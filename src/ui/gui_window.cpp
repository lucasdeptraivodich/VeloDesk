#include "ui/gui_window.h"
#include "common/win_helpers.h"
#include "resource.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <string_view>
#include <vector>

namespace velodesk {
namespace {

constexpr UINT_PTR kUiRefreshTimerId = 1;
constexpr UINT kUiRefreshIntervalMs = 500;
constexpr UINT_PTR kNoticeTimerId = 2;
constexpr UINT kNoticeDurationMs = 6000;

[[nodiscard]] bool PointInRect(float x, float y, const D2D1_RECT_F& r) noexcept {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

[[nodiscard]] D2D1_COLOR_F HexColor(uint32_t rgb, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        alpha);
}

void EnableDarkTitleBar(HWND hwnd) noexcept {
    const BOOL dark = TRUE;
    if (FAILED(::DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        ::DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
}

[[nodiscard]] bool IsSupportedInputExtension(const std::filesystem::path& p) {
    std::wstring ext = p.extension().wstring();
    for (wchar_t& c : ext) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return ext == L".mp4" || ext == L".mov" || ext == L".m4v" ||
           ext == L".heic" || ext == L".jpg" || ext == L".jpeg";
}

}  // namespace

GuiWindow::~GuiWindow() {
    Destroy();
}

void GuiWindow::Initialize(HINSTANCE hInstance, GuiCallbacks callbacks) {
    hInstance_ = hInstance;
    callbacks_ = std::move(callbacks);
}

bool GuiWindow::EnsureWindowCreated() {
    if (hwnd_ && ::IsWindow(hwnd_)) {
        return true;
    }

    if (!iconBig_) {
        iconBig_ = static_cast<HICON>(::LoadImageW(
            hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    }
    if (!iconSmall_) {
        iconSmall_ = static_cast<HICON>(::LoadImageW(
            hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = StaticWndProc;
    wc.hInstance = hInstance_;
    wc.hIcon = iconBig_ ? iconBig_ : ::LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = iconSmall_ ? iconSmall_ : wc.hIcon;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kGuiWindowClass;
    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    hwnd_ = ::CreateWindowExW(
        0,
        kGuiWindowClass,
        L"VeloDesk",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        1020,
        660,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (!hwnd_) {
        return false;
    }

    if (iconBig_) ::SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconBig_));
    if (iconSmall_) ::SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconSmall_));

    dpi_ = ::GetDpiForWindow(hwnd_);
    const int physW = ::MulDiv(1020, static_cast<int>(dpi_), 96);
    const int physH = ::MulDiv(660, static_cast<int>(dpi_), 96);
    ::SetWindowPos(hwnd_, nullptr, 0, 0, physW, physH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    EnableDarkTitleBar(hwnd_);
    ::DragAcceptFiles(hwnd_, TRUE);
    return true;
}

void GuiWindow::Destroy() {
    ReleaseAllD2dResources();
    if (hwnd_ && ::IsWindow(hwnd_)) {
        ::DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    if (iconBig_) {
        ::DestroyIcon(iconBig_);
        iconBig_ = nullptr;
    }
    if (iconSmall_) {
        ::DestroyIcon(iconSmall_);
        iconSmall_ = nullptr;
    }
}

void GuiWindow::Show() {
    if (!EnsureWindowCreated()) {
        return;
    }
    ::ShowWindow(hwnd_, SW_SHOWNORMAL);
    ::SetForegroundWindow(hwnd_);
    ::SetTimer(hwnd_, kUiRefreshTimerId, kUiRefreshIntervalMs, nullptr);
    Refresh();
}

void GuiWindow::Hide() {
    if (!hwnd_) return;
    ::KillTimer(hwnd_, kUiRefreshTimerId);
    ::KillTimer(hwnd_, kNoticeTimerId);
    ::ShowWindow(hwnd_, SW_HIDE);

    ReleaseAllD2dResources();
    if (callbacks_.onGuiHidden) {
        callbacks_.onGuiHidden();
    }
}

void GuiWindow::Refresh() {
    if (hwnd_ && ::IsWindowVisible(hwnd_)) {
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void GuiWindow::SetNotice(const std::wstring& text) {
    noticeText_ = text;
    if (hwnd_ && ::IsWindow(hwnd_)) {
        if (!noticeText_.empty()) {
            ::SetTimer(hwnd_, kNoticeTimerId, kNoticeDurationMs, nullptr);
        } else {
            ::KillTimer(hwnd_, kNoticeTimerId);
        }
        Refresh();
    }
}

void GuiWindow::ClearNotice() {
    if (!noticeText_.empty()) {
        noticeText_.clear();
        if (hwnd_ && ::IsWindow(hwnd_)) {
            ::KillTimer(hwnd_, kNoticeTimerId);
            Refresh();
        }
    }
}

bool GuiWindow::IsVisible() const noexcept {
    return hwnd_ && ::IsWindowVisible(hwnd_);
}

bool GuiWindow::EnsureDeviceIndependentResources() {
    if (d2dFactory_ && dwriteFactory_ && wicFactory_) {
        return true;
    }

    if (FAILED(::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.ReleaseAndGetAddressOf()))) {
        return false;
    }
    if (FAILED(::DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwriteFactory_.ReleaseAndGetAddressOf())))) {
        return false;
    }
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory_)))) {
        return false;
    }

    auto makeFmt = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out,
                       DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                       DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                       bool trimEllipsis = false) -> bool {
        if (FAILED(dwriteFactory_->CreateTextFormat(
                L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                size, L"en-us", out.ReleaseAndGetAddressOf()))) {
            return false;
        }
        out->SetTextAlignment(align);
        out->SetParagraphAlignment(valign);
        if (trimEllipsis) {
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(out.Get(), &ellipsis))) {
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                out->SetTrimming(&trimming, ellipsis.Get());
            }
        }
        return true;
    };

    return makeFmt(21.0f, DWRITE_FONT_WEIGHT_BOLD, titleFormat_) &&
           makeFmt(12.0f, DWRITE_FONT_WEIGHT_NORMAL, subtitleFormat_) &&
           makeFmt(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, sectionFormat_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
           makeFmt(13.0f, DWRITE_FONT_WEIGHT_MEDIUM, bodyFormat_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true) &&
           makeFmt(11.5f, DWRITE_FONT_WEIGHT_MEDIUM, switchFormat_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true) &&
           makeFmt(11.5f, DWRITE_FONT_WEIGHT_NORMAL, smallFormat_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER) &&
           makeFmt(10.5f, DWRITE_FONT_WEIGHT_BOLD, badgeFormat_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
}

bool GuiWindow::EnsureRenderTarget() {
    if (renderTarget_) {
        return true;
    }
    if (!hwnd_ || !EnsureDeviceIndependentResources()) {
        return false;
    }

    RECT rc{};
    ::GetClientRect(hwnd_, &rc);
    const UINT pxW = std::max(1u, static_cast<UINT>(rc.right - rc.left));
    const UINT pxH = std::max(1u, static_cast<UINT>(rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    rtProps.dpiX = static_cast<float>(dpi_);
    rtProps.dpiY = static_cast<float>(dpi_);

    const D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps =
        D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(pxW, pxH));

    if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &renderTarget_))) {
        return false;
    }

    renderTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    if (FAILED(renderTarget_->CreateSolidColorBrush(HexColor(0xFFFFFF), &brush_))) {
        ReleaseAllD2dResources();
        return false;
    }

    dipWidth_ = static_cast<float>(pxW) * 96.0f / static_cast<float>(dpi_);
    dipHeight_ = static_cast<float>(pxH) * 96.0f / static_cast<float>(dpi_);
    return true;
}

