#include "overlay_ui.h"
#include <d2d1.h>
#include <dwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace cameravfx {

namespace {

constexpr double kToolbarShownMs = 3000;
constexpr double kToastMs = 5000;
constexpr LONG kMinSelectionPixels = 8;
constexpr LONG kOffscreen = -16;
constexpr float kReferenceHeight = 1080.f;
constexpr float kScaleStep = 0.25f;
constexpr float kMargin = 16, kGap = 8, kPad = 14, kCorner = 8;
constexpr float kButtonWidth = 116, kButtonHeight = 36;
constexpr float kHintWidth = 640, kHintHeight = 40;
constexpr float kMenuWidth = 300, kMenuItemHeight = 36;
constexpr float kPanelFraction = 0.30f, kPanelMinWidth = 440, kPanelMaxWidth = 760, kPanelHeaderHeight = 46;
constexpr float kToastWidth = 820, kToastHeight = 38;
constexpr float kBodyFont = 17, kSmallFont = 14;
constexpr float kWheelStep = 72;
constexpr float kUnboundedHeight = 1e6f;
constexpr wchar_t kFontName[] = L"Microsoft YaHei UI";
constexpr wchar_t kLocale[] = L"zh-cn";

const D2D1_COLOR_F kBackground = {0.07f, 0.07f, 0.09f, 0.86f};
const D2D1_COLOR_F kRaised = {0.16f, 0.16f, 0.19f, 0.92f};
const D2D1_COLOR_F kHover = {0.26f, 0.26f, 0.31f, 0.96f};
const D2D1_COLOR_F kText = {0.94f, 0.94f, 0.94f, 1.f};
const D2D1_COLOR_F kMuted = {0.62f, 0.62f, 0.66f, 1.f};
const D2D1_COLOR_F kAccent = {0.85f, 0.47f, 0.34f, 1.f};
const D2D1_COLOR_F kBad = {0.93f, 0.38f, 0.36f, 1.f};

enum class Mode { Idle, Selecting, Choosing };
enum Button { kCaptureButton, kPanelButton, kNewChatButton, kButtonCount };
constexpr const wchar_t* kButtonLabels[kButtonCount] = {L"截图  C", L"面板  Tab", L"新对话"};
constexpr wchar_t kHintText[] = L"拖动选择截图区域  ·  Enter 全画面  ·  Esc 取消";
constexpr wchar_t kEmptyPanelText[] = L"按 C 截图，选好区域后选一个预设发给 Claude。";
constexpr wchar_t kSaveOnlyLabel[] = L"仅保存";

struct Entry {
    std::string title, text, status;
    bool failed = false;
};

struct Model {
    FrameSize window;
    Mode mode = Mode::Idle;
    bool toolbar = false;
    bool panel = false;
    int hoverButton = -1, hoverItem = -1;
    RECT selection{};
    std::vector<std::string> presets;
    std::vector<Entry> entries;
    float scroll = 0;
    std::string toast;
};

struct Layout {
    float scale = 1;
    D2D1_RECT_F toolbar{}, buttons[kButtonCount]{}, hint{}, menu{}, panel{}, panelBody{}, toast{};
    std::vector<D2D1_RECT_F> items;
};

bool Contains(const D2D1_RECT_F& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

Layout LayOut(const Model& m) {
    Layout l;
    const float w = (float)m.window.width, h = (float)m.window.height;
    l.scale = std::max(1.f, std::round(h / kReferenceHeight / kScaleStep) * kScaleStep);
    const float s = l.scale;
    for (int i = 0; i < kButtonCount; i++) {
        const float x = kMargin * s + i * (kButtonWidth + kGap) * s;
        l.buttons[i] = {x, kMargin * s, x + kButtonWidth * s, (kMargin + kButtonHeight) * s};
    }
    l.toolbar = {l.buttons[0].left, l.buttons[0].top, l.buttons[kButtonCount - 1].right, l.buttons[0].bottom};
    l.hint = {(w - kHintWidth * s) / 2, kMargin * s, (w + kHintWidth * s) / 2, (kMargin + kHintHeight) * s};
    const float panelWidth = std::min(std::clamp(w * kPanelFraction, kPanelMinWidth * s, kPanelMaxWidth * s), w - 2 * kMargin * s);
    l.panel = {w - kMargin * s - panelWidth, kMargin * s, w - kMargin * s, h - kMargin * s};
    l.panelBody = {l.panel.left + kPad * s, l.panel.top + kPanelHeaderHeight * s, l.panel.right - kPad * s, l.panel.bottom - kPad * s};
    l.toast = {kMargin * s, h - (kMargin + kToastHeight) * s, std::min(w - kMargin * s, (kMargin + kToastWidth) * s), h - kMargin * s};

    const float menuWidth = kMenuWidth * s, menuHeight = (float)(m.presets.size() + 1) * kMenuItemHeight * s + 2 * kGap * s;
    float x = (float)m.selection.right + kGap * s, y = (float)m.selection.bottom - menuHeight;
    if (x + menuWidth > w - kMargin * s) x = (float)m.selection.right - menuWidth - kGap * s;
    x = std::clamp(x, kMargin * s, std::max(kMargin * s, w - kMargin * s - menuWidth));
    y = std::clamp(y, kMargin * s, std::max(kMargin * s, h - kMargin * s - menuHeight));
    l.menu = {x, y, x + menuWidth, y + menuHeight};
    for (size_t i = 0; i <= m.presets.size(); i++) {
        const float top = y + kGap * s + (float)i * kMenuItemHeight * s;
        l.items.push_back({x + kGap * s, top, x + menuWidth - kGap * s, top + kMenuItemHeight * s});
    }
    return l;
}

size_t Mix(size_t seed, size_t value) { return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2)); }
size_t HashOf(const std::string& s) { return std::hash<std::string>{}(s); }

