#!/usr/bin/env python3
"""Exercise TextureCache::FindImage with modeled registration and GPU owner changes."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SHIM = r'''
#include "graphics/host_gpu/renderer/cache/gpuImagePublishPolicy.h"
#include "graphics/host_gpu/renderer/image/viewPlacementPolicy.h"
#include <algorithm>
#include <cassert>
#include <atomic>
#include <compare>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>
#include "graphics/host_gpu/renderer/demonsCounterImagePolicy.h"

#define EXIT(...) std::abort()
namespace Common::PerfStats { bool Enabled() { return false; } }
namespace Libs::Graphics {
using ImageId = unsigned;
namespace UfcPerf {
enum class FastPath { UniqueImageOwner };
void NoteFastPath(FastPath) {}
}
namespace Prospero { enum class BufferFormat { k8UInt }; }
namespace DemonsPcRenderParity { bool enabled=true; bool Enabled() { return enabled; } }
namespace vk::ImageAspectFlagBits { constexpr unsigned eStencil=2,eDepth=1; }
namespace vk {
using ImageAspectFlags=unsigned;
enum class Format { eUndefined, eR32Sfloat, eD32Sfloat, eR32Uint, eD16Unorm, eR16Unorm, eD32SfloatS8Uint, eR8Uint, eR8Unorm, eS8Uint };
}
unsigned FullAspectMask(vk::Format f) {
    return f==vk::Format::eD32Sfloat ? 1 : f==vk::Format::eD32SfloatS8Uint ? 3 : 4;
}
struct Range {
    uint64_t address=0, size=0;
    bool operator==(const Range&) const = default;
    uint64_t End() const { return address+size; }
    bool Valid() const { return size && End()>address; }
    bool Empty() const { return size == 0; }
};
struct Extent {
    unsigned width=1,height=1,depth=1;
    bool operator==(const Extent&) const = default;
};
struct Resources { unsigned levels=1,layers=1; auto operator<=>(const Resources&) const = default; };
struct ImageInfo {
    Range data;
    Extent extent;
    Resources resources;
    unsigned pixel_format=0, type=0, samples=1, tile_mode=0, bytes_per_block=4;
    Prospero::BufferFormat guest_format{};
    struct Metadata { unsigned compression=0; } metadata;
    bool depth=false, has_stencil=false; Range stencil;
    bool IsDepth() const { return depth; }
    bool HasStencil() const { return has_stencil; }
    bool HasMetadata() const { return metadata.compression != 0; }
};
namespace VideoOutCompression { constexpr unsigned Uncompressed = 0; }
struct Image {
    ImageInfo info;
    ImageId depth_id=0;
    bool registered=true, dirty=false, cpu=false;
    uint64_t gpu_write_order=0, tick_accessed_last=0;
    void NormalizeViewFormatAspect(vk::Format&, vk::ImageAspectFlags&) const;
    struct Backing { vk::Format format{}; void* image=reinterpret_cast<void*>(1); } backing;
    struct Binding { bool needs_rebind=false; } binding;
    std::vector<ImageId> stencil_ids;
    struct Usage { bool storage=false,render_target=false; } usage;
    bool SafeToDownload() const { return !cpu; }
    bool IsGpuModified() const { return dirty; }
    bool IsCpuDirty() const { return cpu; }
    bool IsBufferModified() const { return false; }
    void MarkBufferModified() {}
};
struct TextureCache;
namespace BcAlias {
bool Matches(const ImageInfo&,const ImageInfo&) { return false; }
void Resolve(TextureCache&,ImageId,ImageId) { std::abort(); }
}
bool SameBacking(const ImageInfo& a,const ImageInfo& b,bool exact) {
    return a.data==b.data && a.extent==b.extent && (!exact || a.pixel_format==b.pixel_format);
}
bool IsSupportedSampledDepthFormat(unsigned,unsigned) { return false; }
void NoteRecreate(const char*,const ImageInfo&,const ImageInfo&) {}
bool ViewPlacementEnabled() { return true; }

struct TextureCache {
    enum class BindingType { Texture, Storage, RenderTarget, DepthTarget, VideoOut };
    struct ImageDesc {
        ImageInfo info;
        struct View { vk::Format format{}; uint32_t aspect=0,base_layer=0, base_level=0, level_count=1, layer_count=1; } view_info;
        BindingType type=BindingType::Texture;
    };
    struct UniqueImageHint { ImageId image=0; uint64_t registration_epoch=0; };
    std::mutex m_lock;
    std::atomic<uint64_t> m_image_registration_epoch{1};
    struct Slots : std::map<ImageId,Image> {
        Image* try_get(ImageId id) { auto it=find(id); return it==end()?nullptr:&it->second; }
    } m_slot_images;
    struct Scheduler {
        struct Command { bool IsInvalid() const { return false; } } command;
        Command& Current() { return command; }
        uint64_t CurrentTick() { return 42; }
    } m_scheduler;
    struct Buffers { bool HasGpuDirtyBytes(uint64_t,uint64_t) { return false; } } m_buffer_cache;
    using ImageIds=std::vector<ImageId>;
    unsigned searches=0,touches=0,materializations=0;
    ImageId FindImage(ImageDesc&,bool=false,UniqueImageHint* =nullptr);
    const char* DeferredImageRefusal(const ImageDesc&,bool);
    void ValidateImageDesc(ImageDesc&) {}
    ImageId GetNullImage(ImageDesc&) { return 0; }
    ImageIds FindImagesInRegion(uint64_t address,uint64_t size,bool) {
        ++searches;
        ImageIds ids;
        for (const auto& [id,image]:m_slot_images) {
            const auto range=image.info.data;
            if(image.registered && range.address<address+size && address<range.address+range.size)
                ids.push_back(id);
        }
        return ids;
    }
    struct Overlap { ImageId image=0; int32_t mip=-1,layer=-1; };
    Overlap ResolveOverlap(const ImageInfo&,BindingType,ImageId,ImageId,bool* pure=nullptr) { if(pure)*pure=false; return {}; }
    void PlaceBindingView(ImageDesc&,ImageId,bool,int32_t&,int32_t&) {}
    ImageId Add(Image image) {
        const auto id=m_slot_images.empty()?1:m_slot_images.rbegin()->first+1;
        m_slot_images.emplace(id,image);
        ++m_image_registration_epoch;
        return id;
    }
    ImageId InsertImage(const ImageInfo& info,ImageId,bool) { return Add({info}); }
    void FreeImage(ImageId id) { m_slot_images.erase(id); ++m_image_registration_epoch; }
    void TouchImage(Image&) { ++touches; }
    void MaterializeColorClear(ImageId,ImageDesc&,uint32_t) { ++materializations; }
};
'''

TEST = r'''
}
int main() {
    using namespace Libs::Graphics;
    TextureCache c;
    TextureCache::ImageDesc desc{.info={.data={0x1000,0x4000}}};
    TextureCache::UniqueImageHint hint;
    const auto first=c.Add({desc.info});
    assert(c.FindImage(desc,false,&hint)==first && hint.image==first && c.searches==1);
    assert(c.FindImage(desc,false,&hint)==first && c.searches==1);
    c.m_slot_images[first].cpu=true;
    assert(c.FindImage(desc,false,&hint)==first && c.searches==1);
    c.m_slot_images[first].cpu=false;
    assert(c.touches==3 && c.materializations==3 && c.m_slot_images[first].tick_accessed_last==42);
    const auto rival=c.Add({desc.info});
    c.m_slot_images[rival].dirty=true;
    c.m_slot_images[rival].gpu_write_order=8;
    assert(c.FindImage(desc,false,&hint)==rival && hint.image==0 && c.searches==2);
    c.m_slot_images[first].dirty=true;
    c.m_slot_images[first].gpu_write_order=9;
    assert(c.FindImage(desc,false,&hint)==first && hint.image==0 && c.searches==3);
    c.FreeImage(rival);
    assert(c.FindImage(desc,false,&hint)==first && hint.image==first && c.searches==4);
    c.m_slot_images[first].info.resources.levels=1;
    desc.info.resources.levels=2;
    c.FindImage(desc,false,&hint);
    assert(c.searches==5 && hint.image==0);
    // Reuse the address/size pairs from #820 with a modeled live plane
    // and test the normal selected image against the production preflight.
    for(auto [address,size]:{std::pair{0x285b80000ull,3932160u},std::pair{0x2831e0000ull,1835008u}}){
        TextureCache tc; TextureCache::ImageDesc stencil_desc{};
        stencil_desc.info.data={address,size};stencil_desc.info.bytes_per_block=1;
        Image depth{};depth.info.data={address-size,size};depth.info.depth=true;
        const auto parent=tc.Add(depth);
        Image plane{};plane.info=stencil_desc.info;plane.depth_id=parent;
        const auto id=tc.Add(plane);tc.m_slot_images[parent].stencil_ids.push_back(id);
        assert(tc.FindImage(stencil_desc,false)==id);
        assert(!tc.DeferredImageRefusal(stencil_desc,false));
        tc.m_slot_images[id].cpu=true;assert(tc.DeferredImageRefusal(stencil_desc,false));tc.m_slot_images[id].cpu=false;
        tc.m_slot_images[parent].binding.needs_rebind=true;assert(tc.DeferredImageRefusal(stencil_desc,false));
        tc.m_slot_images[parent].binding.needs_rebind=false;
        tc.m_slot_images[parent].stencil_ids.clear();assert(tc.DeferredImageRefusal(stencil_desc,false));
    }
    for (const auto [address,size] : {std::pair{0x282b60000ull,6815744u},std::pair{0x284c80000ull,15728640u}}) {
        for (const auto native : {vk::Format::eD32Sfloat,vk::Format::eD32SfloatS8Uint}) {
            TextureCache tc; TextureCache::ImageDesc view{};
            view.info.data={address,size}; view.view_info.format=vk::Format::eR32Sfloat;
            view.view_info.aspect=4;
            Image owner{}; owner.info=view.info; owner.info.depth=true; owner.backing.format=native;
            const auto id=tc.Add(owner);
            auto& live=tc.m_slot_images[id];
            auto fmt=view.view_info.format; auto aspect=view.view_info.aspect;
            live.NormalizeViewFormatAspect(fmt,aspect);
            assert(fmt==native && aspect==vk::ImageAspectFlagBits::eDepth);
            assert(!tc.DeferredImageRefusal(view,false));
            view.view_info.format=vk::Format::eR8Uint; assert(tc.DeferredImageRefusal(view,false));
            view.view_info.format=vk::Format::eR32Sfloat;
            live.cpu=true; assert(tc.DeferredImageRefusal(view,false)); live.cpu=false;
            view.type=TextureCache::BindingType::Storage; assert(tc.DeferredImageRefusal(view,false));
            view.type=TextureCache::BindingType::Texture;
            DemonsPcRenderParity::enabled=false; assert(tc.DeferredImageRefusal(view,false));
            DemonsPcRenderParity::enabled=true;
            live.info.has_stencil=true; live.info.stencil={address+2048,4096};
            assert(tc.DeferredImageRefusal(view,false));
        }
    }
    TextureCache untouched;
    desc.info.depth=true;
    const auto depth=untouched.Add({desc.info});
    assert(untouched.FindImage(desc,false,&hint)==depth && !hint.image);
}
'''

def main():
    source = (ROOT / "src/graphics/host_gpu/renderer/cache/textureCache.cpp").read_text()
    start = source.index("template<class ImageDescT>\nstatic bool MatchesStencilPlane")
    end = source.index("\nvoid TextureCache::UpdateImage", start)
    gate = source[source.index("const char* TextureCache::DeferredImageRefusal"):source.index("bool TextureCache::HasCachedImageOverlap")]
    image = (ROOT / "src/graphics/host_gpu/renderer/image/imageView.cpp").read_text()
    header = (ROOT / "src/graphics/host_gpu/renderer/image/imageView.h").read_text()
    compat = header[header.index("[[nodiscard]] inline bool IsFormatDepthCompatible"):header.index("} // namespace ImageViewOps")]
    stencil = image[image.index("[[nodiscard]] bool IsStencilViewFormat"):image.index("[[nodiscard]] bool IsValidViewType")]
    normalize = image[image.index("void Image::NormalizeViewFormatAspect"):image.index("vk::ImageView Image::FindView(const ImageViewInfo&")]
    body = "namespace ImageViewOps {" + compat + "}\n" + stencil + normalize + source[start:end] + gate
    assert body.strip().endswith("}")
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "test.cpp"
        binary = Path(tmp) / "test"
        for expected_pass, code in ((True, body), (False, body.replace("selected->NormalizeViewFormatAspect(format, aspect);", "")), (False, body.replace(" && hint->registration_epoch == epoch", ""))):
            assert expected_pass or code != body
            cpp.write_text(SHIM + code + TEST)
            subprocess.run([*shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O2",
                            "-I", str(ROOT / "src"), str(cpp), "-o", str(binary)], check=True)
            result = subprocess.run([binary], cwd=tmp, capture_output=True)
            assert (result.returncode == 0) == expected_pass, result.stderr.decode()
            if not expected_pass and "selected->NormalizeViewFormatAspect(format, aspect);" not in code:
                assert b"!tc.DeferredImageRefusal(view,false)" in result.stderr
            elif not expected_pass:
                assert b"FindImage(desc,false,&hint)==rival" in result.stderr
    print("PASS: exact image owner reuse, registration and ownership changes, capacity and depth controls")


if __name__ == "__main__":
    main()
