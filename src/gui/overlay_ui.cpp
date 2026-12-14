#include "overlay_ui.h"
#include "markdown.h"
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#include <functional>
#include <mutex>
#include <thread>

namespace cameravfx {

namespace {

constexpr double kControlsShownMs = 5000;
constexpr double kToastMs = 5000;
constexpr LONG kMinSelectionPixels = 8;
constexpr LONG kOffscreen = -16;
constexpr float kReferenceHeight = 1080.f;
constexpr float kScaleStep = 0.25f;
constexpr float kMargin = 24, kGap = 10, kPad = 18, kCorner = 10;
constexpr float kButtonWidth = 156, kButtonHeight = 58;
constexpr float kFabSize = 54.f, kFabIdleAlpha = 0.36f, kFabDragThreshold = 6.f;
constexpr float kToolBtnWidth = 128.f, kToolBtnHeight = 48.f, kToolGap = 8.f;
constexpr float kMenuWidth = 380, kMenuItemHeight = 60;
constexpr float kPanelFraction = 0.34f, kPanelMinWidth = 560, kPanelMaxWidth = 920;
constexpr float kPanelMinCustomWidth = 360.f, kPanelMinCustomHeight = 320.f, kPanelMinCollapsedHeight = 240.f;
constexpr float kHeaderPad = 14.f, kHeaderTopPad = 12.f, kHeaderBtnHeight = 40.f, kHeaderRow2Height = 32.f;
constexpr float kResizeOuter = 6.f, kResizeInner = 8.f, kResizeCorner = 18.f, kResizeGrip = 22.f;
constexpr float kMinPanelOpacity = 0.20f, kMaxPanelOpacity = 1.00f, kDefaultPanelOpacity = 0.88f, kOpacityWheelStep = 0.05f;
constexpr float kMinFontScale = 0.70f, kMaxFontScale = 1.80f, kDefaultFontScale = 1.00f, kFontScaleStep = 0.10f;
constexpr int kPresetColumns = 2;
constexpr float kToastWidth = 980, kToastHeight = 50;
constexpr float kBodyFont = 22, kSmallFont = 18, kLabelFont = 20, kCompactFont = 17;
constexpr float kHeadingScale[] = {1.45f, 1.3f, 1.15f, 1.05f, 1.05f, 1.05f};
constexpr float kBlockGap = 10, kEntryGap = 22, kListIndent = 30, kQuoteIndent = 22, kQuoteBar = 4, kCodePad = 12, kRuleHeight = 18;
constexpr float kFocusStroke = 3;
constexpr float kWheelStep = 96;
constexpr float kStickScrollSpeed = 1100, kStickSelectSpeed = 900;
constexpr float kMinPadSelection = 64;
constexpr float kPadSelectionFraction = 0.5f;
constexpr float kOffAxisPenalty = 4.0f;
constexpr float kUnboundedHeight = 1e6f;
constexpr wchar_t kFontName[] = L"Microsoft YaHei UI";
constexpr wchar_t kMonoFontName[] = L"Cascadia Mono";
constexpr wchar_t kLocale[] = L"zh-cn";

const D2D1_COLOR_F kBackground = {0.07f, 0.07f, 0.09f, 0.88f};
const D2D1_COLOR_F kRaised = {0.17f, 0.17f, 0.21f, 0.95f};
const D2D1_COLOR_F kHover = {0.28f, 0.28f, 0.34f, 0.97f};
const D2D1_COLOR_F kPanelBg = {0.07f, 0.07f, 0.09f, 0.98f};
const D2D1_COLOR_F kPanelRaised = {0.17f, 0.17f, 0.21f, 1.0f};
const D2D1_COLOR_F kPanelHover = {0.28f, 0.28f, 0.34f, 1.0f};
const D2D1_COLOR_F kPanelBorder = {0.34f, 0.35f, 0.42f, 0.72f};
const D2D1_COLOR_F kPanelDivider = {0.30f, 0.31f, 0.38f, 0.50f};
const D2D1_COLOR_F kSliderTrack = {0.26f, 0.27f, 0.33f, 1.0f};
const D2D1_COLOR_F kText = {0.95f, 0.95f, 0.95f, 1.f};
const D2D1_COLOR_F kMuted = {0.64f, 0.64f, 0.68f, 1.f};
const D2D1_COLOR_F kAccent = {0.89f, 0.52f, 0.38f, 1.f};
const D2D1_COLOR_F kBad = {0.95f, 0.42f, 0.40f, 1.f};
const D2D1_COLOR_F kCodeText = {0.80f, 0.86f, 0.95f, 1.f};

enum class Mode { Idle, Selecting, Choosing };
enum class PanelOp { None, Move, Resize, Opacity, FabPress };
enum ResizeEdge : unsigned {
    kResizeNone = 0,
    kResizeLeft = 1,
    kResizeRight = 2,
    kResizeTop = 4,
    kResizeBottom = 8,
};

constexpr int kNoItem = -1;
enum Item : int {
    kFabButton = 0,
    kCaptureButton,
    kPanelButton,
    kNewChatButton,
    kClearHeldButton,
    kCaptureFull = 10,
    kCaptureConfirm,
    kCaptureCancel,
    kPanelClose = 20,
    kPanelReset,
    kFontDown,
    kFontUp,
    kOpacitySlider,
    kTogglePresets,
    kPresetBase = 100,
    kMenuBase = 200
};
constexpr wchar_t kHoldLabel[] = L"暂存";
constexpr wchar_t kSaveOnlyLabel[] = L"仅保存";
constexpr wchar_t kCancelLabel[] = L"取消";

struct Entry {
    std::string title, text, status;
    bool failed = false;
};

struct Model {
    FrameSize window;
    Mode mode = Mode::Idle;
    bool fabExpanded = false;
    bool fabCustom = false;
    D2D1_POINT_2F fabPos{};
    bool fabIdle = false;
    bool fabDragged = false;
    bool panel = false;
    int hover = kNoItem;
    int focus = kNoItem;
    bool padFocus = false;
    bool hasSelection = false;
    RECT selection{};
    std::vector<std::string> presets;
    std::string agentName = "Claude";
    int held = 0;
    std::vector<Entry> entries;
    float scroll = 0;
    std::string toast;

    bool panelCustom = false;
    D2D1_RECT_F panelRect{};
    float panelOpacity = kDefaultPanelOpacity;
    float fontScale = kDefaultFontScale;
    bool presetsOpen = true;
    unsigned hoverResize = kResizeNone;
    bool hoverDrag = false;
    PanelOp panelOp = PanelOp::None;
    unsigned activeResize = kResizeNone;

    bool ShowFab() const { return mode == Mode::Idle; }
    bool ShowToolbar() const { return mode == Mode::Idle && fabExpanded; }
    bool ShowPanel() const { return mode == Mode::Idle && panel; }
    bool ShowToast() const { return !toast.empty(); }
    const std::string& ActiveAgentName() const { return agentName; }
    // The menu under a selection: save only, one item per preset, hold for a later question (only with presets,
    // there is nothing to ask otherwise), cancel.
    int HoldItem() const { return presets.empty() ? kNoItem : (int)presets.size() + 1; }
    int MenuItems() const { return (int)presets.size() + (presets.empty() ? 2 : 3); }
};

struct Hot {
    int id = kNoItem;
    D2D1_RECT_F rect{};
};

struct Layout {
    float scale = 1;
    D2D1_RECT_F fab{}, toolbar{}, captureBar{}, menu{}, toast{};
    D2D1_RECT_F panel{}, panelHeader{}, panelGrip{}, panelTitle{}, panelBody{}, presetDivider{}, presetToggle{};
    D2D1_RECT_F fontArea{}, opacityArea{}, opacityIcon{}, opacityTrack{};
    float panelMinW = 0, panelMinH = 0;
    std::vector<Hot> hots;