void GuiWindow::ReleaseAllD2dResources() {
    thumbCache_.clear();
    brush_.Reset();
    renderTarget_.Reset();
    titleFormat_.Reset();
    subtitleFormat_.Reset();
    sectionFormat_.Reset();
    bodyFormat_.Reset();
    switchFormat_.Reset();
    smallFormat_.Reset();
    badgeFormat_.Reset();
    wicFactory_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

ID2D1Bitmap* GuiWindow::GetOrLoadThumbnail(const std::wstring& id, const std::wstring& thumbPath) {
    if (!renderTarget_ || !wicFactory_ || id.empty() || thumbPath.empty()) {
        return nullptr;
    }

    auto it = thumbCache_.find(id);
    if (it != thumbCache_.end()) {
        return it->second.Get();
    }

    if (!std::filesystem::exists(thumbPath)) {
        return nullptr;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wicFactory_->CreateDecoderFromFilename(
            thumbPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return nullptr;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return nullptr;
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wicFactory_->CreateFormatConverter(&converter))) {
        return nullptr;
    }

    if (FAILED(converter->Initialize(
            frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(renderTarget_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap))) {
        return nullptr;
    }

    ID2D1Bitmap* raw = bitmap.Get();
    thumbCache_.emplace(id, std::move(bitmap));
    return raw;
}

void GuiWindow::ComputeLayout(const AppConfig& cfg) {
    const float pad = 24.0f;
    const float headerH = 74.0f;
    const float dockH = 148.0f;

    addBtnRect_ = D2D1::RectF(dipWidth_ - pad - 168.0f, 18.0f, dipWidth_ - pad, 54.0f);
    galleryAreaRect_ = D2D1::RectF(pad, headerH + 6.0f, dipWidth_ - pad, std::max(headerH + 140.0f, dipHeight_ - dockH - 10.0f));
    dockRect_ = D2D1::RectF(0.0f, dipHeight_ - dockH, dipWidth_, dipHeight_);

    cards_.clear();
    const float areaW = galleryAreaRect_.right - galleryAreaRect_.left - 12.0f;
    const float gap = 16.0f;
    const int cols = std::max(2, static_cast<int>(std::floor((areaW + gap) / (230.0f + gap))));
    const float cardW = (areaW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float thumbH = std::round(cardW * 9.0f / 16.0f);
    const float cardH = thumbH + 38.0f;

    const int count = static_cast<int>(cfg.library.size());
    const int rows = (count + cols - 1) / cols;
    const float totalContentH = rows > 0 ? (rows * cardH + (rows - 1) * gap) : 0.0f;
    const float viewH = galleryAreaRect_.bottom - galleryAreaRect_.top;
    maxScrollY_ = std::max(0.0f, totalContentH - viewH);
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScrollY_);

    for (int i = 0; i < count; ++i) {
        const int r = i / cols;
        const int c = i % cols;
        const float x = galleryAreaRect_.left + static_cast<float>(c) * (cardW + gap);
        const float y = galleryAreaRect_.top + static_cast<float>(r) * (cardH + gap) - scrollY_;

        CardLayout cl;
        cl.cardRect = D2D1::RectF(x, y, x + cardW, y + cardH);
        cl.thumbRect = D2D1::RectF(x + 6.0f, y + 6.0f, x + cardW - 6.0f, y + 6.0f + thumbH - 6.0f);
        cl.labelRect = D2D1::RectF(x + 10.0f, y + thumbH + 4.0f, x + cardW - 10.0f, y + cardH - 6.0f);
        cl.deleteRect = D2D1::RectF(x + cardW - 32.0f, y + 12.0f, x + cardW - 12.0f, y + 32.0f);
        cl.id = cfg.library[static_cast<size_t>(i)].id;
        cl.name = cfg.library[static_cast<size_t>(i)].name;
        cl.thumbPath = cfg.library[static_cast<size_t>(i)].thumbPath;
        cl.isLivePhoto = cfg.library[static_cast<size_t>(i)].isLivePhoto;
        cl.active = (!cfg.activeId.empty() && cfg.library[static_cast<size_t>(i)].id == cfg.activeId);
        cl.isFileMissing = callbacks_.isWallpaperMissing ? callbacks_.isWallpaperMissing(cl.id) : false;
        cards_.push_back(std::move(cl));
    }

    // Left column in bottom dock: Play/Pause, Mute, Fill/Fit + Volume Slider
    const float dy = dockRect_.top + 20.0f;
    playPauseRect_ = D2D1::RectF(pad, dy, pad + 100.0f, dy + 38.0f);
    muteRect_ = D2D1::RectF(pad + 108.0f, dy, pad + 196.0f, dy + 38.0f);
    fillModeBtnRect_ = D2D1::RectF(pad + 204.0f, dy, pad + 292.0f, dy + 38.0f);
    volumeTrackRect_ = D2D1::RectF(pad, dy + 56.0f, pad + 242.0f, dy + 80.0f);

    // Right column in bottom dock: 2x2 grid of 1-click toggles
    const float rightColX = std::max(pad + 312.0f, dipWidth_ * 0.34f);
    const float rightTotalW = std::max(400.0f, dipWidth_ - pad - rightColX);
    const float colGap = 16.0f;
    const float switchColW = (rightTotalW - colGap) * 0.5f;

    toggleBootRect_ = D2D1::RectF(rightColX, dy - 2.0f, rightColX + switchColW, dy + 42.0f);
    toggleFullscreenRect_ = D2D1::RectF(rightColX + switchColW + colGap, dy - 2.0f, rightColX + rightTotalW, dy + 42.0f);
    toggleBatteryRect_ = D2D1::RectF(rightColX, dy + 54.0f, rightColX + switchColW, dy + 98.0f);
    toggleLockSyncRect_ = D2D1::RectF(rightColX + switchColW + colGap, dy + 54.0f, rightColX + rightTotalW, dy + 98.0f);
}

void GuiWindow::DrawToggleSwitch(
    const D2D1_RECT_F& rowRect,
    const wchar_t* title,
    bool checked,
    bool hovered) {

    brush_->SetColor(HexColor(hovered ? 0x222836 : 0x1B202B));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(rowRect, 8.0f, 8.0f), brush_.Get());

    brush_->SetColor(HexColor(checked ? 0x3B82F6 : 0x2D3548, checked ? 0.55f : 1.0f));
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(rowRect, 8.0f, 8.0f), brush_.Get(), 1.0f);

    const float pillW = 36.0f;
    const float pillH = 20.0f;
    const float pillX = rowRect.right - 10.0f - pillW;
    const float pillY = (rowRect.top + rowRect.bottom - pillH) * 0.5f;
    const D2D1_RECT_F pillRect = D2D1::RectF(pillX, pillY, pillX + pillW, pillY + pillH);

    brush_->SetColor(HexColor(checked ? 0x3B82F6 : 0x374151));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(pillRect, pillH * 0.5f, pillH * 0.5f), brush_.Get());

    const float knobR = 7.0f;
    const float knobCx = checked ? (pillRect.right - 10.0f) : (pillRect.left + 10.0f);
    const float knobCy = (pillRect.top + pillRect.bottom) * 0.5f;
    brush_->SetColor(HexColor(0xFFFFFF));
    renderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobCx, knobCy), knobR, knobR), brush_.Get());

    const D2D1_RECT_F textRect = D2D1::RectF(rowRect.left + 10.0f, rowRect.top, pillRect.left - 8.0f, rowRect.bottom);
    brush_->SetColor(HexColor(0xE5E7EB));
    renderTarget_->DrawTextW(title, static_cast<UINT32>(::wcslen(title)), switchFormat_.Get(), textRect, brush_.Get());
}

