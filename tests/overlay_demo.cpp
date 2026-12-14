#include "gui/overlay_ui.h"
#include <objbase.h>
#include <wincodec.h>
#include <cstdio>
#include <string>
#include <vector>

using namespace cameravfx;

namespace {

constexpr FrameSize kWindow{1920, 1080};
constexpr int kSettleMs = 400;
constexpr BYTE kBackdropLight = 96, kBackdropDark = 72;
constexpr UINT kBackdropTile = 64;

struct Canvas {
    std::vector<BYTE> overlay = std::vector<BYTE>((size_t)kWindow.width * kWindow.height * 4);
    bool visible = false;

    void Apply(const OverlayFrame& f) {
        visible = f.visible;
        const size_t rowBytes = (size_t)(f.dirty.right - f.dirty.left) * 4;
        for (LONG y = f.dirty.top; y < f.dirty.bottom && !f.pixels.empty(); y++)
            memcpy(&overlay[((size_t)y * kWindow.width + f.dirty.left) * 4], &f.pixels[(size_t)(y - f.dirty.top) * rowBytes], rowBytes);
    }

    std::vector<BYTE> OverBackdrop() const {
        std::vector<BYTE> out(overlay.size());
        for (UINT y = 0; y < kWindow.height; y++)
            for (UINT x = 0; x < kWindow.width; x++) {
                const size_t i = ((size_t)y * kWindow.width + x) * 4;
                const BYTE backdrop = ((x / kBackdropTile + y / kBackdropTile) & 1) ? kBackdropLight : kBackdropDark;
                const unsigned alpha = visible ? overlay[i + 3] : 0;
                for (int c = 0; c < 3; c++) out[i + c] = (BYTE)((visible ? overlay[i + c] : 0) + backdrop * (255 - alpha) / 255);
                out[i + 3] = 255;
            }
        return out;
    }
};

bool SavePng(const std::wstring& path, std::vector<BYTE> bgra) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
           SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(kWindow.width, kWindow.height)) &&
           SUCCEEDED(frame->SetPixelFormat(&format)) && SUCCEEDED(frame->WritePixels(kWindow.height, kWindow.width * 4, (UINT)bgra.size(), bgra.data())) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

bool Point(const std::string& arg, int& x, int& y) { return sscanf(arg.c_str(), "%d,%d", &x, &y) == 2; }
bool DragArgs(const std::string& arg, int& x1, int& y1, int& x2, int& y2) { return sscanf(arg.c_str(), "%d,%d,%d,%d", &x1, &y1, &x2, &y2) == 4; }

int Usage() {
    fprintf(stderr, "usage: overlay_demo OUT.png STEP...\n"
                    "  steps, applied in order to a 1920x1080 overlay: move:X,Y  click:X,Y  down:X,Y  up:X,Y  drag:X1,Y1,X2,Y2  key:c|h|tab|esc|enter|a|0-9\n"
                    "         pad:capture|panel|hide|accept|back|up|down|left|right  answer:TITLE=MARKDOWN  toast:TEXT  held:COUNT  agent:NAME  opacity:FLOAT  font:FLOAT  presets:on|off\n");
    return 2;
}

}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return Usage();
    SetLogConsole(false);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int rc = 0;
    {
        OverlayUi ui;
        int64_t now = Qpc::Now();
        ui.SetWindow(kWindow);
        ui.Start({"讲解画面", "翻译文字", "下一步怎么做"});
        auto mouse = [&](UiMouse::Kind kind, int x, int y) { ui.OnMouse({kind, x, y}, now += Qpc::FromMs(20)); };
        for (int i = 2; i < argc; i++) {
            const std::string step = WideToUtf8(argv[i]);
            const size_t colon = step.find(':');
            const std::string verb = step.substr(0, colon), arg = colon == std::string::npos ? "" : step.substr(colon + 1);
            int x = 0, y = 0, x2 = 0, y2 = 0;
            if (verb == "move" && Point(arg, x, y)) {
                mouse(UiMouse::Kind::Move, x, y);
            } else if ((verb == "click" || verb == "down" || verb == "up") && Point(arg, x, y)) {
                if (verb != "up") mouse(UiMouse::Kind::Move, x, y);
                if (verb != "up") mouse(UiMouse::Kind::Down, x, y);
                if (verb != "down") mouse(UiMouse::Kind::Up, x, y);
            } else if (verb == "drag" && DragArgs(arg, x, y, x2, y2)) {
                mouse(UiMouse::Kind::Move, x, y);
                mouse(UiMouse::Kind::Down, x, y);
                mouse(UiMouse::Kind::Move, x2, y2);
                mouse(UiMouse::Kind::Up, x2, y2);
            } else if (verb == "agent") {
                ui.SetAgentName(arg);
            } else if (verb == "opacity") {
                ui.SetPanelOpacity((float)atof(arg.c_str()));
            } else if (verb == "font") {
                ui.SetFontScale((float)atof(arg.c_str()));
            } else if (verb == "presets") {
                ui.SetPresetsOpen(arg != "off" && arg != "0" && arg != "false");
            } else if (verb == "key") {
                const int vk = arg == "tab" ? VK_TAB : arg == "esc" ? VK_ESCAPE : arg == "enter" ? VK_RETURN : arg.empty() ? 0 : toupper((unsigned char)arg[0]);
                ui.OnKey(vk);
            } else if (verb == "pad") {
                using K = PadEvent::Kind;
                const K kind = arg == "capture" ? K::Capture : arg == "panel" ? K::Panel : arg == "hide" ? K::Hide : arg == "back" ? K::Back : arg == "up" ? K::Up
                             : arg == "down" ? K::Down : arg == "left" ? K::Left : arg == "right" ? K::Right : K::Accept;
                ui.OnPad({kind}, now += Qpc::FromMs(20));
            } else if (verb == "answer") {
                const size_t eq = arg.find('=');
                ui.BeginAnswer(arg.substr(0, eq));
                if (eq != std::string::npos) ui.AppendAnswer(arg.substr(eq + 1));
                ui.FinishAnswer("完成 · 1.2 s · $0.012", false);
            } else if (verb == "toast") {
                ui.Toast(arg, now);
            } else if (verb == "held") {
                ui.SetHeld(atoi(arg.c_str()));
            } else {
                fprintf(stderr, "unknown step %s\n", step.c_str());
                rc = Usage();
            }
            for (UiAction action; ui.PopAction(action);) {}
            ui.Tick(now += Qpc::FromMs(20));
        }
        Canvas canvas;
        for (int waited = 0; waited < kSettleMs; waited += 10) {
            Sleep(10);
            for (OverlayFrame f; ui.TakeFrame(f);) canvas.Apply(f);
        }
        if (!rc && !SavePng(argv[1], canvas.OverBackdrop())) {
            fprintf(stderr, "cannot write the picture\n");
            rc = 1;
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
    LogShutdown();
    return rc;
}
