#pragma once
#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <span>

namespace Libs::Graphics::NativeProducerInputProof {
// Actual bytes transferred to the native owner, not a remembered guest value.
// Only the serial recorder may mutate or consult this table.
struct Mapping { uint64_t backing=0, virt=0; bool operator==(const Mapping&) const=default; };
template<size_t Words=180,size_t Slots=16> struct TableOf {
    static constexpr size_t MaxWords=Words, Capacity=Slots;
    struct Entry {
        uint64_t address=0,bytes=0;
        Mapping mapping{};
        const void* owner=nullptr;
        std::array<uint32_t,MaxWords> words{};
        std::bitset<MaxWords> valid{};
    };
    std::array<Entry,Capacity> entries{};
    size_t next=0;
    bool Active() const {return next!=0;}
    static bool Valid(uint64_t a,uint64_t n){return n&&!(a&3u)&&!(n&3u)&&n<=MaxWords*4&&n<=UINT64_MAX-a;}
    bool Tracks(uint64_t a,uint64_t n) const {
        if(!Active() || !Valid(a,n))return false;
        for(const auto& e:entries)if(e.bytes>=n&&a>=e.address&&a-e.address<=e.bytes-n)return true;
        return false;
    }
    void Watch(uint64_t a,uint64_t n,Mapping mapping){
        if(!Valid(a,n)||!mapping.backing||!mapping.virt)return;
        for(auto& e:entries)if(e.address==a&&e.bytes==n){
            if(e.mapping!=mapping){e.valid.reset();e.owner=nullptr;e.mapping=mapping;}
            return;
        }
        auto& e=entries[next++%Capacity]; e={};e.address=a;e.bytes=n;e.mapping=mapping;
    }
    void Invalidate(uint64_t a,uint64_t n){
        for(auto& e:entries)if(e.bytes&&(!n||n>UINT64_MAX-a||(a<e.address+e.bytes&&e.address<a+n))){e.valid.reset();e.owner=nullptr;}
    }
    void Upload(const void* owner,uint64_t a,std::span<const uint8_t> bytes){
        if(!owner||bytes.empty()||bytes.size()>UINT64_MAX-a)return;
        for(auto& e:entries){
            if(!e.bytes||a>=e.address+e.bytes||e.address>=a+bytes.size())continue;
            if(e.owner!=owner){e.valid.reset();e.owner=owner;}
            for(size_t i=0;i<e.bytes/4;++i){
                const auto word=e.address+i*4;
                if(word>=a+bytes.size()||a>=word+4)continue;
                if(word<a||word+4>a+bytes.size()){e.valid.reset(i);continue;}
                std::memcpy(&e.words[i],bytes.data()+word-a,4);e.valid.set(i);
            }
        }
    }
    bool Read(const void* owner,uint64_t a,Mapping mapping,std::span<uint32_t> output)const{
        if(!owner||!Valid(a,output.size_bytes())||!mapping.backing||!mapping.virt)return false;
        for(const auto& e:entries){
            if(e.owner!=owner||e.mapping!=mapping||a<e.address||output.size_bytes()>e.bytes||a-e.address>e.bytes-output.size_bytes())continue;
            const auto first=(a-e.address)/4;
            bool complete=true;for(size_t i=0;i<output.size();++i)complete&=e.valid[first+i];
            if(!complete)continue;
            std::copy_n(e.words.begin()+first,output.size(),output.begin());return true;
        }
        return false;
    }
};
using Table=TableOf<>;
using MatrixTable=TableOf<796,6>;
}
