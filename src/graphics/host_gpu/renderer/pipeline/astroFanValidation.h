#pragma once
#include <algorithm>
#include <cstdint>
#include <span>

namespace Libs::Graphics::AstroFanValidation {
// Program identity and stage are checked by the caller. These are the other
// input operands copied by SubmitWalk; equality of a program entry alone
// does not establish equality of a particular invocation.
template<class Job, class Runtime>
constexpr bool SameInputs(const Job& job, const Runtime& runtime) {
    return std::ranges::equal(job.user_data, runtime.user_data) &&
           job.shader_base == runtime.shader_base &&
           job.mapped == runtime.mapped &&
           job.indirect_args_address == runtime.indirect_args_address &&
           (job.has_workgroup_counts
                ? std::ranges::equal(job.workgroup_counts, runtime.workgroup_counts)
                : runtime.workgroup_counts.empty());
}

enum Field : uint32_t {
    Buffers=1u, Images=2u, Samplers=4u, Flat=8u, User=16u,
    Reads=32u, Fill=64u, Specialization=128u, Bindless=256u,
    Native=512u, WriteGate=1024u
};
// Compare consumed values, not hashes or merely the list of read addresses.
// Native snapshot ownership is conservative: a distinct owner is a refusal.
template<class Snapshot, class Spec>
constexpr uint32_t Differences(const Snapshot& a, const Spec& as,
                               const Snapshot& b, const Spec& bs) {
    uint32_t mask=0;
    if (a.buffers!=b.buffers) mask|=Buffers;
    if (a.images!=b.images) mask|=Images;
    if (a.samplers!=b.samplers) mask|=Samplers;
    if (a.flattened_srt!=b.flattened_srt) mask|=Flat;
    if (a.user_data!=b.user_data) mask|=User;
    if (a.specialization_reads!=b.specialization_reads) mask|=Reads;
    if (!(a.uniform_fill==b.uniform_fill)) mask|=Fill;
    if (!(as==bs)) mask|=Specialization;
    if (a.bindless_heaps!=b.bindless_heaps) mask|=Bindless;
    if (a.native_srt!=b.native_srt) mask|=Native;
    if (a.write_descriptor_gate.address!=b.write_descriptor_gate.address ||
        a.write_descriptor_gate.expected!=b.write_descriptor_gate.expected) mask|=WriteGate;
    return mask;
}
} // namespace Libs::Graphics::AstroFanValidation
