#include <graphics/Bindings.hpp>
#include <array>
#include <cmath>

namespace gfx {
namespace {
bool valid(ShaderVisibility v) {
    return v == ShaderVisibility::Vertex || v == ShaderVisibility::Fragment ||
           v == ShaderVisibility::All || v == ShaderVisibility::Compute;
}
bool overlaps(ShaderVisibility a, ShaderVisibility b) {
    return a == b || a == ShaderVisibility::All || b == ShaderVisibility::All;
}
bool sampledTextureBinding(BindingType type) {
    return type == BindingType::Texture2D || type == BindingType::Texture1D ||
           type == BindingType::Texture3D || type == BindingType::Texture2DArray ||
           type == BindingType::TextureCube;
}
bool storageBinding(BindingType type) {
    return type == BindingType::StorageBuffer || type == BindingType::StorageTexture2D;
}
bool sameRegisterBank(BindingType a, BindingType b) {
    if (sampledTextureBinding(a) && sampledTextureBinding(b)) return true;
    if (storageBinding(a) && storageBinding(b)) return true;
    return a == b;
}
bool visibleOnStage(ShaderVisibility v, unsigned stage) {
    if (v == ShaderVisibility::All) return true;
    if (stage == 0) return v == ShaderVisibility::Vertex;
    if (stage == 1) return v == ShaderVisibility::Fragment;
    return v == ShaderVisibility::Compute;
}
}
Result<void> validateBindingLayout(const BindingLayout& layout) {
    auto bad=[] {return std::unexpected(Error{ErrorCode::InvalidArgument,"Invalid binding layout: type, visibility, register range, overlap or limits"});};
    if(layout.entries.size()>32 || layout.samplers.size()>16)return bad();
    std::array<unsigned,3> textures{},constants{},uavs{};
    unsigned total=0;
    for(size_t i=0;i<layout.entries.size();++i) {
        const auto& e=layout.entries[i];
        const bool isSampled = sampledTextureBinding(e.type);
        const bool validType = isSampled || e.type==BindingType::ConstantBuffer || storageBinding(e.type);
        if(!validType || !valid(e.visibility) || !e.count || e.space>=0xfffffff0u)return bad();
        if(e.dynamicOffset && (e.count!=1u || (e.type!=BindingType::ConstantBuffer && e.type!=BindingType::StorageBuffer)))return bad();
        const auto limit = isSampled ? 128u : e.type==BindingType::ConstantBuffer ? 14u : 64u;
        if(e.slot>=limit || e.count>limit-e.slot || e.count>256-total)return bad();
        total+=e.count;
        for(unsigned stage=0;stage<3;++stage)if(visibleOnStage(e.visibility, stage)) {
            auto& count = isSampled ? textures[stage] :
                          e.type==BindingType::ConstantBuffer ? constants[stage] : uavs[stage];
            count+=e.count;if(count>limit)return bad();
        }
        for(size_t j=0;j<i;++j) {
            const auto& a=layout.entries[j];
            if(sameRegisterBank(e.type,a.type) && e.space==a.space && overlaps(e.visibility,a.visibility) && e.slot<a.slot+a.count && a.slot<e.slot+e.count)return bad();
        }
    }
    for(size_t i=0;i<layout.samplers.size();++i) {
        const auto& s=layout.samplers[i];
        const bool validAddress = s.address>=SamplerAddress::Clamp && s.address<=SamplerAddress::Border;
        const bool validMip = s.mipFilter==SamplerMipFilter::Nearest || s.mipFilter==SamplerMipFilter::Linear;
        const bool validBorder = s.borderColor>=SamplerBorderColor::TransparentBlack && s.borderColor<=SamplerBorderColor::OpaqueWhite;
        const bool validCompare = s.compareOp>=SamplerCompareOp::None && s.compareOp<=SamplerCompareOp::Always;
        const bool validAniso = s.maxAnisotropy>=1u && s.maxAnisotropy<=16u;
        const bool validLod = std::isfinite(s.mipLodBias) && std::isfinite(s.minLod) && std::isfinite(s.maxLod) && s.minLod<=s.maxLod;
        if(s.slot>=16 || s.space>=0xfffffff0u || !valid(s.visibility) ||
           (s.filter!=SamplerFilter::Point && s.filter!=SamplerFilter::Linear) ||
           !validAddress || !validMip || !validBorder || !validCompare || !validAniso || !validLod)return bad();
        for(size_t j=0;j<i;++j) {const auto& a=layout.samplers[j];if(a.slot==s.slot && a.space==s.space && overlaps(a.visibility,s.visibility))return bad();}
    }
    if(layout.pushConstants.size!=0u) {
        const auto& pc=layout.pushConstants;
        if(pc.size>128u || (pc.size%4u)!=0u || pc.slot>=14u || pc.space>=0xfffffff0u || !valid(pc.visibility))return bad();
        for(const auto& e:layout.entries) {
            if(e.type==BindingType::ConstantBuffer && e.space==pc.space && overlaps(e.visibility,pc.visibility) &&
               pc.slot>=e.slot && pc.slot<e.slot+e.count)return bad();
        }
    }
    return {};
}
}
