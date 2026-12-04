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
inline constexpr std::string_view Game="Patch/Ps5/superbundlelayout/ufc_installpackage_00/cas_02.cas";
inline constexpr std::string_view Data="Data/Ps5/superbundlelayout/ufc_installpackage_00/cas_03.cas";
inline constexpr std::string_view Manifest="Patch/Ps5/superbundlelayout/ufc_installpackage_00/cas_03.cas";
inline constexpr std::string_view OriginalGame="740bc5b7a53776fbfce0ab8d9deab2b5bbbd6fc896efcca7bb83519eac3db5f2";
inline std::vector<Spec> ActorSpecs(unsigned mask) {
    if(mask==0||mask>3)return {};
    const bool slc=mask&1,ref=mask&2;
    const std::string_view game_sha=slc?(ref?"d6ad31119416ff711c787deaf81d0df1a14a6380a7c4783b6769520072042a75":"b263473bace3101d28fb0e609ceae795bd3a88c6eb276624570c1d6d1bebc2f9"):"0b8a049ed06eb9ab5c61cd63d6ffab2c9d9a3ba5d5227888def475d10c38c4dc";
    const std::string_view game_sha1=slc?(ref?"7161f6b3e62d001737e90d50868aaba3103445a8":"af4997046ee762bf59c61fa9a802925263813712"):"5d4a84208f3f10d8d3dede0177e9940ca5813420";
    std::vector<Delta> game;
    if(slc){game.push_back({635470,"536877","486964"});game.push_back({635488,"536877","486964"});}
    if(ref)game.push_back({2073416,"1831","570c"});
    std::vector<Spec> out{{Game,262879045,4306592,OriginalGame,game_sha,std::move(game)}};
    if(slc)out.push_back({Data,248999104,474,"cb582999c1100e94f32f916f2615d23b9b73ed78d1663dad7afaa8466ae3b511","9693e5c2597dfe4c6feaa9341f29a6cda736be6650005d1564376aacaa74d4cd",{{249,"53484f57","48494445"},{276,"53484f57","48494445"},{303,"536877","486964"},{321,"536877","486964"}}});
    if(ref)out.push_back({Data,244903612,560,"be6a496e6f29de63953c98f530acbea7b6bb84148dad66549300b505b06b6288","c08bf71146f102a3b5bbd15bb69cc121a617d2fa4414d695965382b2e11e9b84",{{236,"00","01"}}});
    for(unsigned i=0;i<2;++i){
        const std::string_view before=i?"2814f6db9db0e7b9adc8cab9cc2c3ad457c9922f8eef32e53fa83535d7756908":"30c1d61143ce901db4c23f20f94db5c1bbfb8e85201b5b3e44ce24dc776506f4";
        const std::string_view after=i?(slc?(ref?"b8ca3f6b53f49244604b0bb2db062e6937116322d23c1c6baad58234bec8ec8a":"e3b4dceeb68232ef3ae78f5509f8a7207dad53de73f1cc60c854368b6df36fba"):"99ba67488d97b86848d45b24f556712efe3b638259d0f75168e3557de88fa5e3"):(slc?(ref?"b6e351c34b7c33d078e52a6552a579412a833af25e4de9175ecbb0b41fcebff4":"f9dfcf9a08921a20a913fce67ff81914f75a3aff6b7825cf742137e8cc7eead8"):"a9ae09bd3ff88b249f655c7707aa743fad633766068825d7de0ec657ce7e722f");
        std::vector<Delta> changes{{796,"7c07aec6eff296e6e52cd3514bb3218d6f3a006b",game_sha1}};
        if(ref)changes.push_back({i?57796u:58176u,"e9bb4b41be27d9050e3a91982074c37ce5b3d350","26bd1bad378284fe9a483caafbd4fcb613eaeed9"});
        if(slc)changes.push_back({i?119856u:120236u,"7be7bf35e373442532b15c1a849bd5036a2254f0","c77d64500d6c3f75bc84bceb9ce22934f904fda0"});
        out.push_back({Manifest,i?42045969u:42832005u,i?786036u:975965u,before,after,std::move(changes)});
    }
    return out;
}
inline std::vector<Spec> PlanarSpecs(){
    return {
        {"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",25842322,394,"25f065e40e1bb6e3c0c6c80602b8820e372622ed2e245a9b2cad21d6eaf47c1a","0d7d0e93e0b0334a68c5891394db64233f707cc2f3a993f2bc7e44648466f8e6",{{151,"00","01"}}},
        {"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674188,410,"402f675583cd10d7f79ecfbe4343d067d9461b2b185ba8b08fac2751c7c1c3bd","d7611eb4ac150c3b55360d2e98407a948916b6dc80cef03461acb1f45989133b",{{151,"00","01"}}},
        {"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774674598,420,"624e5ffc3403ad693609293c35ebb07a54f8c354be0d2ae5c5d03bf21db14211","d9cad7b73693f41da30bcf5d01a03bf2ae3c40743fcc39bbdcca3c1d778f8e64",{{151,"00","01"}}},
        {"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",116869396,402,"0fec5e95c42a52ae6709d6503b8639a91e82eb650421a1820d6851144a471c67","fb87de527abc8881a225411d15c8723d2f2802ab983b58a1e87b8a97df29127e",{{151,"00","01"}}},
        {"Data/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",774675018,396,"ea6c85bfe6beaeebcc9336d10720985879c415ac511cad0dce91ba879176f466","8e4503e17b8e4ff3d579c0866fa8c40f08575fbb1b59f61bf61c9c79e37e1c61",{{151,"00","01"}}},
        {"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",74435909,8540082,"88bc251986e0dd2f604d802e71566a28a18f8d95b8b07950ef6c45b9999180ab","183002042766933e38da47673ed97a30a862861a4574a3b213dd507d98e326ce",{{272796,"cffaf7c112b54da9c374c946d21d5734f446307d","257b8725e61884194b359255bdf599b5358f01cc"},{1492556,"c2569fdb448b928d18deb8d2593a8c685e274045","63d739e8cb92a9db78e4bd4f3b8a10394b6ce681"},{1492576,"eb91859df1697387b83bdc974cf0f8ab539a3e3b","513a48723d7ea11a5247bf2054d666869033fc3a"},{1492596,"c33619651e7ca2dd47113ff01ff7e1ecab4feaa8","6fcf70914d80dbe2de0a078f76641c5df65bb393"}}},
        {"Patch/Ps5/superbundlelayout/ufc_installpackage_01/cas_01.cas",9388222,3950613,"22e464ad48d1f1c815a778e236e89bab5e894cde3abccafb1ebf6c1e43bfc490","86171487e63a6d3ce50b10c987b783371bc2ccf0785f191c7f6eac37189b84ac",{{329236,"5c1d4b729f726c394c0195dc24a11ac9b9e74612","c2de14ddb82b2bafba3d64ba3c5180905e61e9bf"}}},
    };
}
inline std::vector<Spec> Specs(unsigned mask){
    if(mask>7)return {};
    auto out=ActorSpecs(mask&3u);
    if(mask&4u){auto planar=PlanarSpecs();out.insert(out.end(),planar.begin(),planar.end());}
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
    Clear();if(!mask)return true;if(title!="PPSA23566"||mask>7)return false;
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
