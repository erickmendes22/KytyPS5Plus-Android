#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace Libs::Graphics::ProvenPublication {
// Only a full set of tracking pages can be superseded without preserving
// old bytes. The caller separately proves mapping, authority and ordering.
constexpr bool WholePages(uint64_t address,uint64_t bytes,uint64_t page,uint64_t limit) {
    return address && bytes && page && bytes<=limit && bytes<=UINT64_MAX-address &&
        address%page==0 && bytes%page==0;
}
struct Span { uint64_t address=0,bytes=0,offset=0; };
// Collect the exact dirty intervals, not merely the faulting byte. Refusal
// never drops an interval or permits a partial page ownership transfer.
template<size_t Capacity>
struct PageBatch {
    std::array<Span,Capacity> spans{};
    uint64_t begin=0,bytes=0,used=0;
    size_t count=0;
    bool valid=true;
    constexpr bool Add(uint64_t start,uint64_t end) {
        if(!valid || !bytes || bytes>UINT64_MAX-begin || end<=start || start<begin ||
           end-begin>bytes || count==Capacity ||
           (count && start<spans[count-1].address+spans[count-1].bytes)) {
            valid=false;return false;
        }
        spans[count++]={start,end-start,used};used+=end-start;
        return true;
    }
    constexpr bool Complete() const {return valid && count!=0 && used<=bytes;}
};
}