    const D2D1_RECT_F* Find(int id) const {
        for (const Hot& h : hots)
            if (h.id == id) return &h.rect;
        return nullptr;
    }
    int Hit(int x, int y) const {
        for (auto h = hots.rbegin(); h != hots.rend(); ++h)
            if (x >= h->rect.left && x < h->rect.right && y >= h->rect.top && y < h->rect.bottom) return h->id;
        return kNoItem;
    }
};

bool Contains(const D2D1_RECT_F& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

float TitleWidth(const std::string& label, float s) {
    float units = 0;
    for (unsigned char c : label) units += c >= 0x80 ? 0.8f : 1.0f;
    return std::clamp(units * 11.5f + 12.f, 72.f, 160.f) * s;
}

unsigned HitResizeEdges(const D2D1_RECT_F& panel, float s, int x, int y) {
    const float outer = kResizeOuter * s, inner = kResizeInner * s, corner = kResizeCorner * s, grip = kResizeGrip * s;
    if (x < panel.left - outer || x > panel.right + outer || y < panel.top - outer || y > panel.bottom + outer) return kResizeNone;
    if (x >= panel.right - grip && y >= panel.bottom - grip) return kResizeRight | kResizeBottom;
    const bool nearL = x <= panel.left + inner;
    const bool nearR = x >= panel.right - inner;
    const bool nearT = y <= panel.top + inner;
    const bool nearB = y >= panel.bottom - inner;
    unsigned edges = kResizeNone;
    if (nearL) edges |= kResizeLeft;
    if (nearR) edges |= kResizeRight;
    if (nearT) edges |= kResizeTop;
    if (nearB) edges |= kResizeBottom;
    if (edges == kResizeNone) return kResizeNone;
    if ((edges & (kResizeLeft | kResizeRight)) && y <= panel.top + corner) edges |= kResizeTop;
    if ((edges & (kResizeLeft | kResizeRight)) && y >= panel.bottom - corner) edges |= kResizeBottom;
    if ((edges & (kResizeTop | kResizeBottom)) && x <= panel.left + corner) edges |= kResizeLeft;
    if ((edges & (kResizeTop | kResizeBottom)) && x >= panel.right - corner) edges |= kResizeRight;
    return edges;
}

UiCursor CursorForResize(unsigned edges) {
    const bool l = (edges & kResizeLeft) != 0, r = (edges & kResizeRight) != 0;
    const bool t = (edges & kResizeTop) != 0, b = (edges & kResizeBottom) != 0;
    if ((l && t) || (r && b)) return UiCursor::SizeNWSE;
    if ((r && t) || (l && b)) return UiCursor::SizeNESW;
    if (l || r) return UiCursor::SizeWE;
    if (t || b) return UiCursor::SizeNS;
    return UiCursor::Arrow;
}

Layout LayOut(const Model& m) {
    Layout l;
    const float w = (float)m.window.width, h = (float)m.window.height;
    l.scale = std::max(1.f, std::round(h / kReferenceHeight / kScaleStep) * kScaleStep);
    const float s = l.scale, margin = kMargin * s, gap = kGap * s, pad = kPad * s;
    const float buttonW = kButtonWidth * s, buttonH = kButtonHeight * s;
    const bool chat = !m.presets.empty();

    // Compute panel outer box and its internal header / body / presets layout first so panel hots sit under toolbar hots.
    const bool hasPresets = !m.presets.empty();
    const bool showPresets = hasPresets && m.presetsOpen;
    const int presetCols = (int)m.presets.size() <= 1 ? 1 : kPresetColumns;
    const int rows = showPresets ? ((int)m.presets.size() + presetCols - 1) / presetCols : 0;
    const float gridHeight = rows ? (float)rows * buttonH + (float)(rows - 1) * gap : 0;
    const float edgePad = kHeaderPad * s;
    const float hBtn = kHeaderBtnHeight * s;
    const float twoRowHeaderH = kHeaderTopPad * s + hBtn + 6 * s + kHeaderRow2Height * s + 8 * s;
    l.panelMinW = std::min(kPanelMinCustomWidth * s, w);
    const float baseMinH = showPresets ? kPanelMinCustomHeight * s : kPanelMinCollapsedHeight * s;
    l.panelMinH = std::min(std::max(baseMinH, twoRowHeaderH + gridHeight + 100 * s), h);

    if (m.panelCustom && w > 0 && h > 0) {
        const float pw = std::clamp(m.panelRect.right - m.panelRect.left, l.panelMinW, w);
        const float ph = std::clamp(m.panelRect.bottom - m.panelRect.top, l.panelMinH, h);
        const float px = std::clamp(m.panelRect.left, 0.f, std::max(0.f, w - pw));
        const float py = std::clamp(m.panelRect.top, 0.f, std::max(0.f, h - ph));
        l.panel = {px, py, px + pw, py + ph};
    } else {
        const float panelWidth = std::min(std::clamp(w * kPanelFraction, kPanelMinWidth * s, kPanelMaxWidth * s), std::max(0.f, w - 2 * margin));
        l.panel = {w - margin - panelWidth, margin, w - margin, h - margin};
    }

    const float r1Top = l.panel.top + kHeaderTopPad * s, r1Bot = r1Top + hBtn;
    l.panelGrip = {l.panel.left + edgePad, r1Top, l.panel.left + edgePad + 16 * s, r1Bot};

    const D2D1_RECT_F closeRect{l.panel.right - edgePad - hBtn, r1Top, l.panel.right - edgePad, r1Bot};
    const D2D1_RECT_F resetRect{closeRect.left - 6 * s - hBtn, r1Top, closeRect.left - 6 * s, r1Bot};
    const float rightLimit = (m.panelCustom ? resetRect.left : closeRect.left) - 12 * s;

    const float titleLeft = l.panelGrip.right + 8 * s;
    const float titleW = TitleWidth(m.ActiveAgentName(), s);
    const float titleRight = titleLeft + titleW;
    l.panelTitle = {titleLeft, r1Top, std::max(titleLeft, std::min(titleRight, rightLimit)), r1Bot};

    const float fontBtnW = 38 * s, fontGap = 4 * s, fontGroupW = 2 * fontBtnW + fontGap;
    const float opacityBlockW = 124 * s, toolsGap = 12 * s;
    const float toolsBlockW = fontGroupW + toolsGap + opacityBlockW;
    const bool oneRowHeader = (rightLimit - toolsBlockW) >= (titleRight + 20 * s);
    D2D1_RECT_F fontDownRect{}, fontUpRect{}, sliderHit{};
    if (oneRowHeader) {
        const float fx = rightLimit - toolsBlockW;
        fontDownRect = {fx, r1Top, fx + fontBtnW, r1Bot};
        fontUpRect = {fontDownRect.right + fontGap, r1Top, fontDownRect.right + fontGap + fontBtnW, r1Bot};
        l.fontArea = {fontDownRect.left, r1Top, fontUpRect.right, r1Bot};
        const float ox = fontUpRect.right + toolsGap;
        l.opacityArea = {ox, r1Top, rightLimit, r1Bot};
        l.opacityIcon = {ox, r1Top, ox + 18 * s, r1Bot};
        l.opacityTrack = {ox + 24 * s, r1Top + (hBtn - 6 * s) / 2, rightLimit, r1Top + (hBtn + 6 * s) / 2};
        sliderHit = {l.opacityTrack.left - 8 * s, r1Top + 4 * s, l.opacityTrack.right + 8 * s, r1Bot - 4 * s};
        l.panelHeader = {l.panel.left, l.panel.top, l.panel.right, r1Bot + 10 * s};
    } else {
        const float r2Top = r1Bot + 6 * s, r2Bot = r2Top + kHeaderRow2Height * s;
        fontDownRect = {l.panel.left + edgePad, r2Top, l.panel.left + edgePad + fontBtnW, r2Bot};
        fontUpRect = {fontDownRect.right + fontGap, r2Top, fontDownRect.right + fontGap + fontBtnW, r2Bot};
        l.fontArea = {fontDownRect.left, r2Top, fontUpRect.right, r2Bot};
        const float ox = fontUpRect.right + 14 * s;
        l.opacityArea = {ox, r2Top, l.panel.right - edgePad, r2Bot};
        l.opacityIcon = {ox, r2Top, ox + 18 * s, r2Bot};
        l.opacityTrack = {l.opacityIcon.right + 8 * s, r2Top + (kHeaderRow2Height * s - 6 * s) / 2, l.opacityArea.right - 6 * s,
                          r2Top + (kHeaderRow2Height * s + 6 * s) / 2};
        sliderHit = {l.opacityTrack.left - 8 * s, r2Top, l.opacityTrack.right + 8 * s, r2Bot};
        l.panelHeader = {l.panel.left, l.panel.top, l.panel.right, r2Bot + 8 * s};
    }

    const float footerPad = pad + 8 * s;
    const float gridTop = l.panel.bottom - footerPad - gridHeight;
    const float toggleH = (showPresets ? 22.f : 24.f) * s;
    const float toggleW = (!showPresets && m.held > 0 ? 88.f : 72.f) * s;
    const float toggleTop = showPresets ? (gridTop - 10 * s - toggleH) : (l.panel.bottom - 14 * s - toggleH);
    const float panelCx = (l.panel.left + l.panel.right) * 0.5f;
    l.presetToggle = {panelCx - toggleW * 0.5f, toggleTop, panelCx + toggleW * 0.5f, toggleTop + toggleH};
    const float divRight = showPresets ? (l.panel.right - edgePad) : (l.panel.right - edgePad - 16 * s);
    l.presetDivider = {l.panel.left + edgePad, toggleTop + toggleH * 0.5f, std::max(l.panel.left + edgePad, divRight), toggleTop + toggleH * 0.5f};

    const float bodyTop = l.panelHeader.bottom + 10 * s;
    const float bodyBottom = hasPresets ? (toggleTop - 8 * s) : (l.panel.bottom - pad);
    l.panelBody = {l.panel.left + pad, bodyTop, l.panel.right - pad, std::max(bodyTop, bodyBottom)};

    if (m.ShowPanel()) {
        l.hots.push_back({kFontDown, fontDownRect});
        l.hots.push_back({kFontUp, fontUpRect});
        l.hots.push_back({kOpacitySlider, sliderHit});
        if (m.panelCustom) l.hots.push_back({kPanelReset, resetRect});
        l.hots.push_back({kPanelClose, closeRect});
        if (hasPresets) {
            const D2D1_RECT_F toggleHit{std::max(l.panel.left + edgePad, l.presetToggle.left - 18 * s), toggleTop - 4 * s,
                                        std::min(divRight, l.presetToggle.right + 18 * s), toggleTop + toggleH + 4 * s};
            l.hots.push_back({kTogglePresets, toggleHit});
        }
        if (showPresets) {
            const float cellW = (l.panelBody.right - l.panelBody.left - (presetCols - 1) * gap) / presetCols;
            for (int i = 0; i < (int)m.presets.size(); i++) {
                const float cx = l.panelBody.left + (float)(i % presetCols) * (cellW + gap);
                const float cy = gridTop + (float)(i / presetCols) * (buttonH + gap);
                l.hots.push_back({kPresetBase + i, {cx, cy, cx + cellW, cy + buttonH}});
            }
        }
    }

    // Floating orb and pop-out toolbar sit visually above the panel, so their hot rects come after the panel's.
    const float fabSize = kFabSize * s, fabR = fabSize * 0.5f;
    const float fabMinX = std::min(margin + fabR, w * 0.5f), fabMaxX = std::max(fabMinX, w - margin - fabR);
    const float fabMinY = std::min(margin + fabR, h * 0.5f), fabMaxY = std::max(fabMinY, h - margin - fabR);
    const float fabCx = m.fabCustom ? std::clamp(m.fabPos.x, fabMinX, fabMaxX) : fabMinX;
    const float fabCy = m.fabCustom ? std::clamp(m.fabPos.y, fabMinY, fabMaxY) : fabMinY;
    l.fab = {fabCx - fabR, fabCy - fabR, fabCx + fabR, fabCy + fabR};

    std::vector<int> toolbar{kCaptureButton};
    if (chat) toolbar.insert(toolbar.end(), {kPanelButton, kNewChatButton});
    if (chat && m.held > 0) toolbar.push_back(kClearHeldButton);
    const int toolbarButtons = (int)toolbar.size();
    const float tBtnW = kToolBtnWidth * s, tBtnH = kToolBtnHeight * s, tGap = kToolGap * s;
    const float rowW = (float)toolbarButtons * tBtnW + (float)(toolbarButtons - 1) * tGap;
    const float spaceRight = w - margin - (l.fab.right + tGap);
    const float spaceLeft = (l.fab.left - tGap) - margin;
    float barLeft = 0, barTop = std::clamp(fabCy - tBtnH * 0.5f, margin, std::max(margin, h - margin - tBtnH));
    if (rowW <= spaceRight || (spaceRight >= spaceLeft && rowW <= w - 2 * margin)) {
        barLeft = std::clamp(l.fab.right + tGap, margin, std::max(margin, w - margin - rowW));
        if (barLeft < l.fab.right + tGap * 0.5f && barLeft + rowW > l.fab.left) {
            // Very tight horizontally: place below or above the orb instead of overlapping it.
            barTop = (l.fab.bottom + tGap + tBtnH <= h - margin) ? (l.fab.bottom + tGap) : std::max(margin, l.fab.top - tGap - tBtnH);
        }
    } else {
        barLeft = std::clamp(l.fab.left - tGap - rowW, margin, std::max(margin, w - margin - rowW));
        if (barLeft + rowW > l.fab.left - tGap * 0.5f && barLeft < l.fab.right) {
            barTop = (l.fab.bottom + tGap + tBtnH <= h - margin) ? (l.fab.bottom + tGap) : std::max(margin, l.fab.top - tGap - tBtnH);
        }
    }
    l.toolbar = {barLeft, barTop, barLeft + rowW, barTop + tBtnH};
    if (m.ShowToolbar())
        for (int i = 0; i < toolbarButtons; i++) {
            const float x = barLeft + (float)i * (tBtnW + tGap);
            l.hots.push_back({toolbar[i], {x, barTop, x + tBtnW, barTop + tBtnH}});
        }
    if (m.ShowFab()) l.hots.push_back({kFabButton, l.fab});

    std::vector<int> captureButtons{kCaptureFull};
    if (m.hasSelection) captureButtons.push_back(kCaptureConfirm);
    captureButtons.push_back(kCaptureCancel);
    const int captureCount = (int)captureButtons.size();
    const float barWidth = (float)captureCount * buttonW + (float)(captureCount - 1) * gap;
    l.captureBar = {(w - barWidth) / 2, margin, (w + barWidth) / 2, margin + buttonH};
    if (m.mode == Mode::Selecting)
        for (int i = 0; i < captureCount; i++) {
            const float x = l.captureBar.left + (float)i * (buttonW + gap);
            l.hots.push_back({captureButtons[i], {x, margin, x + buttonW, margin + buttonH}});
        }

    const float menuWidth = kMenuWidth * s, itemH = kMenuItemHeight * s, menuHeight = (float)m.MenuItems() * itemH + 2 * gap;
    float x = (float)m.selection.right + gap, y = (float)m.selection.bottom - menuHeight;
    if (x + menuWidth > w - margin) x = (float)m.selection.right - menuWidth - gap;
    x = std::clamp(x, margin, std::max(margin, w - margin - menuWidth));
    y = std::clamp(y, margin, std::max(margin, h - margin - menuHeight));
    l.menu = {x, y, x + menuWidth, y + menuHeight};
    if (m.mode == Mode::Choosing)
        for (int i = 0; i < m.MenuItems(); i++) {
            const float top = y + gap + (float)i * itemH;
            l.hots.push_back({kMenuBase + i, {x + gap, top, x + menuWidth - gap, top + itemH}});
        }

    l.toast = {margin, h - margin - kToastHeight * s, std::min(w - margin, margin + kToastWidth * s), h - margin};
    return l;
}

size_t Mix(size_t seed, size_t value) { return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2)); }
size_t HashOf(const std::string& s) { return std::hash<std::string>{}(s); }
size_t EntriesHash(const std::vector<Entry>& entries) {
    size_t hash = entries.size();
    for (const Entry& e : entries) hash = Mix(Mix(Mix(Mix(hash, HashOf(e.title)), HashOf(e.text)), HashOf(e.status)), e.failed);
    return hash;
}

struct Element {
    bool visible = false;
    D2D1_RECT_F rect{};
    size_t signature = 0;
    bool operator==(const Element& o) const {
        return visible == o.visible && signature == o.signature && rect.left == o.rect.left && rect.top == o.rect.top && rect.right == o.rect.right &&
               rect.bottom == o.rect.bottom;
    }
};
enum ElementId { kFabElement, kToolbarElement, kCaptureBarElement, kMenuElement, kPanelElement, kToastElement, kElementCount };

class Painter {
public:
    bool Init() {
        return SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf())) &&
               SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dwrite_.GetAddressOf())) &&
               SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_)));
    }

    bool Draw(const Model& m, OverlayFrame& frame, float& maxScroll) {
        if (!m.window.width || !m.window.height) return false;
        const Layout l = LayOut(m);
        bool whole = false;
        if (m.window.width != size_.width || m.window.height != size_.height || l.scale != scale_) {
            if (!Resize(m.window, l.scale)) return false;
            whole = true;
        }
        auto pointed = [&](int first, int last) {
            auto within = [&](int id) { return id >= first && id <= last ? (size_t)(id - first + 1) : 0; };
            return Mix(within(m.hover), m.padFocus ? within(m.focus) : 0);
        };
        Element now[kElementCount];
        size_t fabSig = Mix(Mix(Mix(pointed(kFabButton, kFabButton), m.fabExpanded), m.fabIdle), m.held);
        fabSig = Mix(fabSig, (size_t)m.fabDragged);
        now[kFabElement] = {m.ShowFab(), l.fab, fabSig};
        size_t toolbarSig = Mix(Mix(pointed(kCaptureButton, kClearHeldButton), m.panel), m.held);
        now[kToolbarElement] = {m.ShowToolbar(), l.toolbar, toolbarSig};
        now[kCaptureBarElement] = {m.mode == Mode::Selecting, l.captureBar, Mix(pointed(kCaptureFull, kCaptureCancel), m.hasSelection)};
        now[kMenuElement] = {m.mode == Mode::Choosing, l.menu, Mix(Mix(pointed(kMenuBase, kMenuBase + m.MenuItems()), m.presets.size()), m.held)};

        size_t panelSig = Mix(EntriesHash(m.entries), (size_t)std::lround(m.scroll * 8));
        panelSig = Mix(panelSig, pointed(kPanelClose, kPresetBase + (int)m.presets.size()));
        panelSig = Mix(panelSig, (size_t)m.held);
        panelSig = Mix(panelSig, (size_t)std::lround(m.panelOpacity * 1000.f));
        panelSig = Mix(panelSig, (size_t)std::lround(m.fontScale * 1000.f));
        panelSig = Mix(panelSig, (size_t)m.presetsOpen);
        panelSig = Mix(panelSig, HashOf(m.ActiveAgentName()));
        panelSig = Mix(panelSig, (size_t)m.panelCustom);
        panelSig = Mix(panelSig, (size_t)m.hoverResize);
        panelSig = Mix(panelSig, (size_t)m.hoverDrag);
        panelSig = Mix(panelSig, (size_t)m.panelOp);
        panelSig = Mix(panelSig, (size_t)m.activeResize);
        now[kPanelElement] = {m.ShowPanel(), l.panel, panelSig};
        now[kToastElement] = {m.ShowToast(), l.toast, HashOf(m.toast)};

        D2D1_RECT_F dirty{(float)size_.width, (float)size_.height, 0, 0};
        auto add = [&](const Element& e) {
            if (!e.visible) return;
            dirty = {std::min(dirty.left, e.rect.left), std::min(dirty.top, e.rect.top), std::max(dirty.right, e.rect.right), std::max(dirty.bottom, e.rect.bottom)};
        };
        bool anyVisible = false;
        for (int i = 0; i < kElementCount; i++) {
            anyVisible |= now[i].visible;
            if (now[i] == drawn_[i]) continue;
            add(drawn_[i]);
            add(now[i]);
        }
        const LONG grow = (LONG)std::ceil(kFocusStroke * l.scale) + 2;
        RECT box{std::max(0L, (LONG)std::floor(dirty.left) - grow), std::max(0L, (LONG)std::floor(dirty.top) - grow),
                 std::min((LONG)size_.width, (LONG)std::ceil(dirty.right) + grow), std::min((LONG)size_.height, (LONG)std::ceil(dirty.bottom) + grow)};
        if (whole) box = {0, 0, (LONG)size_.width, (LONG)size_.height};
        const bool nothingToDraw = box.right <= box.left || box.bottom <= box.top;
        if (nothingToDraw && anyVisible == visible_) return false;
        std::copy(std::begin(now), std::end(now), std::begin(drawn_));
        visible_ = anyVisible;
        frame.size = size_;
        frame.visible = anyVisible;
        if (nothingToDraw) return true;

        target_->BeginDraw();
        target_->PushAxisAlignedClip(D2D1::RectF((float)box.left, (float)box.top, (float)box.right, (float)box.bottom), D2D1_ANTIALIAS_MODE_ALIASED);
        target_->Clear(D2D1::ColorF(0, 0, 0, 0));
        if (m.ShowPanel()) DrawPanel(m, l, maxScroll);
        if (m.ShowToolbar()) DrawToolbar(m, l);
        if (m.ShowFab()) DrawFab(m, l);
        if (m.mode == Mode::Selecting) DrawCaptureBar(m, l);
        if (m.mode == Mode::Choosing) DrawMenu(m, l);
        if (m.ShowToast()) {
            Fill(l.toast, kBackground, l.scale);
            Label(Utf8ToWide(m.toast.c_str()), l.toast, kText, l.scale);
        }
        target_->PopAxisAlignedClip();
        if (FAILED(target_->EndDraw())) return false;
        return CopyOut(box, frame);
    }