struct Element {
    bool visible = false;
    D2D1_RECT_F rect{};
    size_t signature = 0;
    bool operator==(const Element& o) const {
        return visible == o.visible && signature == o.signature && rect.left == o.rect.left && rect.top == o.rect.top && rect.right == o.rect.right &&
               rect.bottom == o.rect.bottom;
    }
};
enum ElementId { kToolbarElement, kHintElement, kMenuElement, kPanelElement, kToastElement, kElementCount };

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
        Element now[kElementCount];
        now[kToolbarElement] = {m.toolbar, l.toolbar, Mix(Mix((size_t)m.hoverButton + 1, m.panel), (size_t)m.mode)};
        now[kHintElement] = {m.mode == Mode::Selecting, l.hint, 0};
        now[kMenuElement] = {m.mode == Mode::Choosing, l.menu, Mix((size_t)m.hoverItem + 1, m.presets.size())};
        size_t panelSignature = (size_t)std::lround(m.scroll * 16);
        for (const Entry& e : m.entries) panelSignature = Mix(Mix(Mix(Mix(panelSignature, HashOf(e.title)), HashOf(e.text)), HashOf(e.status)), e.failed);
        now[kPanelElement] = {m.panel, l.panel, panelSignature};
        now[kToastElement] = {!m.toast.empty(), l.toast, HashOf(m.toast)};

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
        RECT box{std::max(0L, (LONG)std::floor(dirty.left) - 1), std::max(0L, (LONG)std::floor(dirty.top) - 1),
                 std::min((LONG)size_.width, (LONG)std::ceil(dirty.right) + 1), std::min((LONG)size_.height, (LONG)std::ceil(dirty.bottom) + 1)};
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
        if (m.panel) DrawPanel(m, l, maxScroll);
        if (m.toolbar) DrawToolbar(m, l);
        if (m.mode == Mode::Selecting) DrawLabel(l.hint, kHintText, kBackground, kText, l.scale);
        if (m.mode == Mode::Choosing) DrawMenu(m, l);
        if (!m.toast.empty()) DrawLabel(l.toast, Utf8ToWide(m.toast.c_str()), kBackground, kText, l.scale);
        target_->PopAxisAlignedClip();
        if (FAILED(target_->EndDraw())) return false;
        return CopyOut(box, frame);
    }

