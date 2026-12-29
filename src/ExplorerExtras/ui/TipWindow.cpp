#include "TipWindow.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>  // gdiplus.h is written against IStream
#include <shlwapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

// The project builds with NOMINMAX, and gdiplus.h uses min and max unqualified.
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>

#include "../core/Logging.h"
#include "Motion.h"
#include "TipDropTarget.h"

namespace ee {
namespace {

constexpr wchar_t kTipClassName[] = L"ExplorerExtras.Tip";
constexpr UINT_PTR kExpandTimerId = 1;
constexpr UINT kExpandDelayMs = 250;
constexpr UINT_PTR kSpringTimerId = 2;
// Longer than the hover dwell: a drag pauses over a row on its way past far
// more often than a pointer does, and opening a level under a drag by accident
// puts a window between the user and where they were aiming.
constexpr UINT kSpringDelayMs = 550;
constexpr UINT_PTR kAnimTimerId = 3;
constexpr UINT kAnimFrameMs = 15;
constexpr float kAnimMs = 140.0f;       // opening slide and fade, start to finish
constexpr int kAnimSlideDip = 7;        // how far the tip travels in
constexpr int kRowInsetDip = 4;         // row highlight inset from the window edge
constexpr int kRowRadiusDip = 5;        // row highlight corner radius
constexpr int kWindowRadiusDip = 8;     // matches the Windows 11 flyout corner
constexpr int kAccentBarDip = 3;        // marker on the selected row
constexpr int kMaxRows = 28;
constexpr int kMinWidthDip = 140;
constexpr int kMaxWidthDip = 420;
constexpr int kMaxWidthWithCountsDip = 560;
constexpr int kCountGapDip = 20;

int Scale(int dip, UINT dpi) {
    return MulDiv(dip, static_cast<int>(dpi), 96);
}

// GDI+ is started once and lives as long as the process; the tip repaints on
// every pointer move and should not pay for a start-up each time.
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
    const float radius_x = std::min(radius, r.Width / 2.0f);
    const float radius_y = std::min(radius, r.Height / 2.0f);
    const float d = radius_x * 2.0f;
    const float dy = radius_y * 2.0f;
    auto* path = new Gdiplus::GraphicsPath();
    path->StartFigure();
    path->AddArc(r.X, r.Y, d, dy, 180.0f, 90.0f);
    path->AddArc(r.GetRight() - d, r.Y, d, dy, 270.0f, 90.0f);
    path->AddArc(r.GetRight() - d, r.GetBottom() - dy, d, dy, 0.0f, 90.0f);
    path->AddArc(r.X, r.GetBottom() - dy, d, dy, 90.0f, 90.0f);
    path->CloseFigure();
    return path;
}

struct Palette {
    COLORREF background;
    COLORREF text;
    COLORREF dim;
    COLORREF hover;
    COLORREF border;
    COLORREF accent;
    COLORREF drop;
};

Palette PaletteFor(bool dark) {
    if (dark) {
        return {RGB(41, 41, 41), RGB(243, 243, 243), RGB(158, 158, 158), RGB(58, 58, 60),
                RGB(72, 72, 74), RGB(120, 180, 255), RGB(48, 74, 106)};
    }
    return {RGB(250, 250, 250), RGB(26, 26, 26), RGB(104, 104, 104), RGB(232, 236, 242),
            RGB(219, 219, 221), RGB(0, 103, 192), RGB(214, 230, 247)};
}

}  // namespace

