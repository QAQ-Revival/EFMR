#include "resources.h"
#include "image_file.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace ef {
void Data::identify_game_view(uint64_t serial,uint64_t offset,uint64_t size) {
    // The game can rebind another slice of a shared buffer, or recycle a
    // handle. Its allocation serial and bound range identify the EFMI view.
    const uint64_t key[]={serial,offset,size};
    identity=0x20000000u | (crc32c(key,sizeof(key))&0x1fffffffu);
}
uint64_t Data::buffer_size() const {
    if (bufferBytes) return bufferBytes;
    if (bytes) return bytes->size();
    if (file.empty()) return 0;
    std::error_code ec;
    const auto size=std::filesystem::file_size(file,ec);
    if (ec) return 0;
    return bufferBytes=size;
}
void Data::dimensions() {
    if (!image || file.empty() || fileInspected) return;
    fileInspected=true;
    ImageFile info;
    if (!open_image(file,info)) return;
    if (!width) width=info.width;
    if (!height) height=info.height;
    mips=info.mips;
    // open_image accepts only single-layer images.
    if (!layers) layers=1;
    if (format.empty()) format="dxgi"+std::to_string(info.dxgi);
}
bool Data::load() {
    if (bytes) return !bytes->empty();
    if (file.empty() || image) return false;
    auto f=open_binary(file);
    if (!f || _fseeki64(f.get(),0,SEEK_END)) return false;
    const auto length=_ftelli64(f.get());
    if (length<=0 || length>256ll*1024*1024 || _fseeki64(f.get(),0,SEEK_SET)) return false;
    bytes=std::make_shared<Bytes>(size_t(length));
    if (std::fread(bytes->data(),1,bytes->size(),f.get())!=bytes->size()) {bytes.reset();return false;}
    return true;
}
size_t View::size() const {
    if (length) return length;
    if (!data || !data->load() || offset > data->bytes->size()) return 0;
    return data->bytes->size()-offset;
}
std::span<const unsigned char> View::read() const {
    if (data && data->mapped) {
        auto bytes=data->mapped();
        if (offset>bytes.size() || length>bytes.size()-offset) return {};
        return bytes.subspan(offset,length);
    }
    if (!data || !data->load() || offset>data->bytes->size() || length>data->bytes->size()-offset) return {};
    return {data->bytes->data()+offset,length?length:data->bytes->size()-offset};
}

std::span<const unsigned char> InstanceWindow::read(const View &v) {
    if (!v.data || !v.data->mapped || v.size()!=size) return v.read();
    // Two views of one draw can wrap the same record separately.
    const auto start=[](const Data &d,size_t offset){return d.bindingOffset+offset;};
    if (source && (source==v.data?offset==v.offset:source->bufferSerial && source->bufferSerial==v.data->bufferSerial &&
        start(*source,offset)==start(*v.data,v.offset))) return bytes;
    auto input=v.read();
    if (input.size()!=size) return {};
    copy_mapped(bytes.data(),input.data(),size);
    source=v.data;
    offset=v.offset;
    return bytes;
}

void Data::before_write() {
    imageHash=0;
    content=0;
    zeroFrom=SIZE_MAX;
    recorded.reset();
    converted.clear();
    ++revision;
}
std::span<unsigned char> View::write() const {
    if (!data || data->mapped) return {};
    const auto n=read().size();
    if (!n) return {};
    data->before_write();
    if (data->bytes.use_count()>1) data->bytes=std::make_shared<Bytes>(*data->bytes);
    return {data->bytes->data()+offset,n};
}
View View::record() const {
    if (!data || data->mapped || original>=0) return *this;
    if (!data->recorded) {
        auto saved=std::make_shared<Data>(*data);
        saved->converted.clear();
        data->recorded=std::move(saved);
    }
    auto v=*this;
    v.data=data->recorded;
    return v;
}
DrawSlots::DrawSlots(const Slots &slots):ib(slots.ib.record()),wideBlend(slots.wideBlend) {
    slots.vb.each([&](u32 i,const View &v){if (v.data) vb[i]=v.record();});
    auto capture=[&](Stage stage,const auto &range) {
        range.each([&](u32 i,const View &v) {
            if (!v.data) return;
            if (bindings.empty()) bindings.reserve(6);
            bindings.push_back({stage,i,v.record()});
        });
    };
    capture(VertexConstants,slots.vsCB);capture(PixelConstants,slots.psCB);
    capture(VertexViews,slots.vs);capture(PixelViews,slots.ps);
}
void DrawSlots::bind(Stage stage,u32 slot,const View &value) {
    for (auto &item:bindings) if (item.stage==stage && item.slot==slot) {
        item.view=value.record();
        return;
    }
    bindings.push_back({stage,slot,value.record()});
}
const View &DrawSlots::get(Stage stage,u32 slot) const {
    static const View empty;
    for (const auto &item:bindings) if (item.stage==stage && item.slot==slot) return item.view;
    return empty;
}
View View::repack(u32 stride) const {
    if (!data || !data->stride || !stride || stride>256 || !size() || size()%data->stride) return {};
    if (data->stride==stride) return *this;
    const auto source=read();
    if (source.empty()) return {};
    const auto count=source.size()/data->stride;
    if (count>256ull*1024*1024/stride) return {};
    bool cacheable=!offset && !length && !data->mapped;
    if (cacheable) {
        for (const auto &[known,copy]:data->converted)
            if (known==stride && copy->revision==data->revision) return {copy};
    }
    auto result=std::make_shared<Data>();
    result->revision=data->revision;result->stride=stride;result->sourceStride=data->stride;
    result->bytes=std::make_shared<Bytes>(count*stride);
    for (size_t i=0;i<count;++i)
        memcpy(result->bytes->data()+i*stride,source.data()+i*data->stride,std::min(stride,data->stride));
    if (cacheable) {
        std::erase_if(data->converted,[&](const auto &entry){return entry.first==stride;});
        data->converted.emplace_back(stride,result);
    }
    return {result};
}
View View::copy() const {
    if (data && data->image) {
        auto clone=std::make_shared<Data>(*data);
        clone->recorded.reset();
        clone->identity=0;
        View result{std::move(clone)};
        result.viewFormat=viewFormat;
        return result;
    }
    auto src = read();
    if (src.empty()) return {};
    if (data->mapped) {
        auto bytes=std::make_shared<Bytes>(src.size());
        copy_mapped(bytes->data(),src.data(),src.size());
        return copy(std::move(bytes));
    }
    if (src.size()!=data->bytes->size()) return copy(std::make_shared<Bytes>(src.begin(),src.end()));
    auto result=copy(data->bytes);
    result.data->zeroFrom=data->zeroFrom;
    result.data->content=data->content;
    return result;
}
View View::copy(std::shared_ptr<Bytes> bytes) const {
    View result{std::make_shared<Data>()};
    result.data->bytes=std::move(bytes);
    result.data->format = data->format;
    result.data->structured = data->structured;
    result.data->stride = data->stride;
    result.data->sourceStride = data->sourceStride ? data->sourceStride : data->stride;
    return result;
}
}