private:
    bool Resize(FrameSize size, float scale) {
        target_.Reset();
        bitmap_.Reset();
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.f, 96.f);
        const bool ok = SUCCEEDED(wic_->CreateBitmap(size.width, size.height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap_)) &&
                        SUCCEEDED(d2d_->CreateWicBitmapRenderTarget(bitmap_.Get(), properties, &target_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kText, &brush_)) && SUCCEEDED(target_->CreateSolidColorBrush(kAccent, &accent_)) &&
                        SUCCEEDED(target_->CreateSolidColorBrush(kMuted, &muted_)) && SUCCEEDED(target_->CreateSolidColorBrush(kBad, &bad_)) &&
                        MakeFormat(kBodyFont * scale, DWRITE_TEXT_ALIGNMENT_LEADING, body_) &&
                        MakeFormat(kSmallFont * scale, DWRITE_TEXT_ALIGNMENT_LEADING, small_) &&
                        MakeFormat(kSmallFont * scale, DWRITE_TEXT_ALIGNMENT_CENTER, centered_);
        if (!ok) {
            LOGE("overlay: cannot create the %ux%u drawing surface", size.width, size.height);
            size_ = {};
            return false;
        }
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        small_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        centered_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        size_ = size;
        scale_ = scale;
        for (Element& e : drawn_) e = {};
        return true;
    }

    bool MakeFormat(float fontSize, DWRITE_TEXT_ALIGNMENT alignment, ComPtr<IDWriteTextFormat>& format) {
        format.Reset();
        if (FAILED(dwrite_->CreateTextFormat(kFontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSize,
                                             kLocale, &format)))
            return false;
        format->SetTextAlignment(alignment);
        format->SetParagraphAlignment(alignment == DWRITE_TEXT_ALIGNMENT_CENTER ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        return true;
    }

    void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& color, float scale) {
        brush_->SetColor(color);
        target_->FillRoundedRectangle(D2D1::RoundedRect(r, kCorner * scale, kCorner * scale), brush_.Get());
    }

    void Text(const std::wstring& text, IDWriteTextFormat* format, const D2D1_RECT_F& r, const D2D1_COLOR_F& color) {
        brush_->SetColor(color);
        target_->DrawText(text.c_str(), (UINT32)text.size(), format, r, brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void DrawLabel(const D2D1_RECT_F& r, const std::wstring& text, const D2D1_COLOR_F& background, const D2D1_COLOR_F& color, float scale) {
        Fill(r, background, scale);
        Text(text, centered_.Get(), {r.left + kPad * scale, r.top, r.right - kPad * scale, r.bottom}, color);
    }

    void DrawToolbar(const Model& m, const Layout& l) {
        for (int i = 0; i < kButtonCount; i++) {
            const bool active = (i == kPanelButton && m.panel) || (i == kCaptureButton && m.mode != Mode::Idle);
            DrawLabel(l.buttons[i], kButtonLabels[i], i == m.hoverButton ? kHover : kBackground, active ? kAccent : kText, l.scale);
        }
    }

    void DrawMenu(const Model& m, const Layout& l) {
        Fill(l.menu, kBackground, l.scale);
        for (size_t i = 0; i < l.items.size(); i++) {
            const D2D1_RECT_F& r = l.items[i];
            if ((int)i == m.hoverItem) Fill(r, kHover, l.scale);
            const std::wstring label = std::to_wstring(i) + L"   " + (i == 0 ? std::wstring(kSaveOnlyLabel) : Utf8ToWide(m.presets[i - 1].c_str()));
            const float inset = (kMenuItemHeight - kSmallFont * 1.5f) * 0.5f * l.scale;
            Text(label, small_.Get(), {r.left + kPad * l.scale, r.top + inset, r.right - kPad * l.scale, r.bottom}, i == 0 ? kMuted : kText);
        }
    }

    void DrawPanel(const Model& m, const Layout& l, float& maxScroll) {
        const float s = l.scale;
        Fill(l.panel, kBackground, s);
        const float headerInset = (kPanelHeaderHeight - kBodyFont * 1.4f) * 0.5f * s;
        const D2D1_RECT_F header{l.panelBody.left, l.panel.top + headerInset, l.panelBody.right, l.panel.top + kPanelHeaderHeight * s};
        Text(L"Claude", body_.Get(), header, kAccent);
        maxScroll = 0;
        if (m.entries.empty()) {
            Text(kEmptyPanelText, body_.Get(), l.panelBody, kMuted);
            return;
        }
        struct Span {
            DWRITE_TEXT_RANGE range;
            ID2D1Brush* brush;
            bool smallFont;
        };
        std::wstring text;
        std::vector<Span> spans;
        auto append = [&](const std::string& part, ID2D1Brush* brush, bool smallFont) {
            const std::wstring wide = Utf8ToWide(part.c_str());
            if (brush) spans.push_back({{(UINT32)text.size(), (UINT32)wide.size()}, brush, smallFont});
            text += wide + L"\n";
        };
        for (const Entry& e : m.entries) {
            append("▸ " + e.title, accent_.Get(), false);
            if (!e.text.empty()) append(e.text, nullptr, false);
            if (!e.status.empty()) append(e.status, e.failed ? bad_.Get() : muted_.Get(), true);
            text += L"\n";
        }
        const float width = l.panelBody.right - l.panelBody.left, height = l.panelBody.bottom - l.panelBody.top;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_->CreateTextLayout(text.c_str(), (UINT32)text.size(), body_.Get(), width, kUnboundedHeight, &layout))) return;
        for (const Span& span : spans) {
            layout->SetDrawingEffect(span.brush, span.range);
            if (span.smallFont) layout->SetFontSize(kSmallFont * s, span.range);
        }
        DWRITE_TEXT_METRICS metrics{};
        layout->GetMetrics(&metrics);
        maxScroll = std::max(0.f, metrics.height - height);
        const float scroll = std::clamp(m.scroll, 0.f, maxScroll);
        const float y = metrics.height <= height ? l.panelBody.top : l.panelBody.bottom - metrics.height + scroll;
        brush_->SetColor(kText);
        target_->PushAxisAlignedClip(l.panelBody, D2D1_ANTIALIAS_MODE_ALIASED);
        target_->DrawTextLayout({l.panelBody.left, y}, layout.Get(), brush_.Get());
        target_->PopAxisAlignedClip();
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
    ComPtr<ID2D1SolidColorBrush> brush_, accent_, muted_, bad_;
    ComPtr<IDWriteTextFormat> body_, small_, centered_;
    FrameSize size_;
    float scale_ = 0;
    Element drawn_[kElementCount];
    bool visible_ = false;
};

}