void GuiWindow::Render() {
    if (!EnsureRenderTarget()) {
        return;
    }

    const AppConfig cfg = callbacks_.queryConfig ? callbacks_.queryConfig() : AppConfig{};
    const RuntimeStatus st = callbacks_.queryStatus ? callbacks_.queryStatus() : RuntimeStatus{};
    ComputeLayout(cfg);

    renderTarget_->BeginDraw();
    renderTarget_->Clear(HexColor(0x111319));

    // 1. Header
    const float pad = 24.0f;
    constexpr std::wstring_view kTitle = L"VeloDesk";
    brush_->SetColor(HexColor(0xF9FAFB));
    renderTarget_->DrawTextW(
        kTitle.data(), static_cast<UINT32>(kTitle.size()),
        titleFormat_.Get(), D2D1::RectF(pad, 12.0f, 180.0f, 44.0f), brush_.Get());

    if (!noticeText_.empty()) {
        const D2D1_RECT_F noticeRect = D2D1::RectF(pad, 43.0f, addBtnRect_.left - 16.0f, 67.0f);
        brush_->SetColor(HexColor(0xF59E0B, 0.16f));
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(noticeRect, 6.0f, 6.0f), brush_.Get());
        brush_->SetColor(HexColor(0xF59E0B, 0.70f));
        renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(noticeRect, 6.0f, 6.0f), brush_.Get(), 1.0f);
        brush_->SetColor(HexColor(0xFCD34D));
        renderTarget_->DrawTextW(
            noticeText_.c_str(),
            static_cast<UINT32>(noticeText_.size()),
            subtitleFormat_.Get(),
            D2D1::RectF(noticeRect.left + 10.0f, noticeRect.top, noticeRect.right - 10.0f, noticeRect.bottom),
            brush_.Get());
    } else {
        constexpr std::wstring_view kSubtitle =
            L"K\u00e9o-th\u1ea3 Video (.mp4, .mov) ho\u1eb7c Live Photo (.heic/.jpg + .mov) v\u00e0o \u0111\u00e2y";
        brush_->SetColor(HexColor(0x9CA3AF));
        renderTarget_->DrawTextW(
            kSubtitle.data(), static_cast<UINT32>(kSubtitle.size()),
            subtitleFormat_.Get(), D2D1::RectF(pad, 44.0f, addBtnRect_.left - 16.0f, 64.0f), brush_.Get());
    }

    const wchar_t* badgeText = L"IDLE";
    uint32_t badgeHex = 0x374151;
    if (!st.hasActiveWallpaper) {
        badgeText = L"NO VIDEO";
        badgeHex = 0x374151;
    } else if (st.activeFileMissing) {
        badgeText = L"MISSING FILE";
        badgeHex = 0xDC2626;
    } else if (st.mediaError) {
        badgeText = L"ERROR";
        badgeHex = 0xDC2626;
    } else if (st.sessionLocked) {
        badgeText = L"LOCKED (0% GPU)";
        badgeHex = 0xD97706;
    } else if (st.fullscreenPaused) {
        badgeText = L"GAME PAUSED (0% GPU)";
        badgeHex = 0xD97706;
    } else if (st.batteryPaused) {
        badgeText = L"BATTERY PAUSED";
        badgeHex = 0xD97706;
    } else if (st.userPaused) {
        badgeText = L"PAUSED";
        badgeHex = 0x6B7280;
    } else if (st.mediaReady) {
        badgeText = L"PLAYING";
        badgeHex = 0x10B981;
    } else {
        badgeText = L"PRE-WARMING";
        badgeHex = 0x3B82F6;
    }

    const D2D1_RECT_F statusPill = D2D1::RectF(140.0f, 18.0f, 298.0f, 40.0f);
    brush_->SetColor(HexColor(badgeHex, 0.20f));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(statusPill, 11.0f, 11.0f), brush_.Get());
    brush_->SetColor(HexColor(badgeHex));
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(statusPill, 11.0f, 11.0f), brush_.Get(), 1.0f);
    renderTarget_->DrawTextW(badgeText, static_cast<UINT32>(::wcslen(badgeText)), badgeFormat_.Get(), statusPill, brush_.Get());

    const bool addHovered = (hoverTarget_ == HitTarget::AddBtn);
    brush_->SetColor(HexColor(addHovered ? 0x60A5FA : 0x3B82F6));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(addBtnRect_, 8.0f, 8.0f), brush_.Get());
    brush_->SetColor(HexColor(0xFFFFFF));
    constexpr std::wstring_view kAddBtn = L"+ Th\u00eam h\u00ecnh n\u1ec1n";
    renderTarget_->DrawTextW(
        kAddBtn.data(), static_cast<UINT32>(kAddBtn.size()),
        sectionFormat_.Get(), addBtnRect_, brush_.Get());

    // 2. Saved Wallpapers Gallery
    renderTarget_->PushAxisAlignedClip(galleryAreaRect_, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (cards_.empty()) {
        const D2D1_RECT_F dropRect = D2D1::RectF(
            galleryAreaRect_.left + 20.0f,
            galleryAreaRect_.top + 24.0f,
            galleryAreaRect_.right - 20.0f,
            galleryAreaRect_.bottom - 24.0f);
        brush_->SetColor(HexColor(0x181C26));
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(dropRect, 12.0f, 12.0f), brush_.Get());
        brush_->SetColor(HexColor(0x2E364A));
        renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(dropRect, 12.0f, 12.0f), brush_.Get(), 1.5f);
        brush_->SetColor(HexColor(0x9CA3AF));
        constexpr std::wstring_view kEmpty =
            L"Th\u01b0 vi\u1ec7n VeloDesk \u0111ang tr\u1ed1ng.\nK\u00e9o-th\u1ea3 file .mp4, .mov ho\u1eb7c c\u1eb7p Live Photo (.heic/.jpg + .mov) v\u00e0o \u0111\u00e2y, ho\u1eb7c b\u1ea5m \"+ Th\u00eam h\u00ecnh n\u1ec1n\".";
        renderTarget_->DrawTextW(
            kEmpty.data(), static_cast<UINT32>(kEmpty.size()),
            smallFormat_.Get(), dropRect, brush_.Get());
    } else {
        for (int i = 0; i < static_cast<int>(cards_.size()); ++i) {
            const auto& card = cards_[static_cast<size_t>(i)];
            if (card.cardRect.bottom < galleryAreaRect_.top || card.cardRect.top > galleryAreaRect_.bottom) {
                continue;
            }

            const bool isCardHovered = (hoverCardIdx_ == i &&
                (hoverTarget_ == HitTarget::Card || hoverTarget_ == HitTarget::CardDelete));

            brush_->SetColor(HexColor(isCardHovered ? 0x222837 : 0x191D27));
            renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(card.cardRect, 10.0f, 10.0f), brush_.Get());

            if (card.active) {
                brush_->SetColor(HexColor(0x3B82F6));
                renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(card.cardRect, 10.0f, 10.0f), brush_.Get(), 2.0f);
            } else {
                brush_->SetColor(HexColor(isCardHovered ? 0x4B5563 : 0x282F40));
                renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(card.cardRect, 10.0f, 10.0f), brush_.Get(), 1.0f);
            }

            if (ID2D1Bitmap* bmp = GetOrLoadThumbnail(card.id, card.thumbPath)) {
                renderTarget_->DrawBitmap(bmp, card.thumbRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else {
                brush_->SetColor(HexColor(0x111319));
                renderTarget_->FillRectangle(card.thumbRect, brush_.Get());
            }

            brush_->SetColor(HexColor(0x2D3446));
            renderTarget_->DrawRectangle(card.thumbRect, brush_.Get(), 1.0f);

            if (card.active) {
                const D2D1_RECT_F activeTag = D2D1::RectF(
                    card.thumbRect.left + 6.0f, card.thumbRect.top + 6.0f,
                    card.thumbRect.left + 64.0f, card.thumbRect.top + 24.0f);
                brush_->SetColor(HexColor(0x3B82F6, 0.92f));
                renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(activeTag, 4.0f, 4.0f), brush_.Get());
                brush_->SetColor(HexColor(0xFFFFFF));
                constexpr std::wstring_view kActive = L"ACTIVE";
                renderTarget_->DrawTextW(kActive.data(), static_cast<UINT32>(kActive.size()), badgeFormat_.Get(), activeTag, brush_.Get());
            }

            if (card.isLivePhoto) {
                const D2D1_RECT_F liveTag = D2D1::RectF(
                    card.thumbRect.left + 6.0f, card.thumbRect.bottom - 24.0f,
                    card.thumbRect.left + 50.0f, card.thumbRect.bottom - 6.0f);
                brush_->SetColor(HexColor(0x0EA5E9, 0.92f));
                renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(liveTag, 4.0f, 4.0f), brush_.Get());
                brush_->SetColor(HexColor(0xFFFFFF));
                constexpr std::wstring_view kLive = L"LIVE";
                renderTarget_->DrawTextW(kLive.data(), static_cast<UINT32>(kLive.size()), badgeFormat_.Get(), liveTag, brush_.Get());
            }

            if (card.isFileMissing) {
                const D2D1_RECT_F missTag = D2D1::RectF(
                    card.thumbRect.right - 68.0f, card.thumbRect.bottom - 24.0f,
                    card.thumbRect.right - 6.0f, card.thumbRect.bottom - 6.0f);
                brush_->SetColor(HexColor(0xDC2626, 0.94f));
                renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(missTag, 4.0f, 4.0f), brush_.Get());
                brush_->SetColor(HexColor(0xFFFFFF));
                constexpr std::wstring_view kMissing = L"MISSING";
                renderTarget_->DrawTextW(kMissing.data(), static_cast<UINT32>(kMissing.size()), badgeFormat_.Get(), missTag, brush_.Get());
            }

            if (isCardHovered) {
                const bool delHovered = (hoverTarget_ == HitTarget::CardDelete);
                brush_->SetColor(HexColor(delHovered ? 0xEF4444 : 0x111319, delHovered ? 0.95f : 0.80f));
                renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(card.deleteRect, 5.0f, 5.0f), brush_.Get());
                brush_->SetColor(HexColor(0xFFFFFF));
                renderTarget_->DrawTextW(L"\u00D7", 1, badgeFormat_.Get(), card.deleteRect, brush_.Get());
            }

            brush_->SetColor(HexColor(card.active ? 0xFFFFFF : 0xD1D5DB));
            renderTarget_->DrawTextW(
                card.name.c_str(),
                static_cast<UINT32>(card.name.size()),
                bodyFormat_.Get(),
                card.labelRect,
                brush_.Get());
        }
    }

    renderTarget_->PopAxisAlignedClip();

    if (maxScrollY_ > 0.0f) {
        const float trackH = galleryAreaRect_.bottom - galleryAreaRect_.top;
        const float thumbRatio = trackH / (trackH + maxScrollY_);
        const float barH = std::max(28.0f, trackH * thumbRatio);
        const float barY = galleryAreaRect_.top + (scrollY_ / maxScrollY_) * (trackH - barH);
        const D2D1_RECT_F barRect = D2D1::RectF(galleryAreaRect_.right - 5.0f, barY, galleryAreaRect_.right, barY + barH);
        brush_->SetColor(HexColor(0x4B5563));
        renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(barRect, 2.5f, 2.5f), brush_.Get());
    }

    // 3. Bottom Control Dock
    brush_->SetColor(HexColor(0x161922));
    renderTarget_->FillRectangle(dockRect_, brush_.Get());
    brush_->SetColor(HexColor(0x262C3B));
    renderTarget_->DrawLine(D2D1::Point2F(0.0f, dockRect_.top), D2D1::Point2F(dipWidth_, dockRect_.top), brush_.Get(), 1.0f);

    // Play/Pause
    const bool playHovered = (hoverTarget_ == HitTarget::PlayPauseBtn);
    brush_->SetColor(HexColor(playHovered ? 0x2D3548 : 0x222836));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(playPauseRect_, 8.0f, 8.0f), brush_.Get());
    brush_->SetColor(HexColor(0x364057));
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(playPauseRect_, 8.0f, 8.0f), brush_.Get(), 1.0f);
    brush_->SetColor(HexColor(0xF3F4F6));
    const wchar_t* playLbl = st.userPaused ? L"\u25B6  Resume" : L"\u23F8  Pause";
    renderTarget_->DrawTextW(playLbl, static_cast<UINT32>(::wcslen(playLbl)), smallFormat_.Get(), playPauseRect_, brush_.Get());

    // Mute
    const bool muteHovered = (hoverTarget_ == HitTarget::MuteBtn);
    brush_->SetColor(HexColor(muteHovered ? 0x2D3548 : (st.muted ? 0x252236 : 0x222836)));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(muteRect_, 8.0f, 8.0f), brush_.Get());
    brush_->SetColor(HexColor(st.muted ? 0x6366F1 : 0x364057));
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(muteRect_, 8.0f, 8.0f), brush_.Get(), 1.0f);
    brush_->SetColor(HexColor(0xF3F4F6));
    const wchar_t* muteLbl = st.muted ? L"Muted" : L"Sound On";
    renderTarget_->DrawTextW(muteLbl, static_cast<UINT32>(::wcslen(muteLbl)), smallFormat_.Get(), muteRect_, brush_.Get());

    // Aspect Fill/Fit button
    const bool fillHovered = (hoverTarget_ == HitTarget::FillModeBtn);
    brush_->SetColor(HexColor(fillHovered ? 0x2D3548 : 0x222836));
    renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(fillModeBtnRect_, 8.0f, 8.0f), brush_.Get());
    brush_->SetColor(HexColor(0x364057));
    renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(fillModeBtnRect_, 8.0f, 8.0f), brush_.Get(), 1.0f);
    brush_->SetColor(HexColor(0xF3F4F6));
    const wchar_t* fillLbl = st.fillModeCrop ? L"Fill (Crop)" : L"Fit (Bars)";
    renderTarget_->DrawTextW(fillLbl, static_cast<UINT32>(::wcslen(fillLbl)), smallFormat_.Get(), fillModeBtnRect_, brush_.Get());

    // Volume slider
    const float trackCy = (volumeTrackRect_.top + volumeTrackRect_.bottom) * 0.5f;
    const float trackW = volumeTrackRect_.right - volumeTrackRect_.left;
    const float volFrac = static_cast<float>(std::clamp(st.volume, 0.0, 1.0));
    const float knobX = volumeTrackRect_.left + trackW * volFrac;

    brush_->SetColor(HexColor(0x2D3548));
    renderTarget_->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(volumeTrackRect_.left, trackCy - 3.0f, volumeTrackRect_.right, trackCy + 3.0f), 3.0f, 3.0f),
        brush_.Get());

    brush_->SetColor(HexColor(st.muted ? 0x6B7280 : 0x3B82F6));
    renderTarget_->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(volumeTrackRect_.left, trackCy - 3.0f, knobX, trackCy + 3.0f), 3.0f, 3.0f),
        brush_.Get());

    brush_->SetColor(HexColor(hoverTarget_ == HitTarget::VolumeSlider || draggingVolume_ ? 0xFFFFFF : 0xE5E7EB));
    renderTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, trackCy), 7.5f, 7.5f), brush_.Get());

    const std::wstring volPctText = std::to_wstring(static_cast<int>(std::lround(volFrac * 100.0))) + L"%";
    brush_->SetColor(HexColor(0x9CA3AF));
    renderTarget_->DrawTextW(
        volPctText.c_str(),
        static_cast<UINT32>(volPctText.size()),
        smallFormat_.Get(),
        D2D1::RectF(volumeTrackRect_.right + 8.0f, volumeTrackRect_.top, volumeTrackRect_.right + 50.0f, volumeTrackRect_.bottom),
        brush_.Get());

    // 4 1-Click Toggles
    DrawToggleSwitch(
        toggleBootRect_,
        L"Instant Boot Service",
        st.serviceInstalled,
        hoverTarget_ == HitTarget::ToggleInstantBoot);
    DrawToggleSwitch(
        toggleFullscreenRect_,
        L"Auto-Pause Fullscreen",
        st.pauseOnFullscreen,
        hoverTarget_ == HitTarget::ToggleFullscreenPause);
    DrawToggleSwitch(
        toggleBatteryRect_,
        L"Pause on Battery",
        st.pauseOnBattery,
        hoverTarget_ == HitTarget::ToggleBatteryPause);
    DrawToggleSwitch(
        toggleLockSyncRect_,
        L"\u0110\u1ed3ng b\u1ed9 khung h\u00ecnh \u0111\u1ea7u l\u00ean m\u00e0n h\u00ecnh kh\u00f3a",
        st.syncLockScreen,
        hoverTarget_ == HitTarget::ToggleSyncLockScreen);

    const HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseAllD2dResources();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