TipWindow::~TipWindow() {
    if (window_) {
        if (drop_target_) RevokeDragDrop(window_);
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (drop_target_) {
        // OLE can still be holding a reference from a drag in flight, so the
        // object outlives the window and simply stops speaking for it.
        drop_target_->Detach();
        drop_target_->Release();
        drop_target_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

bool TipWindow::EnsureClassRegistered(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TipWindow::WndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kTipClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.style = CS_DBLCLKS;
    registered = RegisterClassExW(&wc) != 0;
    return registered;
}

void TipWindow::BuildFont() {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi_)) {
        font_ = CreateFontIndirectW(&metrics.lfMenuFont);
    }
    if (!font_) font_ = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

SIZE TipWindow::Measure(const RECT& work_area) {
    const HDC dc = GetDC(window_);
    const HGDIOBJ previous = SelectObject(dc, font_);

    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    // A little more air than a plain menu row: the hover pill needs room
    // around the icon and the text or it reads as a full-bleed band again.
    row_height_ = std::max<int>(Scale(icon_size_, dpi_) + Scale(8, dpi_), tm.tmHeight + Scale(10, dpi_));

    int widest = 0;
    int widest_count = 0;
    for (const auto& entry : entries_) {
        SIZE extent{};
        GetTextExtentPoint32W(dc, entry.display_name.c_str(),
                              static_cast<int>(entry.display_name.size()), &extent);
        widest = std::max(widest, static_cast<int>(extent.cx));

        const std::wstring count = DescribeChildCount(entry);
        if (count.empty()) continue;
        SIZE count_extent{};
        GetTextExtentPoint32W(dc, count.c_str(), static_cast<int>(count.size()), &count_extent);
        widest_count = std::max(widest_count, static_cast<int>(count_extent.cx));
    }

    SelectObject(dc, previous);
    ReleaseDC(window_, dc);

    // A couple of pixels of slack: GetTextExtentPoint32W and DrawTextW do not
    // agree to the pixel, and an exactly-sized column ellipsises a name that
    // would otherwise fit.
    widest += Scale(6, dpi_);
    count_column_ = widest_count;
    const int gap = widest_count > 0 ? Scale(kCountGapDip, dpi_) : 0;
    // Allow a wider tip when there is a second column, so names are not
    // squeezed into ellipses to make room for the counts.
    const int max_width = Scale(widest_count > 0 ? kMaxWidthWithCountsDip : kMaxWidthDip, dpi_);
    const int width = std::clamp(text_left_ + widest + gap + widest_count + chevron_ + pad_,
                                 Scale(kMinWidthDip, dpi_), max_width);

    const int room = (work_area.bottom - work_area.top) / std::max(row_height_, 1) - 1;
    const int rows = static_cast<int>(rows_.size()) + (truncated_ ? 1 : 0);
    visible_rows_ = std::clamp(rows, 1, std::min(kMaxRows, std::max(room, 1)));

    return SIZE{width, visible_rows_ * row_height_ + 2};
}

bool TipWindow::Create(HINSTANCE instance, std::vector<ShellEntry> entries, bool truncated,
                       const RECT& avoid, TipPlacement placement) {
    if (!EnsureClassRegistered(instance)) return false;
    entries_ = std::move(entries);
    truncated_ = truncated;
    anchor_ = avoid;
    ApplyFilter();
    dark_ = AppsUseDarkTheme();
    if (entries_.empty() && !truncated_) return false;

    window_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTipClassName,
                              L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
    if (!window_) return false;

    dpi_ = GetDpiForWindow(window_);
    icon_size_ = 16;
    pad_ = Scale(10, dpi_);
    text_left_ = Scale(32, dpi_);
    chevron_ = Scale(16, dpi_);
    BuildFont();

    // Rounded corners to match Windows 11 menus. Ignored on older builds.
    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    const POINT probe{avoid.right, avoid.top};
    GetMonitorInfoW(MonitorFromPoint(probe, MONITOR_DEFAULTTONEAREST), &monitor);
    work_area_ = monitor.rcWork;

    placement_ = placement;
    const SIZE size = Measure(monitor.rcWork);
    const POINT origin = Place(size);

    // The top row starts highlighted so the keyboard has somewhere to begin.
    hover_ = rows_.empty() ? -1 : rows_.front();

    SetWindowPos(window_, HWND_TOPMOST, origin.x, origin.y, size.cx, size.cy, SWP_NOACTIVATE);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
    footprint_ = RECT{origin.x, origin.y, origin.x + size.cx, origin.y + size.cy};
    StartOpenAnimation();

    // A list of folders is a list of places things go, so it accepts drops.
    drop_target_ = new TipDropTarget(this);
    const HRESULT hr = RegisterDragDrop(window_, drop_target_);
    if (FAILED(hr)) {
        EE_INFO(L"RegisterDragDrop failed hr=0x%08X; this tip will not take drops", hr);
        drop_target_->Detach();
        drop_target_->Release();
        drop_target_ = nullptr;
    }
    return true;
}

RECT TipWindow::WindowRect() const {
    RECT rect{};
    if (window_) GetWindowRect(window_, &rect);
    return rect;
}

bool TipWindow::ContainsPoint(POINT screen_pt) const {
    if (!window_) return false;
    RECT rect{};
    GetWindowRect(window_, &rect);
    return PtInRect(&rect, screen_pt) != FALSE;
}

RECT TipWindow::RowRect(int index) const {
    RECT rect{};
    if (!window_) return rect;
    const int position = PositionOf(index);
    if (position < 0) return rect;  // filtered out: it is not on screen
    GetWindowRect(window_, &rect);
    const int top = rect.top + 1 + (position - scroll_) * row_height_;
    return RECT{rect.left, top, rect.right, top + row_height_};
}

int TipWindow::RowAtClient(POINT client_pt) const {
    if (client_pt.y < 1) return -1;
    RECT client{};
    GetClientRect(window_, &client);
    if (client_pt.y >= client.bottom - footer_height_ - 1) return -1;  // the filter footer
    return EntryAt(scroll_ + (client_pt.y - 1) / std::max(row_height_, 1));
}

int TipWindow::RowAtScreen(POINT screen_pt) const {
    if (!window_) return -1;
    POINT client = screen_pt;
    ScreenToClient(window_, &client);
    return RowAtClient(client);
}

void TipWindow::SetDropState(bool dropping, int entry_index) {
    if (dropping == dropping_ && entry_index == drop_row_) return;

    dropping_ = dropping;
    drop_row_ = entry_index;

    // A drag resting on a folder opens it, the same as a pointer resting on
    // one - but the drag keeps hold of what it is carrying.
    KillTimer(window_, kSpringTimerId);
    if (dropping_ && drop_row_ >= 0) SetTimer(window_, kSpringTimerId, kSpringDelayMs, nullptr);

    InvalidateRect(window_, nullptr, FALSE);
}

void TipWindow::NotifyDropped() {
    if (on_dropped_) on_dropped_(this);
}

int TipWindow::PositionOf(int entry_index) const {
    for (size_t i = 0; i < rows_.size(); ++i) {
        if (rows_[i] == entry_index) return static_cast<int>(i);
    }
    return -1;
}

int TipWindow::EntryAt(int position) const {
    if (position < 0 || position >= static_cast<int>(rows_.size())) return -1;
    return rows_[position];
}

void TipWindow::ApplyFilter() {
    rows_.clear();
    rows_.reserve(entries_.size());
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        // Substring rather than prefix: half of what is worth finding in a
        // folder full of similarly named files is in the middle of the name.
        if (filter_.empty() ||
            StrStrIW(entries_[i].display_name.c_str(), filter_.c_str()) != nullptr) {
            rows_.push_back(i);
        }
    }
}

// The column is only as wide as the counts actually on screen. Measured again
// whenever the listing changes, or a row that arrived later - "8 folders" where
// the first listing only ever said "3 files" - is drawn clipped.
void TipWindow::MeasureCountColumn() {
    if (!window_) return;

    const HDC dc = GetDC(window_);
    const HGDIOBJ previous = SelectObject(dc, font_);
    int widest = 0;
    for (const int index : rows_) {
        const std::wstring text = DescribeChildCount(entries_[index]);
        if (text.empty()) continue;
        SIZE extent{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &extent);
        widest = std::max(widest, static_cast<int>(extent.cx));
    }
    SelectObject(dc, previous);
    ReleaseDC(window_, dc);

    RECT client{};
    GetClientRect(window_, &client);
    // Not at the name's expense past a point: the name is what is being read.
    count_column_ = std::min<int>(widest, (client.right - client.left) * 45 / 100);
}

void TipWindow::SetFilter(const std::wstring& text) {
    filter_ = text;
    ApplyFilter();
    MeasureCountColumn();
    scroll_ = 0;
    // Land on the first match, so Enter and Right act on something without
    // any further keys. Selecting deliberately does not arm the dwell timers.
    hover_ = rows_.empty() ? -1 : rows_.front();
    pending_row_ = -1;
    if (window_) {
        KillTimer(window_, kExpandTimerId);
        Relayout();
        InvalidateRect(window_, nullptr, FALSE);
    }
}

void TipWindow::ReplaceEntries(std::vector<ShellEntry> entries, bool truncated) {
    entries_ = std::move(entries);
    truncated_ = truncated;
    // Deliberately not re-measured: the window keeps the width it opened with,
    // since a tip that jumps sideways on a keystroke is worse than a name that
    // ellipsises.
    ApplyFilter();
    MeasureCountColumn();
    scroll_ = 0;
    hover_ = rows_.empty() ? -1 : rows_.front();
    pending_row_ = -1;
    if (window_) {
        KillTimer(window_, kExpandTimerId);
        Relayout();
        InvalidateRect(window_, nullptr, FALSE);
    }
}

// Where a popup of this size belongs, given what it hangs off. A long listing
// gets pushed up the screen to fit; a filtered one is short again and belongs
// back beside the row it came from, so this is worked out afresh every time
// the size changes rather than once when the window opens.
POINT TipWindow::Place(SIZE size) const {
    int x = 0;
    int y = 0;
    if (placement_ == TipPlacement::Below) {
        // Hangs off the anchor's left edge, dropping down; flips above when
        // there is no room below.
        x = anchor_.left;
        y = anchor_.bottom;
        if (y + size.cy > work_area_.bottom) y = anchor_.top - size.cy;
    } else {
        // Right of the anchor by preference, flipped to the left when that
        // would run off the monitor.
        x = anchor_.right;
        if (x + size.cx > work_area_.right) x = anchor_.left - size.cx;
        y = anchor_.top;
        if (y + size.cy > work_area_.bottom) y = work_area_.bottom - size.cy;
    }

    x = std::clamp<int>(x, work_area_.left,
                        std::max<int>(work_area_.left, work_area_.right - size.cx));
    y = std::clamp<int>(y, work_area_.top,
                        std::max<int>(work_area_.top, work_area_.bottom - size.cy));
    return POINT{x, y};
}

void TipWindow::StartOpenAnimation() {
    if (!window_) return;
    RECT current{};
    GetWindowRect(window_, &current);
    anim_final_ = current;

    // Animation effects switched off in Windows: the tip is simply there.
    if (!AnimationsEnabled()) return;

    // Layered so it can fade; the window has no children, so nothing inside it
    // is left out of the blend.
    const LONG_PTR ex_style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
    if ((ex_style & WS_EX_LAYERED) == 0) {
        SetWindowLongPtrW(window_, GWL_EXSTYLE, ex_style | WS_EX_LAYERED);
        layered_ = true;
    }

    // Start a few pixels towards the row it hangs off, so it looks like it
    // unfolds from there: from the left when it opens to the right of the row,
    // from above when it drops below a tab.
    const int slide = Scale(kAnimSlideDip, dpi_);
    int dx = 0;
    int dy = 0;
    if (placement_ == TipPlacement::Below) {
        dy = current.top >= anchor_.bottom ? -slide : slide;
    } else {
        dx = current.left >= anchor_.right ? -slide : slide;
    }
    anim_offset_ = POINT{dx, dy};
    anim_start_ = 0;
    animating_ = true;

    SetLayeredWindowAttributes(window_, 0, 0, LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, current.left + dx, current.top + dy, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    SetTimer(window_, kAnimTimerId, kAnimFrameMs, nullptr);
}

void TipWindow::AdvanceOpenAnimation() {
    if (!animating_ || !window_) return;
    const ULONGLONG now = GetTickCount64();
    if (anim_start_ == 0) anim_start_ = now;
    const float elapsed = static_cast<float>(now - anim_start_);
    const float t = std::clamp(elapsed / kAnimMs, 0.0f, 1.0f);
    const float eased = EaseOutCubic(t);
    const int alpha = static_cast<int>(std::lround(255.0f * eased));
    const int dx = static_cast<int>(std::lround(anim_offset_.x * (1.0f - eased)));
    const int dy = static_cast<int>(std::lround(anim_offset_.y * (1.0f - eased)));
    SetLayeredWindowAttributes(window_, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, anim_final_.left + dx, anim_final_.top + dy, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    if (t >= 1.0f) FinishOpenAnimation();
}

void TipWindow::FinishOpenAnimation() {
    if (!animating_) return;
    animating_ = false;
    if (!window_) return;
    KillTimer(window_, kAnimTimerId);
    if (layered_) SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, anim_final_.left, anim_final_.top, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
}

void TipWindow::Relayout() {
    // Typing into the filter while the tip is still sliding in: land it first,
    // so the new size is measured from its real place.
    FinishOpenAnimation();

    // The truncation notice belongs to the unfiltered list; once a filter is
    // on, the tail it refers to has been searched too.
    const int listed = static_cast<int>(rows_.size()) + ((truncated_ && filter_.empty()) ? 1 : 0);
    const int room = (work_area_.bottom - work_area_.top) / std::max(row_height_, 1) - 1;
    visible_rows_ = std::clamp(std::max(listed, 1), 1, std::min(kMaxRows, std::max(room, 1)));
    footer_height_ = filter_.empty() ? 0 : row_height_;

    RECT rect{};
    GetWindowRect(window_, &rect);
    const SIZE size{rect.right - rect.left, visible_rows_ * row_height_ + footer_height_ + 2};
    const POINT origin = Place(size);

    SetWindowPos(window_, HWND_TOPMOST, origin.x, origin.y, size.cx, size.cy, SWP_NOACTIVATE);

    const RECT placed{origin.x, origin.y, origin.x + size.cx, origin.y + size.cy};
    UnionRect(&footprint_, &footprint_, &placed);
}

void TipWindow::ClearHover() {
    if (hover_ == -1) return;
    hover_ = -1;
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}

void TipWindow::OnMouseMove(POINT client_pt) {
    const int row = RowAtClient(client_pt);

    if (row != hover_) {
        hover_ = row;
        InvalidateRect(window_, nullptr, FALSE);
        if (on_hover_changed_) on_hover_changed_(this);
    }

    // Arm the dwell on the row's own merits, not on the highlight changing.
    // The top row is already selected when a tip opens, so moving onto it is
    // not a change - yet it still has to expand or preview. Keying off
    // pending_row_ also makes a single-child folder reachable by hover alone.
    if (row != pending_row_) {
        KillTimer(window_, kExpandTimerId);
        pending_row_ = row;
        // A folder expands, a file previews - both after the same short dwell.
        if (row >= 0) SetTimer(window_, kExpandTimerId, kExpandDelayMs, nullptr);
    }

    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
    TrackMouseEvent(&track);
}

const ShellEntry* TipWindow::Selected() const {
    if (hover_ < 0 || hover_ >= static_cast<int>(entries_.size())) return nullptr;
    if (PositionOf(hover_) < 0) return nullptr;
    return &entries_[hover_];
}

void TipWindow::EnsureVisible(int index) {
    const int position = PositionOf(index);
    if (position < 0) return;
    if (position < scroll_) {
        scroll_ = position;
    } else if (position >= scroll_ + visible_rows_) {
        scroll_ = position - visible_rows_ + 1;
    }
    const int max_scroll = std::max(0, static_cast<int>(rows_.size()) - visible_rows_);
    scroll_ = std::clamp(scroll_, 0, max_scroll);
}

void TipWindow::SetSelection(int index) {
    if (rows_.empty()) return;
    int position = PositionOf(index);
    if (position < 0) position = 0;  // no longer listed: fall back to the top
    const int clamped = rows_[std::clamp(position, 0, static_cast<int>(rows_.size()) - 1)];
    if (clamped == hover_) return;

    hover_ = clamped;
    EnsureVisible(hover_);
    // Keyboard selection must not trigger the hover dwell; Right and Enter are
    // the only ways it acts.
    KillTimer(window_, kExpandTimerId);
    pending_row_ = -1;
    InvalidateRect(window_, nullptr, FALSE);
    if (on_hover_changed_) on_hover_changed_(this);
}

void TipWindow::MoveSelection(int delta) {
    if (rows_.empty()) return;
    const int position = PositionOf(hover_);
    const int next = std::clamp(position < 0 ? 0 : position + delta, 0,
                                static_cast<int>(rows_.size()) - 1);
    SetSelection(rows_[next]);
}

void TipWindow::OnWheel(int delta) {
    const int rows = static_cast<int>(rows_.size());
    if (rows <= visible_rows_) return;
    const int max_scroll = rows - visible_rows_;
    const int previous = scroll_;
    scroll_ = std::clamp(scroll_ - (delta / WHEEL_DELTA) * 3, 0, max_scroll);
    if (scroll_ != previous) {
        hover_ = -1;
        InvalidateRect(window_, nullptr, FALSE);
    }
}

void TipWindow::OnPaint() {
    PAINTSTRUCT ps{};
    const HDC dc = BeginPaint(window_, &ps);

    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width <= 0 || height <= 0) {
        EndPaint(window_, &ps);
        return;
    }

    // Double buffered: these rows repaint on every pointer move.
    const HDC memory = CreateCompatibleDC(dc);
    const HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
    const HGDIOBJ old_bitmap = SelectObject(memory, bitmap);

    const Palette palette = PaletteFor(dark_);

    const HBRUSH background = CreateSolidBrush(palette.background);
    FillRect(memory, &client, background);
    DeleteObject(background);

    const float dpi_scale = static_cast<float>(dpi_) / 96.0f;
    const float window_radius = static_cast<float>(Scale(kWindowRadiusDip, dpi_));
    const float row_radius = static_cast<float>(Scale(kRowRadiusDip, dpi_));
    const int row_inset = Scale(kRowInsetDip, dpi_);
    const int bar_width = std::max(2, Scale(kAccentBarDip, dpi_));
    const int listed = static_cast<int>(rows_.size());

    // Everything that is a shape rather than a glyph is drawn with GDI+ so
    // the pills, chevrons and thumb are anti-aliased. Text follows below in
    // GDI, which keeps ClearType.
    if (EnsureGdiplus()) {
        Gdiplus::Graphics graphics(memory);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);

        // The window outline: rounded, so the frame follows the DWM corners
        // instead of poking out past them.
        Gdiplus::GraphicsPath* frame =
            RoundRectPath(Gdiplus::RectF(0.5f, 0.5f, static_cast<float>(width) - 1.0f,
                                         static_cast<float>(height) - 1.0f),
                          window_radius);
        {
            Gdiplus::Pen pen(GdiColor(palette.border), 1.0f);
            graphics.DrawPath(&pen, frame);
        }
        if (dropping_) {
            // A drag is over the tip. The row highlight says which folder
            // would take it; this says the tip itself would catch the drop.
            Gdiplus::GraphicsPath* inner = RoundRectPath(
                Gdiplus::RectF(1.5f, 1.5f, static_cast<float>(width) - 3.0f,
                               static_cast<float>(height) - 3.0f),
                std::max(1.0f, window_radius - 1.0f));
            Gdiplus::Pen accent_pen(GdiColor(palette.accent), 2.0f);
            graphics.DrawPath(&accent_pen, inner);
            delete inner;
        }

        for (int slot = 0; slot < visible_rows_; ++slot) {
            const int position = scroll_ + slot;
            const int index = EntryAt(position);
            if (index < 0) continue;

            const bool hot = index == hover_;
            const bool drop = dropping_ && index == drop_row_;
            const float row_top = static_cast<float>(1 + slot * row_height_);

            if (hot || drop) {
                const Gdiplus::RectF pill(
                    static_cast<float>(row_inset), row_top + 1.0f,
                    static_cast<float>(width - row_inset * 2),
                    static_cast<float>(row_height_ - 2));
                if (Gdiplus::GraphicsPath* path = RoundRectPath(pill, row_radius)) {
                    Gdiplus::SolidBrush fill(GdiColor(drop ? palette.drop : palette.hover));
                    graphics.FillPath(&fill, path);
                    if (drop) {
                        Gdiplus::Pen outline(GdiColor(palette.accent), 1.0f);
                        graphics.DrawPath(&outline, path);
                    }
                    delete path;
                }
                if (hot && !drop) {
                    // A slim accent bar marks the row the pointer or the
                    // keyboard is on, in the accent colour Windows itself uses.
                    const float bar_inset_y = static_cast<float>(Scale(6, dpi_));
                    const Gdiplus::RectF bar(
                        static_cast<float>(row_inset) + 1.5f * dpi_scale,
                        row_top + 1.0f + bar_inset_y,
                        static_cast<float>(bar_width),
                        static_cast<float>(row_height_) - 2.0f - bar_inset_y * 2.0f);
                    if (Gdiplus::GraphicsPath* bar_path = RoundRectPath(bar, bar.Width / 2.0f)) {
                        Gdiplus::SolidBrush bar_brush(GdiColor(palette.accent));
                        graphics.FillPath(&bar_brush, bar_path);
                        delete bar_path;
                    }
                }
            }

            const ShellEntry& entry = entries_[index];
            if (entry.is_folder && entry.has_children) {
                // A small chevron, drawn rather than glyphed so it needs no
                // font. Round caps and joins keep it clean at 100% scaling.
                const float cx = static_cast<float>(width - pad_ - chevron_ / 2) - 1.0f * dpi_scale;
                const float cy = row_top + static_cast<float>(row_height_) / 2.0f;
                const float arm_x = 1.6f * dpi_scale;
                const float arm_y = 3.4f * dpi_scale;
                const Gdiplus::PointF points[3] = {
                    Gdiplus::PointF(cx - arm_x, cy - arm_y),
                    Gdiplus::PointF(cx + arm_x, cy),
                    Gdiplus::PointF(cx - arm_x, cy + arm_y),
                };
                const bool lit = hot || drop;
                Gdiplus::Pen pen(GdiColor(lit ? palette.accent : palette.dim),
                                 std::max(1.0f, 1.35f * dpi_scale));
                pen.SetLineJoin(Gdiplus::LineJoinRound);
                pen.SetStartCap(Gdiplus::LineCapRound);
                pen.SetEndCap(Gdiplus::LineCapRound);
                graphics.DrawLines(&pen, points, 3);
            }
        }

        // A slim scroll thumb whenever the list is longer than the tip, so it
        // is clear more is waiting below the fold.
        if (listed > visible_rows_ && visible_rows_ > 0) {
            const float track_top = 1.0f + 3.0f * dpi_scale;
            const float track_bottom =
                1.0f + static_cast<float>(visible_rows_ * row_height_) - 3.0f * dpi_scale;
            const float track_height = std::max(1.0f, track_bottom - track_top);
            const float thumb_height = std::max(
                22.0f * dpi_scale, track_height * static_cast<float>(visible_rows_) / static_cast<float>(listed));
            const float max_scroll = static_cast<float>(std::max(1, listed - visible_rows_));
            const float offset = std::clamp(static_cast<float>(scroll_) / max_scroll, 0.0f, 1.0f);
            const float thumb_y = track_top + (track_height - thumb_height) * offset;
            const float thumb_width = std::max(2.0f, 3.0f * dpi_scale);
            const Gdiplus::RectF thumb(static_cast<float>(width) - 4.0f * dpi_scale - thumb_width,
                                       thumb_y, thumb_width, thumb_height);
            if (Gdiplus::GraphicsPath* thumb_path = RoundRectPath(thumb, thumb_width / 2.0f)) {
                Gdiplus::SolidBrush thumb_brush(GdiColor(palette.dim, 150));
                graphics.FillPath(&thumb_brush, thumb_path);
                delete thumb_path;
            }
        }

        if (footer_height_ > 0) {
            // Hairline between the list and the filter strip.
            const float y = static_cast<float>(height - footer_height_ - 1) + 0.5f;
            Gdiplus::Pen separator(GdiColor(palette.border), 1.0f);
            graphics.DrawLine(&separator, 1.0f, y, static_cast<float>(width) - 1.0f, y);
        }

        delete frame;
    }

    const HGDIOBJ old_font = SelectObject(memory, font_);
    SetBkMode(memory, TRANSPARENT);

    for (int slot = 0; slot < visible_rows_; ++slot) {
        const int position = scroll_ + slot;
        RECT row{1, 1 + slot * row_height_, width - 1, 1 + (slot + 1) * row_height_};

        const int index = EntryAt(position);
        if (index < 0) {
            const wchar_t* note = nullptr;
            if (listed == 0 && position == 0) {
                note = L"no matches";
            } else if (truncated_ && filter_.empty() && position == listed) {
                note = L"more items not shown";
            }
            if (note) {
                SetTextColor(memory, palette.dim);
                RECT text = row;
                text.left += text_left_;
                DrawTextW(memory, note, -1, &text,
                          DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            }
            continue;
        }

        ShellEntry& entry = entries_[index];
        if (entry.icon_index == kIconDeferred) {
            // Resolved as it is drawn rather than as the folder was read: at
            // most a screenful of rows ever needs one.
            entry.icon_index = entry.parsing_path.empty() ? -1 : IconIndexFor(entry.parsing_path);
        }

        if (entry.icon_index >= 0) {
            ImageList_Draw(SystemSmallImageList(), entry.icon_index, memory, pad_,
                           row.top + (row_height_ - Scale(icon_size_, dpi_)) / 2, ILD_TRANSPARENT);
        }

        const std::wstring count = DescribeChildCount(entry);

        SetTextColor(memory, palette.text);
        RECT text = row;
        text.left += text_left_;
        text.right -= chevron_ + pad_;
        if (count_column_ > 0) text.right -= count_column_ + Scale(kCountGapDip, dpi_);
        DrawTextW(memory, entry.display_name.c_str(), -1, &text,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

        if (!count.empty()) {
            SetTextColor(memory, palette.dim);
            RECT counts = row;
            counts.right = width - pad_ - chevron_;
            counts.left = counts.right - count_column_;
            DrawTextW(memory, count.c_str(), -1, &counts,
                      DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        }
    }

    if (footer_height_ > 0) {
        // The tip never has focus, so nothing else would tell the user why the
        // list just shrank. This says what was typed and how much survived it.
        RECT footer{1, height - footer_height_ - 1, width - 1, height - 1};
        RECT text = footer;
        text.left += pad_;
        RECT tally = footer;
        tally.right -= pad_;

        const std::wstring counts =
            std::to_wstring(rows_.size()) + L" of " + std::to_wstring(entries_.size());
        SIZE tally_extent{};
        GetTextExtentPoint32W(memory, counts.c_str(), static_cast<int>(counts.size()), &tally_extent);
        tally.left = std::max<int>(tally.left, tally.right - tally_extent.cx);

        const std::wstring prefix = L"Filter: ";
        SIZE prefix_extent{};
        GetTextExtentPoint32W(memory, prefix.c_str(), static_cast<int>(prefix.size()), &prefix_extent);
        SetTextColor(memory, palette.accent);
        DrawTextW(memory, prefix.c_str(), -1, &text,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        RECT typed = text;
        typed.left += prefix_extent.cx;
        typed.right = std::max<int>(typed.left, tally.left - pad_ / 2);
        SetTextColor(memory, palette.text);
        DrawTextW(memory, filter_.c_str(), -1, &typed,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

        SetTextColor(memory, palette.dim);
        DrawTextW(memory, counts.c_str(), -1, &tally,
                  DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
    }

    SelectObject(memory, old_font);
    BitBlt(dc, 0, 0, width, height, memory, 0, 0, SRCCOPY);

    SelectObject(memory, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    EndPaint(window_, &ps);
}

LRESULT CALLBACK TipWindow::WndProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(window, message, wparam, lparam);
    }

    auto* self = reinterpret_cast<TipWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);

    switch (message) {
        case WM_MOUSEACTIVATE:
            // Never take focus from Explorer.
            return MA_NOACTIVATE;

        case WM_PAINT:
            self->OnPaint();
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_LBUTTONDOWN:
            self->drag_origin_ = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            self->maybe_drag_ = self->hover_ >= 0;
            return 0;

        case WM_MOUSEMOVE: {
            const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            // Held and moved past the system threshold: this is a drag, not a
            // click, and the row becomes a real shell drag source.
            if (self->maybe_drag_ && (wparam & MK_LBUTTON)) {
                if (std::abs(pt.x - self->drag_origin_.x) > GetSystemMetrics(SM_CXDRAG) ||
                    std::abs(pt.y - self->drag_origin_.y) > GetSystemMetrics(SM_CYDRAG)) {
                    self->maybe_drag_ = false;
                    const int row = self->hover_;
                    if (row >= 0 && self->on_drag_) self->on_drag_(self, row);
                    return 0;
                }
            }
            self->OnMouseMove(pt);
            return 0;
        }

        case WM_RBUTTONUP:
            if (self->hover_ >= 0 && self->on_context_) self->on_context_(self, self->hover_);
            return 0;

        case WM_MOUSELEAVE:
            KillTimer(window, kExpandTimerId);
            return 0;

        case WM_MOUSEWHEEL:
            self->OnWheel(GET_WHEEL_DELTA_WPARAM(wparam));
            return 0;

        case WM_TIMER:
            if (wparam == kAnimTimerId) {
                self->AdvanceOpenAnimation();
                return 0;
            }
            if (wparam == kSpringTimerId) {
                KillTimer(window, kSpringTimerId);
                const int row = self->drop_row_;
                if (self->dropping_ && row >= 0 && self->on_spring_) self->on_spring_(self, row);
                return 0;
            }
            if (wparam == kExpandTimerId) {
                KillTimer(window, kExpandTimerId);
                const int row = self->pending_row_;
                if (row >= 0 && row == self->hover_ && row < static_cast<int>(self->entries_.size())) {
                    if (self->entries_[row].is_folder) {
                        if (self->on_expand_) self->on_expand_(self, row);
                    } else if (self->on_preview_) {
                        self->on_preview_(self, row);
                    }
                }
            }
            return 0;

        case WM_LBUTTONUP:
            self->maybe_drag_ = false;
            if (self->hover_ >= 0 && self->on_activate_) self->on_activate_(self, self->hover_);
            return 0;

        default:
            return DefWindowProcW(window, message, wparam, lparam);
    }
}

}  // namespace ee