private:
    struct Piece {
        enum class Decoration { None, Code, Quote, Rule };
        ComPtr<IDWriteTextLayout> layout;
        float x = 0, y = 0, width = 0, height = 0;
        Decoration decoration = Decoration::None;
        std::wstring marker;
        D2D1_COLOR_F color = kText;
    };

    bool Resize(FrameSize size, float scale) {
        panelLayer_.Reset();
        target_.Reset();
        bitmap_.Reset();
        pieces_.clear();
        piecesKey_ = 0;
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f);
        const bool ok = SUCCEEDED(wic_->CreateBitmap(size.width, size.height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap_)) &&
                        SUCCEEDED(d2d_->CreateWicBitmapRenderTarget(bitmap_.Get(), properties, &target_)) &&
                        SUCCEEDED(target_->CreateLayer(nullptr, &panelLayer_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kText, &brush_)) && SUCCEEDED(target_->CreateSolidColorBrush(kAccent, &accent_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kCodeText, &code_)) && MakeFormat(kBodyFont * scale, false, body_) &&
                        MakeFormat(kLabelFont * scale, true, label_) && MakeFormat(kCompactFont * scale, true, compactLabel_);
        if (!ok) {
            LOGE("overlay: cannot create the %ux%u drawing surface", size.width, size.height);
            size_ = {};
            return false;
        }
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        size_ = size;
        scale_ = scale;
        bodyFontScale_ = 1.f;
        for (Element& e : drawn_) e = {};
        return true;
    }

    bool MakeFormat(float fontSize, bool singleCentredLine, ComPtr<IDWriteTextFormat>& format) {
        format.Reset();
        if (FAILED(dwrite_->CreateTextFormat(kFontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSize,
                                             kLocale, &format)))
            return false;
        if (!singleCentredLine) return true;
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteInlineObject> ellipsis;
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(format.Get(), &ellipsis))) format->SetTrimming(&trimming, ellipsis.Get());
        return true;
    }

    void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& color, float scale, float radiusScale = 1.f) {
        brush_->SetColor(color);
        target_->FillRoundedRectangle(D2D1::RoundedRect(r, kCorner * scale * radiusScale, kCorner * scale * radiusScale), brush_.Get());
    }

    void Label(const std::wstring& text, const D2D1_RECT_F& r, const D2D1_COLOR_F& color, float scale, bool compact = false) {
        brush_->SetColor(color);
        const float inset = (compact ? 5.f : kGap) * scale;
        const D2D1_RECT_F inner{r.left + inset, r.top, r.right - inset, r.bottom};
        target_->DrawText(text.c_str(), (UINT32)text.size(), (compact ? compactLabel_ : label_).Get(), inner, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void Button(const Model& m, const Layout& l, int id, const std::wstring& text, const D2D1_COLOR_F& color, const D2D1_COLOR_F& idle,
                const D2D1_COLOR_F& hoverColor = kHover, bool compact = false, bool activeRing = false) {
        const D2D1_RECT_F* r = l.Find(id);
        if (!r) return;
        const float rScale = compact ? 0.75f : 1.f;
        Fill(*r, id == m.hover ? hoverColor : idle, l.scale, rScale);
        if (activeRing) {
            brush_->SetColor(kAccent);
            target_->DrawRoundedRectangle(D2D1::RoundedRect(*r, kCorner * l.scale * rScale, kCorner * l.scale * rScale), brush_.Get(), 1.5f * l.scale);
        }
        Label(text, *r, color, l.scale, compact);
        if (!m.padFocus || m.focus != id) return;
        brush_->SetColor(kAccent);
        target_->DrawRoundedRectangle(D2D1::RoundedRect(*r, kCorner * l.scale * rScale, kCorner * l.scale * rScale), brush_.Get(), kFocusStroke * l.scale);
    }

    void DrawFab(const Model& m, const Layout& l) {
        const float s = l.scale;
        const float cx = (l.fab.left + l.fab.right) * 0.5f, cy = (l.fab.top + l.fab.bottom) * 0.5f;
        const float r = (l.fab.right - l.fab.left) * 0.5f;
        const bool hovered = m.hover == kFabButton || m.fabDragged;
        const bool focused = m.padFocus && m.focus == kFabButton;
        const float alpha = (!m.fabExpanded && !hovered && !focused && m.held == 0 && m.fabIdle) ? kFabIdleAlpha : 1.f;
        auto fade = [&](D2D1_COLOR_F c) {
            c.a *= alpha;
            return c;
        };

        brush_->SetColor(fade(hovered ? kHover : kBackground));
        target_->FillEllipse(D2D1::Ellipse({cx, cy}, r, r), brush_.Get());

        const bool accentRing = m.fabExpanded || hovered || focused || m.held > 0;
        brush_->SetColor(fade(accentRing ? kAccent : kPanelBorder));
        target_->DrawEllipse(D2D1::Ellipse({cx, cy}, r - 0.75f * s, r - 0.75f * s), brush_.Get(), (focused ? kFocusStroke : accentRing ? 1.8f : 1.4f) * s);

        if (m.fabExpanded) {
            const float arm = 6.5f * s;
            brush_->SetColor(fade(hovered ? kAccent : kText));
            target_->DrawLine({cx - arm, cy - arm}, {cx + arm, cy + arm}, brush_.Get(), 2.f * s);
            target_->DrawLine({cx - arm, cy + arm}, {cx + arm, cy - arm}, brush_.Get(), 2.f * s);
        } else if (m.held > 0) {
            Label(std::format(L"{}", m.held), l.fab, fade(kAccent), s, true);
        } else {
            const float dotR = (hovered ? 7.5f : 6.f) * s;
            brush_->SetColor(fade(kAccent));
            target_->FillEllipse(D2D1::Ellipse({cx, cy}, dotR, dotR), brush_.Get());
        }
    }

    void DrawToolbar(const Model& m, const Layout& l) {
        Button(m, l, kCaptureButton, L"截图", kText, kBackground, kHover, true);
        Button(m, l, kPanelButton, L"Agent", m.panel ? kAccent : kText, kBackground, kHover, true);
        Button(m, l, kNewChatButton, L"新对话", kText, kBackground, kHover, true);
        Button(m, l, kClearHeldButton, std::format(L"清空 {} 张", m.held), kAccent, kBackground, kHover, true);
    }

    void DrawCaptureBar(const Model& m, const Layout& l) {
        Button(m, l, kCaptureFull, L"全画面", kText, kBackground);
        Button(m, l, kCaptureConfirm, L"确认选区", kAccent, kBackground);
        Button(m, l, kCaptureCancel, kCancelLabel, kText, kBackground);
    }

    void DrawMenu(const Model& m, const Layout& l) {
        Fill(l.menu, kBackground, l.scale);
        const int last = m.MenuItems() - 1, hold = m.HoldItem();
        const std::wstring together = m.held > 0 ? std::format(L" ({})", m.held + 1) : std::wstring();
        for (int i = 0; i <= last; i++) {
            const std::wstring text = i == 0      ? std::wstring(kSaveOnlyLabel)
                                      : i == last ? std::wstring(kCancelLabel)
                                      : i == hold ? kHoldLabel + (m.held > 0 ? std::format(L" ({})", m.held) : std::wstring())
                                                  : Utf8ToWide(m.presets[i - 1].c_str()) + together;
            Button(m, l, kMenuBase + i, text, i == 0 || i == last ? kMuted : i == hold ? kAccent : kText, kRaised);
        }
    }

    void DrawDragGrip(const D2D1_RECT_F& r, bool highlight, float s) {
        brush_->SetColor(highlight ? kAccent : kMuted);
        const float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f;
        const float dx = 3.5f * s, dy = 5.5f * s, rad = 1.7f * s;
        for (int row = -1; row <= 1; row++)
            for (int col = -1; col <= 1; col += 2)
                target_->FillEllipse(D2D1::Ellipse({cx + col * dx, cy + row * dy}, rad, rad), brush_.Get());
    }

    void DrawOpacityControl(const Model& m, const Layout& l) {
        const float s = l.scale;
        const bool active = m.panelOp == PanelOp::Opacity || m.hover == kOpacitySlider;

        // Half-filled circle icon for opacity.
        const float icx = (l.opacityIcon.left + l.opacityIcon.right) * 0.5f;
        const float icy = (l.opacityIcon.top + l.opacityIcon.bottom) * 0.5f;
        const float ir = 7.f * s;
        brush_->SetColor(active ? kAccent : kMuted);
        target_->PushAxisAlignedClip({icx - ir - 1, icy - ir - 1, icx, icy + ir + 1}, D2D1_ANTIALIAS_MODE_ALIASED);
        target_->FillEllipse(D2D1::Ellipse({icx, icy}, ir, ir), brush_.Get());
        target_->PopAxisAlignedClip();
        target_->DrawEllipse(D2D1::Ellipse({icx, icy}, ir, ir), brush_.Get(), 1.5f * s);

        // Track background and filled accent segment.
        const float t = std::clamp((m.panelOpacity - kMinPanelOpacity) / (kMaxPanelOpacity - kMinPanelOpacity), 0.f, 1.f);
        const float trackW = std::max(1.f, l.opacityTrack.right - l.opacityTrack.left);
        const float thumbX = l.opacityTrack.left + trackW * t;
        const float thumbY = (l.opacityTrack.top + l.opacityTrack.bottom) * 0.5f;
        const float trackR = (l.opacityTrack.bottom - l.opacityTrack.top) * 0.5f;
        brush_->SetColor(kSliderTrack);
        target_->FillRoundedRectangle(D2D1::RoundedRect(l.opacityTrack, trackR, trackR), brush_.Get());
        if (thumbX > l.opacityTrack.left + 1.f) {
            const D2D1_RECT_F filled{l.opacityTrack.left, l.opacityTrack.top, thumbX, l.opacityTrack.bottom};
            brush_->SetColor(kAccent);
            target_->FillRoundedRectangle(D2D1::RoundedRect(filled, trackR, trackR), brush_.Get());
        }

        // Thumb circle.
        const float thumbR = (active ? 9.5f : 7.5f) * s;
        brush_->SetColor(kPanelBg);
        target_->FillEllipse(D2D1::Ellipse({thumbX, thumbY}, thumbR + 1.5f * s, thumbR + 1.5f * s), brush_.Get());
        brush_->SetColor(active ? kAccent : kText);
        target_->FillEllipse(D2D1::Ellipse({thumbX, thumbY}, thumbR, thumbR), brush_.Get());
    }

    void DrawResizeGrip(const D2D1_RECT_F& panel, bool highlight, float s) {
        brush_->SetColor(highlight ? kAccent : kMuted);
        const float pad = 5.f * s;
        for (int i = 0; i < 3; i++) {
            const float len = (5.f + (float)i * 4.5f) * s;
            target_->DrawLine({panel.right - pad - len, panel.bottom - pad}, {panel.right - pad, panel.bottom - pad - len}, brush_.Get(), 1.5f * s);
        }
    }

    void DrawPresetToggle(const Model& m, const Layout& l) {
        const float s = l.scale;
        const float gap = 8.f * s;
        brush_->SetColor(kPanelDivider);
        if (l.presetToggle.left - gap > l.presetDivider.left)
            target_->DrawLine({l.presetDivider.left, l.presetDivider.top}, {l.presetToggle.left - gap, l.presetDivider.top}, brush_.Get(), s);
        if (l.presetDivider.right > l.presetToggle.right + gap)
            target_->DrawLine({l.presetToggle.right + gap, l.presetDivider.top}, {l.presetDivider.right, l.presetDivider.top}, brush_.Get(), s);

        const bool hovered = m.hover == kTogglePresets;
        const bool focused = m.padFocus && m.focus == kTogglePresets;
        const float radius = (l.presetToggle.bottom - l.presetToggle.top) * 0.5f;
        brush_->SetColor(hovered ? kPanelHover : kPanelRaised);
        target_->FillRoundedRectangle(D2D1::RoundedRect(l.presetToggle, radius, radius), brush_.Get());
        if (focused) {
            brush_->SetColor(kAccent);
            target_->DrawRoundedRectangle(D2D1::RoundedRect(l.presetToggle, radius, radius), brush_.Get(), kFocusStroke * s);
        }

        const bool showHeld = !m.presetsOpen && m.held > 0;
        const float cx = (l.presetToggle.left + l.presetToggle.right) * 0.5f - (showHeld ? 13.f * s : 0.f);
        const float cy = (l.presetToggle.top + l.presetToggle.bottom) * 0.5f;
        const float hw = 6.f * s, hh = 3.2f * s;
        const float dir = m.presetsOpen ? 1.f : -1.f;
        brush_->SetColor(hovered || showHeld ? kAccent : kMuted);
        target_->DrawLine({cx - hw, cy - dir * hh}, {cx, cy + dir * hh}, brush_.Get(), 1.8f * s);
        target_->DrawLine({cx, cy + dir * hh}, {cx + hw, cy - dir * hh}, brush_.Get(), 1.8f * s);
        if (showHeld) {
            const D2D1_RECT_F badgeRect{cx + hw + 2.f * s, l.presetToggle.top, l.presetToggle.right - 6.f * s, l.presetToggle.bottom};
            Label(std::format(L"({})", m.held), badgeRect, kAccent, s, true);
        }
    }

    void Style(IDWriteTextLayout* layout, const std::vector<MdSpan>& spans) {
        for (const MdSpan& span : spans) {
            const DWRITE_TEXT_RANGE range{(UINT32)span.start, (UINT32)span.length};
            if (span.style & MdSpan::kBold) layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
            if (span.style & MdSpan::kItalic) layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
            if (span.style & MdSpan::kStrike) layout->SetStrikethrough(TRUE, range);
            if (span.style & MdSpan::kCode) {
                layout->SetFontFamilyName(kMonoFontName, range);
                layout->SetDrawingEffect(code_.Get(), range);
            }
            if (span.style & MdSpan::kLink) {
                layout->SetUnderline(TRUE, range);
                layout->SetDrawingEffect(accent_.Get(), range);
            }
        }
    }

    Piece* AddText(const std::wstring& text, float indent, float width, float& y, float gapAfter) {
        Piece piece;
        if (text.empty() || FAILED(dwrite_->CreateTextLayout(text.c_str(), (UINT32)text.size(), body_.Get(), std::max(1.f, width - indent), kUnboundedHeight, &piece.layout)))
            return nullptr;
        piece.x = indent;
        piece.y = y;
        piece.width = width - indent;
        pieces_.push_back(std::move(piece));
        pendingGap_ = gapAfter;
        pendingY_ = &y;
        return &pieces_.back();
    }

    void Close(Piece* piece, float extraHeight = 0) {
        if (!piece) return;
        DWRITE_TEXT_METRICS metrics{};
        piece->layout->GetMetrics(&metrics);
        piece->height = metrics.height + extraHeight;
        *pendingY_ += piece->height + pendingGap_;
    }

    void AddBlock(const MdBlock& block, float width, float s, float& y) {
        const DWRITE_TEXT_RANGE all{0, (UINT32)block.text.size()};
        const float gap = kBlockGap * s;
        switch (block.kind) {
        case MdBlock::Kind::Rule:
            pieces_.push_back({nullptr, 0, y, width, kRuleHeight * s, Piece::Decoration::Rule});
            y += kRuleHeight * s;
            return;
        case MdBlock::Kind::Heading: {
            y += gap;
            Piece* piece = AddText(block.text, 0, width, y, gap);
            if (!piece) return;
            piece->layout->SetFontSize(kBodyFont * s * kHeadingScale[std::clamp(block.level, 1, (int)std::size(kHeadingScale)) - 1], all);
            piece->layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, all);
            Style(piece->layout.Get(), block.spans);
            Close(piece);
            return;
        }
        case MdBlock::Kind::Code: {
            const float pad = kCodePad * s;
            y += pad;
            Piece* piece = AddText(block.text, pad, width - pad, y, gap + pad);
            if (!piece) return;
            piece->decoration = Piece::Decoration::Code;
            piece->color = kCodeText;
            piece->layout->SetFontFamilyName(kMonoFontName, all);
            piece->layout->SetFontSize(kSmallFont * s, all);
            Close(piece);
            return;
        }
        case MdBlock::Kind::Quote: {
            Piece* piece = AddText(block.text, kQuoteIndent * s, width, y, gap);
            if (!piece) return;
            piece->decoration = Piece::Decoration::Quote;
            piece->color = kMuted;
            Style(piece->layout.Get(), block.spans);
            Close(piece);
            return;
        }
        case MdBlock::Kind::ListItem: {
            Piece* piece = AddText(block.text, (float)(block.level + 1) * kListIndent * s, width, y, gap * 0.5f);
            if (!piece) return;
            piece->marker = block.marker;
            Style(piece->layout.Get(), block.spans);
            Close(piece);
            return;
        }
        case MdBlock::Kind::TableRow:
        case MdBlock::Kind::Paragraph: {
            Piece* piece = AddText(block.text, 0, width, y, block.kind == MdBlock::Kind::TableRow ? gap * 0.4f : gap);
            if (!piece) return;
            if (block.tableHeader) piece->layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, all);
            Style(piece->layout.Get(), block.spans);
            Close(piece);
            return;
        }
        }
    }

    float BuildPieces(const Model& m, float width, float s) {
        const size_t key = Mix(Mix(EntriesHash(m.entries), (size_t)std::lround(width)), (size_t)std::lround(s * 100));
        if (key == piecesKey_ && !pieces_.empty()) return piecesHeight_;
        pieces_.clear();
        float y = 0;
        for (const Entry& e : m.entries) {
            const std::wstring title = L"▸ " + Utf8ToWide(e.title.c_str());
            if (Piece* piece = AddText(title, 0, width, y, kBlockGap * s)) {
                piece->color = kAccent;
                piece->layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, {0, (UINT32)title.size()});
                Close(piece);
            }
            for (const MdBlock& block : ParseMarkdown(e.text)) AddBlock(block, width, s, y);
            const std::wstring status = Utf8ToWide(e.status.c_str());
            if (Piece* piece = AddText(status, 0, width, y, 0)) {
                piece->color = e.failed ? kBad : kMuted;
                piece->layout->SetFontSize(kSmallFont * s, {0, (UINT32)status.size()});
                Close(piece);
            }
            y += kEntryGap * s;
        }
        piecesKey_ = key;
        piecesHeight_ = y;
        return y;
    }

    void DrawPieces(const D2D1_RECT_F& body, float top, float s) {
        target_->PushAxisAlignedClip(body, D2D1_ANTIALIAS_MODE_ALIASED);
        for (const Piece& piece : pieces_) {
            const float x = body.left + piece.x, y = top + piece.y;
            if (y + piece.height < body.top || y > body.bottom) continue;
            if (piece.decoration == Piece::Decoration::Rule) {
                brush_->SetColor(kMuted);
                target_->DrawLine({body.left, y + piece.height / 2}, {body.right, y + piece.height / 2}, brush_.Get(), s);
                continue;
            }
            if (piece.decoration == Piece::Decoration::Code) {
                const float pad = kCodePad * s;
                Fill({body.left, y - pad, body.right, y + piece.height + pad}, kPanelRaised, s);
            }
            if (piece.decoration == Piece::Decoration::Quote) {
                brush_->SetColor(kAccent);
                target_->FillRectangle({body.left, y, body.left + kQuoteBar * s, y + piece.height}, brush_.Get());
            }
            brush_->SetColor(piece.color);
            if (!piece.marker.empty())
                target_->DrawText(piece.marker.c_str(), (UINT32)piece.marker.size(), body_.Get(), {x - kListIndent * s, y, x, y + piece.height}, brush_.Get());
            target_->DrawTextLayout({x, y}, piece.layout.Get(), brush_.Get());
        }
        target_->PopAxisAlignedClip();
    }

    void DrawPanel(const Model& m, const Layout& l, float& maxScroll) {
        const float s = l.scale;
        const float grow = kFocusStroke * s + 2.f;
        const D2D1_RECT_F layerBounds{l.panel.left - grow, l.panel.top - grow, l.panel.right + grow, l.panel.bottom + grow};
        const bool useLayer = panelLayer_ && m.panelOpacity < 0.999f;
        if (useLayer) {
            target_->PushLayer(
                D2D1::LayerParameters(layerBounds, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), m.panelOpacity),
                panelLayer_.Get());
        }

        Fill(l.panel, kPanelBg, s);
        const bool borderHot = m.panelOp == PanelOp::Move || m.panelOp == PanelOp::Resize || m.hoverResize != kResizeNone;
        brush_->SetColor(borderHot ? kAccent : kPanelBorder);
        target_->DrawRoundedRectangle(D2D1::RoundedRect(l.panel, kCorner * s, kCorner * s), brush_.Get(), (borderHot ? 2.f : 1.5f) * s);

        // Header: drag grip, agent title, font size, opacity slider, reset, close, divider.
        DrawDragGrip(l.panelGrip, m.panelOp == PanelOp::Move || m.hoverDrag, s);
        const std::wstring title = Utf8ToWide(m.ActiveAgentName().c_str());
        ComPtr<IDWriteTextLayout> heading;
        const float titleW = std::max(1.f, l.panelTitle.right - l.panelTitle.left);
        const float titleH = std::max(1.f, l.panelTitle.bottom - l.panelTitle.top);
        if (SUCCEEDED(dwrite_->CreateTextLayout(title.c_str(), (UINT32)title.size(), label_.Get(), titleW, titleH, &heading))) {
            heading->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            heading->SetFontSize(kBodyFont * s, {0, (UINT32)title.size()});
            heading->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, {0, (UINT32)title.size()});
            heading->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            heading->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            brush_->SetColor(kAccent);
            target_->DrawTextLayout({l.panelTitle.left, l.panelTitle.top}, heading.Get(), brush_.Get());
        }
        const bool canSmaller = m.fontScale > kMinFontScale + 0.01f;
        const bool canLarger = m.fontScale < kMaxFontScale - 0.01f;
        Button(m, l, kFontDown, L"A−", canSmaller ? kText : kMuted, kPanelRaised, kPanelHover, true);
        Button(m, l, kFontUp, L"A+", canLarger ? kText : kMuted, kPanelRaised, kPanelHover, true);
        DrawOpacityControl(m, l);
        if (m.panelCustom) Button(m, l, kPanelReset, L"↺", kMuted, kPanelRaised, kPanelHover, true);
        Button(m, l, kPanelClose, L"✕", kText, kPanelRaised, kPanelHover, true);

        brush_->SetColor(kPanelDivider);
        target_->DrawLine({l.panel.left + kHeaderPad * s, l.panelHeader.bottom}, {l.panel.right - kHeaderPad * s, l.panelHeader.bottom}, brush_.Get(), s);

        if (!m.presets.empty()) {
            DrawPresetToggle(m, l);
            if (m.presetsOpen) {
                const std::wstring heldBadge = m.held > 0 ? std::format(L" ({})", m.held) : std::wstring();
                for (int i = 0; i < (int)m.presets.size(); i++)
                    Button(m, l, kPresetBase + i, Utf8ToWide(m.presets[i].c_str()) + heldBadge, kText, kPanelRaised, kPanelHover);
            }
        }

        maxScroll = 0;
        const float bodyHeight = l.panelBody.bottom - l.panelBody.top;
        const float bodyWidth = l.panelBody.right - l.panelBody.left;
        if (!m.entries.empty() && bodyHeight > 0 && bodyWidth > 0) {
            if (std::abs(m.fontScale - bodyFontScale_) > 1e-4f) {
                if (MakeFormat(kBodyFont * s * m.fontScale, false, body_)) bodyFontScale_ = m.fontScale;
            }
            const float fs = s * bodyFontScale_;
            const float total = BuildPieces(m, bodyWidth, fs);
            maxScroll = std::max(0.f, total - bodyHeight);
            const float scroll = std::clamp(m.scroll, 0.f, maxScroll);
            DrawPieces(l.panelBody, total <= bodyHeight ? l.panelBody.top : l.panelBody.bottom - total + scroll, fs);
        }

        const unsigned br = kResizeRight | kResizeBottom;
        const bool gripHot = (m.panelOp == PanelOp::Resize && (m.activeResize & br) == br) || (m.hoverResize & br) == br;
        DrawResizeGrip(l.panel, gripHot, s);

        if (useLayer) target_->PopLayer();
    }

    bool CopyOut(const RECT& box, OverlayFrame& frame) {
        const WICRect area{box.left, box.top, box.right - box.left, box.bottom - box.top};
        ComPtr<IWICBitmapLock> lock;
        UINT stride = 0, bytes = 0;
        BYTE* data = nullptr;
        if (FAILED(bitmap_->Lock(&area, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bytes, &data))) return false;
        const size_t rowBytes = (size_t)area.Width * 4;
        frame.dirty = box;
        frame.pixels.resize(rowBytes * area.Height);
        for (int y = 0; y < area.Height; y++) memcpy(frame.pixels.data() + y * rowBytes, data + (size_t)y * stride, rowBytes);
        return true;
    }

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<IWICBitmap> bitmap_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1Layer> panelLayer_;
    ComPtr<ID2D1SolidColorBrush> brush_, accent_, code_;
    ComPtr<IDWriteTextFormat> body_, label_, compactLabel_;
    FrameSize size_;
    float scale_ = 0;
    float bodyFontScale_ = 1.f;
    Element drawn_[kElementCount];
    bool visible_ = false;
    std::vector<Piece> pieces_;
    size_t piecesKey_ = 0;
    float piecesHeight_ = 0;
    float pendingGap_ = 0;
    float* pendingY_ = nullptr;
};

}

