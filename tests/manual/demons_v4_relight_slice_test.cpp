#include "graphics/shader/demonsV4LightTrace.h"
#include <cassert>
#include <set>
using namespace Libs::Graphics::DemonsV4LightTrace;
int main(){
    static_assert(RelightWords==598024);
    static_assert(RelightBytes<Bytes);
    static_assert(RelightCorner(1)==0&&RelightCorner(128)==7&&RelightCorner(0)==8&&RelightCorner(3)==8&&RelightCorner(256)==8);
    constexpr std::array<uint32_t,4> other{0,0,0,0};
    constexpr std::array<std::array<uint32_t,4>,3> positions{other,RelightPosition,other};
    constexpr std::array<uint64_t,3> hashes{0,RelightReferenceRayHash,0};
    static_assert(RelightChoose(positions,hashes)==1);
    constexpr std::array<std::array<uint32_t,4>,3> duplicate{RelightPosition,RelightPosition,other};
    static_assert(RelightChoose(duplicate,hashes)==1);
    constexpr std::array<uint64_t,3> ambiguous{RelightReferenceRayHash,RelightReferenceRayHash,0};
    static_assert(RelightChoose(duplicate,ambiguous)==RelightAmbiguous);
    constexpr std::array<uint64_t,3> changed{0,123,0};
    static_assert(RelightChoose(positions,changed)==1);
    static_assert(RelightChoose(duplicate,changed)==RelightAmbiguous);
    static_assert(RelightChoose(std::span{positions}.first(1),std::span{hashes}.first(1))==RelightNoMatch);
    // Actual #766 resource ordinal vs category-local native array index.
    struct Descriptor{std::array<uint32_t,8> dwords;uint32_t dword_count;};
    struct Metadata{uint32_t descriptor_index;bool written;};
    constexpr std::array<Descriptor,7> images{{
      {{270974976,3399483392,16761087,3499757484,63,7340192,0,0},8},
      {{271204352,3244294144,16761087,3514829092,79,7340032,0,0},8},
      {{271155200,3399483392,2080799,2962689964,191,7340144,0,0},8},
      {{34382080,3242196992,376839,2693791748,23,7340032,0,0},8},
      {{57470976,3242196992,2080831,2693791748,63,7340032,0,0},8},
      {{60379136,3295674368,4177983,3499102124,359,7340032,0,0},8},
      {{59826176,3228565504,6275167,3499098628,359,7340032,0,0},8}
    }};
    constexpr std::array<Metadata,7> image_meta{{{0,false},{0,false},{1,false},{0,false},{1,false},{2,false},{1,false}}};
    static_assert(RelightResolveResource(images,image_meta,images[5].dwords)==5);
    static_assert(RelightResolveResource(images,image_meta,images[6].dwords)==6);
    constexpr auto duplicate_images=[](auto a){a[0]=a[5];return a;}(images);
    static_assert(RelightResolveResource(duplicate_images,image_meta,images[5].dwords)==RelightAmbiguous);
    constexpr auto written_meta=[](auto a){a[5].written=true;return a;}(image_meta);
    static_assert(RelightResolveResource(images,written_meta,images[5].dwords)==RelightNoMatch);
    constexpr std::array<Descriptor,2> bufs{{
      {{1812987904,262147,2097152,20996,0,0,0,0},4},
      {{3679127824,6291459,256,20996,0,0,0,0},4}
    }};
    constexpr std::array<Metadata,2> buf_meta{{{7,false},{0,false}}};
    constexpr std::array<uint32_t,4> packed{1812987904,262147,2097152,20996};
    static_assert(RelightResolveResource(bufs,buf_meta,packed)==0);
    static_assert(buf_meta[RelightResolveResource(bufs,buf_meta,packed)].descriptor_index==7);
    std::set<uint32_t> rays;
    for(uint32_t y=0;y<2;++y)for(uint32_t x=0;x<2;++x)for(uint32_t ly=0;ly<8;++ly)for(uint32_t lx=0;lx<8;++lx)
        assert(rays.insert(RelightRay(x,y,lx,ly)).second);
    assert(rays.size()==256&&*rays.rbegin()==255);
    for(std::size_t i=0;i<RelightSites.size();++i){
        assert(RelightSites[i].count<=24);
        assert(RelightOffset(i+1)-RelightOffset(i)==RelightRows(RelightSites[i])*RelightStride);
    }
}
