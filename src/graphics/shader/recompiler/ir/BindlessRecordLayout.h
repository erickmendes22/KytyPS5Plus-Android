#pragma once
#include <algorithm>
#include <cstdint>

namespace Libs::Graphics::ShaderRecompiler::IR {
// Shared guest record geometry, preserving the exact GPU key. The parent
// record holds either the T# itself or a pointer to a bounded T# array.
struct BindlessRecordLayout {
    uint32_t stride=32;
    uint32_t descriptor_bytes=32;
    uint32_t child_count=1;
    uint32_t child_stride=0;
    uint32_t child_offset=0;
    bool pointer=false;

    bool operator==(const BindlessRecordLayout&) const = default;
    [[nodiscard]] constexpr uint32_t ParentBytes() const {
        return pointer ? 8u : descriptor_bytes;
    }
    [[nodiscard]] constexpr bool Valid() const {
        return (descriptor_bytes==16u || descriptor_bytes==32u) &&
            stride>=ParentBytes() && (stride&3u)==0u &&
            child_count!=0u && (pointer || child_count==1u) &&
            (!pointer || ((child_offset&3u)==0u &&
             (child_count==1u || (child_stride>=descriptor_bytes && (child_stride&3u)==0u))));
    }
    [[nodiscard]] constexpr uint64_t ParentCount(uint64_t size,uint32_t offset) const {
        return !Valid() || size<offset || size-offset<ParentBytes() ? 0u :
            1u+(size-offset-ParentBytes())/stride;
    }
    [[nodiscard]] constexpr uint32_t KeyCount(uint64_t size,uint32_t offset,
                                             uint64_t parent_limit=UINT64_MAX) const {
        constexpr uint64_t MaxKeys=1u<<18u;
        const auto parents=std::min(ParentCount(size,offset),parent_limit);
        // Refuse an unrepresentable table rather than silently wrap/truncate.
        return child_count==0u || parents>MaxKeys/child_count ? 0u :
            static_cast<uint32_t>(parents*child_count);
    }
    [[nodiscard]] constexpr bool ParentAddress(uint64_t base,uint32_t offset,
                                                uint32_t key,uint64_t* address) const {
        if(!Valid() || address==nullptr) return false;
        const auto delta=uint64_t{key/child_count}*stride+offset;
        if(delta>UINT64_MAX-base || ParentBytes()>UINT64_MAX-base-delta) return false;
        *address=base+delta;
        return true;
    }
    [[nodiscard]] constexpr bool ChildAddress(uint64_t base,uint32_t key,
                                               uint64_t* address) const {
        if(!Valid() || !pointer || base==0 || address==nullptr) return false;
        const auto delta=uint64_t{key%child_count}*child_stride+child_offset;
        if(delta>UINT64_MAX-base || descriptor_bytes>UINT64_MAX-base-delta) return false;
        *address=base+delta;
        return true;
    }
};
}