struct OverlayUi::Impl {
    mutable std::mutex m;
    std::condition_variable wake;
    Model model;
    uint64_t revision = 1, drawn = 0;
    bool stop = false;
    float maxScroll = 0;
    int64_t now = 0, lastInput = 0, lastMouse = 0, toastUntil = 0;
    bool inputSeen = false, mouseSeen = false;
    bool dragging = false;
    POINT dragStart{};
    bool scrolling = false;
    int scrollStartY = 0;
    float scrollStart = 0;
    POINT opStartMouse{};
    D2D1_RECT_F opStartPanel{};
    D2D1_POINT_2F opStartFab{};
    float padBox[4] = {};
    std::deque<UiAction> actions;
    std::deque<OverlayFrame> frames;
    Gamepad pad;
    std::thread thread;

    void Changed() {
        revision++;
        wake.notify_one();
    }

    bool Recent(int64_t since) const { return now - since < Qpc::FromMs(kControlsShownMs); }

    int DefaultFocus() const {
        if (model.mode == Mode::Selecting) return model.hasSelection ? kCaptureConfirm : kCaptureFull;
        if (model.mode == Mode::Choosing) return kMenuBase + (model.presets.empty() ? 0 : 1);
        if (model.panel && !model.presets.empty()) return model.presetsOpen ? kPresetBase : kTogglePresets;
        return model.fabExpanded ? kCaptureButton : kFabButton;
    }