struct OverlayUi::Impl {
    mutable std::mutex m;
    std::condition_variable wake;
    Model model;
    uint64_t revision = 1, drawn = 0;
    bool stop = false;
    float maxScroll = 0;
    int64_t now = 0, lastMouse = 0, toastUntil = 0;
    bool mouseSeen = false;
    bool dragging = false;
    POINT dragStart{};
    std::deque<UiAction> actions;
    std::deque<OverlayFrame> frames;
    std::thread thread;

    void Changed() {
        revision++;
        wake.notify_one();
    }

    bool ToolbarWanted() const {
        return model.mode != Mode::Idle || model.panel || (mouseSeen && now - lastMouse < Qpc::FromMs(kToolbarShownMs));
    }

    void Refresh() {
        const bool toolbar = ToolbarWanted();
        const bool toastOver = !model.toast.empty() && now >= toastUntil;
        if (toolbar == model.toolbar && !toastOver) return;
        model.toolbar = toolbar;
        if (toastOver) model.toast.clear();
        Changed();
    }

    void BeginCapture() {
        if (model.mode != Mode::Idle) return;
        model.mode = Mode::Selecting;
        model.selection = {};
        dragging = false;
        actions.push_back({UiAction::Kind::BeginCapture});
        Changed();
    }

    void EndCapture(bool notify) {
        if (model.mode == Mode::Idle) return;
        model.mode = Mode::Idle;
        model.hoverItem = -1;
        dragging = false;
        if (notify) actions.push_back({UiAction::Kind::CancelCapture});
        Changed();
    }