GuiWindow::HitTarget GuiWindow::HitTest(float dipX, float dipY, int* outCardIdx) const noexcept {
    if (outCardIdx) *outCardIdx = -1;

    if (PointInRect(dipX, dipY, addBtnRect_)) return HitTarget::AddBtn;
    if (PointInRect(dipX, dipY, playPauseRect_)) return HitTarget::PlayPauseBtn;
    if (PointInRect(dipX, dipY, muteRect_)) return HitTarget::MuteBtn;
    if (PointInRect(dipX, dipY, fillModeBtnRect_)) return HitTarget::FillModeBtn;
    if (PointInRect(dipX, dipY, volumeTrackRect_)) return HitTarget::VolumeSlider;
    if (PointInRect(dipX, dipY, toggleBootRect_)) return HitTarget::ToggleInstantBoot;
    if (PointInRect(dipX, dipY, toggleFullscreenRect_)) return HitTarget::ToggleFullscreenPause;
    if (PointInRect(dipX, dipY, toggleBatteryRect_)) return HitTarget::ToggleBatteryPause;
    if (PointInRect(dipX, dipY, toggleLockSyncRect_)) return HitTarget::ToggleSyncLockScreen;

    if (PointInRect(dipX, dipY, galleryAreaRect_)) {
        for (int i = 0; i < static_cast<int>(cards_.size()); ++i) {
            const auto& card = cards_[static_cast<size_t>(i)];
            if (PointInRect(dipX, dipY, card.cardRect)) {
                if (outCardIdx) *outCardIdx = i;
                if (PointInRect(dipX, dipY, card.deleteRect)) {
                    return HitTarget::CardDelete;
                }
                return HitTarget::Card;
            }
        }
    }
    return HitTarget::None;
}