    void Refresh() {
        const bool idle = !model.fabExpanded && (!inputSeen || !Recent(lastInput));
        const bool toastOver = !model.toast.empty() && now >= toastUntil;
        bool changed = idle != model.fabIdle || toastOver;
        model.fabIdle = idle;
        if (toastOver) model.toast.clear();
        if (model.padFocus && !LayOut(model).Find(model.focus)) {
            model.focus = DefaultFocus();
            changed = true;
        }
        if (changed) Changed();
    }

    void Touch(bool fromPad) {
        inputSeen = true;
        lastInput = now;
        if (!fromPad) {
            mouseSeen = true;
            lastMouse = now;
        }
        if (model.padFocus == fromPad) return;
        model.padFocus = fromPad;
        Changed();
    }

    void SetScroll(float scroll) {
        scroll = std::clamp(scroll, 0.f, maxScroll);
        if (scroll == model.scroll) return;
        model.scroll = scroll;
        Changed();
    }

    void SetOpacity(float opacity) {
        opacity = std::clamp(opacity, kMinPanelOpacity, kMaxPanelOpacity);
        if (std::abs(opacity - model.panelOpacity) < 1e-4f) return;
        model.panelOpacity = opacity;
        Changed();
    }

    void SetFontScale(float scale) {
        scale = std::clamp(std::round(scale / kFontScaleStep) * kFontScaleStep, kMinFontScale, kMaxFontScale);
        if (std::abs(scale - model.fontScale) < 1e-4f) return;
        model.fontScale = scale;
        Changed();
    }

