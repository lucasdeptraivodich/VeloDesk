#include "engine/frame_extractor.h"
#include "common/win_helpers.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.UserProfile.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace velodesk {
namespace {

std::atomic<uint64_t> g_wallpaperApplySeq{0};
std::mutex g_wallpaperApplyMutex;

struct MfScopeGuard final {
    bool ok = false;
    MfScopeGuard() noexcept {
        ok = SUCCEEDED(::MFStartup(MF_VERSION, MFSTARTUP_LITE));
    }
    ~MfScopeGuard() {
        if (ok) ::MFShutdown();
    }
};

struct BufferLock2DGuard final {
    ComPtr<IMF2DBuffer> buf2d;
    bool locked = false;
    ~BufferLock2DGuard() {
        if (locked && buf2d) buf2d->Unlock2D();
    }
};

struct BufferLock1DGuard final {
    ComPtr<IMFMediaBuffer> buf1d;
    bool locked = false;
    ~BufferLock1DGuard() {
        if (locked && buf1d) buf1d->Unlock();
    }
};

struct WinRtApartmentGuard final {
    bool initialized = false;
    std::wstring error;
    WinRtApartmentGuard() noexcept {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            initialized = true;
        } catch (const winrt::hresult_error& e) {
            error = L"WinRT init_apartment: " + FormatHResult(static_cast<HRESULT>(e.code()));
            if (!e.message().empty()) {
                error += L" (";
                error += e.message().c_str();
                error += L")";
            }
        } catch (...) {
            error = L"WinRT init_apartment failed.";
        }
    }
    ~WinRtApartmentGuard() {
        if (initialized) {
            winrt::uninit_apartment();
        }
    }
};

[[nodiscard]] bool QueryVideoDimensions(
    IMFSourceReader* reader,
    UINT32& outW,
    UINT32& outH,
    LONG& outStride,
    std::wstring* outError) {

    ComPtr<IMFMediaType> type;
    HRESULT hr = reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &type);
    if (FAILED(hr)) {
        if (outError) *outError = L"GetCurrentMediaType failed: " + FormatHResult(hr);
        return false;
    }

    hr = ::MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &outW, &outH);
    if (FAILED(hr) || outW == 0 || outH == 0) {
        if (outError) *outError = L"Invalid video frame dimensions: " + FormatHResult(hr);
        return false;
    }

    UINT32 rawStride = 0;
    if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride)) && rawStride != 0) {
        outStride = static_cast<LONG>(rawStride);
    } else {
        LONG computed = 0;
        if (SUCCEEDED(::MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, outW, &computed)) && computed != 0) {
            outStride = computed;
        } else {
            outStride = static_cast<LONG>(outW * 4);
        }
    }
    return true;
}

[[nodiscard]] WICBitmapTransformOptions QueryExifTransform(IWICBitmapFrameDecode* frame) noexcept {
    ComPtr<IWICMetadataQueryReader> metaReader;
    if (FAILED(frame->GetMetadataQueryReader(&metaReader)) || !metaReader) {
        return WICBitmapTransformRotate0;
    }

    PROPVARIANT pv{};
    ::PropVariantInit(&pv);
    HRESULT hr = metaReader->GetMetadataByName(L"System.Photo.Orientation", &pv);
    if (FAILED(hr)) {
        ::PropVariantClear(&pv);
        hr = metaReader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &pv);
    }

    USHORT orientation = 1;
    if (SUCCEEDED(hr)) {
        if (pv.vt == VT_UI2) orientation = pv.uiVal;
        else if (pv.vt == VT_UI4) orientation = static_cast<USHORT>(pv.ulVal);
    }
    ::PropVariantClear(&pv);

    switch (orientation) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 6: return WICBitmapTransformRotate90;
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

