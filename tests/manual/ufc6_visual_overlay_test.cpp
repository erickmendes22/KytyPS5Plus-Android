#include "common/ufcVisualOverlay.h"
#include <cassert>
#include <iostream>
#include <random>
namespace U=Common::UfcVisualOverlay;
// Optional real-resource mode takes a sparse fixture reconstructed from the
// user's own CAS extents. No game resource is included in the repository.
int main(int argc,char**argv){
    assert(U::Sha256({})=="e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::array<uint8_t,3> abc{'a','b','c'};
    assert(U::Sha256(abc)=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::vector<uint8_t> old{0,1,2,3,4,5},changed=old;
    changed[2]=99;
    U::Spec s{"",20,6,U::Sha256(old),U::Sha256(changed),{{2,"02","63"}}};
    // Keep digest strings alive (Spec contains string_views).
    const auto before=U::Sha256(old),after=U::Sha256(changed);
    s.before=before;s.after=after;
    auto got=old;assert(U::Patch(s,got)&&got==changed);
    auto corrupt=old;corrupt[1]^=1;assert(!U::Patch(s,corrupt));
    U::FileView view;
    view.extents.push_back({20,changed,s.deltas});
    for(uint64_t p=16;p<=27;++p)for(size_t n=0;n<12;++n){
        std::vector<uint8_t> buf(n,77);view.Read(p,buf);
        for(size_t i=0;i<n;++i)assert(buf[i]==(p+i>=20&&p+i<26?changed[p+i-20]:77));
    }
    for(unsigned mask=0;mask<16;++mask){
        auto specs=U::Specs(mask);
        assert(specs.empty()==(mask==0));
        constexpr std::array<size_t,16> expected{0,4,6,9,7,8,12,13,2,6,8,11,8,9,13,14};
        assert(specs.size()==expected[mask]);
        const auto has=[&](uint64_t at){return std::ranges::any_of(specs,[&](const auto& s){return s.at==at;});};
        assert(has(103239499)==bool(mask&1));
        assert(has(774082030)==bool(mask&2));
        assert(has(244903612)==bool(mask&2) && has(262879045)==bool(mask&2));
        assert(has(25842322)==bool(mask&4) && has(774675018)==bool(mask&4));
        assert(has(538242205)==bool(mask&8));
        for(size_t i=0;i<specs.size();++i){
            const auto& a=specs[i];assert(a.before.size()==64&&a.after.size()==64);
            for(size_t j=0;j<i;++j){const auto& b=specs[j];assert(a.file!=b.file||a.at+a.size<=b.at||b.at+b.size<=a.at);}
        }
    }
    assert(!U::Install("missing","PPSA23566",1));assert(!U::Install("missing","PPSA01341",7));assert(U::Install("missing","PPSA23566",0));assert(!U::Install("missing","PPSA23566",16));
    unsigned checks=0;
    if(argc==2){
        const std::filesystem::path root=argv[1];std::mt19937 rng(23566);
        for(unsigned mask=1;mask<=15;++mask){
            assert(U::Install(root,"PPSA23566",mask));
            for(const auto& spec:U::Specs(mask)){
                auto file=U::Find(root/std::filesystem::path(spec.file));assert(file);
                std::ifstream in(root/std::filesystem::path(spec.file),std::ios::binary);in.seekg(spec.at);
                std::vector<uint8_t> raw(spec.size);assert(in.read(reinterpret_cast<char*>(raw.data()),raw.size()));
                assert(U::Sha256(raw)==spec.before);auto expected=raw;assert(U::Patch(spec,expected));
                if (spec.at == 774082030) {
                    // Both original Show edges must now use the exact same port
                    // as the prefab's native Hide edge. Keep the graph intact.
                    auto replay = raw;
                    for (size_t edge : {size_t{0x3a4}, size_t{0x404}}) {
                        assert(!std::equal(raw.begin()+edge,raw.begin()+edge+4,raw.begin()+0x444));
                        std::copy_n(raw.begin()+0x444,4,replay.begin()+edge);
                    }
                    assert(replay == expected);
                }
                for(size_t p=0;p<raw.size();){auto n=std::min<size_t>(raw.size()-p,rng()%32768+1);file->Read(spec.at+p,std::span(raw).subspan(p,n));p+=n;++checks;}
                assert(raw==expected);
            }
            U::Clear();for(const auto& spec:U::Specs(mask))assert(!U::Find(root/std::filesystem::path(spec.file)));
        }
    }
    std::cout<<"UFC visual overlay: synthetic guards passed; "<<checks<<" real-extent fragmented checks\n";
}
