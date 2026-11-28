#include "engine/media_engine.h"
#include "common/win_helpers.h"

#include <algorithm>
#include <cmath>

namespace velodesk {

class MediaEngineNotifyImpl final : public IMFMediaEngineNotify {
public:
    explicit MediaEngineNotifyImpl(MediaEnginePlayer* owner) noexcept : owner_(owner) {}

    void Detach() noexcept { owner_.store(nullptr, std::memory_order_release); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) {
            *ppv = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            delete this;
        }
        return count;
    }

    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR /*param1*/, DWORD /*param2*/) override {
        if (auto* owner = owner_.load(std::memory_order_acquire)) {
            owner->OnMediaEngineEvent(event);
        }
        return S_OK;
    }

private:
    ~MediaEngineNotifyImpl() = default;

    std::atomic<ULONG> refCount_{1};
    std::atomic<MediaEnginePlayer*> owner_{nullptr};
};

MediaEnginePlayer::MediaEnginePlayer() = default;

MediaEnginePlayer::~MediaEnginePlayer() {
    Shutdown();
}

bool MediaEnginePlayer::Initialize(HWND targetHwnd, UINT width, UINT height, std::wstring* outError) {
    Shutdown();

    if (!targetHwnd || !::IsWindow(targetHwnd)) {
        if (outError) *outError = L"Invalid target HWND for MediaEnginePlayer.";
        return false;
    }

    targetHwnd_ = targetHwnd;
    width_ = std::max(1u, width);
    height_ = std::max(1u, height);

    wakeEvent_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wakeEvent_) {
        if (outError) *outError = L"CreateEventW failed: " + FormatHResult(HRESULT_FROM_WIN32(::GetLastError()));
        return false;
    }

    if (!CreateDeviceAndSwapChain(targetHwnd_, width_, height_, outError)) {
        Shutdown();
        return false;
    }

    HRESULT hr = ::MFCreateDXGIDeviceManager(&resetToken_, &dxgiDeviceManager_);
    if (FAILED(hr)) {
        if (outError) *outError = L"MFCreateDXGIDeviceManager failed: " + FormatHResult(hr);
        Shutdown();
        return false;
    }

    hr = dxgiDeviceManager_->ResetDevice(d3dDevice_.Get(), resetToken_);
    if (FAILED(hr)) {
        if (outError) *outError = L"IMFDXGIDeviceManager::ResetDevice failed: " + FormatHResult(hr);
        Shutdown();
        return false;
    }

    if (!CreateMediaEngine(outError)) {
        Shutdown();
        return false;
    }

    stopRequested_.store(false, std::memory_order_release);
    renderThread_ = std::jthread([this]() { RenderThreadMain(); });
    return true;
}

void MediaEnginePlayer::Shutdown() {
    stopRequested_.store(true, std::memory_order_release);
    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }

    if (renderThread_.joinable()) {
        renderThread_.join();
    }

    if (notifyCallback_) {
        static_cast<MediaEngineNotifyImpl*>(notifyCallback_.Get())->Detach();
    }

    {
        std::lock_guard lock(engineMutex_);
        if (mediaEngine_) {
            mediaEngine_->Shutdown();
            mediaEngine_.Reset();
        }
        notifyCallback_.Reset();
        dxgiDeviceManager_.Reset();
        reusableBackBuffer_.Reset();
        primaryOutput_.Reset();
        swapChain_.Reset();
        dxgiFactory_.Reset();
        d3dMultithread_.Reset();
        if (d3dContext_) {
            d3dContext_->ClearState();
            d3dContext_->Flush();
            d3dContext_.Reset();
        }
        d3dDevice_.Reset();
    }

    if (wakeEvent_) {
        ::CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
    }

    targetHwnd_ = nullptr;
    width_ = 0;
    height_ = 0;
    videoWidth_ = 0;
    videoHeight_ = 0;
    mediaReady_.store(false, std::memory_order_release);
    mediaError_.store(false, std::memory_order_release);
    prewarmFramePending_.store(false, std::memory_order_release);
    deviceLost_.store(false, std::memory_order_release);
}

