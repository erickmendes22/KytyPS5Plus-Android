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

#define EXIT(...) std::abort()
namespace Common::PerfStats { bool Enabled() { return false; } }
namespace Libs::Graphics {
using ImageId = unsigned;
namespace UfcPerf {
enum class FastPath { UniqueImageOwner };
void NoteFastPath(FastPath) {}
}
namespace Prospero { enum class BufferFormat { k8UInt }; }
struct Range {
    uint64_t address=0, size=0;
    bool operator==(const Range&) const = default;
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
    bool depth=false, stencil=false;
    bool IsDepth() const { return depth; }
    bool HasStencil() const { return stencil; }
    bool HasMetadata() const { return metadata.compression != 0; }
};
namespace VideoOutCompression { constexpr unsigned Uncompressed = 0; }
struct Image {
    ImageInfo info;
    ImageId depth_id=0;
    bool registered=true, dirty=false, cpu=false;
    uint64_t gpu_write_order=0, tick_accessed_last=0;
    struct Usage { bool render_target=false; } usage;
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
        struct View { uint32_t base_layer=0, base_level=0, level_count=1, layer_count=1; } view_info;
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
    Overlap ResolveOverlap(const ImageInfo&,BindingType,ImageId,ImageId) { return {}; }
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
    TextureCache untouched;
    desc.info.depth=true;
    const auto depth=untouched.Add({desc.info});
    assert(untouched.FindImage(desc,false,&hint)==depth && !hint.image);
}
'''

def main():
    source = (ROOT / "src/graphics/host_gpu/renderer/cache/textureCache.cpp").read_text()
    start = source.index("ImageId TextureCache::FindImage(ImageDesc& desc")
    end = source.index("\nvoid TextureCache::UpdateImage", start)
    body = source[start:end]
    assert body.strip().endswith("}")
    with tempfile.TemporaryDirectory() as tmp:
        cpp = Path(tmp) / "test.cpp"
        binary = Path(tmp) / "test"
        for expected_pass, code in ((True, body), (False, body.replace(" && hint->registration_epoch == epoch", ""))):
            assert expected_pass or code != body
            cpp.write_text(SHIM + code + TEST)
            subprocess.run([*shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O2",
                            "-I", str(ROOT / "src"), str(cpp), "-o", str(binary)], check=True)
            result = subprocess.run([binary], cwd=tmp, capture_output=True)
            assert (result.returncode == 0) == expected_pass, result.stderr.decode()
            if not expected_pass:
                assert b"FindImage(desc,false,&hint)==rival" in result.stderr
    print("PASS: exact image owner reuse, registration and ownership changes, capacity and depth controls")


if __name__ == "__main__":
    main()