    void SetPresetsOpen(bool open) {
        if (model.presetsOpen == open) return;
        model.presetsOpen = open;
        if (model.padFocus && !LayOut(model).Find(model.focus)) model.focus = DefaultFocus();
        Changed();
    }

    void SetOpacityFromX(const Layout& l, int x) {
        const float span = std::max(1.f, l.opacityTrack.right - l.opacityTrack.left);
        const float t = std::clamp(((float)x - l.opacityTrack.left) / span, 0.f, 1.f);
        SetOpacity(kMinPanelOpacity + t * (kMaxPanelOpacity - kMinPanelOpacity));
    }

    void CancelPanelOp() {
        if (model.panelOp == PanelOp::None && model.activeResize == kResizeNone && !model.fabDragged) return;
        model.panelOp = PanelOp::None;
        model.activeResize = kResizeNone;
        model.fabDragged = false;
        Changed();
    }

    void SetFabExpanded(bool expanded) {
        if (model.fabExpanded == expanded) return;
        model.fabExpanded = expanded;
        if (model.padFocus) model.focus = expanded ? kCaptureButton : DefaultFocus();
        Changed();
    }

    void BeginCapture(bool withPad) {
        if (model.mode != Mode::Idle) return;
        CancelPanelOp();
        model.fabExpanded = false;
        model.mode = Mode::Selecting;
        model.hasSelection = withPad;
        model.selection = {};
        if (withPad) {
            const float w = (float)model.window.width, h = (float)model.window.height;
            const float inset = (1 - kPadSelectionFraction) / 2;
            model.selection = {(LONG)(w * inset), (LONG)(h * inset), (LONG)(w * (1 - inset)), (LONG)(h * (1 - inset))};
        }
        dragging = scrolling = false;
        model.focus = DefaultFocus();
        actions.push_back({UiAction::Kind::BeginCapture});
        Changed();
    }

    void EndCapture(bool notify) {
        if (model.mode == Mode::Idle) return;
        model.mode = Mode::Idle;
        model.hasSelection = false;
        dragging = false;
        model.focus = DefaultFocus();
        if (notify) actions.push_back({UiAction::Kind::CancelCapture});
        Changed();
    }

    bool SelectionUsable() const {
        return model.hasSelection && model.selection.right - model.selection.left >= kMinSelectionPixels &&
               model.selection.bottom - model.selection.top >= kMinSelectionPixels;
    }

    void Choose() {
        if (!SelectionUsable()) return;
        model.mode = Mode::Choosing;
        dragging = false;
        model.focus = DefaultFocus();
        Changed();
    }

    void TogglePanel() {
        if (model.presets.empty()) return;
        model.panel = !model.panel;
        scrolling = false;
        CancelPanelOp();
        model.focus = DefaultFocus();
        Changed();
    }

    void Activate(int id) {
        const int presets = (int)model.presets.size();
        if (id == kFabButton) {
            SetFabExpanded(!model.fabExpanded);
        } else if (id == kCaptureButton) {
            BeginCapture(model.padFocus);
        } else if (id == kPanelButton) {
            TogglePanel();
        } else if (id == kNewChatButton) {
            actions.push_back({UiAction::Kind::NewChat});
        } else if (id == kClearHeldButton) {
            actions.push_back({UiAction::Kind::ClearHeld});
        } else if (id == kCaptureFull) {
            model.selection = {0, 0, (LONG)model.window.width, (LONG)model.window.height};
            model.hasSelection = true;
            Choose();
        } else if (id == kCaptureConfirm) {
            Choose();
        } else if (id == kCaptureCancel) {
            EndCapture(true);
        } else if (id == kPanelClose) {
            TogglePanel();
        } else if (id == kPanelReset) {
            model.panelCustom = false;
            model.panelRect = {};
            Changed();
        } else if (id == kFontDown) {
            SetFontScale(model.fontScale - kFontScaleStep);
        } else if (id == kFontUp) {
            SetFontScale(model.fontScale + kFontScaleStep);
        } else if (id == kTogglePresets) {
            SetPresetsOpen(!model.presetsOpen);
        } else if (id == kOpacitySlider) {
            // Gamepad accept on opacity slider steps opacity cyclically.
            const float next = model.panelOpacity <= kMinPanelOpacity + 0.05f ? kMaxPanelOpacity : model.panelOpacity - 0.15f;
            SetOpacity(next);
        } else if (id >= kPresetBase && id < kPresetBase + presets) {
            actions.push_back({UiAction::Kind::QuickAsk, {}, id - kPresetBase});
        } else if (id >= kMenuBase && id < kMenuBase + model.MenuItems() && model.mode == Mode::Choosing) {
            const int item = id - kMenuBase;
            if (item == model.HoldItem()) actions.push_back({UiAction::Kind::Capture, model.selection, UiAction::kHold});
            else if (item <= presets) actions.push_back({UiAction::Kind::Capture, model.selection, item - 1});
            EndCapture(item == model.MenuItems() - 1);
        }
    }

