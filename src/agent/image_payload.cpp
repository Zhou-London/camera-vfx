#include "image_payload.h"
#include "util/common.h"
#include <objbase.h>
#include <wincodec.h>
#include <vector>

namespace cameravfx {

namespace {
constexpr float kJpegQuality = 0.92f;

std::string Base64(const BYTE* data, size_t size) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (size_t i = 0; i < size; i += 3) {
        const unsigned b0 = data[i], b1 = i + 1 < size ? data[i + 1] : 0, b2 = i + 2 < size ? data[i + 2] : 0;
        out += kAlphabet[b0 >> 2];
        out += kAlphabet[((b0 & 3) << 4) | (b1 >> 4)];
        out += i + 1 < size ? kAlphabet[((b1 & 15) << 2) | (b2 >> 6)] : '=';
        out += i + 2 < size ? kAlphabet[b2 & 63] : '=';
    }
    return out;
}

bool SetJpegQuality(IPropertyBag2* options) {
    PROPBAG2 name{};
    wchar_t key[] = L"ImageQuality";
    name.pstrName = key;
    VARIANT value;
    VariantInit(&value);
    value.vt = VT_R4;
    value.fltVal = kJpegQuality;
    return SUCCEEDED(options->Write(1, &name, &value));
}
}

std::optional<std::string> EncodeJpegBase64(const std::filesystem::path& image, unsigned maxEdge) {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> decoded;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(image.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &decoded)))
        return std::nullopt;
    UINT w = 0, h = 0;
    if (FAILED(decoded->GetSize(&w, &h)) || !w || !h) return std::nullopt;
    ComPtr<IWICBitmapSource> source = decoded;
    if (std::max(w, h) > maxEdge) {
        const double scale = (double)maxEdge / std::max(w, h);
        w = std::max(1u, (UINT)(w * scale + 0.5));
        h = std::max(1u, (UINT)(h * scale + 0.5));
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(source.Get(), w, h, WICBitmapInterpolationModeFant))) return std::nullopt;
        source = scaler;
    }
    ComPtr<IWICFormatConverter> bgr;
    if (FAILED(factory->CreateFormatConverter(&bgr)) ||
        FAILED(bgr->Initialize(source.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return std::nullopt;

    ComPtr<IStream> memory;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memory)) || FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(memory.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, &options)) ||
        !SetJpegQuality(options.Get()) || FAILED(frame->Initialize(options.Get())) || FAILED(frame->SetSize(w, h)) ||
        FAILED(frame->SetPixelFormat(&format)) || FAILED(frame->WriteSource(bgr.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return std::nullopt;

    STATSTG stat{};
    if (FAILED(memory->Stat(&stat, STATFLAG_NONAME))) return std::nullopt;
    std::vector<BYTE> bytes((size_t)stat.cbSize.QuadPart);
    ULONG read = 0;
    if (FAILED(memory->Seek({}, STREAM_SEEK_SET, nullptr)) || FAILED(memory->Read(bytes.data(), (ULONG)bytes.size(), &read)) || read != bytes.size())
        return std::nullopt;
    return Base64(bytes.data(), bytes.size());
}

}
