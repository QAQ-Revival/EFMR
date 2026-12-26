#include "shader.h"
#include "predicates.h"
#include <bit>
#include <spirv_reflect.h>
#include <algorithm>

namespace ef {
namespace {
// A DX structured element can be tightly packed while its SPIR-V array
// requires tail padding. This check covers contiguous fields only.
u32 packed_stride(const SpvReflectBlockVariable &element) {
    if (!element.member_count) {
        if (element.numeric.matrix.column_count) return 0;
        return element.numeric.scalar.width/8*std::max(1u,element.numeric.vector.component_count);
    }
    u32 end=0;
    for (u32 i=0;i<element.member_count;++i) {
        const auto &field=element.members[i];
        if (field.offset!=end || !field.size) return 0;
        end+=field.size;
    }
    return end;
}

// The bytes of a record without any padding, for a record whose fields
// leave gaps inside it. A matrix or an unsized field gives 0.
u32 tight_size(const SpvReflectBlockVariable &element) {
    u32 count=1;
    for (u32 i=0;i<element.array.dims_count;++i) count*=element.array.dims[i];
    if (!element.member_count) {
        if (element.numeric.matrix.column_count || !element.numeric.scalar.width) return 0;
        return count*element.numeric.scalar.width/8*std::max(1u,element.numeric.vector.component_count);
    }
    u32 total=0;
    for (u32 i=0;i<element.member_count;++i) {
        const auto size=tight_size(element.members[i]);
        if (!size) return 0;
        total+=size;
    }
    return count*total;
}

// EFMI uses two sizes for one uniform binding. A resource copy needs the
// whole block. A shader test counts float4 registers up to the last access,
// including only the used prefix of the final dynamically indexed record.
struct Accesses {
    std::unordered_map<u32,u32> constants;
    std::unordered_map<u32,std::vector<std::span<const u32>>> chains;
    std::unordered_set<u32> loaded;
    void add(std::span<const u32> instruction) {
        const auto opcode=instruction.front()&0xffff;
        if (instruction.size()<4) return;
        if (opcode==SpvOpConstant) constants[instruction[2]]=instruction[3];
        else if (opcode==SpvOpAccessChain || opcode==SpvOpInBoundsAccessChain)
            chains[instruction[3]].push_back(instruction.subspan(4));
        else if (opcode==SpvOpLoad) loaded.insert(instruction[3]);
    }
    void describe(const SpvReflectDescriptorBinding &binding,Register &r) const {
        if (loaded.contains(binding.spirv_id)) r.used=r.size;
        auto list=chains.find(binding.spirv_id);
        if (list==chains.end()) {if (binding.accessed) r.used=r.size;return;}
        for(auto path:list->second) {
            const SpvReflectBlockVariable *node=&binding.block;
            size_t offset=0;
            u32 bytes=r.size;
            size_t depth=0;
            for(auto index:path) {
                auto n=constants.find(index);
                if (depth<node->array.dims_count) {
                    auto count=node->array.dims[depth++];
                    if (!count || !node->array.stride) break;
                    if (n==constants.end()) r.indexed=true;
                    auto element=n==constants.end()?count-1:n->second;
                    if (element>=count) break;
                    bytes=node->array.stride;
                    offset+=size_t(bytes)*element;
                } else if (node->member_count && n!=constants.end() && n->second<node->member_count) {
                    node=node->members+n->second;
                    offset+=node->offset;
                    bytes=node->size;
                    depth=0;
                } else break;
            }
            r.used=std::max(r.used,u32(std::min<size_t>(offset+bytes,r.size)));
        }
    }
};
}
Interface reflect(std::span<const u32> words) {
    Interface out;
    SpvReflectShaderModule module{};
    if (spvReflectCreateShaderModule(words.size_bytes(),words.data(),&module)!=SPV_REFLECT_RESULT_SUCCESS) return out;
    out.stage=VkShaderStageFlags(module.shader_stage);
    if (out.stage==VK_SHADER_STAGE_VERTEX_BIT) {
        for (u32 i=0;i<module.input_variable_count;++i) {
            const auto &v=*module.input_variables[i];
            if ((v.decoration_flags&SPV_REFLECT_DECORATION_BUILT_IN) && v.built_in==SpvBuiltInInstanceIndex)
                out.instanceIndex=true;
        }
        auto position=[](const SpvReflectInterfaceVariable &v) {
            return (v.decoration_flags&SPV_REFLECT_DECORATION_BUILT_IN) && v.built_in==SpvBuiltInPosition;
        };
        for (u32 i=0;i<module.output_variable_count;++i) {
            const auto &v=*module.output_variables[i];
            out.position|=position(v);
            for (u32 j=0;j<v.member_count;++j) out.position|=position(v.members[j]);
        }
    }
    auto io=[&](const SpvReflectInterfaceVariable &var,auto &formats) {
        if (var.decoration_flags&SPV_REFLECT_DECORATION_BUILT_IN) return;
        if (var.location>=formats.size() || var.array.dims_count || var.member_count ||
            var.numeric.matrix.column_count || var.format==SPV_REFLECT_FORMAT_UNDEFINED) {
            out.complexIO=true;
            return;
        }
        formats[var.location]=VkFormat(var.format);
    };
    for (u32 i=0;i<module.input_variable_count;++i) io(*module.input_variables[i],out.inputFormat);
    for (u32 i=0;i<module.output_variable_count;++i) io(*module.output_variables[i],out.outputFormat);
    bool deterministic=module.shader_stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT;
    if (module.shader_stage==SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT) {
        for (u32 i=0;i<module.input_variable_count;++i) {
            const auto &input=*module.input_variables[i];
            if (input.decoration_flags&SPV_REFLECT_DECORATION_BUILT_IN)
                out.fragCoord|=input.built_in==SpvBuiltInFragCoord;
            else if (input.decoration_flags&SPV_REFLECT_DECORATION_FLAT) out.flatInput=true;
            else if (!(input.decoration_flags&SPV_REFLECT_DECORATION_NOPERSPECTIVE) &&
                     input.format==SPV_REFLECT_FORMAT_R32G32B32_SFLOAT) out.linearXYZ=true;
            if (!input.location && (input.format==SPV_REFLECT_FORMAT_R32G32_SFLOAT ||
                input.format==SPV_REFLECT_FORMAT_R32G32B32A32_SFLOAT)) out.uv0=true;
        }
    }
    for (u32 i=0;i<module.output_variable_count;++i) {
        auto location=module.output_variables[i]->location;
        if (!location && module.output_variables[i]->format==SPV_REFLECT_FORMAT_R32G32B32A32_SFLOAT) out.color0=true;
        if (location<8) out.outputs|=1u<<location;
    }
    // Descriptor binding numbers need not follow the order of the shader's
    // declarations. EFMI addresses CBs and views by declaration order.
    std::unordered_map<u32,size_t> order;
    // 0 = floating point, 1 = unsigned integer, 2 = signed integer.
    std::unordered_map<u32,unsigned char> imageType;
    std::unordered_map<u32,u32> source;
    std::vector<u32> samples;
    Accesses access;
    u32 scalarFloat=0;
    for (size_t pos=5;pos<words.size();) {
        auto n=words[pos]>>16;
        if (!n || n>words.size()-pos) break;
        access.add(words.subspan(pos,n));
        if ((words[pos]&65535)==SpvOpVariable && n>=4) order.emplace(words[pos+2],pos);
        // Follow a sampled operand through loads and combined samplers
        // back to its descriptor variable. Shader declarations alone
        // include resources never used by the current game pass.
        const u32 op=words[pos]&65535;
        if (out.stage==VK_SHADER_STAGE_VERTEX_BIT) {
            if (op==SpvOpTypeFloat && n==3 && words[pos+2]==32) scalarFloat=words[pos+1];
            if (op==SpvOpFMul && n==5 && words[pos+1]==scalarFloat) {
                auto left=access.constants.find(words[pos+3]),right=access.constants.find(words[pos+4]);
                if ((left==access.constants.end())!=(right==access.constants.end())) {
                    auto factor=(left==access.constants.end()?right:left)->second;
                    out.scalarProducts.push_back(std::bit_cast<float>(factor));
                }
            }
        }
        if ((op==SpvOpDecorate && n>=4 && words[pos+2]==SpvDecorationBuiltIn && words[pos+3]==SpvBuiltInDrawIndex) ||
            (op==SpvOpMemberDecorate && n>=5 && words[pos+3]==SpvDecorationBuiltIn && words[pos+4]==SpvBuiltInDrawIndex))
            out.drawIndex=true;
        if (deterministic && ((op==SpvOpCapability && n>=2 && words[pos+1]!=SpvCapabilityShader) ||
            (op>=SpvOpAtomicLoad && op<=SpvOpAtomicXor) || op==SpvOpControlBarrier ||
            op==SpvOpMemoryBarrier || op==SpvOpAtomicFlagTestAndSet || op==SpvOpAtomicFlagClear ||
            (op==SpvOpVariable && n>=4 && words[pos+3]==SpvStorageClassWorkgroup))) deterministic=false;
        if (n>=4) {
            auto origin=[&](u32 id){auto it=source.find(id);return it==source.end()?id:it->second;};
            if (op==SpvOpLoad || op==SpvOpSampledImage || op==SpvOpImage || op==SpvOpCopyObject ||
                op==SpvOpAccessChain || op==SpvOpInBoundsAccessChain) source[words[pos+2]]=origin(words[pos+3]);
            if (op>=SpvOpImageSampleImplicitLod && op<=SpvOpImageDrefGather) {
                auto id=origin(words[pos+3]);
                if (std::find(samples.begin(),samples.end(),id)==samples.end()) samples.push_back(id);
            }
        }
        switch(words[pos]&65535) {
        case SpvOpTypeInt: if(n>=4) imageType[words[pos+1]]=words[pos+3]?2:1; break;
        case SpvOpTypeSampledImage:
        case SpvOpTypeArray:
        case SpvOpTypeRuntimeArray:
        case SpvOpTypeImage: if(n>=3) imageType[words[pos+1]]=imageType[words[pos+2]]; break;
        case SpvOpTypePointer: if(n>=4) imageType[words[pos+1]]=imageType[words[pos+3]];break;
        case SpvOpVariable: if(n>=3) imageType[words[pos+2]]=imageType[words[pos+1]];break;
        default: break;
        }
        pos+=n;
    }
    std::vector<const SpvReflectDescriptorBinding *> bindings;
    for (u32 i=0;i<module.descriptor_binding_count;++i) bindings.push_back(module.descriptor_bindings+i);
    std::sort(bindings.begin(),bindings.end(),[&](auto a,auto b){return order.at(a->spirv_id)<order.at(b->spirv_id);});
    std::unordered_map<u32,u32> indices;
    for (auto *b:bindings) {
        Register r{b->set,b->binding,static_cast<VkDescriptorType>(b->descriptor_type),b->block.size,0};
        r.descriptors=b->count;r.id=b->spirv_id;
        out.sampled3D|=r.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && b->image.dim==SpvDim3D;
        r.readOnly=r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || r.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
            (r.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER &&
             ((b->decoration_flags&SPV_REFLECT_DECORATION_NON_WRITABLE) ||
              (b->block.member_count==1 && !b->block.members[0].member_count &&
               (b->block.members[0].decoration_flags&SPV_REFLECT_DECORATION_NON_WRITABLE))));
        r.uintImage=imageType[b->spirv_id]==1;
        r.sintImage=imageType[b->spirv_id]==2;
        if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) r.imageKind=Register::TexelBuffer;
        if (r.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || r.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
            switch (b->image.dim) {
            case SpvDim1D:r.imageKind=b->image.arrayed?Register::LineArray:Register::Line;break;
            case SpvDim2D:
                if (b->image.ms) r.imageKind=b->image.arrayed?Register::MultisampleArray:Register::Multisample;
                else if (b->image.arrayed) r.imageKind=Register::PlaneArray;
                else r.sampled2D=true;
                break;
            case SpvDim3D:if (!b->image.arrayed) r.imageKind=Register::Volume;break;
            case SpvDimCube:r.imageKind=b->image.arrayed?Register::CubeArray:Register::Cube;break;
            default:break;
            }
        }
        if (b->block.member_count) {
            const auto &member=b->block.members[b->block.member_count-1];
            r.stride=member.array.stride;
            if (!r.stride && member.type_description) r.stride=member.type_description->traits.array.stride;
            if (module.shader_stage==SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT &&
                r.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && r.stride && !member.offset) {
                const auto packed=packed_stride(member);
                if (packed<r.stride) r.packedStride=packed;
                // The top-level record itself, not the runtime array around it.
                if (!packed) {
                    u32 tight=0;
                    for (u32 i=0;i<member.member_count;++i) {
                        const auto size=tight_size(member.members[i]);
                        if (!size) {tight=0;break;}
                        tight+=size;
                    }
                    if (tight && tight<r.stride) r.gappedStride=tight;
                    // A pair of three-component vectors can be copied as two
                    // independently padded rows. Size alone also matches other
                    // layouts, e.g. float2 followed by float4.
                    const auto triple=[](const SpvReflectBlockVariable &v) {
                        return !v.member_count && !v.array.dims_count && !v.numeric.matrix.column_count &&
                            v.numeric.scalar.width==32 && v.numeric.vector.component_count==3;
                    };
                    if (r.gappedStride==24 && r.stride==32 && member.member_count==2 &&
                        member.members[0].offset==0 && member.members[1].offset==16 &&
                        triple(member.members[0]) && triple(member.members[1])) r.packedStride=tight;
                }
            }
        }
        if (r.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) access.describe(*b,r);
        out.bindings.push_back(r);
        switch (r.type) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: out.cb.push_back(r); break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
            indices[b->spirv_id]=u32(out.t.size());out.t.push_back(r);break;
        default:break;
        }
    }
    for(auto sample:samples) if (auto it=indices.find(sample);it!=indices.end()) out.sampled.push_back(it->second);
    if (deterministic) {
        unsigned writable=0;
        for (const auto &b:out.bindings) {
            if (b.type!=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && b.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) deterministic=false;
            if (b.binding>=192) ++writable;
        }
        out.replayable=deterministic && writable==1;
    }
    spvReflectDestroyShaderModule(&module);
    if (out.stage==VK_SHADER_STAGE_FRAGMENT_BIT && out.outputs==1 && out.t.size()==1)
        out.lodCopy=direct_lod_copy(words,out);
    return out;
}
} // namespace ef
