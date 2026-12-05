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
    // Exact source and replacement hashes calculated against the supplied
    // CAS extents and all matching SHA1 manifest references. Keep lateral
    // visibility bit 1 unchanged; bit 2 selects the game's named referee
    // presentation gate; bit 4 brings LOD thresholds into fight distances;
    // bit 8 lowers nonzero shadow dimensions without removing the graph.
    if ((mask & 1u) == 1u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",103239499,8056,"df8b509dbdf169d748610c76204201e0d4806b58e81a207ee802efba9c3d6901","f798766094618ea7e38697633ff65734a68a9cccbb088c7231be1305df57b0be",{{6188,"01000000","00000000"}}});
    if ((mask & 5u) == 1u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","ce2b58e1f03417a4fa2fd05176450d46e279044d89a4e38fc642ae5c96e3dafd",{{96,"0ad7a33c","3333733f"}}});
    if ((mask & 5u) == 4u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","83d39f473707f30cbd71add02c4fc90bdf17c87592491a71014f2057bbfaaafb",{{116,"00004040","8fc2753d"},{104,"00002041","cdcc4c3e"},{108,"00007041","9a99993e"},{128,"0000c841","0000003f"},{144,"00009642","0000c03f"}}});
    if ((mask & 5u) == 5u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","d492795e080a4bdd0d222230f33cc9a58cc8baeda0ecfaa80be067dd71989c17",{{96,"0ad7a33c","3333733f"},{116,"00004040","8fc2753d"},{104,"00002041","cdcc4c3e"},{108,"00007041","9a99993e"},{128,"0000c841","0000003f"},{144,"00009642","0000c03f"}}});
    if ((mask & 5u) == 1u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","e7e4cc36a4575311c622aa9dbb96d27ed43e38701852b73a1ecb8652f9a9140e",{{96,"0ad7a33c","3333733f"}}});
    if ((mask & 5u) == 4u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","04095c1a29fe77840339e68c9385ab52b27bf7d73e8bfa9bfd0a695bdf28c5de",{{104,"00002041","cdcc4c3e"},{108,"00007041","9a99993e"},{128,"0000c841","0000003f"},{144,"00009642","0000c03f"}}});
    if ((mask & 5u) == 5u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","557b96486c885854c977b23d99f7a7ac04b6fc269dcc8e3d51f95403c161bb74",{{96,"0ad7a33c","3333733f"},{104,"00002041","cdcc4c3e"},{108,"00007041","9a99993e"},{128,"0000c841","0000003f"},{144,"00009642","0000c03f"}}});
    if ((mask & 2u) == 2u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_00/cas_03.cas",244903612,560,"be6a496e6f29de63953c98f530acbea7b6bb84148dad66549300b505b06b6288","c08bf71146f102a3b5bbd15bb69cc121a617d2fa4414d695965382b2e11e9b84",{{236,"00000000","01000000"}}});
    if ((mask & 2u) == 2u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_00/cas_02.cas",262879045,4306592,"740bc5b7a53776fbfce0ab8d9deab2b5bbbd6fc896efcca7bb83519eac3db5f2","0b8a049ed06eb9ab5c61cd63d6ffab2c9d9a3ba5d5227888def475d10c38c4dc",{{2073416,"1831","570c"}}});
    if ((mask & 4u) == 4u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",25842322,394,"25f065e40e1bb6e3c0c6c80602b8820e372622ed2e245a9b2cad21d6eaf47c1a","3a78202ee0fd32208221d4d8d4e4814aeb94e2fc6964a751e4e33b62cc2857d6",{{116,"00004842","0000803f"},{104,"0000c842","00000040"},{108,"00001643","00004040"},{128,"00004843","00008040"},{144,"00007a43","0000a040"}}});
    if ((mask & 4u) == 4u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",116869396,402,"0fec5e95c42a52ae6709d6503b8639a91e82eb650421a1820d6851144a471c67","b4afc56c82ff259e6e0cba4b8e5443c6c2ceee910bb92832c7e647aaa91c58b2",{{116,"00004842","0000803f"},{104,"0000c842","00000040"},{108,"00001643","00004040"},{128,"00004843","00008040"},{144,"00007a43","0000a040"}}});
    if ((mask & 4u) == 4u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774675018,396,"ea6c85bfe6beaeebcc9336d10720985879c415ac511cad0dce91ba879176f466","8a3f04227e4f90245f855e8495cf7c7f5f54c163d0aa690bbd370e230488f2b4",{{116,"0000a040","cdcccc3d"},{104,"00002041","cdcc4c3e"},{108,"00007041","9a99993e"},{128,"0000c841","0000003f"},{144,"00009642","0000c03f"}}});
    if ((mask & 8u) == 8u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",538242205,2230,"1eba3752b213a2bdad332b371559db17297cd8ad6897d89c366fb79f33dba13a","75c5f7e42ca64bf90eeb5b9ee5e0e61d8c19da1ad111dc70618b0f1df659569e",{{816,"00020000","40000000"},{888,"78010000","30000000"},{1296,"00040000","40000000"},{1368,"f0020000","30000000"},{976,"00080000","40000000"},{1048,"e0050000","30000000"}}});
    if ((mask & 2u) == 2u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_00/cas_03.cas",42832005,975965,"30c1d61143ce901db4c23f20f94db5c1bbfb8e85201b5b3e44ce24dc776506f4","a9ae09bd3ff88b249f655c7707aa743fad633766068825d7de0ec657ce7e722f",{{58176,"e9bb4b41be27d9050e3a91982074c37ce5b3d350","26bd1bad378284fe9a483caafbd4fcb613eaeed9"},{796,"7c07aec6eff296e6e52cd3514bb3218d6f3a006b","5d4a84208f3f10d8d3dede0177e9940ca5813420"}}});
    if ((mask & 2u) == 2u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_00/cas_03.cas",42045969,786036,"2814f6db9db0e7b9adc8cab9cc2c3ad457c9922f8eef32e53fa83535d7756908","99ba67488d97b86848d45b24f556712efe3b638259d0f75168e3557de88fa5e3",{{57796,"e9bb4b41be27d9050e3a91982074c37ce5b3d350","26bd1bad378284fe9a483caafbd4fcb613eaeed9"},{796,"7c07aec6eff296e6e52cd3514bb3218d6f3a006b","5d4a84208f3f10d8d3dede0177e9940ca5813420"}}});
    if ((mask & 12u) == 4u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","4c933b149d220da3d97882bba2d6b0a88ad06dee06359fbd6d098b1daf1a559c",{{329236,"5c1d4b729f726c394c0195dc24a11ac9b9e74612","740680c784af4f69b788eca72cfe0ea2a2586a18"}}});
    if ((mask & 12u) == 8u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","9c12cc0d9ba2a7019dea0ae9cfa07b13ed13c25774eebea40b99495cc5ba62d9",{{373056,"755c67173b0cbba6845e4d04199769560b129efc","95f182b7830c5cec0cff538319f6973e03a7e18d"}}});
    if ((mask & 12u) == 12u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","57820b14e6b40b92ab2d9092fb7971e1a6062d52d9a931000a4ffa93c2c51dd3",{{329236,"5c1d4b729f726c394c0195dc24a11ac9b9e74612","740680c784af4f69b788eca72cfe0ea2a2586a18"},{373056,"755c67173b0cbba6845e4d04199769560b129efc","95f182b7830c5cec0cff538319f6973e03a7e18d"}}});
    // The referee fade prefab sends Show on two edges and Hide on fade-out.
    // Route both visible outcomes to its existing Hide port. Preserve timing,
    // event sources, actor simulation, and the general SLC fade graph.
    if ((mask & 2u) == 2u) out.push_back({"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774082030,2108,"52bc2a86341cdd633d44d61fb6bab7f93e5462532734df4041ad17e1b03785be","55aabd78071a046ff7a78b4dc2aafcdacaccc3cdf1c661898124f73d9c07670f",{{932,"662f8a7c","65f0857c"},{1028,"662f8a7c","65f0857c"}}});
    if ((mask & 7u) == 1u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","a9320b63ebfbcfd77519837ff2bceb60c32dff2a130c351a04709339a4894b83",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","8bacbe126a67a38bb0d29db3d15cbc71608bceb8"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","5ad1642a20548323cf1df2276ea3e1e5c89f23ff"}}});
    if ((mask & 7u) == 2u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","dea7f8d22e283fd809bd3a27368d40ef8230df47757fe7cfd51a922cc4ef86f4",{{1491696,"ee818b79beef123d459ad5e22f8831d27b025bca","2e427ca335b370b2007060447b7e1f260838d830"}}});
    if ((mask & 7u) == 3u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","4188cff27b363e83a753c21c617224db857e07e0222b35da9b21d297580ba2be",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","8bacbe126a67a38bb0d29db3d15cbc71608bceb8"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","5ad1642a20548323cf1df2276ea3e1e5c89f23ff"},{1491696,"ee818b79beef123d459ad5e22f8831d27b025bca","2e427ca335b370b2007060447b7e1f260838d830"}}});
    if ((mask & 7u) == 4u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","04109058ceca4c63bf716f37ee759851896977c3708206ac12b043730e73206e",{{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","4b655884dc52bbc5102dc2d8c7ffa4d5383c64ab"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","7da92caf53a1c9b2d5fc5d9cf3428c565cd48323"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","634091a1db64f5c233495ed05a22264e02502205"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","24ac282fc070bd04210e296004722928f2c6e5f4"}}});
    if ((mask & 7u) == 5u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","a1ec59729776486097cae7b81025e57ec4e731f356ca62c0b949561661c0efde",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","3ae7e6b7e6e2a71ac391d6cc789f9e5a55a354b4"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","0920d28592fd03eaa1fff3c96bff7c58039f6581"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","634091a1db64f5c233495ed05a22264e02502205"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","24ac282fc070bd04210e296004722928f2c6e5f4"}}});
    if ((mask & 7u) == 6u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","bf1941c7bcc81e5e5678da924eb43b08b4230d97d9630cf2662b9b00c60169f6",{{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","4b655884dc52bbc5102dc2d8c7ffa4d5383c64ab"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","7da92caf53a1c9b2d5fc5d9cf3428c565cd48323"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","634091a1db64f5c233495ed05a22264e02502205"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","24ac282fc070bd04210e296004722928f2c6e5f4"},{1491696,"ee818b79beef123d459ad5e22f8831d27b025bca","2e427ca335b370b2007060447b7e1f260838d830"}}});
    if ((mask & 7u) == 7u) out.push_back({"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","b4b9550040bd878dac9b36be8c51a960c00b52382a77ea02304d330011e6cfa9",{{270476,"58f9fbe29ea5a0ab29bae31ead92cb8233750297","277f2d269f2be0f749711aa59ff9150a5b420197"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","3ae7e6b7e6e2a71ac391d6cc789f9e5a55a354b4"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","0920d28592fd03eaa1fff3c96bff7c58039f6581"},{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","634091a1db64f5c233495ed05a22264e02502205"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","24ac282fc070bd04210e296004722928f2c6e5f4"},{1491696,"ee818b79beef123d459ad5e22f8831d27b025bca","2e427ca335b370b2007060447b7e1f260838d830"}}});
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