void GuiWindow::UpdateVolumeFromDipX(float dipX) {
    const float w = std::max(1.0f, volumeTrackRect_.right - volumeTrackRect_.left);
    const double vol = std::clamp(static_cast<double>((dipX - volumeTrackRect_.left) / w), 0.0, 1.0);
    if (callbacks_.onSetVolume) {
        callbacks_.onSetVolume(vol);
    }
    Refresh();
}

void GuiWindow::OpenMediaPickerDialog() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return;
    }

    const COMDLG_FILTERSPEC filters[] = {
        {L"Video & Live Photo (*.mp4;*.mov;*.heic;*.jpg;*.jpeg)", L"*.mp4;*.mov;*.m4v;*.heic;*.jpg;*.jpeg"},
        {L"All Files", L"*.*"}
    };
    dlg->SetFileTypes(ARRAYSIZE(filters), filters);
    dlg->SetTitle(L"Ch\u1ecdn Video ho\u1eb7c Live Photo");

    DWORD flags = 0;
    if (SUCCEEDED(dlg->GetOptions(&flags))) {
        dlg->SetOptions(flags | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT);
    }

    if (SUCCEEDED(dlg->Show(hwnd_))) {
        ComPtr<IShellItemArray> items;
        if (SUCCEEDED(dlg->GetResults(&items)) && items) {
            DWORD count = 0;
            items->GetCount(&count);
            std::vector<std::wstring> selected;
            selected.reserve(count);
            for (DWORD i = 0; i < count; ++i) {
                ComPtr<IShellItem> item;
                if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                    PWSTR filePath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &filePath)) && filePath) {
                        selected.emplace_back(filePath);
                        ::CoTaskMemFree(filePath);
                    }
                }
            }
            if (!selected.empty() && callbacks_.onAddInputs) {
                callbacks_.onAddInputs(selected);
                Refresh();
            }
        }
    }
}