bool MediaEnginePlayer::CreateDeviceAndSwapChain(HWND targetHwnd, UINT width, UINT height, std::wstring* outError) {
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    // Never enable D3D11_CREATE_DEVICE_DEBUG in Release builds to avoid SDK debug-layer overhead.
    D3D_FEATURE_LEVEL achieved{};
    HRESULT hr = ::D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        levels,
        ARRAYSIZE(levels),
        D3D11_SDK_VERSION,
        &d3dDevice_,
        &achieved,
        &d3dContext_);

    if (FAILED(hr)) {
        hr = ::D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels + 1,
            ARRAYSIZE(levels) - 1,
            D3D11_SDK_VERSION,
            &d3dDevice_,
            &achieved,
            &d3dContext_);
    }

    if (FAILED(hr)) {
        hr = ::D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels + 1,
            ARRAYSIZE(levels) - 1,
            D3D11_SDK_VERSION,
            &d3dDevice_,
            &achieved,
            &d3dContext_);
    }

    if (FAILED(hr)) {
        if (outError) *outError = L"D3D11CreateDevice failed: " + FormatHResult(hr);
        return false;
    }

    if (SUCCEEDED(d3dDevice_.As(&d3dMultithread_))) {
        d3dMultithread_->SetMultithreadProtected(TRUE);
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    hr = d3dDevice_.As(&dxgiDevice);
    if (FAILED(hr)) {
        if (outError) *outError = L"ID3D11Device -> IDXGIDevice failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice->GetAdapter(&adapter);
    if (FAILED(hr)) {
        if (outError) *outError = L"GetAdapter failed: " + FormatHResult(hr);
        return false;
    }

    adapter->EnumOutputs(0, &primaryOutput_);

    hr = adapter->GetParent(IID_PPV_ARGS(&dxgiFactory_));
    if (FAILED(hr)) {
        if (outError) *outError = L"GetParent(IDXGIFactory2) failed: " + FormatHResult(hr);
        return false;
    }

    dxgiFactory_->MakeWindowAssociation(targetHwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = width;
    scDesc.Height = height;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    hr = dxgiFactory_->CreateSwapChainForHwnd(d3dDevice_.Get(), targetHwnd, &scDesc, nullptr, nullptr, &swapChain_);
    if (FAILED(hr)) {
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        hr = dxgiFactory_->CreateSwapChainForHwnd(d3dDevice_.Get(), targetHwnd, &scDesc, nullptr, nullptr, &swapChain_);
    }
    if (FAILED(hr)) {
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        scDesc.BufferCount = 2;
        hr = dxgiFactory_->CreateSwapChainForHwnd(d3dDevice_.Get(), targetHwnd, &scDesc, nullptr, nullptr, &swapChain_);
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"CreateSwapChainForHwnd failed: " + FormatHResult(hr);
        return false;
    }

    // Create a single reusable ID3D11Texture2D render target for TransferVideoFrame.
    return EnsureReusableBackBufferLocked();
}

bool MediaEnginePlayer::EnsureReusableBackBufferLocked() {
    if (reusableBackBuffer_) {
        return true;
    }
    if (!d3dDevice_ || width_ == 0 || height_ == 0) {
        return false;
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = width_;
    texDesc.Height = height_;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.SampleDesc.Quality = 0;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    const HRESULT hr = d3dDevice_->CreateTexture2D(&texDesc, nullptr, &reusableBackBuffer_);
    return SUCCEEDED(hr) && reusableBackBuffer_;
}

bool MediaEnginePlayer::CreateMediaEngine(std::wstring* outError) {
    ComPtr<IMFMediaEngineClassFactory> factory;
    HRESULT hr = ::CoCreateInstance(
        CLSID_MFMediaEngineClassFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        if (outError) *outError = L"CoCreateInstance(CLSID_MFMediaEngineClassFactory) failed: " + FormatHResult(hr);
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    hr = ::MFCreateAttributes(&attrs, 3);
    if (FAILED(hr)) {
        if (outError) *outError = L"MFCreateAttributes failed: " + FormatHResult(hr);
        return false;
    }

    notifyCallback_.Attach(new MediaEngineNotifyImpl(this));
    hr = attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notifyCallback_.Get());
    if (SUCCEEDED(hr)) {
        hr = attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, dxgiDeviceManager_.Get());
    }
    if (SUCCEEDED(hr)) {
        hr = attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    if (FAILED(hr)) {
        if (outError) *outError = L"Failed to configure MediaEngine attributes: " + FormatHResult(hr);
        return false;
    }

    hr = factory->CreateInstance(0, attrs.Get(), &mediaEngine_);
    if (FAILED(hr)) {
        if (outError) *outError = L"IMFMediaEngineClassFactory::CreateInstance failed: " + FormatHResult(hr);
        return false;
    }

    return true;
}

bool MediaEnginePlayer::RecoverLostDevice() {
    std::lock_guard lock(engineMutex_);
    if (!targetHwnd_ || !::IsWindow(targetHwnd_)) {
        return false;
    }

    reusableBackBuffer_.Reset();
    primaryOutput_.Reset();
    swapChain_.Reset();
    dxgiFactory_.Reset();
    d3dMultithread_.Reset();
    if (d3dContext_) {
        d3dContext_->ClearState();
        d3dContext_->Flush();
        d3dContext_.Reset();
    }
    d3dDevice_.Reset();

    std::wstring err;
    if (!CreateDeviceAndSwapChain(targetHwnd_, std::max(1u, width_), std::max(1u, height_), &err)) {
        return false;
    }

    if (dxgiDeviceManager_ && FAILED(dxgiDeviceManager_->ResetDevice(d3dDevice_.Get(), resetToken_))) {
        return false;
    }

    deviceLost_.store(false, std::memory_order_release);
    return true;
}

bool MediaEnginePlayer::LoadSource(
    const std::wstring& videoPath,
    bool muted,
    double volume,
    bool fillModeCrop,
    bool startPlaying,
    std::wstring* outError) {

    std::wstring url;
    if (!ToFileUrl(videoPath, url)) {
        url = videoPath;
    }

    {
        std::lock_guard lock(engineMutex_);
        if (!mediaEngine_) {
            if (outError) *outError = L"MediaEngine is not initialized.";
            return false;
        }

        currentVolume_ = std::clamp(volume, 0.0, 1.0);
        muted_.store(muted, std::memory_order_release);
        fillModeCrop_.store(fillModeCrop, std::memory_order_release);
        paused_.store(!startPlaying, std::memory_order_release);
        mediaReady_.store(false, std::memory_order_release);
        mediaError_.store(false, std::memory_order_release);
        prewarmFramePending_.store(!startPlaying, std::memory_order_release);
        videoWidth_ = 0;
        videoHeight_ = 0;

        // Apply muted & volume BEFORE SetSource to prevent any brief audio burst on boot.
        mediaEngine_->SetMuted(muted ? TRUE : FALSE);
        mediaEngine_->SetVolume(muted ? 0.0 : currentVolume_);
        mediaEngine_->SetLoop(TRUE);
        mediaEngine_->SetAutoPlay(startPlaying ? TRUE : FALSE);

        Bstr bstrUrl(url);
        if (!bstrUrl) {
            if (outError) *outError = L"Out of memory allocating BSTR.";
            return false;
        }

        const HRESULT hr = mediaEngine_->SetSource(bstrUrl.Get());
        if (FAILED(hr)) {
            if (outError) *outError = L"SetSource failed: " + FormatHResult(hr);
            return false;
        }

        if (startPlaying) {
            mediaEngine_->Play();
        } else {
            mediaEngine_->Load();
        }
    }

    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }
    return true;
}

void MediaEnginePlayer::ClearSource() {
    paused_.store(true, std::memory_order_release);
    mediaReady_.store(false, std::memory_order_release);
    mediaError_.store(false, std::memory_order_release);
    prewarmFramePending_.store(false, std::memory_order_release);

    {
        std::lock_guard lock(engineMutex_);
        videoWidth_ = 0;
        videoHeight_ = 0;
        if (mediaEngine_) {
            mediaEngine_->SetAutoPlay(FALSE);
            mediaEngine_->Pause();
            mediaEngine_->SetSource(nullptr);
        }
    }

    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }
}

bool MediaEnginePlayer::Resize(UINT width, UINT height) {
    const UINT newW = std::max(1u, width);
    const UINT newH = std::max(1u, height);

    {
        std::lock_guard lock(engineMutex_);
        if (newW == width_ && newH == height_) {
            return true;
        }
        width_ = newW;
        height_ = newH;

        if (!swapChain_) {
            return false;
        }

        // Release all references to swap-chain back buffers before ResizeBuffers.
        reusableBackBuffer_.Reset();
        if (d3dContext_) {
            d3dContext_->ClearState();
            d3dContext_->Flush();
        }

        const HRESULT hr = swapChain_->ResizeBuffers(0, width_, height_, DXGI_FORMAT_UNKNOWN, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            deviceLost_.store(true, std::memory_order_release);
        } else if (FAILED(hr)) {
            return false;
        } else {
            RenderSingleFrameLocked();
        }
    }

    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }
    return true;
}

