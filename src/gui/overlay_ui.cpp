#include "overlay_ui.h"
#include "markdown.h"
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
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
constexpr float kHintWidth = 380;
constexpr float kMenuWidth = 380, kMenuItemHeight = 60;
constexpr float kPanelFraction = 0.34f, kPanelMinWidth = 560, kPanelMaxWidth = 920, kPanelHeaderHeight = 74;
constexpr float kPresetLabelHeight = 34;
constexpr int kPresetColumns = 2;
constexpr float kToastWidth = 980, kToastHeight = 50;
constexpr float kBodyFont = 22, kSmallFont = 18, kLabelFont = 20;
constexpr float kHeadingScale[] = {1.45f, 1.3f, 1.15f, 1.05f, 1.05f, 1.05f};
constexpr float kBlockGap = 10, kEntryGap = 22, kListIndent = 30, kQuoteIndent = 22, kQuoteBar = 4, kCodePad = 12, kRuleHeight = 18;
constexpr float kFocusStroke = 3;
constexpr float kWheelStep = 96;
constexpr float kStickScrollSpeed = 1100, kStickSelectSpeed = 900;
constexpr float kMinPadSelection = 64;
constexpr float kPadSelectionFraction = 0.5f;
constexpr float kOffAxisPenalty = 2.5f;
constexpr float kUnboundedHeight = 1e6f;
constexpr wchar_t kFontName[] = L"Microsoft YaHei UI";
constexpr wchar_t kMonoFontName[] = L"Cascadia Mono";
constexpr wchar_t kLocale[] = L"zh-cn";

const D2D1_COLOR_F kBackground = {0.07f, 0.07f, 0.09f, 0.88f};
const D2D1_COLOR_F kRaised = {0.17f, 0.17f, 0.21f, 0.95f};
const D2D1_COLOR_F kHover = {0.28f, 0.28f, 0.34f, 0.97f};
const D2D1_COLOR_F kText = {0.95f, 0.95f, 0.95f, 1.f};
const D2D1_COLOR_F kMuted = {0.64f, 0.64f, 0.68f, 1.f};
const D2D1_COLOR_F kAccent = {0.89f, 0.52f, 0.38f, 1.f};
const D2D1_COLOR_F kBad = {0.95f, 0.42f, 0.40f, 1.f};
const D2D1_COLOR_F kCodeText = {0.80f, 0.86f, 0.95f, 1.f};

enum class Mode { Idle, Selecting, Choosing };

constexpr int kNoItem = -1;
enum Item : int { kCaptureButton = 0, kPanelButton, kNewChatButton, kHideButton, kShowButton, kClearHeldButton, kCaptureFull = 10, kCaptureConfirm, kCaptureCancel, kPanelClose = 20, kPresetBase = 100, kMenuBase = 200 };
constexpr wchar_t kHintText[] = L"拖动选择截图区域";
constexpr wchar_t kEmptyPanelText[] =
    L"点下面的预设，截取当前全画面发给 Claude；也可以先点「截图」选一块区域。\n\n一屏放不下的内容：选区后点「暂存，继续截」，翻页再截，截到最后一张时选预设，几张一起提问。";
constexpr wchar_t kPresetLabelText[] = L"截取全画面并提问";
constexpr wchar_t kHoldLabel[] = L"暂存，继续截";
constexpr wchar_t kSaveOnlyLabel[] = L"仅保存";
constexpr wchar_t kCancelLabel[] = L"取消";

struct Entry {
    std::string title, text, status;
    bool failed = false;
};

struct Model {
    FrameSize window;
    Mode mode = Mode::Idle;
    bool controls = false;
    bool hidden = false;
    bool panel = false;
    int hover = kNoItem;
    int focus = kNoItem;
    bool padFocus = false;
    bool hasSelection = false;
    RECT selection{};
    std::vector<std::string> presets;
    int held = 0;
    std::vector<Entry> entries;
    float scroll = 0;
    std::string toast;

