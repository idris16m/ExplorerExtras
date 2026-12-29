#include "PreviewWindow.h"

#include <dwmapi.h>
#include <objidl.h>  // gdiplus.h is written against IStream
#include <shlwapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

// The project builds with NOMINMAX, and gdiplus.h uses min and max unqualified.
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>

#include "../core/Logging.h"
#include "../core/Settings.h"
#include "../core/ShellItems.h"
#include "Motion.h"

namespace ee {
namespace {

constexpr wchar_t kPreviewClassName[] = L"ExplorerExtras.Preview";
constexpr wchar_t kMediaHostClassName[] = L"ExplorerExtras.MediaHost";

bool EnsureMediaHostClass(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = kMediaHostClassName;
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    registered = RegisterClassExW(&wc) != 0;
    return registered;
}
constexpr UINT_PTR kMediaTimerId = 1;
constexpr UINT kMediaTickMs = 200;
constexpr UINT_PTR kAnimationTimerId = 2;
constexpr UINT_PTR kOpenAnimTimerId = 3;
constexpr UINT kOpenAnimFrameMs = 15;
constexpr float kOpenAnimMs = 150.0f;   // entrance slide and fade, start to finish
constexpr int kOpenSlideDip = 8;        // how far the frame travels in
constexpr int kWindowRadiusDip = 8;     // matches the Windows 11 flyout corner
constexpr int kImageRadiusDip = 6;      // rounded corners on the picture itself

ULONG_PTR g_gdiplus_token = 0;
bool EnsureGdiplus() {
    if (g_gdiplus_token) return true;
    Gdiplus::GdiplusStartupInput input;
    return Gdiplus::GdiplusStartup(&g_gdiplus_token, &input, nullptr) == Gdiplus::Ok &&
           g_gdiplus_token != 0;
}

Gdiplus::Color GdiColor(COLORREF colour, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(colour), GetGValue(colour), GetBValue(colour));
}

Gdiplus::GraphicsPath* RoundRectPath(const Gdiplus::RectF& r, float radius) {
    const float rx = std::min(radius, r.Width / 2.0f);
    const float ry = std::min(radius, r.Height / 2.0f);
    const float d = rx * 2.0f;
    const float dy = ry * 2.0f;
    auto* path = new Gdiplus::GraphicsPath();
    path->StartFigure();
    path->AddArc(r.X, r.Y, d, dy, 180.0f, 90.0f);
    path->AddArc(r.GetRight() - d, r.Y, d, dy, 270.0f, 90.0f);
    path->AddArc(r.GetRight() - d, r.GetBottom() - dy, d, dy, 0.0f, 90.0f);
    path->AddArc(r.X, r.GetBottom() - dy, d, dy, 90.0f, 90.0f);
    path->CloseFigure();
    return path;
}

Gdiplus::Color AccentColour(bool dark) {
    const COLORREF accent = dark ? RGB(118, 185, 255) : RGB(0, 103, 192);
    return GdiColor(accent);
}


// Roomy enough to actually read a page of a PDF or a screenful of code.
constexpr int kHandlerWidthDip = 560;
constexpr int kHandlerHeightDip = 680;
constexpr int kVideoWidthDip = 560;
constexpr int kVideoHeightDip = 315;
constexpr int kAudioWidthDip = 380;
constexpr int kAudioHeightDip = 8;  // no album art: the strip is the whole UI
constexpr int kAudioArtDip = 220;
constexpr int kControlsDip = 26;
constexpr int kFooterDip = 38;

// A preview is never narrower than its own footer, and never widened past this
// to fit one: a long name ellipsises instead of dragging the window across the
// screen.
constexpr int kMaxFooterWidthDip = 420;

// Transport strip layout: [button][elapsed][bar][remaining]. Fixed widths keep
// the hit rectangles identical to what is painted, with no measuring involved.
constexpr int kButtonDip = 22;
constexpr int kTimeDip = 54;
constexpr int kGapDip = 6;

int Scale(int dip, UINT dpi) {
    return MulDiv(dip, static_cast<int>(dpi), 96);
}

// Measured, not assumed: none of WS_EX_NOACTIVATE, WS_EX_TOPMOST or
// WS_EX_TOOLWINDOW has any bearing on whether a hosted preview renders. Each
// was tested in isolation against a reproducible hang and made no difference.

std::wstring FormatClock(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return L"--:--";
    const int total = static_cast<int>(seconds);
    const int hours = total / 3600;
    const int minutes = (total % 3600) / 60;
    const int secs = total % 60;

    wchar_t buffer[32];
    if (hours > 0) {
        _snwprintf_s(buffer, _TRUNCATE, L"%d:%02d:%02d", hours, minutes, secs);
    } else {
        _snwprintf_s(buffer, _TRUNCATE, L"%d:%02d", minutes, secs);
    }
    return buffer;
}

}  // namespace

