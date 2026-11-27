#include "engine/frame_extractor.h"
#include "common/win_helpers.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <vector>

namespace velodesk {
namespace {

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

    const std::filesystem::path outPath(outputJpegPath);
    if (outPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
    }
    const std::filesystem::path tmpPath = outPath.wstring() + L".tmp";

    {
        ComPtr<IWICImagingFactory> wicFactory;
        hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
        if (FAILED(hr)) {
            if (outError) *outError = L"CoCreateInstance(CLSID_WICImagingFactory) failed: " + FormatHResult(hr);
            return false;
        }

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

        if (SUCCEEDED(hr) && maxWidth > 0 && width > maxWidth) {
            // RAM/Disk optimization: downscale library preview thumbnails to maxWidth (e.g. 320px).
            const UINT targetW = maxWidth;
            const UINT targetH = std::max(1u, static_cast<UINT>((static_cast<uint64_t>(height) * targetW) / width));

            ComPtr<IWICBitmap> srcBmp;
            hr = wicFactory->CreateBitmapFromMemory(
                width,
                height,
                GUID_WICPixelFormat32bppBGR,
                writeStride,
                writeStride * height,
                writePtr,
                &srcBmp);

            ComPtr<IWICBitmapScaler> scaler;
            if (SUCCEEDED(hr)) hr = wicFactory->CreateBitmapScaler(&scaler);
            if (SUCCEEDED(hr)) hr = scaler->Initialize(srcBmp.Get(), targetW, targetH, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) hr = frame->SetSize(targetW, targetH);
            if (SUCCEEDED(hr)) {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGR;
                hr = frame->SetPixelFormat(&fmt);
            }
            if (SUCCEEDED(hr)) hr = frame->WriteSource(scaler.Get(), nullptr);
        } else {
            if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
            if (SUCCEEDED(hr)) {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGR;
                hr = frame->SetPixelFormat(&fmt);
            }
            if (SUCCEEDED(hr)) hr = frame->WritePixels(height, writeStride, writeStride * height, writePtr);
        }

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

bool ApplyDesktopWallpaper(const std::wstring& imagePath, std::wstring* outError) {
    std::error_code ec;
    const std::wstring absPath = std::filesystem::absolute(imagePath, ec).wstring();
    const std::wstring& target = absPath.empty() ? imagePath : absPath;

    if (!::SystemParametersInfoW(
            SPI_SETDESKWALLPAPER,
            0,
            const_cast<LPWSTR>(target.c_str()),
            SPIF_UPDATEINIFILE | SPIF_SENDCHANGE)) {
        if (outError) {
            *outError = L"SystemParametersInfoW failed: " + FormatHResult(HRESULT_FROM_WIN32(::GetLastError()));
        }
        return false;
    }
    return true;
}

}  // namespace velodesk
