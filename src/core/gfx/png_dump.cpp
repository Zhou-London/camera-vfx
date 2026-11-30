#include "png_dump.h"
#include <wincodec.h>
#include <thread>
#include <vector>

namespace cameravfx {

namespace {

constexpr DWORD kReadbackPollMs = 2;
constexpr int kReadbackPolls = 1000;
constexpr UINT kRgbBytes = 3, kRgbaBytes = 4;

bool WritePng(const std::filesystem::path& path, UINT w, UINT h, const std::vector<BYTE>& bgr) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
           SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
           format == GUID_WICPixelFormat24bppBGR &&
           SUCCEEDED(frame->WritePixels(h, w * kRgbBytes, (UINT)bgr.size(), const_cast<BYTE*>(bgr.data()))) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}

// Map without blocking: the context is shared with the render thread, and a blocking Map would hold its lock.
bool ReadBack(ID3D11DeviceContext* ctx, ID3D11Texture2D* staging, UINT w, UINT h, std::vector<BYTE>& bgr) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = DXGI_ERROR_WAS_STILL_DRAWING;
    for (int i = 0; i < kReadbackPolls && hr == DXGI_ERROR_WAS_STILL_DRAWING; i++) {
        hr = ctx->Map(staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) Sleep(kReadbackPollMs);
    }
    if (FAILED(hr)) return false;
    bgr.resize((size_t)w * h * kRgbBytes);
    for (UINT y = 0; y < h; y++) {
        const BYTE* src = (const BYTE*)mapped.pData + (size_t)y * mapped.RowPitch;
        BYTE* dst = bgr.data() + (size_t)y * w * kRgbBytes;
        for (UINT x = 0; x < w; x++, src += kRgbaBytes, dst += kRgbBytes) {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
        }
    }
    ctx->Unmap(staging, 0);
    return true;
}

}

void SavePngAsync(Device& dev, const Device::Tex& tex, const std::filesystem::path& path, std::function<void(bool saved)> done) {
    D3D11_TEXTURE2D_DESC desc{};
    tex.tex->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) {
        LOGW("cannot save %s: texture format %d is not RGBA8", WideToUtf8(path.c_str()).c_str(), (int)desc.Format);
        if (done) done(false);
        return;
    }
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev.D3dDevice()->CreateTexture2D(&desc, nullptr, &staging))) {
        LOGW("cannot save %s: no staging texture", WideToUtf8(path.c_str()).c_str());
        if (done) done(false);
        return;
    }
    ComPtr<ID3D11DeviceContext> ctx = dev.Context();
    ctx->CopyResource(staging.Get(), tex.tex.Get());
    ctx->Flush();
    std::thread([ctx, staging, path, w = desc.Width, h = desc.Height, done = std::move(done)] {
        SetThreadDescription(GetCurrentThread(), L"CameraVFX png");
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<BYTE> bgr;
        const bool ok = ReadBack(ctx.Get(), staging.Get(), w, h, bgr) && WritePng(path, w, h, bgr);
        if (!ok) LOGW("cannot save %s", WideToUtf8(path.c_str()).c_str());
        if (done) done(ok);
        if (SUCCEEDED(com)) CoUninitialize();
    }).detach();
}

}
