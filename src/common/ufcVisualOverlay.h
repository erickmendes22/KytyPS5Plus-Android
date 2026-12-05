#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Common::UfcVisualOverlay {
// The assets are exact measured CAS extents, including their manifests.
// Only read views are substituted, after all selected extents pass both hashes.
struct Delta { uint32_t at; std::string_view before,after; };
struct Spec { std::string_view file; uint64_t at; uint32_t size; std::string_view before,after; std::vector<Delta> deltas; };
inline std::vector<Spec> Specs(unsigned mask) {
    if(mask>15)return {};
    std::vector<Spec> out;
    // slc_viewexclusion_prefab
    switch(mask&1u) {
    case 1u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",103239499,8056,"df8b509dbdf169d748610c76204201e0d4806b58e81a207ee802efba9c3d6901","f798766094618ea7e38697633ff65734a68a9cccbb088c7231be1305df57b0be",{{6188,"01000000","00000000"}}}); break;
    default: break; }
    // fighter_lod_group
    switch(mask&4u) {
    case 4u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",25842322,394,"25f065e40e1bb6e3c0c6c80602b8820e372622ed2e245a9b2cad21d6eaf47c1a","244f00a62e273b7fe3dedd5c1618a6180732f5992973eddc5cdd66439829ac21",{{116,"00004842","0000c841"},{104,"0000c842","00004842"},{108,"00001643","00009642"},{128,"00004843","0000c842"},{144,"00007a43","0000fa42"},{124,"00208044","00200044"}}}); break;
    default: break; }
    // slc_gameplay_night_lodgrp
    switch(mask&5u) {
    case 1u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","ce2b58e1f03417a4fa2fd05176450d46e279044d89a4e38fc642ae5c96e3dafd",{{96,"0ad7a33c","3333733f"}}}); break;
    case 4u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","39fb551ab2447814baf6406f5bbe60234130b4d30901d4f0e3a6dfca4c889769",{{116,"00004040","0000c03f"},{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"}}}); break;
    case 5u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","844fc53fa39f1d07b9a1d09b545fc6d918fd40c48281d63fd49c85c203f8a539",{{116,"00004040","0000c03f"},{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"},{96,"0ad7a33c","3333733f"}}}); break;
    default: break; }
    // slc_gameplay_night_xbss_lodgrp
    switch(mask&5u) {
    case 1u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","e7e4cc36a4575311c622aa9dbb96d27ed43e38701852b73a1ecb8652f9a9140e",{{96,"0ad7a33c","3333733f"}}}); break;
    case 4u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","5504d5342e8828a4028f989e182dd64efad2a88a3eb4018e1e8e73559180a743",{{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"}}}); break;
    case 5u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","f33497dd261cb64fefef7d38be58d014ef5b7e8e9cb6292dab4b7302dcafe3e6",{{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"},{96,"0ad7a33c","3333733f"}}}); break;
    default: break; }
    // ufc_default_lod_group
    switch(mask&4u) {
    case 4u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",116869396,402,"0fec5e95c42a52ae6709d6503b8639a91e82eb650421a1820d6851144a471c67","5c5fe50ae294d9daaf4624d932d761a1f8199cf3c7628ccadee4c781448a95b6",{{116,"00004842","0000c841"},{104,"0000c842","00004842"},{108,"00001643","00009642"},{128,"00004843","0000c842"},{144,"00007a43","0000fa42"},{124,"00208044","00200044"}}}); break;
    default: break; }
    // slc_referee_lodgrp
    switch(mask&6u) {
    case 2u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774675018,396,"ea6c85bfe6beaeebcc9336d10720985879c415ac511cad0dce91ba879176f466","61769e2ef45b3a9404b1cde1f8235d05a73116a8d517fbff7f4396ff8904abbc",{{96,"0ad7a33c","3333733f"}}}); break;
    case 4u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774675018,396,"ea6c85bfe6beaeebcc9336d10720985879c415ac511cad0dce91ba879176f466","86d21ed257ef39b54d240fd60e0ef08735035ed256faf40e9d9b9437cd1fde77",{{116,"0000a040","00002040"},{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"}}}); break;
    case 6u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774675018,396,"ea6c85bfe6beaeebcc9336d10720985879c415ac511cad0dce91ba879176f466","8bf919007e49c8a38cbf9525c726cecec6d6b6ead7d469b48c3342406b4e00e1",{{116,"0000a040","00002040"},{104,"00002041","0000a040"},{108,"00007041","0000f040"},{128,"0000c841","00004841"},{144,"00009642","00001642"},{124,"0000c842","00004842"},{96,"0ad7a33c","3333733f"}}}); break;
    default: break; }
    // deferredgameplay_upsampled
    switch(mask&8u) {
    case 8u: out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",538242205,2230,"1eba3752b213a2bdad332b371559db17297cd8ad6897d89c366fb79f33dba13a","82125f03c7a507ca962f341594487397538f678b0652f321952b5557290cb420",{{816,"00020000","00010000"},{888,"78010000","bc000000"},{1296,"00040000","00010000"},{1368,"f0020000","bc000000"},{976,"00080000","00010000"},{1048,"e0050000","bc000000"}}}); break;
    default: break; }
    // manifest 3
    switch(mask&7u) {
    case 1u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","a9320b63ebfbcfd77519837ff2bceb60c32dff2a130c351a04709339a4894b83",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","8bacbe126a67a38bb0d29db3d15cbc71608bceb8"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","5ad1642a20548323cf1df2276ea3e1e5c89f23ff"}}}); break;
    case 2u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","2b9b504d0134d8c3d28c7c5bd5eb34a5f54af044ec0511f3689389f6f7164cc2",{{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","792688f51e204a0c372d1ba219911ac849a7def6"}}}); break;
    case 3u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","4f7184705261fa86de57f5dd44b53e9f702e8e97e60302ed64a93183ae40ddd7",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","8bacbe126a67a38bb0d29db3d15cbc71608bceb8"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","5ad1642a20548323cf1df2276ea3e1e5c89f23ff"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","792688f51e204a0c372d1ba219911ac849a7def6"}}}); break;
    case 4u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","40702ec2f92bebf70c847bee1c13763fc1a75c82c8f9910d87d3c9e3ba089819",{{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","14d86e9a2035ff6b434190eae69b15ba0f2dae21"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","e2fab94610cc872db6c6c8d87f99d0619c3e705c"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","b23b3221c3e40ef7f9cce6849cf4e70d1a90c0cd"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","aaad4013e7290d5e3a2125417e0c968d50e96951"}}}); break;
    case 5u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","3d443b753de3667a672f86bda97810857484136c42a3f62632857e7283246a3b",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","14d86e9a2035ff6b434190eae69b15ba0f2dae21"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","c132b2f772259074c2425d23954a209770d83b07"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","d7cc476753b81f89fcc217bc38c95251905372c9"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","aaad4013e7290d5e3a2125417e0c968d50e96951"}}}); break;
    case 6u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","fed55f89efec31dd528b021554f563f4c75fa5ba034f389468771347f259583a",{{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","14d86e9a2035ff6b434190eae69b15ba0f2dae21"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","e2fab94610cc872db6c6c8d87f99d0619c3e705c"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","b23b3221c3e40ef7f9cce6849cf4e70d1a90c0cd"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","91a2da70797d95db713f17aadf914391b2b9ecb4"}}}); break;
    case 7u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","8a9fbcc1a23fce10f618282dfef231159ab00093e8de81a3d581af481e0a058a",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","14d86e9a2035ff6b434190eae69b15ba0f2dae21"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","c132b2f772259074c2425d23954a209770d83b07"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","d7cc476753b81f89fcc217bc38c95251905372c9"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","91a2da70797d95db713f17aadf914391b2b9ecb4"}}}); break;
    default: break; }
    // manifest 4
    switch(mask&12u) {
    case 4u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","5106e71c9cf5a4bd9bdf53f9005c04b9ce08f4c533baa04910f771aba293e149",{{329236,"5c1d4b729f726c394c0195dc24a11ac9b9e74612","7b0c70a2cd1605ecd6538842258d3f6a6b3cbea8"}}}); break;
    case 8u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","40b7dd3083ed4439ab51e26f1692b4d80a47db072d23aa92fee7f8ee7db52cef",{{373056,"755c67173b0cbba6845e4d04199769560b129efc","7d2061420a0016eb379b6a783eb8fb7c954cda83"}}}); break;
    case 12u: out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","df42e6085f94be53740680b536e5d0697aef8d5ee5ce625e96e410bd114de625",{{329236,"5c1d4b729f726c394c0195dc24a11ac9b9e74612","7b0c70a2cd1605ecd6538842258d3f6a6b3cbea8"},{373056,"755c67173b0cbba6845e4d04199769560b129efc","7d2061420a0016eb379b6a783eb8fb7c954cda83"}}}); break;
    default: break; }
    return out;
}
inline std::string Sha256(std::span<const uint8_t> bytes) {
    constexpr std::array<uint32_t,64> K{0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    std::array<uint32_t,8> H{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    auto block=[&](const uint8_t* p){
        std::array<uint32_t,64>w{};
        for(size_t i=0;i<16;++i)w[i]=(uint32_t(p[4*i])<<24)|(uint32_t(p[4*i+1])<<16)|(uint32_t(p[4*i+2])<<8)|p[4*i+3];
        for(size_t i=16;i<64;++i){auto x=w[i-15],y=w[i-2];w[i]=w[i-16]+(std::rotr(x,7)^std::rotr(x,18)^(x>>3))+w[i-7]+(std::rotr(y,17)^std::rotr(y,19)^(y>>10));}
        auto [a,b,c,d,e,f,g,h]=H;
        for(size_t i=0;i<64;++i){auto t=h+(std::rotr(e,6)^std::rotr(e,11)^std::rotr(e,25))+((e&f)^(~e&g))+K[i]+w[i];auto u=(std::rotr(a,2)^std::rotr(a,13)^std::rotr(a,22))+((a&b)^(a&c)^(b&c));h=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;}
        const std::array<uint32_t,8> v{a,b,c,d,e,f,g,h};for(size_t i=0;i<8;++i)H[i]+=v[i];
    };
    size_t pos=0;for(;bytes.size()-pos>=64;pos+=64)block(bytes.data()+pos);
    std::array<uint8_t,128> tail{};const auto n=bytes.size()-pos;
    if(n)std::copy_n(bytes.data()+pos,n,tail.data());
    tail[n]=0x80;
    const size_t length=n<56?64:128;const uint64_t bits=uint64_t(bytes.size())*8;
    for(size_t i=0;i<8;++i)tail[length-1-i]=uint8_t(bits>>(i*8));
    block(tail.data());if(length==128)block(tail.data()+64);
    constexpr char digits[]="0123456789abcdef";std::string out;out.reserve(64);
    for(auto v:H)for(int shift=28;shift>=0;shift-=4)out+=digits[(v>>shift)&15];
    return out;
}
inline unsigned Nibble(char c){return c>='0'&&c<='9'?unsigned(c-'0'):c>='a'&&c<='f'?unsigned(c-'a'+10):16u;}
inline bool Patch(const Spec& spec,std::vector<uint8_t>& bytes){
    if(bytes.size()!=spec.size||Sha256(bytes)!=spec.before)return false;
    for(const auto& d:spec.deltas){
        if(d.before.empty()||d.before.size()!=d.after.size()||(d.before.size()&1)||d.at>bytes.size()||d.before.size()/2>bytes.size()-d.at)return false;
        for(size_t i=0;i<d.before.size()/2;++i){
            auto a=Nibble(d.before[2*i]),b=Nibble(d.before[2*i+1]),c=Nibble(d.after[2*i]),e=Nibble(d.after[2*i+1]);
            if(a>15||b>15||c>15||e>15||bytes[d.at+i]!=(a*16+b))return false;
            bytes[d.at+i]=uint8_t(c*16+e);
        }
    }
    return Sha256(bytes)==spec.after;
}
struct Extent { uint64_t at; std::vector<uint8_t> bytes; std::vector<Delta> deltas; std::shared_ptr<std::atomic_bool> logged=std::make_shared<std::atomic_bool>(false); };
struct FileView {
    std::filesystem::path path;
    std::vector<Extent> extents;
    void Read(uint64_t pos,std::span<uint8_t> data) const {
        if(data.empty()||data.size()>UINT64_MAX-pos)return;
        for(const auto& e:extents){
            const auto begin=std::max(pos,e.at),end=std::min(pos+data.size(),e.at+e.bytes.size());
            if(begin<end){
                std::copy_n(e.bytes.data()+begin-e.at,end-begin,data.data()+begin-pos);
                if(!e.logged->load(std::memory_order_relaxed))for(const auto& d:e.deltas){
                    if(begin<e.at+d.at+d.after.size()/2 && e.at+d.at<end && !e.logged->exchange(true)){
                        std::printf("[UFC_VISUAL] consumed %s extent=%llu bytes=%zu\n",path.filename().string().c_str(),static_cast<unsigned long long>(e.at),e.bytes.size());break;
                    }
                }
            }
        }
    }
};
using State=std::vector<std::shared_ptr<const FileView>>;
inline std::mutex state_mutex;
inline std::shared_ptr<const State> active;
inline void Clear(){std::lock_guard lock(state_mutex);active.reset();}
inline bool Enabled(const char* key){const char* v=std::getenv(key);return v&&std::string_view(v)=="1";}
inline bool Install(const std::filesystem::path& root,std::string_view title,unsigned mask){
    Clear();if(!mask)return true;if(title!="PPSA23566"||mask>15)return false;
    std::vector<std::shared_ptr<FileView>> files;
    for(const auto& spec:Specs(mask)){
        std::error_code ec;auto path=std::filesystem::canonical(root/std::filesystem::path(spec.file),ec);
        if(ec)return false;
        std::ifstream in(path,std::ios::binary);if(!in.seekg(static_cast<std::streamoff>(spec.at)))return false;
        std::vector<uint8_t> bytes(spec.size);
        if(!in.read(reinterpret_cast<char*>(bytes.data()),bytes.size())||!Patch(spec,bytes)){
            std::printf("[UFC_VISUAL] rejected source %s at %llu; all visual overlays disabled\n",path.filename().string().c_str(),static_cast<unsigned long long>(spec.at));return false;
        }
        auto it=std::find_if(files.begin(),files.end(),[&](auto& f){return f->path==path;});
        if(it==files.end()){files.push_back(std::make_shared<FileView>());it=files.end()-1;(*it)->path=path;}
        (*it)->extents.push_back({spec.at,std::move(bytes),spec.deltas});
    }
    auto state=std::make_shared<State>();for(auto& f:files)state->push_back(std::move(f));
    {std::lock_guard lock(state_mutex);active=state;}
    std::printf("[UFC_VISUAL] validated mask=%u files=%zu; original CAS files untouched\n",mask,state->size());return true;
}
inline std::shared_ptr<const FileView> Find(const std::filesystem::path& path){
    if(path.extension()!=".cas")return {};
    std::shared_ptr<const State> state;{std::lock_guard lock(state_mutex);state=active;}
    if(!state)return {};
    std::error_code ec;const auto normalized=std::filesystem::canonical(path,ec);if(ec)return {};
    for(const auto& f:*state)if(f->path==normalized)return f;
    return {};
}
} // namespace Common::UfcVisualOverlay