    void MoveFocus(float dx, float dy) {
        const Layout l = LayOut(model);
        const D2D1_RECT_F* from = l.Find(model.focus);
        if (!from) {
            model.focus = DefaultFocus();
            Changed();
            return;
        }
        const float fx = (from->left + from->right) / 2, fy = (from->top + from->bottom) / 2;
        int best = kNoItem;
        float bestScore = 0;
        for (const Hot& h : l.hots) {
            if (h.id == model.focus) continue;
            const float ox = (h.rect.left + h.rect.right) / 2 - fx, oy = (h.rect.top + h.rect.bottom) / 2 - fy;
            const float along = ox * dx + oy * dy, across = std::abs(ox * dy - oy * dx);
            if (along <= 1) continue;
            const float score = along + kOffAxisPenalty * across;
            if (best == kNoItem || score < bestScore) {
                best = h.id;
                bestScore = score;
            }
        }
        if (best == kNoItem) return;
        model.focus = best;
        Changed();
    }

    void AdjustSelection(const PadEvent& e, float scale) {
        const RECT& r = model.selection;
        const bool inSync = std::lround(padBox[0]) == r.left && std::lround(padBox[1]) == r.top && std::lround(padBox[2]) == r.right && std::lround(padBox[3]) == r.bottom;
        if (!inSync || !model.hasSelection) {
            if (!model.hasSelection) {
                const float w = (float)model.window.width, h = (float)model.window.height;
                const float inset = (1 - kPadSelectionFraction) / 2;
                model.selection = {(LONG)(w * inset), (LONG)(h * inset), (LONG)(w * (1 - inset)), (LONG)(h * (1 - inset))};
                model.hasSelection = true;
                Changed();
            }
            padBox[0] = (float)model.selection.left;
            padBox[1] = (float)model.selection.top;
            padBox[2] = (float)model.selection.right;
            padBox[3] = (float)model.selection.bottom;
        }
        const float step = kStickSelectSpeed * scale * e.seconds, minSize = kMinPadSelection * scale;
        const float w = (float)model.window.width, h = (float)model.window.height;
        float width = std::clamp(padBox[2] - padBox[0] + e.rightX * step, minSize, w);
        float height = std::clamp(padBox[3] - padBox[1] - e.rightY * step, minSize, h);
        const float cx = (padBox[0] + padBox[2]) / 2, cy = (padBox[1] + padBox[3]) / 2;
        const float left = std::clamp(cx - width / 2 + e.leftX * step, 0.f, w - width);
        const float top = std::clamp(cy - height / 2 + e.leftY * step, 0.f, h - height);
        padBox[0] = left;
        padBox[1] = top;
        padBox[2] = left + width;
        padBox[3] = top + height;
        model.selection = {std::lround(padBox[0]), std::lround(padBox[1]), std::lround(padBox[2]), std::lround(padBox[3])};
    }

    void OnPad(const PadEvent& e) {
        Touch(true);
        if (!LayOut(model).Find(model.focus)) {
            model.focus = DefaultFocus();
            Changed();
        }
        const bool boxUnderSticks = model.mode == Mode::Selecting;
        switch (e.kind) {
        case PadEvent::Kind::Up: if (!(boxUnderSticks && e.fromStick)) MoveFocus(0, -1); break;
        case PadEvent::Kind::Down: if (!(boxUnderSticks && e.fromStick)) MoveFocus(0, 1); break;
        case PadEvent::Kind::Left: if (!(boxUnderSticks && e.fromStick)) MoveFocus(-1, 0); break;
        case PadEvent::Kind::Right: if (!(boxUnderSticks && e.fromStick)) MoveFocus(1, 0); break;
        case PadEvent::Kind::Accept: Activate(model.focus); break;
        case PadEvent::Kind::Back:
            if (model.mode != Mode::Idle) {
                EndCapture(true);
            } else if (model.panel) {
                TogglePanel();
            } else if (model.fabExpanded) {
                SetFabExpanded(false);
            } else {
                inputSeen = false;
                model.padFocus = false;
                Changed();
            }
            break;
        case PadEvent::Kind::Capture: BeginCapture(true); break;
        case PadEvent::Kind::Panel: TogglePanel(); break;
        case PadEvent::Kind::Hide:
            if (model.mode != Mode::Idle) EndCapture(true);
            else SetFabExpanded(!model.fabExpanded);
            break;
        case PadEvent::Kind::Sticks: {
            const float scale = LayOut(model).scale;
            if (boxUnderSticks) AdjustSelection(e, scale);
            else if (model.ShowPanel()) SetScroll(model.scroll - e.rightY * kStickScrollSpeed * scale * e.seconds);
            break;
        }
        }
    }

    void Select(int x, int y) {
        const LONG w = (LONG)model.window.width, h = (LONG)model.window.height;
        const LONG cx = std::clamp((LONG)x, 0L, w), cy = std::clamp((LONG)y, 0L, h);
        model.selection = {std::min(dragStart.x, cx), std::min(dragStart.y, cy), std::max(dragStart.x, cx), std::max(dragStart.y, cy)};
    }

    void DragFabTo(const Layout& l, int x, int y) {
        const float dx = (float)(x - opStartMouse.x), dy = (float)(y - opStartMouse.y);
        const float thresh = kFabDragThreshold * l.scale;
        if (!model.fabDragged && dx * dx + dy * dy <= thresh * thresh) return;
        model.fabDragged = true;
        model.fabCustom = true;
        const float w = (float)model.window.width, h = (float)model.window.height;
        const float edge = kMargin * l.scale + kFabSize * l.scale * 0.5f;
        const float cx = std::clamp(opStartFab.x + dx, std::min(edge, w * 0.5f), std::max(edge, w - edge));
        const float cy = std::clamp(opStartFab.y + dy, std::min(edge, h * 0.5f), std::max(edge, h - edge));
        if (cx == model.fabPos.x && cy == model.fabPos.y) return;
        model.fabPos = {cx, cy};
        Changed();
    }

    void MovePanelTo(int x, int y) {
        const float w = (float)model.window.width, h = (float)model.window.height;
        const float pw = opStartPanel.right - opStartPanel.left, ph = opStartPanel.bottom - opStartPanel.top;
        const float dx = (float)(x - opStartMouse.x), dy = (float)(y - opStartMouse.y);
        const float left = std::clamp(opStartPanel.left + dx, 0.f, std::max(0.f, w - pw));
        const float top = std::clamp(opStartPanel.top + dy, 0.f, std::max(0.f, h - ph));
        const D2D1_RECT_F next{left, top, left + pw, top + ph};
        if (next.left == model.panelRect.left && next.top == model.panelRect.top && next.right == model.panelRect.right &&
            next.bottom == model.panelRect.bottom)
            return;
        model.panelRect = next;
        Changed();
    }

    void ResizePanelTo(const Layout& l, int x, int y) {
        const float w = (float)model.window.width, h = (float)model.window.height;
        const float dx = (float)(x - opStartMouse.x), dy = (float)(y - opStartMouse.y);
        D2D1_RECT_F r = opStartPanel;
        if (model.activeResize & kResizeLeft) r.left = std::clamp(opStartPanel.left + dx, 0.f, opStartPanel.right - l.panelMinW);
        if (model.activeResize & kResizeRight) r.right = std::clamp(opStartPanel.right + dx, opStartPanel.left + l.panelMinW, w);
        if (model.activeResize & kResizeTop) r.top = std::clamp(opStartPanel.top + dy, 0.f, opStartPanel.bottom - l.panelMinH);
        if (model.activeResize & kResizeBottom) r.bottom = std::clamp(opStartPanel.bottom + dy, opStartPanel.top + l.panelMinH, h);
        if (r.left == model.panelRect.left && r.top == model.panelRect.top && r.right == model.panelRect.right && r.bottom == model.panelRect.bottom) return;
        model.panelRect = r;
        Changed();
    }

    void Paint() {
        Painter painter;
        if (!painter.Init()) {
            LOGE("overlay: Direct2D / DirectWrite unavailable; no on-screen controls");
            return;
        }
        for (;;) {
            Model snapshot;
            uint64_t snapshotRevision = 0;
            {
                std::unique_lock<std::mutex> lk(m);
                wake.wait(lk, [&] { return stop || revision != drawn; });
                if (stop) return;
                snapshot = model;
                snapshotRevision = revision;
            }
            OverlayFrame frame;
            float scrollLimit = 0;
            const bool produced = painter.Draw(snapshot, frame, scrollLimit);
            std::lock_guard<std::mutex> lk(m);
            drawn = snapshotRevision;
            if (!produced) continue;
            if (snapshot.ShowPanel()) maxScroll = scrollLimit;
            frames.push_back(std::move(frame));
        }
    }

    void Run() {
        SetThreadDescription(GetCurrentThread(), L"CameraVFX overlay");
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Paint();
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

OverlayUi::OverlayUi() : p_(std::make_unique<Impl>()) {}

OverlayUi::~OverlayUi() { Stop(); }

void OverlayUi::Start(std::vector<std::string> presetLabels) {
    p_->model.presets = std::move(presetLabels);
    p_->thread = std::thread([this] { p_->Run(); });
    p_->pad.Start();
}

void OverlayUi::Stop() {
    p_->pad.Stop();
    if (!p_->thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(p_->m);
        p_->stop = true;
    }
    p_->wake.notify_all();
    p_->thread.join();
}

void OverlayUi::SetWindow(FrameSize size) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (size.width == p_->model.window.width && size.height == p_->model.window.height) return;
    p_->model.window = size;
    p_->Changed();
}

void OverlayUi::SetAgentName(std::string name) {
    if (name.empty()) return;
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.agentName == name) return;
    p_->model.agentName = std::move(name);
    p_->Changed();
}

void OverlayUi::SetPanelOpacity(float opacity) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->SetOpacity(opacity);
}

float OverlayUi::PanelOpacity() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.panelOpacity;
}

void OverlayUi::SetFontScale(float scale) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->SetFontScale(scale);
}

float OverlayUi::FontScale() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.fontScale;
}

void OverlayUi::SetPresetsOpen(bool open) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->SetPresetsOpen(open);
}

bool OverlayUi::PresetsOpen() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.presetsOpen;
}

bool OverlayUi::PanelOpen() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.panel;
}

bool OverlayUi::FabExpanded() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.fabExpanded;
}

POINT OverlayUi::FabCenter() const {
    std::lock_guard<std::mutex> lk(p_->m);
    const D2D1_RECT_F r = LayOut(p_->model).fab;
    return {std::lround((r.left + r.right) * 0.5f), std::lround((r.top + r.bottom) * 0.5f)};
}

RECT OverlayUi::PanelRect() const {
    std::lock_guard<std::mutex> lk(p_->m);
    const D2D1_RECT_F r = LayOut(p_->model).panel;
    return {std::lround(r.left), std::lround(r.top), std::lround(r.right), std::lround(r.bottom)};
}

void OverlayUi::Tick(int64_t now) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->now = now;
    for (PadEvent e; p_->pad.Pop(e);) p_->OnPad(e);
    p_->Refresh();
}