void MediaEnginePlayer::SetPaused(bool paused) {
    const bool prev = paused_.exchange(paused, std::memory_order_acq_rel);
    if (prev == paused) {
        return;
    }

    {
        std::lock_guard lock(engineMutex_);
        if (mediaEngine_) {
            mediaEngine_->SetAutoPlay(!paused ? TRUE : FALSE);
            if (paused) {
                mediaEngine_->Pause();
            } else {
                prewarmFramePending_.store(false, std::memory_order_release);
                mediaEngine_->Play();
            }
        }
    }

    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }
}

void MediaEnginePlayer::SetMuted(bool muted, double volume) {
    muted_.store(muted, std::memory_order_release);
    std::lock_guard lock(engineMutex_);
    currentVolume_ = std::clamp(volume, 0.0, 1.0);
    if (mediaEngine_) {
        mediaEngine_->SetMuted(muted ? TRUE : FALSE);
        mediaEngine_->SetVolume(muted ? 0.0 : currentVolume_);
    }
}

void MediaEnginePlayer::SetFillModeCrop(bool crop) {
    fillModeCrop_.store(crop, std::memory_order_release);
    if (wakeEvent_) {
        ::SetEvent(wakeEvent_);
    }
}

void MediaEnginePlayer::OnMediaEngineEvent(DWORD event) {
    switch (event) {
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
        case MF_MEDIA_ENGINE_EVENT_CANPLAY:
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
        case MF_MEDIA_ENGINE_EVENT_PLAYING:
            mediaError_.store(false, std::memory_order_release);
            mediaReady_.store(true, std::memory_order_release);
            if (wakeEvent_) {
                ::SetEvent(wakeEvent_);
            }
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            mediaReady_.store(false, std::memory_order_release);
            mediaError_.store(true, std::memory_order_release);
            if (wakeEvent_) {
                ::SetEvent(wakeEvent_);
            }
            break;
        default:
            break;
    }
}

