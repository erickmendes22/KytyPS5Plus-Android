#!/usr/bin/env python3
"""Exercise the real texture-cache query bodies with host-only image mocks.

    python3 tests/manual/empty_image_range_cache_test.py [--cxx g++]
    python3 tests/manual/empty_image_range_cache_test.py --benchmark --baseline OLD_TEXTURE_CACHE_CPP

Only the standard library and a C++20 compiler are required. The helper is
included directly; both production function bodies and the shared hint/epoch
declarations are extracted with explicit adjacent boundaries. No implementation
of those functions is copied into the fixture. A byte-ownership oracle is
independent of the interval queries used by the mock image index.

The mock covers registration/geometry epochs, clean/GPU-owned images, publication
selection, cache sharing and invalid input. It does not validate Vulkan, guest
address folding, driver visibility, concurrent renderer execution or gameplay.
The production page-index/inline-owner containers are also included, with only
their fatal assertion handler stubbed. Optional timings compare actual old/new
query bodies over the same host fixture; they measure host control flow, not
device performance or expected FPS.
Two temporary source mutations must fail: treating clean images as absent and
stamping a completed proof with a newer epoch. Production files stay untouched.
"""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


PREFIX = r'''
#include "graphics/host_gpu/renderer/cache/emptyImageRangeCache.h"
#include "graphics/host_gpu/renderer/cache/gpuImagePublishPolicy.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "page_index.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <random>
#include <vector>

void Check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
namespace Kernel::AddressFold { uint64_t Fold(uint64_t address) { return address; } }
namespace Libs::Graphics {
using ImageId = unsigned;
enum class VideoOutCompression { Uncompressed };
struct GuestRange {
    uint64_t address = 0, size = 0;
    bool Valid() const { return address && size && address < (1ull << 44) && size <= (1ull << 44) - address; }
};
struct ImageInfo {
    GuestRange data;
    unsigned samples = 1;
    struct { VideoOutCompression compression = VideoOutCompression::Uncompressed; } metadata;
};
struct Image {
    ImageInfo info;
    bool registered = true, gpu = false, cpu = false, buffer = false;
    ImageId depth_id = 0;
    uint64_t gpu_write_order = 1;
    struct { unsigned format = 1, samples = 1; } backing;
    bool Overlaps(uint64_t a, uint64_t n, bool) const {
        return a < info.data.address + info.data.size && info.data.address < a + n;
    }
    bool IsGpuModified() const { return gpu; }
    bool IsCpuDirty() const { return cpu; }
    bool IsBufferModified() const { return buffer; }
    bool SafeToDownload() const { return gpu && !cpu && !buffer; }
};
struct Slots {
    std::vector<Image> data{1};
    Image* try_get(ImageId id) { return id && id < data.size() ? &data[id] : nullptr; }
    Image& operator[](ImageId id) { return data[id]; }
};
struct CountedLock {
    std::mutex mutex;
    uint64_t acquisitions = 0;
    void lock() { mutex.lock(); ++acquisitions; }
    void unlock() { mutex.unlock(); }
};
using ImageIds = InlinePageOwnerList<ImageId,16>;
using ImagePageTable = MultiLevelPageTable<ImageIds,20,44,14>;
class TextureCache;
namespace BcAlias { bool Publish(TextureCache&, Image&); }
class TextureCache {
public:
    struct GpuImagePublication {
        const char* failure = nullptr;
        uint64_t owner_address = 0, owner_size = 0;
        uint32_t format = 0, samples = 0;
    };
    CountedLock m_lock;
    Slots m_slot_images;
    ImagePageTable m_image_page_table;
    unsigned publications = 0, refreshes = 0;
    uint64_t published_order = 0;
    bool publish_allowed = true;
    std::optional<GuestRange> inject_after_query;
    __attribute__((noinline)) bool HasCachedImageOverlap(uint64_t, uint64_t);
    __attribute__((noinline)) bool PublishGpuImageForIndirectArgs(uint64_t, uint64_t, GpuImagePublication* = nullptr);
    static bool SameBacking(const ImageInfo& a, const ImageInfo& b, bool) {
        return a.data.address == b.data.address && a.data.size == b.data.size;
    }
    void RefreshImage(ImageId id) { ++refreshes; m_slot_images[id].cpu = m_slot_images[id].buffer = false; }
    ImageIds FindImagesInRegion(uint64_t a, uint64_t n, bool) {
        ImageIds result;
        ImagePageTable::PageRange pages;
        if (!ImagePageTable::TryGetPageRange(a, n, pages)) return result;
        for (auto page = pages.first; page < pages.last_exclusive; ++page) {
            const auto* ids = m_image_page_table.Find(page);
            if (!ids) continue;
            for (auto id : *ids) {
                auto* image = m_slot_images.try_get(id);
                if (image && image->Overlaps(a, n, false) && !result.Contains(id)) result.push_back(id);
            }
        }
        if (inject_after_query) {
            // Deliberately inject a topology transition at the response boundary
            // to verify the epoch tag. This is not a renderer concurrency model.
            Image image; image.info.data = *inject_after_query;
            inject_after_query.reset(); m_slot_images.data.push_back(image);
            Reindex(); InvalidateEmptyPages();
        }
        return result;
    }
    void Reindex() {
        m_image_page_table = ImagePageTable{};
        for (ImageId id = 1; id < m_slot_images.data.size(); ++id) {
            const auto& image = m_slot_images[id];
            if (!image.registered) continue;
            ImagePageTable::PageRange r;
            Check(ImagePageTable::TryGetPageRange(image.info.data.address, image.info.data.size, r), "fixture range");
            for (auto p = r.first; p < r.last_exclusive; ++p) m_image_page_table[p].push_back(id);
        }
    }
    ImageId Register(uint64_t a, uint64_t n, bool gpu = false) {
        std::scoped_lock lock{m_lock};
        Image image; image.info.data = {a, n}; image.gpu = gpu;
        m_slot_images.data.push_back(image); Reindex(); InvalidateEmptyPages();
        return static_cast<ImageId>(m_slot_images.data.size() - 1);
    }
    void Unregister(ImageId id) {
        std::scoped_lock lock{m_lock};
        m_slot_images[id].registered = false; Reindex(); InvalidateEmptyPages();
    }
    void Resize(ImageId id, uint64_t a, uint64_t n) {
        std::scoped_lock lock{m_lock};
        // The stencil path invalidates before replacing info under the same lock.
        InvalidateEmptyPages(); m_slot_images[id].info.data = {a, n}; Reindex();
    }
'''

