#include "kernel/producerMappingHistory.h"
#include <cassert>
#include <cstdio>
using namespace Kernel::ProducerMappingHistory;
int main() {
    // Exact #914 guest destination ranges; physical ranges are deliberately
    // modelled, not values claimed to have been captured on Android.
    const auto a = Span::From(0x20ed7fcb0ull,720);
    const auto b = Span::From(0x208880010ull,3184);
    const auto pa = Span::From(0x10000,720);
    const auto pb = Span::From(0x20000,3184);
    for (unsigned i = 0; i < 10000; ++i) {
        Journal<8> j;
        j.Record(10,20,Span::From(0x102e800000ull + 0x400000ull*i,0x400000),Span::From(0x400000ull*i+0x800000,0x400000));
        assert(j.Unchanged(10,20,a,pa) && j.Unchanged(10,20,b,pb));
        j.Record(20,23,Span::From(a.begin+320,4));
        assert(!j.Unchanged(10,23,a,pa) && j.Unchanged(10,23,b,pb));
        // An unrelated virtual address can alias the exact physical DWORD.
        j.Record(23,25,Span::From(0x500000000ull,4),Span::From(pb.begin+8,4));
        assert(!j.Unchanged(20,25,b,pb));
        assert(j.Unchanged(23,25,a,pa));
    }
    Journal<2> j;
    j.Record(1,3,Span::From(a.end,4));
    j.Record(3,5,{},Span::From(pa.end,4));
    assert(j.Unchanged(1,5,a,pa));
    j.Record(5,8,{},Span::From(pa.begin,1));
    assert(!j.Unchanged(1,8,a,pa));
    assert(!j.Unchanged(3,8,a,pa));
    assert(j.Unchanged(8,8,a,pa));
    assert(!j.Unchanged(2,5,a,pa));
    assert(!j.Unchanged(8,7,a,pa));
    assert(!j.Unchanged(0,8,a,pa));
    assert(!j.Unchanged(8,8,Span::From(UINT64_MAX,4),pa));
    Journal<2> invalid;
    invalid.Record(1,2,Span::From(UINT64_MAX,4));
    assert(!invalid.Unchanged(1,2,a,pa));
    Span combined;
    combined.Include(Span::From(0,4));
    combined.Include(Span::From(16,4));
    assert(combined.Intersects(Span::From(7,1)));
    assert(!combined.Intersects(Span::From(20,1)));
    std::puts("10000 disjoint and overlapping mapping histories, physical aliases, zero/discard, history loss and overflow: PASS");
}