[[nodiscard]] bool EncodeWicSourceToJpeg(
    IWICImagingFactory* wicFactory,
    IWICBitmapSource* source,
    const std::wstring& outputJpegPath,
    UINT maxWidth,
    float jpegQuality,
    std::wstring* outError) {

    if (!wicFactory || !source) {
        return false;
    }

    UINT origW = 0;
    UINT origH = 0;
    HRESULT hr = source->GetSize(&origW, &origH);
    if (FAILED(hr) || origW == 0 || origH == 0) {
        if (outError) *outError = L"Invalid WIC source dimensions: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IWICBitmapSource> finalSource = source;
    UINT finalW = origW;
    UINT finalH = origH;

    if (maxWidth > 0 && origW > maxWidth) {
        finalW = maxWidth;
        finalH = std::max(1u, static_cast<UINT>((static_cast<uint64_t>(origH) * finalW) / origW));
        ComPtr<IWICBitmapScaler> scaler;
        hr = wicFactory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr)) {
            hr = scaler->Initialize(source, finalW, finalH, WICBitmapInterpolationModeFant);
        }
        if (FAILED(hr)) {
            if (outError) *outError = L"IWICBitmapScaler failed: " + FormatHResult(hr);
            return false;
        }
        finalSource = scaler;
    }

    const std::filesystem::path outPath(outputJpegPath);
    if (outPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
    }
    const std::filesystem::path tmpPath = outPath.wstring() + L".tmp";

    {
        ComPtr<IWICStream> stream;
        hr = wicFactory->CreateStream(&stream);
        if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(tmpPath.c_str(), GENERIC_WRITE);
        if (FAILED(hr)) {
            if (outError) *outError = L"IWICStream failed: " + FormatHResult(hr);
            return false;
        }

        ComPtr<IWICBitmapEncoder> encoder;
        hr = wicFactory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
        if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (FAILED(hr)) {
            if (outError) *outError = L"IWICBitmapEncoder failed: " + FormatHResult(hr);
            return false;
        }

        ComPtr<IWICBitmapFrameEncode> frame;
        ComPtr<IPropertyBag2> bag;
        hr = encoder->CreateNewFrame(&frame, &bag);
        if (FAILED(hr)) {
            if (outError) *outError = L"CreateNewFrame failed: " + FormatHResult(hr);
            return false;
        }

        if (bag) {
            PROPBAG2 opt{};
            opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT val{};
            ::VariantInit(&val);
            val.vt = VT_R4;
            val.fltVal = std::clamp(jpegQuality, 0.1f, 1.0f);
            bag->Write(1, &opt, &val);
            ::VariantClear(&val);
        }

        hr = frame->Initialize(bag.Get());
        if (SUCCEEDED(hr)) hr = frame->SetSize(finalW, finalH);
        if (SUCCEEDED(hr)) {
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGR;
            hr = frame->SetPixelFormat(&fmt);
        }
        // Always use WriteSource so WIC converts 32bppBGR -> negotiated JPEG 24bppBGR (WritePixels would corrupt stride/color).
        if (SUCCEEDED(hr)) hr = frame->WriteSource(finalSource.Get(), nullptr);
        if (SUCCEEDED(hr)) hr = frame->Commit();
        if (SUCCEEDED(hr)) hr = encoder->Commit();
        if (FAILED(hr)) {
            ::DeleteFileW(tmpPath.c_str());
            if (outError) *outError = L"WIC JPEG commit failed: " + FormatHResult(hr);
            return false;
        }
    }

    if (!::MoveFileExW(tmpPath.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = ::GetLastError();
        ::DeleteFileW(tmpPath.c_str());
        if (outError) *outError = L"MoveFileExW failed: " + FormatHResult(HRESULT_FROM_WIN32(err));
        return false;
    }

    return true;
}

}  // namespace

