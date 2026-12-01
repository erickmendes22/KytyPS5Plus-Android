#include "graphics/host_gpu/renderer/demonsDominantGeometry.h"
#include "graphics/guest_gpu/command_processor/indirectDrawPacketPolicy.h"
#include "graphics/host_gpu/renderer/indirectDispatchPolicy.h"
#include "graphics/host_gpu/renderer/demonsReadbackLead.h"
#include <cassert>
#include <cstdio>

using Libs::Graphics::ChooseIndirectDispatchSource;
using Libs::Graphics::IndirectDispatchSource;
using Libs::Graphics::ReserveIndirectLdsFromGpu;

// GPU-origin dispatch counts may already have been published into a cached
// Vulkan buffer, clearing dirty tracking while leaving the CPU's snapshot
// zero. Full preallocated LDS storage is required by every opted-in indirect
// dispatch, independent of CPU dirty flags and without extra allocation.
static_assert(ReserveIndirectLdsFromGpu(0x21c77f7dcull, true));
static_assert(ReserveIndirectLdsFromGpu(0x21c77f7f4ull, true));
static_assert(!ReserveIndirectLdsFromGpu(0x21c77f7dcull, false));
static_assert(!ReserveIndirectLdsFromGpu(0ull, true));

// No extra work is emitted when the GPU argument record really contains zero;
// only the unsafe early CPU return is suppressed for GPU-authored arguments.
static_assert(ChooseIndirectDispatchSource(true, true, false) == IndirectDispatchSource::Skip);
static_assert(ChooseIndirectDispatchSource(true, true, true) == IndirectDispatchSource::Gpu);
static_assert(ChooseIndirectDispatchSource(false, true, false) == IndirectDispatchSource::Gpu);
static_assert(ChooseIndirectDispatchSource(false, true, true) == IndirectDispatchSource::Gpu);
static_assert(ChooseIndirectDispatchSource(true, false, true) == IndirectDispatchSource::Cpu);
static_assert(ChooseIndirectDispatchSource(true, false, false) == IndirectDispatchSource::Cpu);

int main() {
    using Libs::Graphics::DemonsReadbackLead;
    constexpr uint64_t A=0x201234560, slow=30'000'000;
    DemonsReadbackLead lead;
    lead.Observe(A,4,10,slow);
    lead.NoteWrite(A,4,11); assert(!lead.Consume(11,true));
    lead.Observe(A,4,10,slow);
    lead.NoteWrite(A,4,12); assert(!lead.Consume(12,true));
    lead.Observe(A,4,20,slow);
    lead.NoteWrite(A+4,4,21); assert(!lead.Consume(21,true));
    lead.NoteWrite(A-4,8,22); assert(lead.HasPending() && lead.Consume(22,true));
    assert(!lead.Consume(22,true) && !lead.HasPending());
    lead.NoteWrite(A,4,23); assert(!lead.Consume(23,true));
    lead.NoteWrite(A,4,38); assert(!lead.Consume(38,false));
    assert(!lead.Consume(38,true));
    lead.NoteWrite(A,4,39); assert(!lead.Consume(40,true));
    lead.NoteWrite(A,4,41); assert(lead.Consume(41,true));
    lead.NoteWrite(A,4,9000); assert(!lead.Consume(9000,true));
    lead.Observe(A,4,9001,slow); lead.NoteWrite(A,4,9002); assert(!lead.Consume(9002,true));
    lead.Observe(A,4,9010,slow); lead.NoteWrite(A,4,9011); assert(lead.Consume(9011,true));
    DemonsReadbackLead bad;
    for (uint64_t t=1;t<=3;++t) {
        bad.Observe(A,4,t,100); bad.Observe(A,0,t,slow);
        bad.Observe(A,65,t,slow); bad.Observe(UINT64_MAX-1,4,t,slow);
    }
    bad.NoteWrite(A,4,4); assert(!bad.Consume(4,true));
    bad.NoteWrite(UINT64_MAX-1,4,5); assert(!bad.Consume(5,true));
    DemonsReadbackLead bound;
    for (uint64_t i=0;i<17;++i) { bound.Observe(A+64*i,4,1,slow); bound.Observe(A+64*i,4,2,slow); }
    bound.NoteWrite(A,4,3); assert(!bound.Consume(3,true));
    bound.NoteWrite(A+64*16,4,4); assert(bound.Consume(4,true));
    std::puts("demons readback lead policy passed");
    return 0;
}

namespace P = Libs::Graphics::IndirectDrawPacketPolicy;
static_assert(P::SubdrawRegister(0x000002a5u) == P::NoRegister);
static_assert(P::SubdrawRegister(0x800002a5u) == 0x2a5u);
static_assert(P::SubdrawRegister(0xd00002a5u) == 0x2a5u);
static_assert(!P::RequiresCpu(P::NoRegister,P::NoRegister));
static_assert(P::RequiresCpu(0x2a0u,P::NoRegister));
static_assert(P::RequiresCpu(P::NoRegister,0x2a5u));

namespace D = Libs::Graphics::DemonsDominantGeometry;
static_assert(D::CountOverlap(0x20934d2a4ull,4));
static_assert(D::CountOverlap(0x20934d2a0ull,20));
static_assert(!D::CountOverlap(0x20934d2a0ull,4));
static_assert(!D::CountOverlap(0x20934d2a8ull,4));
static_assert(D::CountOverlap(0x20934d000ull,4096));
static_assert(D::WatchedIndirectVs(0x6a9c615b413ad6bfull));
static_assert(D::ProbeDepthPs(0x3dce2bd78d58db62ull));