bool OverlayUi::OnKey(int vk) {
    std::lock_guard<std::mutex> lk(p_->m);
    Impl& s = *p_;
    const Mode mode = s.model.mode;
    if (vk == 'C') {
        s.BeginCapture(false);
    } else if (vk == VK_TAB) {
        s.TogglePanel();
    } else if (vk == 'H') {
        if (mode != Mode::Idle) s.EndCapture(true);
        else s.SetFabExpanded(!s.model.fabExpanded);
    } else if (vk == VK_ESCAPE) {
        if (mode != Mode::Idle) s.EndCapture(true);
        else if (s.model.panel) s.TogglePanel();
        else if (s.model.fabExpanded) s.SetFabExpanded(false);
        else return false;
    } else if (vk == VK_RETURN && mode == Mode::Selecting) {
        s.Activate(kCaptureFull);
    } else if (vk >= '0' && vk <= '9' && mode == Mode::Choosing) {
        if ((size_t)(vk - '0') <= s.model.presets.size()) s.Activate(kMenuBase + (vk - '0'));
    } else if (vk == 'A' && mode == Mode::Choosing && s.model.HoldItem() != kNoItem) {
        s.Activate(kMenuBase + s.model.HoldItem());
    } else {
        return false;
    }
    s.Refresh();
    return true;
}

void OverlayUi::OnMouse(const UiMouse& e, int64_t now) {
    std::lock_guard<std::mutex> lk(p_->m);
    Impl& s = *p_;
    s.now = now;
    s.Touch(false);
    s.Refresh();
    const Layout l = LayOut(s.model);
    switch (e.kind) {
    case UiMouse::Kind::Move:
        if (s.model.panelOp == PanelOp::FabPress) s.DragFabTo(l, e.x, e.y);
        else if (s.model.panelOp == PanelOp::Move) s.MovePanelTo(e.x, e.y);
        else if (s.model.panelOp == PanelOp::Resize) s.ResizePanelTo(l, e.x, e.y);
        else if (s.model.panelOp == PanelOp::Opacity) s.SetOpacityFromX(l, e.x);
        else if (s.dragging) s.Select(e.x, e.y);
        else if (s.scrolling) s.SetScroll(s.scrollStart + (float)(e.y - s.scrollStartY));
        break;
    case UiMouse::Kind::Down: {
        if (e.right) {
            s.CancelPanelOp();
            s.EndCapture(true);
            break;
        }
        const int hit = l.Hit(e.x, e.y);
        if (hit == kFabButton) {
            s.model.panelOp = PanelOp::FabPress;
            s.model.fabDragged = false;
            s.opStartMouse = {e.x, e.y};
            s.opStartFab = {(l.fab.left + l.fab.right) * 0.5f, (l.fab.top + l.fab.bottom) * 0.5f};
        } else if (hit == kOpacitySlider) {
            s.model.panelOp = PanelOp::Opacity;
            s.SetOpacityFromX(l, e.x);
            s.Changed();
        } else if (hit != kNoItem) {
            s.Activate(hit);
        } else if (s.model.mode != Mode::Idle) {
            s.model.mode = Mode::Selecting;
            s.model.hasSelection = false;
            s.dragging = true;
            s.dragStart = {std::clamp((LONG)e.x, 0L, (LONG)s.model.window.width), std::clamp((LONG)e.y, 0L, (LONG)s.model.window.height)};
            s.Select(e.x, e.y);
            s.Changed();
        } else if (s.model.ShowPanel()) {
            const unsigned edges = HitResizeEdges(l.panel, l.scale, e.x, e.y);
            if (edges != kResizeNone) {
                s.model.panelOp = PanelOp::Resize;
                s.model.activeResize = edges;
                s.opStartMouse = {e.x, e.y};
                s.opStartPanel = l.panel;
                s.model.panelCustom = true;
                s.model.panelRect = l.panel;
                s.Changed();
            } else if (Contains(l.panelHeader, e.x, e.y) && !Contains(l.opacityArea, e.x, e.y) && !Contains(l.fontArea, e.x, e.y)) {
                s.model.panelOp = PanelOp::Move;
                s.opStartMouse = {e.x, e.y};
                s.opStartPanel = l.panel;
                s.model.panelCustom = true;
                s.model.panelRect = l.panel;
                s.Changed();
            } else if (Contains(l.panelBody, e.x, e.y)) {
                s.scrolling = true;
                s.scrollStartY = e.y;
                s.scrollStart = s.model.scroll;
            }
        }
        break;
    }
    case UiMouse::Kind::Up: {
        s.scrolling = false;
        const bool fabClick = s.model.panelOp == PanelOp::FabPress && !s.model.fabDragged;
        s.CancelPanelOp();
        if (fabClick) s.SetFabExpanded(!s.model.fabExpanded);
        if (!s.dragging) break;
        s.dragging = false;
        s.Select(e.x, e.y);
        s.model.hasSelection = true;
        if (s.SelectionUsable()) {
            s.Choose();
        } else {
            s.model.hasSelection = false;
            s.Changed();
        }
        break;
    }
    case UiMouse::Kind::Wheel:
        if (s.model.ShowPanel()) {
            if (Contains(l.opacityArea, e.x, e.y))
                s.SetOpacity(s.model.panelOpacity + kOpacityWheelStep * (float)e.wheel / (float)WHEEL_DELTA);
            else if (Contains(l.fontArea, e.x, e.y))
                s.SetFontScale(s.model.fontScale + kFontScaleStep * (float)e.wheel / (float)WHEEL_DELTA);
            else s.SetScroll(s.model.scroll + kWheelStep * l.scale * (float)e.wheel / (float)WHEEL_DELTA);
        }
        break;
    }

    const Layout after = LayOut(s.model);
    const bool busy = s.dragging || s.scrolling || s.model.panelOp != PanelOp::None;
    const int hover = busy ? kNoItem : after.Hit(e.x, e.y);
    const unsigned hoverResize = !busy && hover == kNoItem && s.model.ShowPanel() ? HitResizeEdges(after.panel, after.scale, e.x, e.y) : kResizeNone;
    const bool hoverDrag = !busy && hover == kNoItem && hoverResize == kResizeNone && s.model.ShowPanel() &&
                           Contains(after.panelHeader, e.x, e.y) && !Contains(after.opacityArea, e.x, e.y) && !Contains(after.fontArea, e.x, e.y);
    if (hover != s.model.hover || hoverResize != s.model.hoverResize || hoverDrag != s.model.hoverDrag) {
        s.model.hover = hover;
        s.model.hoverResize = hoverResize;
        s.model.hoverDrag = hoverDrag;
        s.Changed();
    }
    s.Refresh();
}

void OverlayUi::OnPad(const PadEvent& e, int64_t now) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->now = now;
    p_->OnPad(e);
    p_->Refresh();
}

bool OverlayUi::PopAction(UiAction& action) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->actions.empty()) return false;
    action = p_->actions.front();
    p_->actions.pop_front();
    return true;
}

void OverlayUi::CancelCapture() {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->EndCapture(false);
    p_->Refresh();
}

void OverlayUi::SetHeld(int count) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.held == count) return;
    p_->model.held = count;
    p_->Changed();
    p_->Refresh();
}

void OverlayUi::BeginAnswer(std::string title) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->model.entries.push_back({std::move(title), {}, {}, false});
    p_->model.panel = true;
    p_->model.focus = p_->DefaultFocus();
    p_->model.scroll = 0;
    p_->Changed();
    p_->Refresh();
}

void OverlayUi::SetActivity(std::string text) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.entries.empty()) return;
    p_->model.entries.back().status = std::move(text);
    p_->Changed();
}

void OverlayUi::AppendAnswer(std::string text) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.entries.empty()) return;
    std::string& answer = p_->model.entries.back().text;
    answer += (answer.empty() ? "" : "\n\n") + text;
    p_->Changed();
}

void OverlayUi::AppendAnswerDelta(std::string text) {
    if (text.empty()) return;
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.entries.empty()) return;
    p_->model.entries.back().text += text;
    p_->Changed();
}

void OverlayUi::FinishAnswer(std::string status, bool failed) {
    std::lock_guard<std::mutex> lk(p_->m);
    if (p_->model.entries.empty()) return;
    Entry& entry = p_->model.entries.back();
    entry.status = std::move(status);
    entry.failed = failed;
    p_->Changed();
}

void OverlayUi::ClearAnswers() {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->model.entries.clear();
    p_->model.scroll = 0;
    p_->Changed();
}

void OverlayUi::Toast(std::string text, int64_t now) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->model.toast = std::move(text);
    p_->toastUntil = now + Qpc::FromMs(kToastMs);
    p_->Changed();
}

std::optional<RECT> OverlayUi::Spotlight() const {
    std::lock_guard<std::mutex> lk(p_->m);
    const Impl& s = *p_;
    if (s.model.mode == Mode::Idle) return std::nullopt;
    if (!s.model.hasSelection && !s.dragging) return RECT{kOffscreen, kOffscreen, kOffscreen, kOffscreen};
    return s.model.selection;
}

bool OverlayUi::WantsCursor() const {
    std::lock_guard<std::mutex> lk(p_->m);
    const Impl& s = *p_;
    if (s.model.padFocus) return false;
    return s.model.mode != Mode::Idle || s.model.panelOp != PanelOp::None || (s.mouseSeen && s.Recent(s.lastMouse));
}

UiCursor OverlayUi::Cursor() const {
    std::lock_guard<std::mutex> lk(p_->m);
    const Impl& s = *p_;
    if (s.model.padFocus) return UiCursor::None;
    const bool visible = s.model.mode != Mode::Idle || s.model.panelOp != PanelOp::None || (s.mouseSeen && s.Recent(s.lastMouse));
    if (!visible) return UiCursor::None;
    if (s.model.mode == Mode::Selecting && s.model.hover == kNoItem) return UiCursor::Cross;
    if (s.model.panelOp == PanelOp::Move || s.model.fabDragged) return UiCursor::Move;
    if (s.model.panelOp == PanelOp::Resize) return CursorForResize(s.model.activeResize);
    if (s.model.panelOp == PanelOp::Opacity) return UiCursor::SizeWE;
    if (s.model.ShowPanel()) {
        if (s.model.hoverResize != kResizeNone) return CursorForResize(s.model.hoverResize);
        if (s.model.hoverDrag) return UiCursor::Move;
    }
    return UiCursor::Arrow;
}

bool OverlayUi::TakeFrame(OverlayFrame& frame) {
    std::unique_lock<std::mutex> lk(p_->m, std::try_to_lock);
    if (!lk || p_->frames.empty()) return false;
    frame = std::move(p_->frames.front());
    p_->frames.pop_front();
    return true;
}

}