bool ExtractFirstFrameToJpeg(
    const std::wstring& videoPath,
    const std::wstring& outputJpegPath,
    UINT maxWidth,
    float jpegQuality,
    std::wstring* outError) {

    if (!std::filesystem::exists(videoPath)) {
        if (outError) *outError = L"Video file not found: " + videoPath;
        return false;
    }

    ComInitializer comInit(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!comInit) {
        if (outError) *outError = L"CoInitializeEx failed: " + FormatHResult(comInit.result());
        return false;
    }

    MfScopeGuard mfScope;
    if (!mfScope.ok) {
        if (outError) *outError = L"MFStartup failed.";
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    HRESULT hr = ::MFCreateAttributes(&attrs, 1);
    if (SUCCEEDED(hr)) {
        hr = attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"MFCreateAttributes failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IMFSourceReader> reader;
    hr = ::MFCreateSourceReaderFromURL(videoPath.c_str(), attrs.Get(), &reader);
    if (FAILED(hr)) {
        if (outError) *outError = L"MFCreateSourceReaderFromURL failed: " + FormatHResult(hr);
        return false;
    }

    hr = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    if (SUCCEEDED(hr)) {
        hr = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"Failed to select video stream: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IMFMediaType> rgbType;
    hr = ::MFCreateMediaType(&rgbType);
    if (SUCCEEDED(hr)) hr = rgbType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = rgbType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (SUCCEEDED(hr)) {
        hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, rgbType.Get());
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"Failed to negotiate MFVideoFormat_RGB32: " + FormatHResult(hr);
        return false;
    }

    UINT32 width = 0;
    UINT32 height = 0;
    LONG defaultStride = 0;
    if (!QueryVideoDimensions(reader.Get(), width, height, defaultStride, outError)) {
        return false;
    }

    PropVariant zeroPos;
    zeroPos.SetInt64(0);
    hr = reader->SetCurrentPosition(GUID_NULL, zeroPos.Get());
    if (FAILED(hr)) {
        if (outError) *outError = L"SetCurrentPosition(0) failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IMFSample> sample;
    for (int i = 0; i < 32; ++i) {
        DWORD streamIdx = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> candidate;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &streamIdx, &flags, &ts, &candidate);
        if (FAILED(hr)) {
            if (outError) *outError = L"ReadSample failed: " + FormatHResult(hr);
            return false;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            if (!QueryVideoDimensions(reader.Get(), width, height, defaultStride, outError)) {
                return false;
            }
        }
        if (candidate) {
            sample = std::move(candidate);
            break;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            break;
        }
    }

    if (!sample) {
        if (outError) *outError = L"No video frame decoded at 00:00.000.";
        return false;
    }

    ComPtr<IMFMediaBuffer> buf;
    hr = sample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr)) {
        if (outError) *outError = L"ConvertToContiguousBuffer failed: " + FormatHResult(hr);
        return false;
    }

    BYTE* topScanline = nullptr;
    LONG signedPitch = defaultStride;
    DWORD flatLen = 0;
    BufferLock2DGuard lock2d;
    BufferLock1DGuard lock1d;

    if (SUCCEEDED(buf.As(&lock2d.buf2d)) && SUCCEEDED(lock2d.buf2d->Lock2D(&topScanline, &signedPitch))) {
        lock2d.locked = true;
    } else {
        BYTE* rawData = nullptr;
        hr = buf->Lock(&rawData, nullptr, &flatLen);
        if (FAILED(hr) || !rawData) {
            if (outError) *outError = L"IMFMediaBuffer::Lock failed: " + FormatHResult(hr);
            return false;
        }
        lock1d.buf1d = buf;
        lock1d.locked = true;
        topScanline = rawData;
        signedPitch = defaultStride;
    }

    const UINT rowBytes = width * 4;
    const UINT absPitch = static_cast<UINT>(signedPitch >= 0 ? signedPitch : -signedPitch);
    if (absPitch < rowBytes || (lock1d.locked && flatLen < absPitch * height)) {
        if (outError) *outError = L"Decoded frame buffer size mismatch.";
        return false;
    }

    std::vector<BYTE> topDownScratch;
    BYTE* writePtr = topScanline;
    UINT writeStride = absPitch;

    if (signedPitch < 0) {
        topDownScratch.resize(static_cast<size_t>(rowBytes) * height);
        for (UINT y = 0; y < height; ++y) {
            const BYTE* srcRow = lock2d.locked
                ? (topScanline + static_cast<std::ptrdiff_t>(y) * signedPitch)
                : (topScanline + static_cast<size_t>(height - 1 - y) * absPitch);
            std::memcpy(topDownScratch.data() + static_cast<size_t>(y) * rowBytes, srcRow, rowBytes);
        }
        writePtr = topDownScratch.data();
        writeStride = rowBytes;
    }

    ComPtr<IWICImagingFactory> wicFactory;
    hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
    if (FAILED(hr)) {
        if (outError) *outError = L"CoCreateInstance(CLSID_WICImagingFactory) failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IWICBitmap> srcBmp;
    hr = wicFactory->CreateBitmapFromMemory(
        width,
        height,
        GUID_WICPixelFormat32bppBGR,
        writeStride,
        writeStride * height,
        writePtr,
        &srcBmp);
    if (FAILED(hr)) {
        if (outError) *outError = L"CreateBitmapFromMemory failed: " + FormatHResult(hr);
        return false;
    }

    return EncodeWicSourceToJpeg(wicFactory.Get(), srcBmp.Get(), outputJpegPath, maxWidth, jpegQuality, outError);
}

bool ExtractStillImageToJpeg(
    const std::wstring& stillImagePath,
    const std::wstring& outputJpegPath,
    UINT maxWidth,
    float jpegQuality,
    std::wstring* outError) {

    if (!std::filesystem::exists(stillImagePath)) {
        if (outError) *outError = L"Still image not found: " + stillImagePath;
        return false;
    }

    ComInitializer comInit(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!comInit) {
        if (outError) *outError = L"CoInitializeEx failed: " + FormatHResult(comInit.result());
        return false;
    }

    ComPtr<IWICImagingFactory> wicFactory;
    HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
    if (FAILED(hr)) {
        if (outError) *outError = L"CoCreateInstance(CLSID_WICImagingFactory) failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    hr = wicFactory->CreateDecoderFromFilename(
        stillImagePath.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnLoad,
        &decoder);
    if (FAILED(hr)) {
        if (outError) *outError = L"WIC CreateDecoderFromFilename failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr)) {
        if (outError) *outError = L"WIC GetFrame failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IWICBitmapSource> orientedSource = frame;
    const WICBitmapTransformOptions exifTransform = QueryExifTransform(frame.Get());
    if (exifTransform != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmapFlipRotator> rotator;
        if (SUCCEEDED(wicFactory->CreateBitmapFlipRotator(&rotator)) &&
            SUCCEEDED(rotator->Initialize(frame.Get(), exifTransform))) {
            orientedSource = rotator;
        }
    }

    ComPtr<IWICFormatConverter> converter;
    hr = wicFactory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) {
        hr = converter->Initialize(
            orientedSource.Get(),
            GUID_WICPixelFormat32bppBGR,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom);
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"WIC format conversion failed: " + FormatHResult(hr);
        return false;
    }

    return EncodeWicSourceToJpeg(wicFactory.Get(), converter.Get(), outputJpegPath, maxWidth, jpegQuality, outError);
}

bool ExtractWallpaperPreviewToJpeg(
    const std::wstring& stillImagePath,
    const std::wstring& videoPath,
    const std::wstring& outputJpegPath,
    UINT maxWidth,
    float jpegQuality,
    std::wstring* outError) {

    if (!stillImagePath.empty() && std::filesystem::exists(stillImagePath)) {
        std::wstring stillErr;
        if (ExtractStillImageToJpeg(stillImagePath, outputJpegPath, maxWidth, jpegQuality, &stillErr)) {
            return true;
        }
        // Automatic fallback if system lacks HEIF/HEIC WIC codec -> decode frame 00:00.000 from .MOV.
    }

    return ExtractFirstFrameToJpeg(videoPath, outputJpegPath, maxWidth, jpegQuality, outError);
}

namespace {

[[nodiscard]] std::wstring NormalizeAbsPath(const std::wstring& path) {
    if (path.empty()) return {};
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(path, ec);
    p.make_preferred();
    return p.empty() ? path : p.wstring();
}

void PostLockSyncResult(
    HWND notifyHwnd,
    std::wstring wallpaperId,
    bool succeeded,
    bool userInitiated,
    std::wstring error) {

    if (!notifyHwnd || !::IsWindow(notifyHwnd)) {
        return;
    }
    auto payload = std::make_unique<LockSyncResultPayload>();
    payload->wallpaperId = std::move(wallpaperId);
    payload->succeeded = succeeded;
    payload->userInitiated = userInitiated;
    payload->error = std::move(error);

    if (::PostMessageW(
            notifyHwnd,
            WM_VELODESK_LOCKSYNC_RESULT,
            0,
            reinterpret_cast<LPARAM>(payload.get()))) {
        payload.release();
    }
}

[[nodiscard]] bool IsLockScreenPointingTo(const std::wstring& expectedAbsPath) {
    try {
        const auto uri = winrt::Windows::System::UserProfile::LockScreen::OriginalImageFile();
        if (!uri) {
            return false;
        }
        const std::wstring rawUri = uri.AbsoluteUri().c_str();
        wchar_t localPath[MAX_PATH * 4]{};
        DWORD len = ARRAYSIZE(localPath);
        if (FAILED(::PathCreateFromUrlW(rawUri.c_str(), localPath, &len, 0))) {
            return false;
        }
        std::error_code ec;
        if (std::filesystem::equivalent(
                std::filesystem::path(localPath),
                std::filesystem::path(expectedAbsPath),
                ec)) {
            return true;
        }
        return ::_wcsicmp(localPath, expectedAbsPath.c_str()) == 0;
    } catch (...) {
        return false;
    }
}

[[nodiscard]] bool ApplyLockScreenImageWinRt(
    const std::wstring& absPath,
    uint64_t seq,
    std::wstring& outError) {

    auto formatWinRtErr = [](const wchar_t* stage, const winrt::hresult_error& e) -> std::wstring {
        std::wstring msg = std::wstring(stage) + L": " + FormatHResult(static_cast<HRESULT>(e.code()));
        if (!e.message().empty()) {
            msg += L" (";
            msg += e.message().c_str();
            msg += L")";
        }
        return msg;
    };

    try {
        const auto storageFile =
            winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(absPath).get();
        if (!storageFile) {
            outError = L"StorageFile::GetFileFromPathAsync returned null.";
            return false;
        }
        if (g_wallpaperApplySeq.load(std::memory_order_acquire) != seq) {
            return true;
        }

        try {
            winrt::Windows::System::UserProfile::LockScreen::SetImageFileAsync(storageFile).get();
            return true;
        } catch (const winrt::hresult_error& fileErr) {
            if (g_wallpaperApplySeq.load(std::memory_order_acquire) != seq) {
                return true;
            }
            // Fallback to stream API if file-based activation hits a Windows sharing/broker quirk.
            try {
                const auto stream =
                    storageFile.OpenAsync(winrt::Windows::Storage::FileAccessMode::Read).get();
                if (stream && g_wallpaperApplySeq.load(std::memory_order_acquire) == seq) {
                    winrt::Windows::System::UserProfile::LockScreen::SetImageStreamAsync(stream).get();
                    return true;
                }
            } catch (const winrt::hresult_error& streamErr) {
                outError = formatWinRtErr(L"LockScreen::SetImageStreamAsync", streamErr);
                return false;
            }
            outError = formatWinRtErr(L"LockScreen::SetImageFileAsync", fileErr);
            return false;
        }
    } catch (const winrt::hresult_error& e) {
        outError = formatWinRtErr(L"StorageFile::GetFileFromPathAsync", e);
        return false;
    } catch (const std::exception& ex) {
        outError = L"LockScreen exception: " + Utf8ToWide(ex.what());
        return false;
    } catch (...) {
        outError = L"LockScreen sync failed with an unknown exception.";
        return false;
    }
}

}  // namespace

bool ApplyDesktopWallpaper(
    const std::wstring& imagePath,
    bool syncLockScreen,
    std::wstring* outError,
    HWND notifyHwnd,
    const std::wstring& wallpaperId,
    bool userInitiated) {

    if (imagePath.empty() || !std::filesystem::exists(imagePath)) {
        if (outError) *outError = L"Wallpaper image not found: " + imagePath;
        return false;
    }

    const std::wstring absPath = NormalizeAbsPath(imagePath);
    const uint64_t seq = g_wallpaperApplySeq.fetch_add(1, std::memory_order_acq_rel) + 1;

    // Run both SystemParametersInfoW and C++/WinRT LockScreen sync asynchronously
    // on a detached background thread so UI interaction remains instantaneous without any hitch.
    std::thread([absPath, syncLockScreen, seq, notifyHwnd, wallpaperId, userInitiated]() {
        std::lock_guard lock(g_wallpaperApplyMutex);
        if (g_wallpaperApplySeq.load(std::memory_order_acquire) != seq) {
            return;
        }

        ::SystemParametersInfoW(
            SPI_SETDESKWALLPAPER,
            0,
            const_cast<LPWSTR>(absPath.c_str()),
            SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);

        if (syncLockScreen && g_wallpaperApplySeq.load(std::memory_order_acquire) == seq) {
            bool ok = false;
            std::wstring lockErr;
            {
                WinRtApartmentGuard winrtGuard;
                if (winrtGuard.initialized) {
                    ok = ApplyLockScreenImageWinRt(absPath, seq, lockErr);
                } else {
                    lockErr = winrtGuard.error;
                }
            }
            if (g_wallpaperApplySeq.load(std::memory_order_acquire) == seq) {
                PostLockSyncResult(notifyHwnd, wallpaperId, ok, userInitiated, std::move(lockErr));
            }
        }

        TrimProcessWorkingSet();
    }).detach();

    return true;
}

void SyncLockScreenForWallpaperAsync(
    const std::wstring& wallpaperId,
    const std::wstring& stillImagePath,
    const std::wstring& videoPath,
    const std::wstring& cachedImagePath,
    bool onlyIfNeeded,
    bool allowRegenerateCache,
    bool userInitiated,
    HWND notifyHwnd) {

    if (cachedImagePath.empty()) {
        return;
    }

    const std::wstring absCachePath = NormalizeAbsPath(cachedImagePath);
    const uint64_t seq = g_wallpaperApplySeq.fetch_add(1, std::memory_order_acq_rel) + 1;

    std::thread([wallpaperId, stillImagePath, videoPath, absCachePath, onlyIfNeeded, allowRegenerateCache, userInitiated, notifyHwnd, seq]() {
        std::lock_guard lock(g_wallpaperApplyMutex);
        if (g_wallpaperApplySeq.load(std::memory_order_acquire) != seq) {
            return;
        }

        std::error_code ec;
        bool cacheValid =
            std::filesystem::exists(absCachePath, ec) &&
            std::filesystem::file_size(absCachePath, ec) > 0;
        bool regeneratedCache = false;
        std::wstring extractErr;

        if ((!cacheValid || allowRegenerateCache) &&
            !videoPath.empty() &&
            std::filesystem::exists(videoPath, ec)) {
            std::wstring tempErr;
            if (ExtractWallpaperPreviewToJpeg(stillImagePath, videoPath, absCachePath, 0, 0.92f, &tempErr)) {
                cacheValid = true;
                regeneratedCache = true;
            } else if (!cacheValid) {
                extractErr = std::move(tempErr);
            }
        }

        if (g_wallpaperApplySeq.load(std::memory_order_acquire) != seq) {
            return;
        }

        if (!cacheValid) {
            if (extractErr.empty()) {
                extractErr = L"Cached first-frame image not found: " + absCachePath;
            }
            PostLockSyncResult(notifyHwnd, wallpaperId, false, userInitiated, std::move(extractErr));
            TrimProcessWorkingSet();
            return;
        }

        if (regeneratedCache) {
            ::SystemParametersInfoW(
                SPI_SETDESKWALLPAPER,
                0,
                const_cast<LPWSTR>(absCachePath.c_str()),
                SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
        }

        bool needApply = true;
        bool ok = false;
        std::wstring lockErr;
        {
            WinRtApartmentGuard winrtGuard;
            if (!winrtGuard.initialized) {
                lockErr = winrtGuard.error;
            } else {
                if (onlyIfNeeded && !regeneratedCache && IsLockScreenPointingTo(absCachePath)) {
                    needApply = false;
                } else {
                    ok = ApplyLockScreenImageWinRt(absCachePath, seq, lockErr);
                }
            }
        }

        if (needApply && g_wallpaperApplySeq.load(std::memory_order_acquire) == seq) {
            PostLockSyncResult(notifyHwnd, wallpaperId, ok, userInitiated, std::move(lockErr));
        }

        TrimProcessWorkingSet();
    }).detach();
}

}  // namespace velodesk