LRESULT CALLBACK GuiWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<GuiWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<GuiWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
        return TRUE;
    }
    if (!self) {
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return self->HandleMessage(msg, wParam, lParam);
}

LRESULT GuiWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    auto toDip = [&](LPARAM lp, float& outX, float& outY) {
        const float pxX = static_cast<float>(static_cast<int16_t>(LOWORD(lp)));
        const float pxY = static_cast<float>(static_cast<int16_t>(HIWORD(lp)));
        outX = pxX * 96.0f / static_cast<float>(dpi_);
        outY = pxY * 96.0f / static_cast<float>(dpi_);
    };

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            ::BeginPaint(hwnd_, &ps);
            Render();
            ::EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED && renderTarget_) {
                const UINT pxW = std::max(1u, static_cast<UINT>(LOWORD(lParam)));
                const UINT pxH = std::max(1u, static_cast<UINT>(HIWORD(lParam)));
                renderTarget_->Resize(D2D1::SizeU(pxW, pxH));
                dipWidth_ = static_cast<float>(pxW) * 96.0f / static_cast<float>(dpi_);
                dipHeight_ = static_cast<float>(pxH) * 96.0f / static_cast<float>(dpi_);
                Refresh();
            }
            return 0;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = ::MulDiv(780, static_cast<int>(dpi_), 96);
            mmi->ptMinTrackSize.y = ::MulDiv(540, static_cast<int>(dpi_), 96);
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (renderTarget_) {
                renderTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            }
            ::SetWindowPos(
                hwnd_, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            Refresh();
            return 0;
        }

        case WM_TIMER:
            if (wParam == kUiRefreshTimerId && IsVisible()) {
                Refresh();
            } else if (wParam == kNoticeTimerId) {
                ClearNotice();
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!trackingMouseLeave_) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                ::TrackMouseEvent(&tme);
                trackingMouseLeave_ = true;
            }
            float dx = 0.0f;
            float dy = 0.0f;
            toDip(lParam, dx, dy);

            if (draggingVolume_) {
                UpdateVolumeFromDipX(dx);
                return 0;
            }

            int idx = -1;
            const HitTarget hit = HitTest(dx, dy, &idx);
            if (hit != hoverTarget_ || idx != hoverCardIdx_) {
                hoverTarget_ = hit;
                hoverCardIdx_ = idx;
                Refresh();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            trackingMouseLeave_ = false;
            if (hoverTarget_ != HitTarget::None || hoverCardIdx_ != -1) {
                hoverTarget_ = HitTarget::None;
                hoverCardIdx_ = -1;
                Refresh();
            }
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT && hoverTarget_ != HitTarget::None) {
                ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN: {
            float dx = 0.0f;
            float dy = 0.0f;
            toDip(lParam, dx, dy);

            int idx = -1;
            const HitTarget hit = HitTest(dx, dy, &idx);
            switch (hit) {
                case HitTarget::AddBtn:
                    OpenMediaPickerDialog();
                    return 0;
                case HitTarget::Card:
                    if (idx >= 0 && idx < static_cast<int>(cards_.size()) && callbacks_.onSelectWallpaper) {
                        callbacks_.onSelectWallpaper(cards_[static_cast<size_t>(idx)].id);
                        Refresh();
                    }
                    return 0;
                case HitTarget::CardDelete:
                    if (idx >= 0 && idx < static_cast<int>(cards_.size()) && callbacks_.onDeleteWallpaper) {
                        callbacks_.onDeleteWallpaper(cards_[static_cast<size_t>(idx)].id);
                        Refresh();
                    }
                    return 0;
                case HitTarget::PlayPauseBtn:
                    if (callbacks_.onTogglePlayPause) callbacks_.onTogglePlayPause();
                    Refresh();
                    return 0;
                case HitTarget::MuteBtn:
                    if (callbacks_.onToggleMute) callbacks_.onToggleMute();
                    Refresh();
                    return 0;
                case HitTarget::FillModeBtn:
                    if (callbacks_.onToggleFillMode) callbacks_.onToggleFillMode();
                    Refresh();
                    return 0;
                case HitTarget::VolumeSlider:
                    draggingVolume_ = true;
                    ::SetCapture(hwnd_);
                    UpdateVolumeFromDipX(dx);
                    return 0;
                case HitTarget::ToggleInstantBoot:
                    if (callbacks_.onToggleInstantBootService) callbacks_.onToggleInstantBootService();
                    Refresh();
                    return 0;
                case HitTarget::ToggleFullscreenPause:
                    if (callbacks_.onTogglePauseFullscreen) callbacks_.onTogglePauseFullscreen();
                    Refresh();
                    return 0;
                case HitTarget::ToggleBatteryPause:
                    if (callbacks_.onTogglePauseBattery) callbacks_.onTogglePauseBattery();
                    Refresh();
                    return 0;
                case HitTarget::ToggleSyncLockScreen:
                    if (callbacks_.onToggleSyncLockScreen) callbacks_.onToggleSyncLockScreen();
                    Refresh();
                    return 0;
                case HitTarget::None:
                default:
                    break;
            }
            return 0;
        }

        case WM_LBUTTONUP:
            if (draggingVolume_) {
                draggingVolume_ = false;
                ::ReleaseCapture();
                Refresh();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (maxScrollY_ > 0.0f) {
                scrollY_ = std::clamp(scrollY_ - (static_cast<float>(delta) / 120.0f) * 48.0f, 0.0f, maxScrollY_);
                Refresh();
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            const UINT count = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> dropped;
            dropped.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = ::DragQueryFileW(hDrop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring path(len + 1, L'\0');
                    ::DragQueryFileW(hDrop, i, path.data(), len + 1);
                    path.resize(::wcsnlen(path.data(), path.size()));
                    if (IsSupportedInputExtension(path)) {
                        dropped.push_back(std::move(path));
                    }
                }
            }
            ::DragFinish(hDrop);
            if (!dropped.empty() && callbacks_.onAddInputs) {
                callbacks_.onAddInputs(dropped);
                Refresh();
            }
            return 0;
        }

        case WM_CLOSE:
            Hide();
            return 0;

        default:
            break;
    }

    return ::DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace velodesk
