#include "graphics/host_gpu/renderer/ExactSmallProducerRead.h"
#include <cassert>
#include <cstdio>
using namespace Libs::Graphics::ExactSmallProducer;

static Shape Make(unsigned words, uint64_t address) {
    return {{0x2000000,4u*words},{address,4u*words},{0x3000000,16},words,(words+63)/64};
}

int main() {
    std::array<uint32_t,796> data{};
    ReadTable table;
    uint64_t writer=0, checks=0;
    auto arm=[&](const Shape& shape){
        ++writer;
        for(unsigned i=0;i<shape.words;++i) data[i]=uint32_t(writer+i);
        return table.Arm(shape,std::span(data).first(shape.words),
                         std::array{shape.words,shape.words,0u,0u},{1,2},writer,1);
    };
    auto check=[&](const Shape& shape,uint64_t version) {
        unsigned index=shape.words==180?48:170;
        auto address=shape.destination.address+4*index;
        auto* record=table.Find(address,4);
        std::array<uint32_t,1> out{};
        assert(record && record->writer==version);
        assert(table.Read(*record,shape.words==180?Lighting:0x87f8e2aba008556dull,address,out));
        assert(out[0]==uint32_t(version+index));
        ++checks;
    };
    for(unsigned words:{180u,796u}){
        auto cold=Make(words,0x20ed7fcb0ull);
        auto hot=Make(words==180?796:180,0x208880010ull);
        table.Invalidate(0,0);
        assert(arm(cold));auto version=writer;
        for(unsigned i=0;i<100000;++i){
            assert(arm(hot));check(hot,writer);
            assert(table.Find(cold.destination.address+192,4));
        }
        check(cold,version);
        // Saturate both banks and refuse a third disjoint destination in each.
        const auto second=Make(words,0x210000000ull);
        const auto other=Make(hot.words,0x212000000ull);
        const auto hot_version=writer;
        assert(arm(second));auto v2=writer;
        assert(arm(other));auto v3=writer;
        assert(!arm(Make(words,0x214000000ull)));
        assert(!arm(Make(hot.words,0x216000000ull)));
        check(cold,version);check(hot,hot_version);check(second,v2);check(other,v3);
        // Reuse an invalidated slot even when both banks were full.
        table.Invalidate(second.destination.address+4,4);
        assert(!table.Find(second.destination.address+192,4));
        assert(arm(second));check(second,writer);
        // A write overlapping the other bank invalidates it even on refusal.
        auto overlap=Make(hot.words,cold.destination.address);
        assert(!arm(overlap));
        assert(!table.Find(cold.destination.address+192,4));
        check(hot,hot_version);check(other,v3);
        // Exhaust the existing reader budget, then reuse the expired record.
        auto addr=hot.destination.address+(hot.words==180?192:680);
        while(table.Find(addr,4))check(hot,hot_version);
        assert(arm(Make(hot.words,0x214000000ull)));check(other,v3);
    }
    std::printf("bursts=200000 validated_reads=%llu table_bytes=%zu\n",
                static_cast<unsigned long long>(checks),sizeof(table));
}
