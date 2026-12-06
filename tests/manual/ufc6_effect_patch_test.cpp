#include "loader/ufc6EffectPatch.h"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace Loader::GamePatch::Ufc6Effects;
struct Write { uint64_t source_address; std::vector<uint8_t> off, on; };
std::vector<uint8_t> Bytes(std::string_view s) {
    std::vector<uint8_t> r;
    for (std::size_t i=0;i<s.size();i+=2) r.push_back(uint8_t((Nibble(s[i])<<4)|Nibble(s[i+1])));
    return r;
}
std::vector<Write> Make(unsigned mask) {
    std::vector<Write> result;
    for (std::size_t i=0;i<Sites.size();++i)
        if (mask & (1u<<i)) result.push_back({Sites[i].address,Bytes(Sites[i].off),Bytes(Sites[i].on)});
    return result;
}
int main() {
    // Independent guest RVAs from the unique off-signature positions in the supplied
    // SELF (executable PT_LOAD p_vaddr=0, physical base=0x401d0). They are NOT
    // derived from Sites[].address. Matches() must admit one common source base.
    constexpr uint64_t common_base=0x3c1d0ull;
    constexpr std::array<uint64_t,25> rvas{{
        0x4a272fe,0x4a27cc4,0x4a280d5,0x4a29bd5,0x4a29e0e,0x4a3131c,
        0x4a31260,0x758e4a2,0x758ef4d,0x3e27899,0x73e90dc,0x7cbd5d3,
        0x2c40621,0x3e27f92,0x7cbd5fd,0x7a0d535,0x7a0d550,0x7a0d5f2,
        0x7a0d6f1,0x7a0d711,0x6cc42e8,0x6cc43e0,0x6cc430b,0x6cc43d7,0x21f9081
    }};
    static_assert(rvas.size()==Sites.size());
    for(size_t i=0;i<Sites.size();++i)
        assert(Sites[i].address==rvas[i]+common_base);
    auto mixed=Make(EmitterSpot|0x3fu);
    mixed.back().source_address=0x021f9081ull;
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v4",2,mixed));
    struct Profile { std::string_view version; std::size_t mods; unsigned masks[3]; };
    const Profile profiles[] = {
        {"@ufc6-crowd-signatures-v1",1,{0x0f,0,0}},
        {"@ufc6-crowd-signatures-v2",1,{0x3f,0,0}},
        {"@ufc6-crowd-signatures-v3",1,{0x7f,0,0}},
        {"@ufc6-lensflare-signatures-v1",1,{0x180,0,0}},
        {"@ufc6-effects-combined-v1",2,{0x18f,0x1bf,0x1ff}},
    };
    unsigned cases=0;
    for (const auto& p:profiles) {
        for (unsigned mask=0;mask<512;++mask) {
            auto w=Make(mask);
            bool expected=mask!=0 && (mask==p.masks[0]||mask==p.masks[1]||mask==p.masks[2]);
            auto check=[&](const auto& writes){return Validate("PPSA23566","eboot.bin",p.version,p.mods,writes);};
            assert(check(w)==expected); ++cases;
            if (!expected) continue;
            assert(!Validate("PPSA01341","eboot.bin",p.version,p.mods,w));
            assert(!Validate("PPSA23566","other.bin",p.version,p.mods,w));
            assert(!Validate("PPSA23566","eboot.bin",p.version,0,w));
            for (std::size_t k=0;k<w.size();++k) {
                auto duplicate=w;duplicate.push_back(w[k]);assert(!check(duplicate));++cases;
                auto wrong=w;wrong[k].source_address++;assert(!check(wrong));++cases;
                for (bool on:{false,true}) {
                    auto& bytes=on?w[k].on:w[k].off;
                    for(std::size_t j=0;j<bytes.size();++j) {
                        uint8_t original=bytes[j];
                        for(unsigned v=0;v<256;++v) if(v!=original) {
                            bytes[j]=uint8_t(v);assert(!check(w));++cases;
                        }
                        bytes[j]=original;
                    }
                }
            }
        }
    }
    // Exercise all 2048 subsets of the new group; only the complete
    // shadow group is valid, alone or alongside a complete prior group.
    for(unsigned sub=0;sub<2048;++sub) {
        auto w=Make(sub<<9);
        assert(Validate("PPSA23566","eboot.bin","@ufc6-shadowmaps-signatures-v1",1,w)==(sub==2047));
        ++cases;
        for(unsigned old:{0x0fu,0x3fu,0x7fu,0x180u,0x18fu,0x1bfu,0x1ffu}) {
            auto combined=Make(old|(sub<<9));
            unsigned mods=old>=0x180u&&old!=0x180u?3u:2u;
            assert(Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v2",mods,combined)==(sub==2047));
            ++cases;
        }
    }
    auto shadow=Make(Shadowmaps);
    for(auto& w:shadow)for(bool on:{false,true}) {
        auto& bytes=on?w.on:w.off;
        for(auto& byte:bytes){byte^=1;assert(!Validate("PPSA23566","eboot.bin","@ufc6-shadowmaps-signatures-v1",1,shadow));byte^=1;++cases;}
    }
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v2",2,Make(Shadowmaps|0x1u)));
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v2",3,Make(Shadowmaps|0x0fu)));
    for(unsigned crowd:{0u,0xfu,0x3fu,0x7fu})for(unsigned subset=0;subset<16;++subset) {
        unsigned mask=crowd,groups=crowd?1u:0u;
        const unsigned bits[]={0x180u,Shadowmaps,RefereeRig,SidelineRig};
        for(unsigned i=0;i<4;++i)if(subset&(1u<<i)){mask|=bits[i];++groups;}
        const bool expected=groups>=2 && (mask&(RefereeRig|SidelineRig));
        auto w=Make(mask);
        assert(Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v3",groups,w)==expected);
        ++cases;
        if(expected) {
            assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v3",groups+1,w));
            for(size_t i=0;i<w.size();++i) {
                auto missing=w;missing.erase(missing.begin()+i);
                // Dropping the seventh animation instruction yields the complete
                // legacy six-write profile, which v3 intentionally also accepts.
                const bool complete_preparation=crowd==0x7fu && w[i].source_address==Sites[6].address;
                assert(Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v3",groups,missing)==complete_preparation);
                auto altered=w;altered[i].on[0]^=1;
                assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v3",groups,altered));
                cases+=2;
            }
        }
    }
    assert(Validate("PPSA23566","eboot.bin","@ufc6-referee-rig-signatures-v1",1,Make(RefereeRig)));
    assert(Validate("PPSA23566","eboot.bin","@ufc6-sideline-rig-signatures-v1",1,Make(SidelineRig)));
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-referee-rig-signatures-v1",1,Make(SidelineRig)));
    assert(Validate("PPSA23566","eboot.bin","@ufc6-emitter-spot-signatures-v1",1,Make(EmitterSpot)));
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-emitter-spot-signatures-v1",1,Make(EmitterSpot|RefereeRig)));
    assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v4",2,Make(EmitterSpot|0x7fu)));
    for(unsigned crowd:{0u,0xfu,0x3fu})for(unsigned subset=0;subset<16;++subset) {
        unsigned mask=EmitterSpot|crowd,groups=crowd?2u:1u;
        const unsigned bits[]={0x180u,Shadowmaps,RefereeRig,SidelineRig};
        for(unsigned i=0;i<4;++i)if(subset&(1u<<i)){mask|=bits[i];++groups;}
        auto w=Make(mask);
        assert(Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v4",groups,w)==(groups>=2));++cases;
        assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v3",groups,w));++cases;
        if(groups<2)continue;
        for(size_t i=0;i<w.size();++i) {
            auto missing=w;missing.erase(missing.begin()+i);
            assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v4",groups,missing));
            auto altered=w;altered[i].off[0]^=1;
            assert(!Validate("PPSA23566","eboot.bin","@ufc6-effects-combined-v4",groups,altered));cases+=2;
        }
    }
    auto light=Make(EmitterSpot);
    for(auto& w:light)for(bool on:{false,true}) {
        auto& bytes=on?w.on:w.off;
        for(auto& byte:bytes){byte^=1;assert(!Validate("PPSA23566","eboot.bin","@ufc6-emitter-spot-signatures-v1",1,light));byte^=1;++cases;}
    }
    std::printf("UFC6 effect guard: %u cases passed\n",cases);
}
