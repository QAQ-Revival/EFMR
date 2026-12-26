#include "machine.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <sstream>

namespace ef::script {
static const auto &format_ids() {
    static const std::map<SV,uint16_t> formats={
        {"r32g32b32a32_float",2},{"r32g32b32a32_uint",3},{"r32g32b32a32_sint",4},{"r32g32b32_float",6},
        {"r16g16b16a16_float",10},{"r16g16b16a16_unorm",11},{"r16g16b16a16_uint",12},
        {"r32g32_float",16},{"r32g32_uint",17},{"r32g32_sint",18},
        {"r10g10b10a2_unorm",24},{"r11g11b10_float",26},{"r8g8b8a8_typeless",27},
        {"r8g8b8a8_unorm",28},{"r8g8b8a8_unorm_srgb",29},{"r32_float",41},{"r32_uint",42},
        {"r32_sint",43},{"d24_unorm_s8_uint",45},{"r8g8_unorm",49},{"d32_float",40},
        {"r16_float",54},{"d16_unorm",55},{"r16_unorm",56},{"r16_uint",57},{"r16_sint",59},
        {"r8_unorm",61},{"r8_uint",62},{"r8_sint",64},{"bc1_unorm",71},{"bc1_unorm_srgb",72},
        {"bc2_unorm",74},{"bc2_unorm_srgb",75},{"bc3_unorm",77},{"bc3_unorm_srgb",78},
        {"bc4_unorm",80},{"bc4_snorm",81},{"bc5_unorm",83},{"bc5_snorm",84},
        {"b8g8r8a8_unorm",87},{"b8g8r8a8_unorm_srgb",91},{"bc6h_uf16",95},{"bc6h_sf16",96},
        {"bc7_unorm",98},{"bc7_unorm_srgb",99}
    };
    return formats;
}
uint16_t format_code(SV name) {
    const auto &formats=format_ids();
    const auto found=formats.find(name);
    return found==formats.end()?0:found->second;
}

SV format_name(uint16_t code) {
    for (const auto &[name,value]:format_ids()) if (value==code) return name;
    return {};
}

namespace {
u32 format_width(SV f) {
    auto suffix=f.find('_');
    if (suffix==SV::npos) return 0;
    unsigned bits=0;
    for (unsigned i=0;i<suffix;) {
        if (SV("rgba").find(f[i++])==SV::npos) return 0;
        unsigned n=0;
        while(i<suffix && f[i]>='0' && f[i]<='9') n=n*10+f[i++]-'0';
        bits+=n;
    }
    return bits/8;
}

// Inline Buffer data can carry a source format even when the destination
// is a structured buffer whose stride is inferred from its array length.
static void initial_buffer(const Decl &decl,Data &data,u32 count) {
    const auto &s=decl.initial;
    auto &bytes=*(data.bytes=std::make_shared<Bytes>());
    if (s.size()>=2 && s.front()=='"' && s.back()=='"') {
        if (data.format.empty()) data.format="r8_uint";
        if (data.format!="r8_uint" && data.format!="r8_sint") throw Fault{"text buffer format"};
        bytes.assign(s.begin()+1,s.end()-1);
    } else {
        std::istringstream values(s);
        string token,fmt=data.format;
        if (!(values>>token)) throw Fault{"missing buffer data"};
        auto prefix=lower(token);
        take(prefix,"dxgi_format_");
        if (format_width(prefix)) {
            fmt=prefix;
            if (data.format.empty() && !decl.structured) data.format=fmt;
        } else values.seekg(0);
        const auto width=fmt.starts_with("r32")?4:fmt.starts_with("r16")?2:fmt.starts_with("r8")?1:0;
        if (!width) throw Fault{"unsupported initial buffer format"};
        while (values>>token) {
            char *end{};
            u32 bits{};
            if (token.starts_with("0x") || token.starts_with("0X"))
                bits=u32(std::strtoull(token.c_str(),&end,16));
            else if (fmt.ends_with("_float") && width==4)
                bits=std::bit_cast<u32>(std::strtof(token.c_str(),&end));
            else if (fmt.ends_with("_uint") || fmt.ends_with("_sint"))
                bits=u32(std::strtoll(token.c_str(),&end,10));
            else if (width<=2 && (fmt.ends_with("_unorm") || fmt.ends_with("_snorm"))) {
                const bool sign=fmt.ends_with("_snorm");
                const auto n=std::strtof(token.c_str(),&end);
                bits=u32(std::lround(std::clamp(n,sign?-1.f:0.f,1.f)*((1<<(width*8-sign))-1)));
            } else throw Fault{"unsupported initial buffer format"};
            if (end!=token.data()+token.size()) throw Fault{"invalid buffer data"};
            const auto pos=bytes.size();
            bytes.resize(pos+width);
            memcpy(bytes.data()+pos,&bits,width);
        }
    }
    if (decl.structured && !data.stride && count) {
        if (bytes.size()%count) throw Fault{"structured data size"};
        data.stride=u32(bytes.size()/count);
    }
    if (!data.stride) data.stride=format_width(data.format);
    if (count && data.stride && uint64_t(count)*data.stride!=bytes.size())
        throw Fault{"buffer data size"};
}
}
void Machine::texture_desc(Data &data,const Decl &decl) {
    // copy_desc starts with the donor description. Destination overrides
    // take precedence, and size multipliers apply to the resulting extent.
    if (decl.width) data.width=positive(eval(decl.width));
    if (decl.height) data.height=positive(eval(decl.height));
    if (decl.mips) data.mips=positive(eval(decl.mips));
    if (data.image && decl.array) {
        const auto layers=eval(decl.array);
        // A fractional declaration cannot qualify as a single-layer target.
        data.layers=layers==std::trunc(layers)?positive(layers):0;
    }
    if (decl.widthMultiplier) data.width=positive(data.width*eval(decl.widthMultiplier));
    if (decl.heightMultiplier) data.height=positive(data.height*eval(decl.heightMultiplier));
}
void Machine::init_view(Id id) {
    auto it=program.declarations.find(id);
    if (it==program.declarations.end()) return;
    auto &d=it->second;
    auto &s=program.symbols[id];
    s.assigned=true;
    if (d.path.empty() && !d.array && !d.width && d.initial.empty()) return;
    auto data=std::make_shared<Data>();
    data->file=d.path;
    data->structured=d.structured;
    data->format=d.fmt;
    data->stride=d.stride ? positive(eval(d.stride)) : format_width(d.fmt);
    auto ext=lower(utf(d.path.extension()));
    data->image=d.image || ext==".dds" || ext==".png" || ext==".jpg";
    if (d.image && d.path.empty()) data->layers=d.volume?Data::noArray:1;
    texture_desc(*data,d);
    // Only explicit single-layer colour allocations can leave a draw's
    // recording. A copied game description never grants this permission.
    data->privateColor=d.private_color() && data->mips==1 && data->layers==1;
    if (!data->image && data->file.empty() && !d.initial.empty()) {
        initial_buffer(d,*data,d.array?positive(eval(d.array)):0);
    } else if (!data->image && data->file.empty() && d.array) {
        auto bytes=uint64_t(positive(eval(d.array)))*data->stride;
        if (bytes>256ull*1024*1024) throw Fault{"allocation too large"};
        data->bytes=std::make_shared<Bytes>(bytes);
        data->zeroFrom=0;
    }
    s.resource={std::move(data)};
}
} // namespace ef::script