    bool ShowToolbar() const { return mode == Mode::Idle && controls && !hidden; }
    bool ShowRestore() const { return hidden && controls; }
    bool ShowPanel() const { return mode == Mode::Idle && panel && !hidden; }
    bool ShowToast() const { return !toast.empty() && !hidden; }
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
    D2D1_RECT_F toolbar{}, captureBar{}, hint{}, menu{}, panel{}, panelBody{}, presetLabel{}, toast{};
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

Layout LayOut(const Model& m) {
    Layout l;
    const float w = (float)m.window.width, h = (float)m.window.height;
    l.scale = std::max(1.f, std::round(h / kReferenceHeight / kScaleStep) * kScaleStep);
    const float s = l.scale, margin = kMargin * s, gap = kGap * s, pad = kPad * s;
    const float buttonW = kButtonWidth * s, buttonH = kButtonHeight * s;
    const bool chat = !m.presets.empty();

    std::vector<int> toolbar{kCaptureButton};
    if (chat) toolbar.insert(toolbar.end(), {kPanelButton, kNewChatButton});
    toolbar.push_back(kHideButton);
    if (chat && m.held > 0) toolbar.push_back(kClearHeldButton);
    const int toolbarButtons = (int)toolbar.size();
    l.toolbar = {margin, margin, margin + toolbarButtons * buttonW + (toolbarButtons - 1) * gap, margin + buttonH};
    if (m.ShowRestore()) toolbar = {kShowButton};
    if (m.ShowToolbar() || m.ShowRestore())
        for (int i = 0; i < (int)toolbar.size(); i++) {
            const float x = margin + i * (buttonW + gap);
            l.hots.push_back({toolbar[i], {x, margin, x + buttonW, margin + buttonH}});
        }

    const float barWidth = kHintWidth * s + 3 * (buttonW + gap);
    l.captureBar = {(w - barWidth) / 2, margin, (w + barWidth) / 2, margin + buttonH};
    l.hint = {l.captureBar.left, margin, l.captureBar.left + kHintWidth * s, margin + buttonH};
    if (m.mode == Mode::Selecting)
        for (int i = 0; i < 3; i++) {
            const float x = l.hint.right + gap + i * (buttonW + gap);
            l.hots.push_back({kCaptureFull + i, {x, margin, x + buttonW, margin + buttonH}});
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

    const float panelWidth = std::min(std::clamp(w * kPanelFraction, kPanelMinWidth * s, kPanelMaxWidth * s), w - 2 * margin);
    l.panel = {w - margin - panelWidth, margin, w - margin, h - margin};
    const int rows = ((int)m.presets.size() + kPresetColumns - 1) / kPresetColumns;
    const float gridHeight = rows ? (float)rows * (buttonH + gap) + kPresetLabelHeight * s : 0;
    const float gridTop = l.panel.bottom - pad - gridHeight;
    l.presetLabel = {l.panel.left + pad, gridTop, l.panel.right - pad, gridTop + kPresetLabelHeight * s};
    l.panelBody = {l.panel.left + pad, l.panel.top + kPanelHeaderHeight * s, l.panel.right - pad, gridTop - (rows ? pad : 0)};
    if (m.ShowPanel()) {
        const float inset = (kPanelHeaderHeight - kButtonHeight) / 2 * s;
        l.hots.push_back({kPanelClose, {l.panel.right - inset - buttonH, l.panel.top + inset, l.panel.right - inset, l.panel.top + inset + buttonH}});
        const float cellW = (l.panelBody.right - l.panelBody.left - (kPresetColumns - 1) * gap) / kPresetColumns;
        for (int i = 0; i < (int)m.presets.size(); i++) {
            const float cx = l.panelBody.left + (float)(i % kPresetColumns) * (cellW + gap);
            const float cy = l.presetLabel.bottom + (float)(i / kPresetColumns) * (buttonH + gap);
            l.hots.push_back({kPresetBase + i, {cx, cy, cx + cellW, cy + buttonH}});
        }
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
enum ElementId { kToolbarElement, kCaptureBarElement, kMenuElement, kPanelElement, kToastElement, kElementCount };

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
        now[kToolbarElement] = {m.ShowToolbar() || m.ShowRestore(), l.toolbar, Mix(Mix(Mix(pointed(kCaptureButton, kClearHeldButton), m.panel), m.hidden), m.held)};
        now[kCaptureBarElement] = {m.mode == Mode::Selecting, l.captureBar, Mix(pointed(kCaptureFull, kCaptureCancel), m.hasSelection)};
        now[kMenuElement] = {m.mode == Mode::Choosing, l.menu, Mix(Mix(pointed(kMenuBase, kMenuBase + m.MenuItems()), m.presets.size()), m.held)};
        const size_t panelSignature = Mix(Mix(EntriesHash(m.entries), (size_t)std::lround(m.scroll * 8)), pointed(kPanelClose, kPresetBase + (int)m.presets.size()));
        now[kPanelElement] = {m.ShowPanel(), l.panel, Mix(panelSignature, m.held)};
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
        const LONG grow = (LONG)std::ceil(kFocusStroke * l.scale) + 1;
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
        if (m.ShowToolbar() || m.ShowRestore()) DrawToolbar(m, l);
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
        target_.Reset();
        bitmap_.Reset();
        pieces_.clear();
        piecesKey_ = 0;
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f);
        const bool ok = SUCCEEDED(wic_->CreateBitmap(size.width, size.height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap_)) &&
                        SUCCEEDED(d2d_->CreateWicBitmapRenderTarget(bitmap_.Get(), properties, &target_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kText, &brush_)) && SUCCEEDED(target_->CreateSolidColorBrush(kAccent, &accent_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kCodeText, &code_)) && MakeFormat(kBodyFont * scale, false, body_) &&
                        MakeFormat(kLabelFont * scale, true, label_);
        if (!ok) {
            LOGE("overlay: cannot create the %ux%u drawing surface", size.width, size.height);
            size_ = {};
            return false;
        }
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        size_ = size;
        scale_ = scale;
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

    void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& color, float scale) {
        brush_->SetColor(color);
        target_->FillRoundedRectangle(D2D1::RoundedRect(r, kCorner * scale, kCorner * scale), brush_.Get());
    }

    void Label(const std::wstring& text, const D2D1_RECT_F& r, const D2D1_COLOR_F& color, float scale) {
        brush_->SetColor(color);
        const D2D1_RECT_F inner{r.left + kGap * scale, r.top, r.right - kGap * scale, r.bottom};
        target_->DrawText(text.c_str(), (UINT32)text.size(), label_.Get(), inner, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void Button(const Model& m, const Layout& l, int id, const std::wstring& text, const D2D1_COLOR_F& color, const D2D1_COLOR_F& idle) {
        const D2D1_RECT_F* r = l.Find(id);
        if (!r) return;
        Fill(*r, id == m.hover ? kHover : idle, l.scale);
        Label(text, *r, color, l.scale);
        if (!m.padFocus || m.focus != id) return;
        brush_->SetColor(kAccent);
        target_->DrawRoundedRectangle(D2D1::RoundedRect(*r, kCorner * l.scale, kCorner * l.scale), brush_.Get(), kFocusStroke * l.scale);
    }

    void DrawToolbar(const Model& m, const Layout& l) {
        Button(m, l, kCaptureButton, L"截图", kText, kBackground);
        Button(m, l, kPanelButton, L"Claude", m.panel ? kAccent : kText, kBackground);
        Button(m, l, kNewChatButton, L"新对话", kText, kBackground);
        Button(m, l, kHideButton, L"隐藏", kMuted, kBackground);
        Button(m, l, kShowButton, L"显示控件", kText, kBackground);
        Button(m, l, kClearHeldButton, std::format(L"清空 {} 张", m.held), kAccent, kBackground);
    }

    void DrawCaptureBar(const Model& m, const Layout& l) {
        Fill(l.hint, kBackground, l.scale);
        Label(kHintText, l.hint, kText, l.scale);
        Button(m, l, kCaptureFull, L"全画面", kText, kBackground);
        Button(m, l, kCaptureConfirm, L"用这个选区", m.hasSelection ? kAccent : kMuted, kBackground);
        Button(m, l, kCaptureCancel, kCancelLabel, kText, kBackground);
    }

    void DrawMenu(const Model& m, const Layout& l) {
        Fill(l.menu, kBackground, l.scale);
        const int last = m.MenuItems() - 1, hold = m.HoldItem();
        const std::wstring together = m.held > 0 ? std::format(L"（共 {} 张）", m.held + 1) : std::wstring();
        for (int i = 0; i <= last; i++) {
            const std::wstring text = i == 0      ? std::wstring(kSaveOnlyLabel)
                                      : i == last ? std::wstring(kCancelLabel)
                                      : i == hold ? kHoldLabel + (m.held > 0 ? std::format(L"（已有 {} 张）", m.held) : std::wstring())
                                                  : Utf8ToWide(m.presets[i - 1].c_str()) + together;
            Button(m, l, kMenuBase + i, text, i == 0 || i == last ? kMuted : i == hold ? kAccent : kText, kRaised);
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
                Fill({body.left, y - pad, body.right, y + piece.height + pad}, kRaised, s);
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
        Fill(l.panel, kBackground, s);
        const std::wstring title = L"Claude";
        ComPtr<IDWriteTextLayout> heading;
        if (SUCCEEDED(dwrite_->CreateTextLayout(title.c_str(), (UINT32)title.size(), body_.Get(), l.panelBody.right - l.panelBody.left, kPanelHeaderHeight * s, &heading))) {
            heading->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, {0, (UINT32)title.size()});
            heading->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            brush_->SetColor(kAccent);
            target_->DrawTextLayout({l.panelBody.left, l.panel.top}, heading.Get(), brush_.Get());
        }
        Button(m, l, kPanelClose, L"✕", kText, kRaised);
        if (!m.presets.empty()) {
            ComPtr<IDWriteTextLayout> label;
            const std::wstring text = m.held > 0 ? std::format(L"用已暂存的 {} 张提问", m.held) : std::wstring(kPresetLabelText);
            if (SUCCEEDED(dwrite_->CreateTextLayout(text.c_str(), (UINT32)text.size(), body_.Get(), l.presetLabel.right - l.presetLabel.left, kUnboundedHeight, &label))) {
                label->SetFontSize(kSmallFont * s, {0, (UINT32)text.size()});
                brush_->SetColor(kMuted);
                target_->DrawTextLayout({l.presetLabel.left, l.presetLabel.top}, label.Get(), brush_.Get());
            }
            for (int i = 0; i < (int)m.presets.size(); i++) Button(m, l, kPresetBase + i, Utf8ToWide(m.presets[i].c_str()), kText, kRaised);
        }

        maxScroll = 0;
        if (m.entries.empty()) {
            brush_->SetColor(kMuted);
            const std::wstring empty = kEmptyPanelText;
            target_->DrawText(empty.c_str(), (UINT32)empty.size(), body_.Get(), l.panelBody, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            return;
        }
        const float height = l.panelBody.bottom - l.panelBody.top;
        const float total = BuildPieces(m, l.panelBody.right - l.panelBody.left, s);
        maxScroll = std::max(0.f, total - height);
        const float scroll = std::clamp(m.scroll, 0.f, maxScroll);
        DrawPieces(l.panelBody, total <= height ? l.panelBody.top : l.panelBody.bottom - total + scroll, s);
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
    ComPtr<ID2D1SolidColorBrush> brush_, accent_, code_;
    ComPtr<IDWriteTextFormat> body_, label_;
    FrameSize size_;
    float scale_ = 0;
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
        if (model.hidden) return kShowButton;
        if (model.mode == Mode::Selecting) return model.hasSelection ? kCaptureConfirm : kCaptureFull;
        if (model.mode == Mode::Choosing) return kMenuBase + (model.presets.empty() ? 0 : 1);
        return model.panel && !model.presets.empty() ? kPresetBase : kCaptureButton;
    }

    void Refresh() {
        const bool controls = (model.panel && !model.hidden) || (inputSeen && Recent(lastInput));
        const bool toastOver = !model.toast.empty() && now >= toastUntil;
        bool changed = controls != model.controls || toastOver;
        model.controls = controls;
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

    void SetHidden(bool hidden) {
        if (model.hidden == hidden) return;
        if (hidden) EndCapture(true);
        model.hidden = hidden;
        scrolling = false;
        model.focus = DefaultFocus();
        Changed();
    }

    void BeginCapture(bool withPad) {
        if (model.mode != Mode::Idle) return;
        SetHidden(false);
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
        if (model.hidden) {
            SetHidden(false);
            if (model.panel) return;
        }
        model.panel = !model.panel;
        scrolling = false;
        model.focus = DefaultFocus();
        Changed();
    }

    void Activate(int id) {
        const int presets = (int)model.presets.size();
        if (id == kCaptureButton) {
            BeginCapture(model.padFocus);
        } else if (id == kPanelButton) {
            TogglePanel();
        } else if (id == kNewChatButton) {
            actions.push_back({UiAction::Kind::NewChat});
        } else if (id == kHideButton || id == kShowButton) {
            SetHidden(id == kHideButton);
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
            } else {
                inputSeen = false;
                model.padFocus = false;
                Changed();
            }
            break;
        case PadEvent::Kind::Capture: BeginCapture(true); break;
        case PadEvent::Kind::Panel: TogglePanel(); break;
        case PadEvent::Kind::Hide: SetHidden(!model.hidden); break;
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
        s.SetHidden(!s.model.hidden);
    } else if (vk == VK_ESCAPE) {
        if (mode != Mode::Idle) s.EndCapture(true);
        else if (s.model.panel) s.TogglePanel();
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
        if (s.dragging) s.Select(e.x, e.y);
        if (s.scrolling) s.SetScroll(s.scrollStart + (float)(e.y - s.scrollStartY));
        break;
    case UiMouse::Kind::Down: {
        if (e.right) {
            s.EndCapture(true);
            break;
        }
        const int hit = l.Hit(e.x, e.y);
        if (hit != kNoItem) {
            s.Activate(hit);
        } else if (s.model.mode != Mode::Idle) {
            s.model.mode = Mode::Selecting;
            s.model.hasSelection = false;
            s.dragging = true;
            s.dragStart = {std::clamp((LONG)e.x, 0L, (LONG)s.model.window.width), std::clamp((LONG)e.y, 0L, (LONG)s.model.window.height)};
            s.Select(e.x, e.y);
            s.Changed();
        } else if (s.model.ShowPanel() && Contains(l.panelBody, e.x, e.y)) {
            s.scrolling = true;
            s.scrollStartY = e.y;
            s.scrollStart = s.model.scroll;
        }
        break;
    }
    case UiMouse::Kind::Up:
        s.scrolling = false;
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
    case UiMouse::Kind::Wheel:
        if (s.model.ShowPanel()) s.SetScroll(s.model.scroll + kWheelStep * l.scale * (float)e.wheel / (float)WHEEL_DELTA);
        break;
    }
    const int hover = s.dragging || s.scrolling ? kNoItem : LayOut(s.model).Hit(e.x, e.y);
    if (hover != s.model.hover) {
        s.model.hover = hover;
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
    return s.model.mode != Mode::Idle || (s.mouseSeen && s.Recent(s.lastMouse));
}

bool OverlayUi::TakeFrame(OverlayFrame& frame) {
    std::unique_lock<std::mutex> lk(p_->m, std::try_to_lock);
    if (!lk || p_->frames.empty()) return false;
    frame = std::move(p_->frames.front());
    p_->frames.pop_front();
    return true;
}

}