PreviewWindow::~PreviewWindow() {
    Hide();
}

bool PreviewWindow::EnsureClassRegistered(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PreviewWindow::WndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kPreviewClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    registered = RegisterClassExW(&wc) != 0;
    return registered;
}

void PreviewWindow::Hide() {
    // Release the handler and stop playback before the window they drew into
    // goes away - otherwise audio keeps going after the preview disappears.
    if (window_) {
        KillTimer(window_, kMediaTimerId);
        KillTimer(window_, kAnimationTimerId);
        KillTimer(window_, kOpenAnimTimerId);
    }
    animating_ = false;
    layered_ = false;
    animation_.Close();
    frame_ = 0;
    // Unload, not Close: the handler object is kept alive between previews so
    // the next file of the same type reuses it instead of restarting it.
    handler_host_.Unload();
    media_.Close();  // must go before the window it renders into
    hosting_ = false;
    media_mode_ = false;
    handler_mode_ = false;

    if (video_host_) {
        DestroyWindow(video_host_);
        video_host_ = nullptr;
    }

    if (window_) {
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (bitmap_) {
        DeleteObject(bitmap_);
        bitmap_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    if (small_font_) {
        DeleteObject(small_font_);
        small_font_ = nullptr;
    }
    caption_.clear();
    detail_.clear();
}

void PreviewWindow::SetActivatable(bool activatable) {
    if (!window_) return;
    const LONG_PTR style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
    const LONG_PTR wanted =
        activatable ? (style & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE)) : (style | WS_EX_NOACTIVATE);
    if (wanted != style) SetWindowLongPtrW(window_, GWL_EXSTYLE, wanted);
}

void PreviewWindow::TrackPointer(POINT screen_pt) {
    if (!window_ || !handler_mode_ || !Visible()) return;
    // Measured: a handler built on WebView2 answers the click's activation
    // itself, never asking this window, and activates it - but only within
    // this process. Windows still will not make a no-activate window the
    // foreground, so the keyboard stays wherever it was. Dropping the style
    // while the pointer is over the document lets that same click do what a
    // click does anywhere else.
    POINT client = screen_pt;
    ScreenToClient(window_, &client);
    const RECT content = ContentRect();
    SetActivatable(PtInRect(&content, client) != FALSE);
}

bool PreviewWindow::CursorInContent() const {
    POINT pt{};
    if (!window_ || !GetCursorPos(&pt) || !ScreenToClient(window_, &pt)) return false;
    const RECT content = ContentRect();
    return PtInRect(&content, pt) != FALSE;
}

void PreviewWindow::Dismiss() {
    if (window_ && handler_mode_) {
        // Keep the window and the browser inside it; only drop the document.
        handler_host_.Unload();
        SetActivatable(false);
        ShowWindow(window_, SW_HIDE);
        return;
    }
    Hide();
}

void PreviewWindow::Shutdown() {
    Hide();
    handler_host_.Close();
    AnimatedImage::ShutdownDecoder();
}

COLORREF PreviewWindow::BackgroundColour() const {
    return dark_ ? RGB(43, 43, 43) : RGB(249, 249, 249);
}

bool PreviewWindow::ContainsPoint(POINT screen_pt) const {
    if (!Visible()) return false;
    RECT rect{};
    GetWindowRect(window_, &rect);
    return PtInRect(&rect, screen_pt) != FALSE;
}

RECT PreviewWindow::ContentRect() const {
    return RECT{pad_, pad_, pad_ + content_.cx, pad_ + content_.cy};
}

RECT PreviewWindow::ControlsRect() const {
    RECT client{};
    GetClientRect(window_, &client);
    const int top = pad_ + content_.cy;
    return RECT{pad_, top, client.right - pad_, top + controls_height_};
}

RECT PreviewWindow::PlayButtonRect() const {
    const RECT controls = ControlsRect();
    return RECT{controls.left, controls.top, controls.left + Scale(kButtonDip, dpi_),
                controls.bottom};
}

RECT PreviewWindow::ProgressBarRect() const {
    const RECT controls = ControlsRect();
    const int left = controls.left + Scale(kButtonDip, dpi_) + Scale(kGapDip, dpi_) +
                     Scale(kTimeDip, dpi_) + Scale(kGapDip, dpi_);
    const int right = controls.right - Scale(kTimeDip, dpi_) - Scale(kGapDip, dpi_);
    return RECT{left, controls.top, std::max(left, right), controls.bottom};
}

RECT PreviewWindow::FooterRect() const {
    RECT client{};
    GetClientRect(window_, &client);
    return RECT{pad_, client.bottom - footer_height_, client.right - pad_, client.bottom};
}

bool PreviewWindow::CreateFrame(HINSTANCE instance, const std::wstring& path, SIZE content,
                                const RECT& avoid, int controls_dip, bool animate) {
    if (!EnsureClassRegistered(instance)) return false;

    caption_ = PathFindFileNameW(path.c_str());
    detail_ = FileFactsLine(path);
    dark_ = AppsUseDarkTheme();

    window_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                              kPreviewClassName, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0,
                              nullptr, nullptr, instance, this);
    if (!window_) return false;

    dpi_ = GetDpiForWindow(window_);
    pad_ = Scale(8, dpi_);
    footer_height_ = Scale(kFooterDip, dpi_);
    controls_height_ = controls_dip > 0 ? Scale(controls_dip, dpi_) : 0;
    content_ = content;

    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_)) {
        font_ = CreateFontIndirectW(&metrics.lfMenuFont);
        // Not named "small": rpcndr.h defines that as a macro for char.
        LOGFONTW compact = metrics.lfMenuFont;
        compact.lfHeight = static_cast<LONG>(compact.lfHeight * 0.88);
        small_font_ = CreateFontIndirectW(&compact);
    }
    if (!font_) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    if (!small_font_) small_font_ = font_;

    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    // The footer sits under the content, and a small picture is narrower than
    // its own two lines of text - a 100 pixel GIF would cut "Modified" in half.
    // Measured rather than assumed, and capped so a long name cannot stretch
    // the window across the screen.
    if (const HDC dc = GetDC(window_)) {
        int footer_width = 0;
        SIZE extent{};
        const HGDIOBJ previous = SelectObject(dc, font_);
        if (GetTextExtentPoint32W(dc, caption_.c_str(), static_cast<int>(caption_.size()), &extent)) {
            footer_width = std::max<int>(footer_width, extent.cx);
        }
        SelectObject(dc, small_font_);
        if (GetTextExtentPoint32W(dc, detail_.c_str(), static_cast<int>(detail_.size()), &extent)) {
            footer_width = std::max<int>(footer_width, extent.cx);
        }
        SelectObject(dc, previous);
        ReleaseDC(window_, dc);

        content_.cx = std::max<LONG>(content_.cx,
                                     std::min<int>(footer_width, Scale(kMaxFooterWidthDip, dpi_)));
    }

    const int width = content_.cx + pad_ * 2;
    const int height = content_.cy + pad_ + controls_height_ + footer_height_;

    const POINT at = PlaceBeside(avoid, width, height);
    SetWindowPos(window_, HWND_TOPMOST, at.x, at.y, width, height, SWP_NOACTIVATE);

    anim_final_ = RECT{at.x, at.y, at.x + width, at.y + height};
    // A layered frame is only painted after its fade has been armed, so the
    // very first thing on screen is the first animation step, never a flash
    // of the finished window.
    if (animate && AnimationsEnabled()) {
        const LONG_PTR style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        SetWindowLongPtrW(window_, GWL_EXSTYLE, style | WS_EX_LAYERED);
        layered_ = true;
        SetLayeredWindowAttributes(window_, 0, 0, LWA_ALPHA);
        anim_offset_ = POINT{width + Scale(8, dpi_), 0};
        SetWindowPos(window_, HWND_TOPMOST, at.x + anim_offset_.x, at.y, 0, 0,
                     SWP_NOSIZE | SWP_NOACTIVATE);
    }
    ShowWindow(window_, SW_SHOWNOACTIVATE);
    if (layered_) {
        animating_ = true;
        anim_start_ = 0;
        SetTimer(window_, kOpenAnimTimerId, kOpenAnimFrameMs, nullptr);
    }
    return true;
}