    void Choose(int item) {
        actions.push_back({UiAction::Kind::Capture, model.selection, item - 1});
        EndCapture(false);
    }

    void TogglePanel() {
        model.panel = !model.panel;
        Changed();
    }

    void Press(int button) {
        if (button == kCaptureButton) model.mode == Mode::Idle ? BeginCapture() : EndCapture(true);
        else if (button == kPanelButton) TogglePanel();
        else if (button == kNewChatButton) actions.push_back({UiAction::Kind::NewChat});
    }

    void Hover(int x, int y) {
        const Layout l = LayOut(model);
        int button = -1, item = -1;
        if (model.toolbar)
            for (int i = 0; i < kButtonCount; i++)
                if (Contains(l.buttons[i], x, y)) button = i;
        if (model.mode == Mode::Choosing)
            for (size_t i = 0; i < l.items.size(); i++)
                if (Contains(l.items[i], x, y)) item = (int)i;
        if (button == model.hoverButton && item == model.hoverItem) return;
        model.hoverButton = button;
        model.hoverItem = item;
        Changed();
    }

    void Select(int x, int y) {
        const LONG w = (LONG)model.window.width, h = (LONG)model.window.height;
        const LONG cx = std::clamp((LONG)x, 0L, w), cy = std::clamp((LONG)y, 0L, h);
        model.selection = {std::min(dragStart.x, cx), std::min(dragStart.y, cy), std::max(dragStart.x, cx), std::max(dragStart.y, cy)};
    }