SUFFIX = r'''
};
namespace BcAlias {
bool Publish(TextureCache& cache, Image& image) {
    ++cache.publications; cache.published_order=image.gpu_write_order; return cache.publish_allowed;
}
}
'''

TESTS = r'''
void RunTests(bool fast) {
    int owner1 = 0, owner2 = 0;
    EmptyImageRangeCache hints;
    Check(hints.Observe(&owner1, 9, 4092, 8) == EmptyImageRangeCache::Observation::First, "cold admission");
    Check(!hints.Contains(&owner1, 9, 4092, 8), "first observation became a proof");
    Check(hints.Observe(&owner1, 9, 4092, 8) == EmptyImageRangeCache::Observation::Repeated, "repeated admission");
    hints.Decline(&owner1, 9, 4092, 8);
    Check(hints.Observe(&owner1, 9, 4092, 8) == EmptyImageRangeCache::Observation::First, "failed geometry retried indefinitely");
    Check(!hints.Contains(&owner1, 9, 4092, 8), "occupied observation became negative proof");
    Check(hints.Observe(&owner1, 10, 4092, 8) == EmptyImageRangeCache::Observation::First, "decline survived epoch change");
    const auto max = std::numeric_limits<uint64_t>::max();
    for (auto [a, n] : std::array<std::pair<uint64_t, uint64_t>, 6>{{{0,4},{1,0},{1,65},{max,1},{max-3,4},{1,max}}}) {
        hints.Remember(&owner1, 7, a, n);
        Check(!hints.Contains(&owner1, 7, a, n), "invalid or oversized range admitted");
    }
    for (auto [a, n] : std::array<std::pair<uint64_t, uint64_t>, 5>{{{1,1},{4092,4},{4080,64},{max-64,64},{max-4,4}}}) {
        hints.Remember(&owner1, 7, a, n);
        Check(hints.Contains(&owner1, 7, a, n), "valid exact span lost");
        Check(!hints.Contains(&owner2, 7, a, n), "proof crossed owners");
        Check(!hints.Contains(&owner1, 8, a, n), "proof crossed epochs");
        Check(!hints.Contains(&owner1, 7, a, n+1), "proof expanded its size");
        Check(!hints.Contains(&owner1, 7, a+1, n), "proof expanded its address");
    }
    constexpr uint64_t base = 0x200000000ull;
    TextureCache cache;
    cache.Register(base+256, 64);
    Check(!cache.HasCachedImageOverlap(base+32, 4), "neighbor overlaps disjoint span");
    auto locks = cache.m_lock.acquisitions;
    Check(!cache.HasCachedImageOverlap(base+32, 4), "negative replay changed result");
    Check(cache.m_lock.acquisitions == locks, "exact negative did not bypass lookup");
    TextureCache::GpuImagePublication details;
    Check(!cache.PublishGpuImageForIndirectArgs(base+32, 4, &details), "negative range published");
    if (fast) Check(cache.m_lock.acquisitions == locks, "Has -> Publish proof not shared");
    Check(details.failure == nullptr, "negative hint changed publication detail");
    Check(!cache.PublishGpuImageForIndirectArgs(base+64, 8), "neighbor published");
    Check(!cache.PublishGpuImageForIndirectArgs(base+64, 8), "repeated neighbor published");
    locks = cache.m_lock.acquisitions;
    Check(!cache.HasCachedImageOverlap(base+64, 8), "Publish -> Has result");
    if (fast) Check(cache.m_lock.acquisitions == locks, "Publish -> Has proof not shared");
    auto added = cache.Register(base+32, 4);
    Check(cache.HasCachedImageOverlap(base+32, 4), "registration failed to invalidate exact proof");
    Check(!cache.PublishGpuImageForIndirectArgs(base+32, 4), "clean image published");
    Check(!cache.PublishGpuImageForIndirectArgs(base+32, 4), "repeated clean image published");
    Check(cache.HasCachedImageOverlap(base+32, 4), "clean image admitted as empty geometry");
    cache.m_slot_images[added].gpu = true; // Content changes do NOT change registration epoch.
    Check(cache.PublishGpuImageForIndirectArgs(base+32, 4), "clean-to-GPU transition hidden by proof");
    cache.Unregister(added);
    Check(!cache.HasCachedImageOverlap(base+32, 4), "unregistered owner still overlaps");
    cache.Resize(1, base+32, 64);
    Check(cache.HasCachedImageOverlap(base+32, 4), "stencil/resize invalidation lost");

    TextureCache empty;
    Check(!empty.HasCachedImageOverlap(base+32, 4), "empty page result");
    locks = empty.m_lock.acquisitions;
    Check(!empty.HasCachedImageOverlap(base+128, 64), "empty-page hit result");
    Check(empty.m_lock.acquisitions == locks, "empty page stopped being first fast path");
    Check(!TextureCache::EmptyRangeHints().Contains(&empty, empty.m_image_registration_epoch.load(), base+128, 64),
          "empty-page hit unnecessarily filled range cache");
    empty.Register(base+128, 64);
    Check(empty.HasCachedImageOverlap(base+128, 64), "registration failed to invalidate page proof");

    for (uint64_t boundary : {base+4096, base+(1u<<20)}) {
        TextureCache cross;
        const auto q = boundary-32;
        cross.Register(q-64, 16); // Adjacent, never overlapping.
        Check(!cross.HasCachedImageOverlap(q,64), "cross-boundary negative result");
        locks = cross.m_lock.acquisitions;
        Check(!cross.HasCachedImageOverlap(q,64), "cross-boundary replay result");
        Check(cross.m_lock.acquisitions == locks, "cross-boundary proof not cached");
        auto first = cross.Register(q, 1);
        Check(cross.HasCachedImageOverlap(q,64), "first half overlap missed");
        cross.Unregister(first);
        auto last = cross.Register(q+63, 1);
        Check(cross.HasCachedImageOverlap(q,64), "last half overlap missed");
        Check(!cross.PublishGpuImageForIndirectArgs(q,64), "partial clean image published");
        Check(cross.HasCachedImageOverlap(q,64), "cross-boundary clean owner cached as empty");
        cross.Unregister(last);
        cross.Register(q+64, 1);
        Check(!cross.HasCachedImageOverlap(q,64), "half-open upper boundary overlaps");
    }

    alignas(TextureCache) std::byte storage[sizeof(TextureCache)];
    auto* first = new (storage) TextureCache;
    first->Register(base+256,64);
    Check(!first->HasCachedImageOverlap(base+32,4), "first lifetime probe");
    const auto old_epoch = first->m_image_registration_epoch.load();
    first->~TextureCache();
    auto* second = new (storage) TextureCache;
    Check(second->m_image_registration_epoch.load() != old_epoch, "owner address reuse retained epoch");
    second->Register(base+32,4);
    Check(second->HasCachedImageOverlap(base+32,4), "proof survived owner lifetime");
    second->~TextureCache();

    // A proof completed with an old epoch must not be relabeled with the new one.
    TextureCache changed;
    const auto before = changed.m_image_registration_epoch.load();
    changed.Register(base+32,4);
    TextureCache::EmptyRangeHints().Remember(&changed,before,base+32,4);
    Check(changed.HasCachedImageOverlap(base+32,4), "old proof acquired current registration epoch");

    TextureCache has_transition;
    has_transition.Register(base+256,64);
    has_transition.inject_after_query = GuestRange{base+32,4};
    Check(!has_transition.HasCachedImageOverlap(base+32,4), "response-boundary Has fixture");
    Check(has_transition.HasCachedImageOverlap(base+32,4), "Has relabeled an old exact proof with a new epoch");
    TextureCache publish_transition;
    const auto cross_query = base+(1u<<20)-32;
    Check(!publish_transition.PublishGpuImageForIndirectArgs(cross_query,64), "cold transition fixture");
    publish_transition.inject_after_query = GuestRange{cross_query,64};
    Check(!publish_transition.PublishGpuImageForIndirectArgs(cross_query,64), "response-boundary Publish fixture");
    Check(publish_transition.HasCachedImageOverlap(cross_query,64), "Publish relabeled an old proof with a new epoch");

    for (auto [a,n] : std::array<std::pair<uint64_t,uint64_t>,4>{{{0,4},{base,0},{max-3,4},{base,max}}}) {
        Check(cache.HasCachedImageOverlap(a,n), "invalid overlap was not conservative");
        Check(!cache.PublishGpuImageForIndirectArgs(a,n), "invalid publication accepted");
    }

    // Explicit aliases and publication effects supplement the disjoint byte oracle.
    TextureCache aliases;
    const auto older=aliases.Register(base,16,true), newer=aliases.Register(base,16,true);
    aliases.m_slot_images[older].gpu_write_order=3;
    aliases.m_slot_images[newer].gpu_write_order=9;
    details={};
    Check(aliases.PublishGpuImageForIndirectArgs(base,16,&details),"exact alias publication");
    Check(aliases.publications==1 && aliases.published_order==9 && details.failure==nullptr &&
          details.owner_address==base && details.owner_size==16,"latest writer selection/details changed");
    aliases.m_slot_images[older].gpu_write_order=10; // No topology change.
    Check(aliases.PublishGpuImageForIndirectArgs(base,16,&details) && aliases.published_order==10,
          "positive geometry incorrectly memoized the selected writer");
    aliases.m_slot_images[newer].gpu_write_order=10;
    Check(!aliases.PublishGpuImageForIndirectArgs(base,16,&details) &&
          details.failure && std::strcmp(details.failure,"conflicting_owners")==0 && aliases.publications==2,
          "equal-order alias conflict or early return changed");
    TextureCache overlapping;
    overlapping.Register(base,32,true); overlapping.Register(base+4,32,true);
    details={};
    Check(!overlapping.PublishGpuImageForIndirectArgs(base+8,16,&details) &&
          details.failure && std::strcmp(details.failure,"conflicting_owners")==0 && overlapping.publications==0,
          "nonexact overlapping owners were arbitrarily ordered");
    TextureCache stencil;
    const auto plane=stencil.Register(base,16,true);
    stencil.m_slot_images[plane].depth_id=1;
    details={};
    Check(!stencil.PublishGpuImageForIndirectArgs(base,16,&details) && details.failure &&
          std::strcmp(details.failure,"stencil_alias")==0 && stencil.publications==0 &&
          stencil.HasCachedImageOverlap(base,16),"stencil alias was published or cached as absent");
    TextureCache partial;
    partial.Register(base+8,8,true); details={};
    Check(!partial.PublishGpuImageForIndirectArgs(base,32,&details) && details.failure &&
          std::strcmp(details.failure,"range_not_covered")==0 && partial.publications==0,
          "partial range publication or failure details changed");
    TextureCache refresh;
    const auto dirty=refresh.Register(base,16,true);
    refresh.m_slot_images[dirty].cpu=refresh.m_slot_images[dirty].buffer=true;
    details={};
    Check(refresh.PublishGpuImageForIndirectArgs(base,16,&details) && refresh.refreshes==1 &&
          refresh.publications==1 && details.failure==nullptr,"refresh/publication ordering changed");
    refresh.m_slot_images[dirty].cpu=true; refresh.m_slot_images[dirty].info.samples=2;
    Check(!refresh.PublishGpuImageForIndirectArgs(base,16,&details) && details.failure &&
          std::strcmp(details.failure,"owner_cpu_dirty")==0 && refresh.refreshes==1 && refresh.publications==1,
          "unsafe owner was published");
    refresh.m_slot_images[dirty].cpu=false; refresh.publish_allowed=false;
    Check(!refresh.PublishGpuImageForIndirectArgs(base,16,&details) && details.failure &&
          std::strcmp(details.failure,"unsupported_readback")==0 && refresh.publications==2,
          "failed publication result/details changed");

    // Independent oracle: enumerate ownership of individual bytes, not interval tests.
    constexpr uint64_t start = base + (1u<<20) - 32768;
    constexpr unsigned bytes = 65536;
    TextureCache random_cache;
    for (unsigned i=0;i<64;++i) random_cache.Register(start+i*512+128,32,i&1);
    std::vector<ImageId> byte_owner(bytes);
    std::mt19937 rng(0x801cace);
    unsigned comparisons = 0;
    for (unsigned round=0;round<800;++round) {
        const ImageId id = 1 + rng()%64;
        auto& image = random_cache.m_slot_images[id];
        image.gpu = (rng()&1) != 0;
        image.registered = (rng()%4) != 0;
        random_cache.Resize(id, start+(id-1)*512+rng()%384, 1+rng()%128);
        std::fill(byte_owner.begin(),byte_owner.end(),0);
        for (ImageId j=1;j<random_cache.m_slot_images.data.size();++j) {
            const auto& item = random_cache.m_slot_images[j];
            if (!item.registered) continue;
            for (uint64_t b=0;b<item.info.data.size;++b) byte_owner[item.info.data.address-start+b]=j;
        }
        for (unsigned sample=0;sample<100;++sample) {
            const unsigned n=1+rng()%80, offset=rng()%(bytes-n);
            bool overlap=false;
            const ImageId owner=byte_owner[offset];
            bool publication=owner && random_cache.m_slot_images[owner].gpu;
            for (unsigned b=0;b<n;++b) {
                overlap |= byte_owner[offset+b]!=0;
                publication &= byte_owner[offset+b]==owner;
            }
            for (unsigned repeat=0;repeat<2;++repeat) {
                Check(random_cache.HasCachedImageOverlap(start+offset,n)==overlap,"byte oracle overlap mismatch");
                Check(random_cache.PublishGpuImageForIndirectArgs(start+offset,n)==publication,"byte oracle publication mismatch");
                comparisons+=2;
            }
        }
    }
    std::printf("empty_image_range_cache: %u byte-oracle comparisons + boundary/epoch/owner/publication cases passed (fast=%d)\n", comparisons,fast);
}
'''