MFVideoNormalizedRect MediaEnginePlayer::ComputeSourceRect(UINT targetWidth, UINT targetHeight) const noexcept {
    if (!fillModeCrop_.load(std::memory_order_acquire) ||
        videoWidth_ == 0 || videoHeight_ == 0 || targetWidth == 0 || targetHeight == 0) {
        return MFVideoNormalizedRect{0.0f, 0.0f, 1.0f, 1.0f};
    }

    const double videoAspect = static_cast<double>(videoWidth_) / static_cast<double>(videoHeight_);
    const double targetAspect = static_cast<double>(targetWidth) / static_cast<double>(targetHeight);
    if (std::abs(videoAspect - targetAspect) < 1e-4) {
        return MFVideoNormalizedRect{0.0f, 0.0f, 1.0f, 1.0f};
    }

    if (videoAspect > targetAspect) {
        const float visible = static_cast<float>(targetAspect / videoAspect);
        const float margin = (1.0f - visible) * 0.5f;
        return MFVideoNormalizedRect{margin, 0.0f, 1.0f - margin, 1.0f};
    }

    const float visible = static_cast<float>(videoAspect / targetAspect);
    const float margin = (1.0f - visible) * 0.5f;
    return MFVideoNormalizedRect{0.0f, margin, 1.0f, 1.0f - margin};
}

