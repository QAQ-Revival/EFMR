#include "image_file.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <bit>

namespace ef {
using Microsoft::WRL::ComPtr;
static bool read_dds_header(ImageFile &out) {
    auto *f=out.dds.get();
    // The four-byte magic has already been consumed.
    u32 h[32]{};
    if (std::fread(h+1,sizeof(u32),31,f)!=31 || h[1]!=124 || h[19]!=32 ||
        !h[3] || !h[4] || h[3]>16384 || h[4]>16384 || (h[28]&0x200)) return false;
    out.width=h[4];out.height=h[3];
    switch(h[21]) {
    case 0x30315844: {
        u32 extra[5]{};
        if (std::fread(extra,sizeof(extra),1,f)!=1 || extra[1]!=3 || extra[3]!=1) return false;
        out.dxgi=extra[0]; break;
    }
    case 0x31545844: out.dxgi=71;break;
    case 0x33545844: out.dxgi=74;break;
    case 0x35545844: out.dxgi=77;break;
    case 0x31495441: case 0x55344342: out.dxgi=80;break;
    case 0x32495441: case 0x55354342: out.dxgi=83;break;
    case 0: if (h[22]!=32) return false; out.dxgi=h[23]==255?28:87;break;
    default: return false;
    }
    out.mips=std::max(1u,h[7]);
    return out.mips<=std::bit_width(std::max(out.width,out.height));
}

static bool srgb_png(IWICBitmapFrameDecode *frame) {
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame->GetMetadataQueryReader(&metadata))) return false;
    PROPVARIANT tag{};
    const bool srgb=SUCCEEDED(metadata->GetMetadataByName(L"/sRGB/RenderingIntent",&tag)) && tag.vt==VT_UI1;
    PropVariantClear(&tag);
    if (srgb) return true;
    const bool gamma=SUCCEEDED(metadata->GetMetadataByName(L"/gAMA/ImageGamma",&tag)) &&
        tag.vt==VT_UI4 && tag.ulVal==45455;
    PropVariantClear(&tag);
    return gamma;
}

bool open_image(const std::filesystem::path &file,ImageFile &out,const PixelDestination &pixels) {
    auto f=open_binary(file);
    u32 magic{};
    if (!f || std::fread(&magic,sizeof(magic),1,f.get())!=1) return false;
    if (magic==0x20534444) {
        out.dds=std::move(f);
        return read_dds_header(out);
    }
    f.reset();
    struct Apartment {
        HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        ~Apartment(){if (SUCCEEDED(hr)) CoUninitialize();}
    } apartment;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder)) ||
        FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&out.width,&out.height)) ||
        !out.width || !out.height || out.width>16384 || out.height>16384) return false;
    out.dxgi=magic==0x474e5089 && srgb_png(frame.Get())?29:28;
    if (!pixels) return true;
    const auto size=size_t(out.width)*out.height*4;
    if (size>512ull*1024*1024) return false;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(),GUID_WICPixelFormat32bppRGBA,WICBitmapDitherTypeNone,
            nullptr,0,WICBitmapPaletteTypeCustom))) return false;
    const auto dst=pixels(size);
    return dst.size()>=size && SUCCEEDED(converter->CopyPixels(nullptr,out.width*4,static_cast<UINT>(size),dst.data()));
}
}