BENCHMARK = r'''
template<class Cache> double BenchCold(bool publish) {
    constexpr uint64_t base=0x200000000ull;
    std::array<double,7> samples;
    for (auto& sample:samples) {
        Cache cache;
        cache.Register(base+4000,96);
        size_t positive=0;
        const auto begin=std::chrono::steady_clock::now();
        // Distinct byte addresses/sizes, all in a gap beside a clean image.
        for (unsigned i=0;i<7800;++i) {
            const uint64_t a=base+i%3900, n=1+i/3900;
            positive+=publish ? cache.PublishGpuImageForIndirectArgs(a,n) : cache.HasCachedImageOverlap(a,n);
        }
        sample=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-begin).count()/7800;
        Check(positive==0,"cold benchmark result changed");
    }
    std::sort(samples.begin(),samples.end()); return samples[samples.size()/2];
}
template<class Cache> double Bench(const std::vector<uint64_t>& queries, bool neighbor, bool publish, bool dense=false) {
    Cache cache;
    if (dense) {
        for (unsigned i=0;i<128;++i) cache.Register(0x200000000ull+i*256+128,64);
    } else {
        for (auto a:queries) if (neighbor) cache.Register((a&~uint64_t{255})+128,64);
    }
    for (auto a:queries) {
        if (publish) (void)cache.PublishGpuImageForIndirectArgs(a,4);
        else (void)cache.HasCachedImageOverlap(a,4);
    }
    std::array<double,7> samples;
    constexpr size_t rounds=300000;
    for (auto& sample:samples) {
        size_t positive=0;
        const auto begin=std::chrono::steady_clock::now();
        for (size_t i=0;i<rounds;++i) {
            const auto a=queries[i%queries.size()];
            positive+=publish ? cache.PublishGpuImageForIndirectArgs(a,4) : cache.HasCachedImageOverlap(a,4);
        }
        sample=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-begin).count()/rounds;
        Check(positive==0,"benchmark result changed");
    }
    std::sort(samples.begin(),samples.end()); return samples[samples.size()/2];
}
void RunBenchmarks() {
    constexpr uint64_t base=0x200000000ull;
    std::vector<uint64_t> thrash;
    for (unsigned i=0;i<128;++i) thrash.push_back(base+i*256+32);
    for (bool publish:{false,true}) {
        for (unsigned mode=0;mode<3;++mode) {
            const auto queries=mode==2 ? thrash : std::vector<uint64_t>{base+32};
            const bool neighbor=mode!=0;
            const double old_ns=Bench<BaselineTextureCache>(queries,neighbor,publish);
            const double new_ns=Bench<TextureCache>(queries,neighbor,publish);
            std::printf("host query benchmark %s %s: old=%.2f ns/query new=%.2f ns/query ratio=%.3f\n",
                publish?"Publish":"Has",mode==0?"empty-page-hit":mode==1?"neighbor-range-hit":"128-range-thrash",
                old_ns,new_ns,new_ns/old_ns);
        }
        const double cold_old=BenchCold<BaselineTextureCache>(publish), cold_new=BenchCold<TextureCache>(publish);
        std::printf("host query benchmark %s cold-distinct: old=%.2f ns/query new=%.2f ns/query delta=%.2f ns\n",
            publish?"Publish":"Has",cold_old,cold_new,cold_new-cold_old);
        const std::vector<uint64_t> middle{base+64*256+32};
        const double dense_old=Bench<BaselineTextureCache>(middle,true,publish,true);
        const double dense_new=Bench<TextureCache>(middle,true,publish,true);
        std::printf("host query benchmark %s 128-owner-range-hit: old=%.2f ns/query new=%.2f ns/query saved=%.2f ns\n",
            publish?"Publish":"Has",dense_old,dense_new,dense_old-dense_new);
    }
}
'''