    void Run() {
        SetThreadDescription(GetCurrentThread(), L"CameraVFX overlay");
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Painter painter;
        if (!painter.Init()) {
            LOGE("overlay: Direct2D / DirectWrite unavailable; no on-screen controls");
        } else {
            for (;;) {
                Model snapshot;
                uint64_t snapshotRevision = 0;
                {
                    std::unique_lock<std::mutex> lk(m);
                    wake.wait(lk, [&] { return stop || revision != drawn; });
                    if (stop) break;
                    snapshot = model;
                    snapshotRevision = revision;
                }
                OverlayFrame frame;
                float scrollLimit = 0;
                const bool produced = painter.Draw(snapshot, frame, scrollLimit);
                std::lock_guard<std::mutex> lk(m);
                drawn = snapshotRevision;
                if (!produced) continue;
                if (snapshot.panel) maxScroll = scrollLimit;
                frames.push_back(std::move(frame));
            }
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

OverlayUi::OverlayUi() : p_(std::make_unique<Impl>()) {}

OverlayUi::~OverlayUi() { Stop(); }

void OverlayUi::Start(std::vector<std::string> presetLabels) {
    p_->model.presets = std::move(presetLabels);
    p_->thread = std::thread([this] { p_->Run(); });
}

void OverlayUi::Stop() {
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
    p_->Refresh();
}

bool OverlayUi::OnKey(int vk) {
    std::lock_guard<std::mutex> lk(p_->m);
    Impl& s = *p_;
    const Mode mode = s.model.mode;
    if (vk == 'C') {
        s.BeginCapture();
    } else if (vk == VK_TAB) {
        s.TogglePanel();
    } else if (vk == VK_ESCAPE) {
        if (mode != Mode::Idle) s.EndCapture(true);
        else if (s.model.panel) s.TogglePanel();
        else return false;
    } else if (vk == VK_RETURN && mode == Mode::Selecting) {
        s.model.selection = {0, 0, (LONG)s.model.window.width, (LONG)s.model.window.height};
        s.dragging = false;
        s.model.mode = Mode::Choosing;
        s.Changed();
    } else if (vk >= '0' && vk <= '9' && mode == Mode::Choosing) {
        if ((size_t)(vk - '0') <= s.model.presets.size()) s.Choose(vk - '0');
    } else {
        return false;
    }
    s.Refresh();
    return true;
}

void OverlayUi::OnMouse(const UiMouse& e, int64_t now) {
    std::lock_guard<std::mutex> lk(p_->m);
    Impl& s = *p_;
    s.now = s.lastMouse = now;
    s.mouseSeen = true;
    switch (e.kind) {
    case UiMouse::Kind::Move:
        if (s.dragging) s.Select(e.x, e.y);
        break;
    case UiMouse::Kind::Down: {
        if (e.right) {
            s.EndCapture(true);
            break;
        }
        const Layout l = LayOut(s.model);
        int button = -1, item = -1;
        if (s.model.toolbar)
            for (int i = 0; i < kButtonCount; i++)
                if (Contains(l.buttons[i], e.x, e.y)) button = i;
        if (s.model.mode == Mode::Choosing)
            for (size_t i = 0; i < l.items.size(); i++)
                if (Contains(l.items[i], e.x, e.y)) item = (int)i;
        if (button >= 0) {
            s.Press(button);
        } else if (item >= 0) {
            s.Choose(item);
        } else if (s.model.mode != Mode::Idle) {
            s.model.mode = Mode::Selecting;
            s.dragging = true;
            s.dragStart = {std::clamp((LONG)e.x, 0L, (LONG)s.model.window.width), std::clamp((LONG)e.y, 0L, (LONG)s.model.window.height)};
            s.Select(e.x, e.y);
            s.Changed();
        }
        break;
    }
    case UiMouse::Kind::Up:
        if (!s.dragging) break;
        s.dragging = false;
        s.Select(e.x, e.y);
        if (s.model.selection.right - s.model.selection.left >= kMinSelectionPixels && s.model.selection.bottom - s.model.selection.top >= kMinSelectionPixels) {
            s.model.mode = Mode::Choosing;
            s.Changed();
        }
        break;
    case UiMouse::Kind::Wheel:
        if (s.model.panel) {
            const float step = kWheelStep * LayOut(s.model).scale * (float)e.wheel / (float)WHEEL_DELTA;
            const float scroll = std::clamp(s.model.scroll + step, 0.f, s.maxScroll);
            if (scroll != s.model.scroll) {
                s.model.scroll = scroll;
                s.Changed();
            }
        }
        break;
    }
    s.Hover(e.x, e.y);
    s.Refresh();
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

void OverlayUi::BeginAnswer(std::string title) {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->model.entries.push_back({std::move(title), {}, {}, false});
    p_->model.panel = true;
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
    answer += (answer.empty() ? "" : "\n") + text;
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
    if (s.model.mode == Mode::Selecting && !s.dragging) return RECT{kOffscreen, kOffscreen, kOffscreen, kOffscreen};
    return s.model.selection;
}

bool OverlayUi::WantsCursor() const {
    std::lock_guard<std::mutex> lk(p_->m);
    return p_->model.mode != Mode::Idle || (p_->mouseSeen && p_->now - p_->lastMouse < Qpc::FromMs(kToolbarShownMs));
}

bool OverlayUi::TakeFrame(OverlayFrame& frame) {
    std::unique_lock<std::mutex> lk(p_->m, std::try_to_lock);
    if (!lk || p_->frames.empty()) return false;
    frame = std::move(p_->frames.front());
    p_->frames.pop_front();
    return true;
}

}
