#pragma once
#include <cstdint>
namespace Libs::Graphics::CompletedMetadataSlice {
// Read-only proof. The caller holds the native writer/dirty-range lock and
// verifies mapping and priority publication before and after this scan.
constexpr bool Eligible(uint64_t bytes,uint64_t writer,uint64_t known,uint64_t current,
                        bool coherent,bool exact) {
    return bytes>=4 && bytes<=8192 && !(bytes&3) && writer && writer<current &&
           writer<=known && coherent && exact;
}
template<class Read,class Reject>
bool Prove(uint64_t bytes,uint64_t writer,uint64_t known,uint64_t current,
           bool coherent,bool exact,Read&& read,Reject&& reject) {
    if(!Eligible(bytes,writer,known,current,coherent,exact))return false;
    for(uint64_t offset=0;offset<bytes;offset+=4) {
        uint32_t word=0;
        if(!read(offset,word))return false;
        if(reject(word))return true;
    }
    return false;
}
}