def between(source, begin, end):
    if source.count(begin) != 1 or source.count(end) != 1:
        raise RuntimeError(f"Production boundary moved or became ambiguous: {begin!r}")
    first = source.index(begin)
    last = source.index(end, first)
    return source[first:last]


def query_bodies(source):
    return (between(source, "bool TextureCache::HasCachedImageOverlap(", "bool TextureCache::ClearImageFromBuffer(")
            + between(source, "bool TextureCache::PublishGpuImageForIndirectArgs(", "void TextureCache::RestoreMappedProtection("))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    parser.add_argument("--benchmark", action="store_true")
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--android-counters", action="store_true", help="Enable the real Android TLS counter branch in this host-only harness")
    args = parser.parse_args()
    if args.benchmark and not args.baseline:
        parser.error("--benchmark needs --baseline OLD_TEXTURE_CACHE_CPP")
    root = Path(__file__).resolve().parents[2]
    cache_dir = root / "src/graphics/host_gpu/renderer/cache"
    cpp = (cache_dir / "textureCache.cpp").read_text()
    header = (cache_dir / "textureCache.h").read_text()
    hints = between(header, "\tstruct EmptyImagePage {", "\tstd::unordered_map<uint64_t, ImageId>")
    generated = PREFIX + hints + SUFFIX + query_bodies(cpp) + TESTS
    if args.benchmark:
        generated += r'''
class BaselineTextureCache : public TextureCache {
public:
    __attribute__((noinline)) bool HasCachedImageOverlap(uint64_t,uint64_t);
    __attribute__((noinline)) bool PublishGpuImageForIndirectArgs(uint64_t,uint64_t,GpuImagePublication* = nullptr);
};
'''
        generated += query_bodies(args.baseline.read_text()).replace("TextureCache::", "BaselineTextureCache::") + BENCHMARK
    generated += '\n} // namespace Libs::Graphics\nint main() {\n'
    generated += 'const bool fast=std::getenv("KYTY_DS_LOOKUP_FAST") && std::getenv("KYTY_DS_LOOKUP_FAST")[0]==\'1\';\n'
    generated += '''
#if defined(__ANDROID__)
Libs::Graphics::UfcPerf::sampling_stages=true;
#endif
Libs::Graphics::RunTests(fast);
#if defined(__ANDROID__)
using namespace Libs::Graphics::UfcPerf;
Check(sampled_fast_paths[static_cast<size_t>(FastPath::ImageEmptyPage)]>0,"page hit counter absent");
Check(sampled_fast_paths[static_cast<size_t>(FastPath::ImageEmptyRange)]>0,"range hit counter absent");
Check(sampled_fast_paths[static_cast<size_t>(FastPath::ImageSearch)]>0,"search counter absent");
sampling_stages=false;
#endif
'''
    if args.benchmark:
        generated += 'if (fast) Libs::Graphics::RunBenchmarks();\n'
    generated += '}\n'
    with tempfile.TemporaryDirectory(prefix="kyty-empty-image-range-") as work:
        source, binary = Path(work)/"test.cpp", Path(work)/"test"
        page_index = (cache_dir / "multiLevelPageTable.h").read_text()
        assertion_include = '#include "common/assert.h"'
        if page_index.count(assertion_include) != 1:
            raise RuntimeError("Page-index assertion dependency changed")
        (Path(work)/"page_index.h").write_text(page_index.replace(assertion_include, '#include <cstdlib>\n#define EXIT(...) std::abort()'))
        source.write_text(generated)
        command = shlex.split(args.cxx) + ["-std=c++20", "-O3", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(root/"src"), str(source), "-o", str(binary)]
        if args.android_counters:
            command.insert(len(shlex.split(args.cxx)), "-D__ANDROID__")
        subprocess.run(command, check=True)
        for fast in ("1", "0"):
            subprocess.run([str(binary)], env={**os.environ,"KYTY_DS_LOOKUP_FAST":fast}, check=True)
        controls = (
            ("clean image geometry", "image && image->registered && image->Overlaps(address, size, false)",
             "image && image->registered && image->IsGpuModified() && image->Overlaps(address, size, false)",
             "clean image admitted as empty geometry"),
            ("proof epoch capture", "EmptyRangeHints().Remember(this, proof_epoch, address, size);",
             "EmptyRangeHints().Remember(this, m_image_registration_epoch.load(std::memory_order_relaxed), address, size);",
             "Has relabeled an old exact proof with a new epoch"),
        )
        for name, old, new, expected_failure in controls:
            if old not in generated:
                raise RuntimeError(f"Negative-control boundary changed: {name}")
            source.write_text(generated.replace(old, new))
            subprocess.run(command, check=True)
            result = subprocess.run([str(binary)], env={**os.environ,"KYTY_DS_LOOKUP_FAST":"1"}, capture_output=True, text=True)
            if result.returncode == 0 or expected_failure not in result.stderr:
                raise RuntimeError(f"Negative control was not detected: {name}\n{result.stdout}\n{result.stderr}")
            print(f"negative control rejected: {name}", flush=True)


if __name__ == "__main__":
    main()