void PreviewWindow::AdvanceOpenAnimation() {
    if (!animating_ || !window_) return;
    const ULONGLONG now = GetTickCount64();
    if (anim_start_ == 0) anim_start_ = now;
    const float t = std::clamp(static_cast<float>(now - anim_start_) / kOpenAnimMs, 0.0f, 1.0f);
    const float eased = EaseOutCubic(t);
    const int alpha = static_cast<int>(std::lround(255.0f * eased));
    const int dx = static_cast<int>(std::lround(anim_offset_.x * (1.0f - eased)));
    SetLayeredWindowAttributes(window_, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, anim_final_.left + dx, anim_final_.top, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    if (t >= 1.0f) FinishOpenAnimation();
}

void PreviewWindow::FinishOpenAnimation() {
    if (!animating_) return;
    animating_ = false;
    if (!window_) return;
    KillTimer(window_, kOpenAnimTimerId);
    if (layered_) SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, anim_final_.left, anim_final_.top, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
}

POINT PreviewWindow::PlaceBeside(const RECT& avoid, int width, int height) const {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const POINT probe{avoid.right, avoid.top};
    GetMonitorInfoW(MonitorFromPoint(probe, MONITOR_DEFAULTTONEAREST), &monitor);

    int x = avoid.right + Scale(4, dpi_);
    if (x + width > monitor.rcWork.right) x = avoid.left - width - Scale(4, dpi_);
    x = std::clamp<int>(x, monitor.rcWork.left,
                        std::max<int>(monitor.rcWork.left, monitor.rcWork.right - width));

    int y = avoid.top;
    if (y + height > monitor.rcWork.bottom) y = monitor.rcWork.bottom - height;
    y = std::max<int>(y, monitor.rcWork.top);
    return POINT{x, y};
}

bool PreviewWindow::Show(HINSTANCE instance, HBITMAP bitmap, const std::wstring& path,
                         const RECT& avoid) {
    Hide();
    if (!bitmap) return false;

    BITMAP info{};
    if (GetObjectW(bitmap, sizeof(info), &info) == 0 || info.bmWidth <= 0 || info.bmHeight <= 0) {
        DeleteObject(bitmap);
        return false;
    }

    if (!CreateFrame(instance, path, SIZE{info.bmWidth, info.bmHeight}, avoid, 0, true)) {
        DeleteObject(bitmap);
        Hide();
        return false;
    }
    bitmap_ = bitmap;
    bitmap_size_ = SIZE{info.bmWidth, info.bmHeight};
    InvalidateRect(window_, nullptr, FALSE);
    return true;
}

bool PreviewWindow::ShowAnimation(HINSTANCE instance, const std::wstring& path, const RECT& avoid) {
    AnimatedImage image;
    if (!image.Open(path)) return false;  // a still, or unreadable: not ours

    Hide();

    // Scaled down to the image-preview edge, never up: a 32-pixel emoji GIF
    // blown up to 480 is a worse picture than the one it started as. The edge
    // is the one the thumbnails use, so a GIF preview is the size of the
    // picture it replaces.
    const int edge = PreviewEdgePixels(Config().previewSize.load(std::memory_order_relaxed));
    const SIZE natural = image.Size();
    SIZE content = natural;
    const LONG longest = std::max(natural.cx, natural.cy);
    if (longest > edge) {
        content.cx = std::max<LONG>(1, natural.cx * edge / longest);
        content.cy = std::max<LONG>(1, natural.cy * edge / longest);
    }

    if (!CreateFrame(instance, path, content, avoid, 0, true)) {
        Hide();
        return false;
    }

    animation_ = std::move(image);
    frame_ = 0;
    bitmap_ = animation_.RenderFrame(0, content, BackgroundColour());
    bitmap_size_ = content;
    if (!bitmap_) {
        Hide();
        return false;
    }

    SetTimer(window_, kAnimationTimerId, animation_.DelayMs(0), nullptr);
    InvalidateRect(window_, nullptr, FALSE);
    EE_INFO(L"preview: animating %d frames of '%s'", animation_.Frames(), path.c_str());
    return true;
}

void PreviewWindow::AdvanceFrame() {
    if (!window_ || animation_.Frames() <= 1) return;

    frame_ = (frame_ + 1) % animation_.Frames();
    if (HBITMAP next = animation_.RenderFrame(frame_, bitmap_size_, BackgroundColour())) {
        if (bitmap_) DeleteObject(bitmap_);
        bitmap_ = next;
        const RECT content = ContentRect();
        InvalidateRect(window_, &content, FALSE);
    }
    // Reset rather than run on one interval: a GIF's frames each carry their
    // own delay, and plenty of them vary from frame to frame.
    SetTimer(window_, kAnimationTimerId, animation_.DelayMs(frame_), nullptr);
}

bool PreviewWindow::ShowHandler(HINSTANCE instance, const std::wstring& path, const RECT& avoid) {
    CLSID clsid{};
    if (!PreviewHandlerHost::FindHandler(path, &clsid)) {
        Hide();
        return false;
    }

    if (window_ && handler_mode_) {
        // A handler preview is already on screen. Keep the window - and with it
        // the WebView2 the handler parked inside - and just retarget it. Every
        // destroy/recreate re-parents that browser, which is what eventually
        // leaves one stuck on its loading screen.
        handler_host_.Unload();
        caption_ = PathFindFileNameW(path.c_str());
        detail_ = FileFactsLine(path);

        RECT current{};
        GetWindowRect(window_, &current);
        const POINT at =
            PlaceBeside(avoid, current.right - current.left, current.bottom - current.top);
        SetActivatable(false);
        SetWindowPos(window_, HWND_TOPMOST, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(window_, SW_SHOWNOACTIVATE);  // it may have been dismissed
        InvalidateRect(window_, nullptr, FALSE);
    } else {
        Hide();

        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        const POINT probe{avoid.right, avoid.top};
        GetMonitorInfoW(MonitorFromPoint(probe, MONITOR_DEFAULTTONEAREST), &monitor);

        const UINT dpi = GetDpiForSystem();
        SIZE content{Scale(kHandlerWidthDip, dpi), Scale(kHandlerHeightDip, dpi)};
        content.cx = std::min<LONG>(content.cx, (monitor.rcWork.right - monitor.rcWork.left) / 2);
        content.cy = std::min<LONG>(content.cy, monitor.rcWork.bottom - monitor.rcWork.top - 120);

        if (!CreateFrame(instance, path, content, avoid, 0)) return false;
    }

    // Painted before the handler is asked for anything: it keeps the thread until the
    // document is drawn, which for a large one can be seconds, and an empty box for
    // that long reads as broken rather than busy.
    loading_ = true;
    InvalidateRect(window_, nullptr, FALSE);
    UpdateWindow(window_);
    const bool opened = handler_host_.Open(window_, ContentRect(), path);
    loading_ = false;
    if (!opened) {
        Hide();
        return false;
    }
    hosting_ = true;
    handler_mode_ = true;
    return true;
}

bool PreviewWindow::ShowMedia(HINSTANCE instance, const std::wstring& path, const RECT& avoid,
                              bool autoplay) {
    Hide();
    if (!MediaPreview::IsMedia(path)) return false;

    const UINT dpi = GetDpiForSystem();
    const bool audio_only = MediaPreview::IsAudio(path);

    // Audio has no picture of its own, but most tracks carry album art. Where
    // there is none the strip stays slim rather than showing a black box.
    HBITMAP art = nullptr;
    SIZE art_size{};
    SIZE content{};
    if (audio_only) {
        art = LoadThumbnail(path, Scale(kAudioArtDip, dpi));
        BITMAP info{};
        if (art && GetObjectW(art, sizeof(info), &info) != 0 && info.bmWidth > 0) {
            art_size = SIZE{info.bmWidth, info.bmHeight};
            // Keep the box wide enough for the transport strip and footer.
            content = SIZE{std::max<LONG>(art_size.cx, Scale(kAudioWidthDip, dpi)), art_size.cy};
        } else {
            if (art) {
                DeleteObject(art);
                art = nullptr;
            }
            content = SIZE{Scale(kAudioWidthDip, dpi), Scale(kAudioHeightDip, dpi)};
        }
    } else {
        content = SIZE{Scale(kVideoWidthDip, dpi), Scale(kVideoHeightDip, dpi)};
    }

    if (!CreateFrame(instance, path, content, avoid, kControlsDip)) {
        if (art) DeleteObject(art);
        return false;
    }

    const RECT host = ContentRect();

    if (audio_only) {
        // No video stream, so the engine paints nothing; we own the content
        // area and draw the album art into it ourselves.
        bitmap_ = art;
        bitmap_size_ = art_size;
        hosting_ = art == nullptr;
        if (!media_.Open(window_, host, path, autoplay)) {
            Hide();
            return false;
        }
    } else {
        // Hand the engine a child sized to the content area, never the whole
        // window, or it paints over the transport strip and the footer.
        if (!EnsureMediaHostClass(instance)) {
            Hide();
            return false;
        }
        video_host_ =
            CreateWindowExW(0, kMediaHostClassName, L"", WS_CHILD | WS_VISIBLE, host.left, host.top,
                            host.right - host.left, host.bottom - host.top, window_, nullptr,
                            instance, nullptr);
        if (!video_host_) {
            Hide();
            return false;
        }

        RECT child{0, 0, host.right - host.left, host.bottom - host.top};
        if (!media_.Open(video_host_, child, path, autoplay)) {
            Hide();
            return false;
        }
        hosting_ = true;
    }

    media_mode_ = true;
    SetTimer(window_, kMediaTimerId, kMediaTickMs, nullptr);
    return true;
}

void PreviewWindow::OnClick(POINT client_pt) {
    if (!media_mode_) return;

    const RECT button = PlayButtonRect();
    const RECT content = ContentRect();

    // The button, or the picture itself. Anywhere else on the strip does
    // nothing - an invisible hit target is worse than no hit target.
    if (PtInRect(&button, client_pt) || PtInRect(&content, client_pt)) {
        media_.TogglePause();
        const RECT controls = ControlsRect();
        InvalidateRect(window_, &controls, FALSE);
        return;
    }

    const RECT bar = ProgressBarRect();
    if (!PtInRect(&bar, client_pt)) return;

    double position = 0, duration = 0;
    if (!media_.GetTimes(&position, &duration) || !std::isfinite(duration) || duration <= 0) return;

    const int width = bar.right - bar.left;
    if (width <= 0) return;

    const double fraction =
        std::clamp(static_cast<double>(client_pt.x - bar.left) / width, 0.0, 1.0);
    media_.Seek(fraction * duration);
}

void PreviewWindow::OnPaint() {
    PAINTSTRUCT ps{};
    const HDC dc = BeginPaint(window_, &ps);

    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;

    const COLORREF background = BackgroundColour();
    const COLORREF border = dark_ ? RGB(70, 70, 72) : RGB(214, 214, 216);
    const COLORREF text = dark_ ? RGB(243, 243, 243) : RGB(26, 26, 26);
    const COLORREF dim = dark_ ? RGB(158, 158, 158) : RGB(104, 104, 104);
    const COLORREF track = dark_ ? RGB(70, 70, 72) : RGB(220, 224, 230);
    const COLORREF fill_colour = dark_ ? RGB(118, 185, 255) : RGB(0, 103, 192);
    const COLORREF separator = dark_ ? RGB(58, 58, 60) : RGB(232, 232, 234);

    const HBRUSH fill = CreateSolidBrush(background);
    FillRect(dc, &client, fill);
    DeleteObject(fill);

    const float dpi_scale = static_cast<float>(dpi_) / 96.0f;
    const bool gdiplus = EnsureGdiplus();

    // In hosted modes the handler or the media engine paints its own surface;
    // only the chrome belongs to us. The picture, when there is one, is drawn
    // with rounded corners so it sits inside the frame like a card.
    if (!hosting_ && bitmap_ && width > 0 && height > 0) {
        const int x = pad_ + std::max<LONG>(0, (content_.cx - bitmap_size_.cx) / 2);
        if (gdiplus) {
            Gdiplus::Graphics graphics(dc);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Bitmap picture(bitmap_, nullptr);
            if (Gdiplus::GraphicsPath* clip = RoundRectPath(
                    Gdiplus::RectF(static_cast<float>(x), static_cast<float>(pad_),
                                   static_cast<float>(bitmap_size_.cx), static_cast<float>(bitmap_size_.cy)),
                    static_cast<float>(Scale(kImageRadiusDip, dpi_)))) {
                graphics.SetClip(clip);
                graphics.DrawImage(&picture, x, pad_, bitmap_size_.cx, bitmap_size_.cy);
                graphics.ResetClip();
                delete clip;
            }
        } else {
            const HDC memory = CreateCompatibleDC(dc);
            const HGDIOBJ previous = SelectObject(memory, bitmap_);
            // Centred: album art is usually narrower than the box, which is sized
            // for the transport strip rather than for the picture.
            BitBlt(dc, x, pad_, bitmap_size_.cx, bitmap_size_.cy, memory, 0, 0, SRCCOPY);
            SelectObject(memory, previous);
            DeleteDC(memory);
        }
    }

    if (gdiplus && width > 0 && height > 0) {
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);

        // The frame: rounded, following the DWM corners rather than a square
        // line that gets clipped away at them.
        if (Gdiplus::GraphicsPath* frame = RoundRectPath(
                Gdiplus::RectF(0.5f, 0.5f, static_cast<float>(width) - 1.0f, static_cast<float>(height) - 1.0f),
                static_cast<float>(Scale(kWindowRadiusDip, dpi_)))) {
            Gdiplus::Pen pen(GdiColor(border), 1.0f);
            graphics.DrawPath(&pen, frame);
            delete frame;
        }

        // Hairline between the picture and the footer.
        if (!caption_.empty() || !detail_.empty()) {
            const RECT footer = FooterRect();
            const float y = static_cast<float>(footer.top) - 0.5f + static_cast<float>(Scale(4, dpi_)) * 0.0f;
            Gdiplus::Pen line(GdiColor(separator), 1.0f);
            const float inset = static_cast<float>(pad_);
            graphics.DrawLine(&line, inset, y, static_cast<float>(width) - inset, y);
        }

        if (media_mode_) {
            double position = 0, duration = 0;
            media_.GetTimes(&position, &duration);
            const bool known = std::isfinite(duration) && duration > 0;
            const bool paused = media_.IsPaused();

            const RECT controls = ControlsRect();
            const RECT button = PlayButtonRect();
            const RECT bar_area = ProgressBarRect();

            // Play / pause glyph, drawn rather than glyphed so it needs no font.
            {
                const float cx = (button.left + button.right) / 2.0f;
                const float cy = (button.top + button.bottom) / 2.0f;
                const float glyph = 10.0f * dpi_scale;
                Gdiplus::SolidBrush ink(GdiColor(text));
                if (paused) {
                    const float r = glyph * 0.60f;
                    const Gdiplus::PointF triangle[3] = {
                        Gdiplus::PointF(cx - r * 0.72f, cy - r),
                        Gdiplus::PointF(cx + r, cy),
                        Gdiplus::PointF(cx - r * 0.72f, cy + r),
                    };
                    graphics.FillPolygon(&ink, triangle, 3);
                    Gdiplus::Pen round_join(GdiColor(text), 1.5f * dpi_scale);
                    round_join.SetLineJoin(Gdiplus::LineJoinRound);
                    graphics.DrawPolygon(&round_join, triangle, 3);
                } else {
                    const float bar_w = 3.4f * dpi_scale;
                    const float bar_h = glyph;
                    const float gap = 2.4f * dpi_scale;
                    for (int side = -1; side <= 1; side += 2) {
                        const float left = side < 0 ? cx - gap / 2.0f - bar_w : cx + gap / 2.0f;
                        const Gdiplus::RectF bar(left, cy - bar_h / 2.0f, bar_w, bar_h);
                        if (Gdiplus::GraphicsPath* pill = RoundRectPath(bar, bar_w / 2.0f)) {
                            graphics.FillPath(&ink, pill);
                            delete pill;
                        }
                    }
                }
            }

            // Progress: a rounded track, a rounded fill and a small knob at the
            // playhead so it reads as a control, not just a rule.
            const float bar_height = std::max(3.0f * dpi_scale, 4.0f * dpi_scale);
            const float cy = (controls.top + controls.bottom) / 2.0f;
            if (bar_area.right > bar_area.left) {
                const Gdiplus::RectF bar(static_cast<float>(bar_area.left), cy - bar_height / 2.0f,
                                         static_cast<float>(bar_area.right - bar_area.left), bar_height);
                if (Gdiplus::GraphicsPath* path = RoundRectPath(bar, bar_height / 2.0f)) {
                    Gdiplus::SolidBrush track_brush(GdiColor(track));
                    graphics.FillPath(&track_brush, path);
                    delete path;
                }

                const double fraction =
                    known ? std::clamp(position / duration, 0.0, 1.0) : 0.0;
                const float filled = static_cast<float>((bar_area.right - bar_area.left) * fraction);
                if (filled > 0.5f) {
                    const Gdiplus::RectF done(bar.X, bar.Y, std::max(filled, bar_height), bar_height);
                    const float radius = std::min(done.Width, done.Height) / 2.0f;
                    if (Gdiplus::GraphicsPath* path = RoundRectPath(done, radius)) {
                        Gdiplus::SolidBrush done_brush(GdiColor(fill_colour));
                        graphics.FillPath(&done_brush, path);
                        delete path;
                    }
                    if (known) {
                        const float knob = 5.0f * dpi_scale;
                        const Gdiplus::RectF dot(bar.X + filled - knob, cy - knob, knob * 2.0f, knob * 2.0f);
                        Gdiplus::SolidBrush knob_brush(GdiColor(fill_colour));
                        graphics.FillEllipse(&knob_brush, dot);
                    }
                }
            }
        }
    }

    SetBkMode(dc, TRANSPARENT);

    if (loading_) {
        RECT content = ContentRect();
        const HGDIOBJ previous_font = SelectObject(dc, font_);
        SetTextColor(dc, dim);
        DrawTextW(dc, L"Loading preview\x2026", -1, &content,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, previous_font);
    }

    if (media_mode_) {
        double position = 0, duration = 0;
        media_.GetTimes(&position, &duration);
        const bool known = std::isfinite(duration) && duration > 0;

        const RECT controls = ControlsRect();
        const RECT button = PlayButtonRect();

        const HGDIOBJ previous_font = SelectObject(dc, small_font_);
        SetTextColor(dc, dim);

        const int time_width = Scale(kTimeDip, dpi_);
        RECT left_text{button.right + Scale(kGapDip, dpi_), controls.top,
                       button.right + Scale(kGapDip, dpi_) + time_width, controls.bottom};
        DrawTextW(dc, FormatClock(position).c_str(), -1, &left_text,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        const std::wstring remaining =
            known ? (L"-" + FormatClock(std::max(0.0, duration - position))) : L"--:--";
        RECT right_text{controls.right - time_width, controls.top, controls.right, controls.bottom};
        DrawTextW(dc, remaining.c_str(), -1, &right_text,
                  DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        SelectObject(dc, previous_font);
    }

    // Footer: name on top, facts beneath. The footer background differs from
    // the picture area on dark so the two lines read as a caption band.
    const RECT footer = FooterRect();
    if (!caption_.empty()) {
        const HGDIOBJ previous_font = SelectObject(dc, font_);
        SetTextColor(dc, text);
        RECT name{footer.left, footer.top, footer.right, footer.top + footer_height_ / 2};
        DrawTextW(dc, caption_.c_str(), -1, &name,
                  DT_SINGLELINE | DT_VCENTER | DT_PATH_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, previous_font);
    }
    if (!detail_.empty()) {
        const HGDIOBJ previous_font = SelectObject(dc, small_font_);
        SetTextColor(dc, dim);
        RECT facts{footer.left, footer.top + footer_height_ / 2, footer.right, footer.bottom};
        DrawTextW(dc, detail_.c_str(), -1, &facts,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, previous_font);
    }

    EndPaint(window_, &ps);
}

LRESULT CALLBACK PreviewWindow::WndProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(window, message, wparam, lparam);
    }

    auto* self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);

    switch (message) {
        case WM_MOUSEACTIVATE:
            // Passed up from the handler's own window, often in another
            // process. A click in the document is the user reaching for it -
            // to select and copy, which takes the keyboard, and a handler
            // without focus shows no selection at all. So that click, and only
            // that, activates the preview; showing it never does.
            if (self->handler_mode_ && self->CursorInContent()) {
                self->SetActivatable(true);
                return MA_ACTIVATE;
            }
            return MA_NOACTIVATE;

        case WM_ACTIVATE:
            // Not DefWindowProc, which would put the focus on this frame -
            // where no key does anything - rather than in the document.
            if (LOWORD(wparam) != WA_INACTIVE && self->handler_mode_) {
                self->handler_host_.Focus();
                return 0;
            }
            return DefWindowProcW(window, message, wparam, lparam);

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            self->OnPaint();
            return 0;

        case WM_LBUTTONDOWN:
            self->drag_origin_ = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            self->maybe_drag_ = true;
            return 0;

        case WM_MOUSEMOVE: {
            const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (self->maybe_drag_ && (wparam & MK_LBUTTON)) {
                if (std::abs(pt.x - self->drag_origin_.x) > GetSystemMetrics(SM_CXDRAG) ||
                    std::abs(pt.y - self->drag_origin_.y) > GetSystemMetrics(SM_CYDRAG)) {
                    self->maybe_drag_ = false;
                    if (self->on_drag_) self->on_drag_();
                }
            }
            return 0;
        }

        case WM_LBUTTONUP:
            self->maybe_drag_ = false;
            self->OnClick(POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            return 0;

        case WM_RBUTTONUP:
            if (self->on_context_) self->on_context_();
            return 0;

        case WM_TIMER:
            if (wparam == kOpenAnimTimerId) {
                self->AdvanceOpenAnimation();
                return 0;
            }
            if (wparam == kMediaTimerId && self->media_mode_) {
                // Only the transport strip changes; leave the video alone.
                const RECT controls = self->ControlsRect();
                InvalidateRect(window, &controls, FALSE);
            }
            if (wparam == kAnimationTimerId) self->AdvanceFrame();
            return 0;

        default:
            return DefWindowProcW(window, message, wparam, lparam);
    }
}

}  // namespace ee