void MediaEnginePlayer::RenderSingleFrameLocked() {
    if (!mediaEngine_ || !swapChain_ || width_ == 0 || height_ == 0) {
        return;
    }

    if (videoWidth_ == 0 || videoHeight_ == 0) {
        DWORD vw = 0;
        DWORD vh = 0;
        if (SUCCEEDED(mediaEngine_->GetNativeVideoSize(&vw, &vh)) && vw > 0 && vh > 0) {
            videoWidth_ = vw;
            videoHeight_ = vh;
        }
    }

    if (!EnsureReusableBackBufferLocked()) {
        return;
    }

    const MFVideoNormalizedRect srcRect = ComputeSourceRect(width_, height_);
    const RECT dstRect{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    const MFARGB borderColor{0, 0, 0, 255};

    HRESULT hr = mediaEngine_->TransferVideoFrame(reusableBackBuffer_.Get(), &srcRect, &dstRect, &borderColor);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        reusableBackBuffer_.Reset();
        deviceLost_.store(true, std::memory_order_release);
        return;
    }
    if (FAILED(hr)) {
        return;
    }

    ComPtr<ID3D11Texture2D> swapBackBuffer;
    hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&swapBackBuffer));
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            reusableBackBuffer_.Reset();
            deviceLost_.store(true, std::memory_order_release);
        }
        return;
    }

    d3dContext_->CopyResource(swapBackBuffer.Get(), reusableBackBuffer_.Get());

    hr = swapChain_->Present(0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        reusableBackBuffer_.Reset();
        deviceLost_.store(true, std::memory_order_release);
    }
}

void MediaEnginePlayer::RenderThreadMain() {
    ComInitializer comInit(COINIT_MULTITHREADED);

    while (!stopRequested_.load(std::memory_order_acquire)) {
        if (deviceLost_.load(std::memory_order_acquire)) {
            if (!RecoverLostDevice()) {
                ::WaitForSingleObject(wakeEvent_, 250);
                continue;
            }
        }

        const bool isPaused = paused_.load(std::memory_order_acquire);
        const bool isReady = mediaReady_.load(std::memory_order_acquire);
        const bool isErrored = mediaError_.load(std::memory_order_acquire);

        if (isPaused || !isReady || isErrored) {
            if (isPaused && prewarmFramePending_.load(std::memory_order_acquire) && isReady && !isErrored) {
                std::lock_guard lock(engineMutex_);
                LONGLONG pts = 0;
                if (mediaEngine_ && mediaEngine_->OnVideoStreamTick(&pts) == S_OK) {
                    RenderSingleFrameLocked();
                    prewarmFramePending_.store(false, std::memory_order_release);
                }
            }
            ::WaitForSingleObject(wakeEvent_, INFINITE);
            continue;
        }

        bool vblankOk = false;
        const ULONGLONG t0 = ::GetTickCount64();
        if (primaryOutput_) {
            vblankOk = SUCCEEDED(primaryOutput_->WaitForVBlank());
        }
        if (!vblankOk || (::GetTickCount64() - t0) < 2) {
            ::WaitForSingleObject(wakeEvent_, 16);
        }

        if (stopRequested_.load(std::memory_order_acquire) || paused_.load(std::memory_order_acquire)) {
            continue;
        }

        std::lock_guard lock(engineMutex_);
        if (!mediaEngine_ || !swapChain_) {
            continue;
        }

        LONGLONG pts = 0;
        const HRESULT tickHr = mediaEngine_->OnVideoStreamTick(&pts);
        if (tickHr == S_OK) {
            RenderSingleFrameLocked();
        } else if (mediaEngine_->IsEnded()) {
            mediaEngine_->SetCurrentTime(0.0);
            mediaEngine_->Play();
        }
    }
}

}  // namespace velodesk
