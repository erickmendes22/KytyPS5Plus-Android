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
    std::printf("UFC6 effect guard: %u cases passed\n",cases);
}
