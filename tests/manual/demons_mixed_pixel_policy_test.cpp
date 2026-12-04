#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/host_gpu/renderer/demonsNativeBufferClear.h"
#include <cassert>
#include <initializer_list>
using namespace Libs::Graphics::DemonsMixedPixel;
int main() {
    for (auto shader : {Lighting, Composite, uint64_t{42}}) {
        assert(!OrderedWriter(shader,0,100));
        assert(!OrderedWriter(shader,101,100));
        assert(OrderedWriter(shader,100,100));
        assert(OrderedWriter(shader,99,100) == Consumer(shader));
    }
    assert(MayReadCompletedPage(false,true,0,100));
    assert(MayReadCompletedPage(false,true,100,100));
    assert(!MayReadCompletedPage(true,true,100,100));
    assert(MayReadCompletedPage(true,false,101,100));
    assert(!MayReadCompletedPage(false,false,100,100));
    assert(CanRetryNative(4,true));
    assert(!CanRetryNative(4,false));
    assert(!CanRetryNative(8,true));
    assert(!CanRetryNative(0,true));
    namespace Hot = Libs::Graphics::DemonsSrtHot;
    for (auto op : {0x15u,0x25u,0x2du,0x35u,0x38u}) {
        assert(Hot::SharedMatrixLeaf(0xced3513fca739c65ull,op,Hot::MatrixBegin));
        assert(Hot::SharedMatrixLeaf(0xd95ac098a977da71ull,op,Hot::MatrixBegin+Hot::MatrixBytes-4));
        assert(!Hot::SharedMatrixLeaf(1,op,Hot::MatrixBegin-4));
        assert(!Hot::SharedMatrixLeaf(1,op,Hot::MatrixBegin+Hot::MatrixBytes));
        assert(!Hot::SharedMatrixLeaf(1,op,Hot::MatrixBegin+1));
        assert(!Hot::SharedMatrixLeaf(0,op,Hot::MatrixBegin));
    }
    assert(!Hot::SharedMatrixLeaf(1,0x16,Hot::MatrixBegin));
    // Reproduce the captured 0x35 writer identity. Historical host-page
    // use must not block the exact current writer, but no other reader,
    // opcode, interval, absent, ambiguous or stale claim can pass.
    {
        constexpr auto shader=Hot::MatrixReaderShader;
        constexpr auto addr=Hot::MatrixHotWord;
        constexpr auto tick=103943ull;
        Hot::Reader claim{};
        claim.address=addr;claim.begin=Hot::MatrixBegin;claim.size=Hot::MatrixBytes;
        claim.writer=Hot::MatrixProducerShader;claim.tick=tick;claim.measured=true;
        for(uint64_t a=Hot::MatrixBegin;a<Hot::MatrixBegin+Hot::MatrixBytes;a+=4) {
            assert(Hot::MatrixCurrentProducer(claim,shader,0x35,a,tick,tick));
            assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,a,tick-1,tick));
            assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,a,tick,tick+1));
            assert(!Hot::MatrixCurrentProducer(claim,shader^1,0x35,a,tick,tick));
            assert(!Hot::MatrixCurrentProducer(claim,shader,0x16,a,tick,tick));
        }
        assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,Hot::MatrixBegin-4,tick,tick));
        assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,Hot::MatrixBegin+Hot::MatrixBytes,tick,tick));
        assert(Hot::MatrixRun(shader,0x35,addr,64));
        assert(!Hot::MatrixRun(shader,0x35,addr,68));
        assert(!Hot::MatrixRun(shader,0x35,addr+1,4));
        claim.ambiguous=true;
        assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,addr,tick,tick));
        claim.ambiguous=false;claim.measured=false;
        assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,addr,tick,tick));
        claim.measured=true;claim.writer^=1;
        assert(!Hot::MatrixCurrentProducer(claim,shader,0x35,addr,tick,tick));
    }
    constexpr auto late = uint64_t{0x87f8e2aba008556dull};
    static_assert(!Hot::LateScalarConsumer(0x87f8e2ab12345678ull));
    assert(!Hot::ObservedSlowScalar(late));
    Hot::ObserveSlowScalar(late,16);assert(!Hot::ObservedSlowScalar(late));
    Hot::ObserveSlowScalar(late,4);assert(Hot::ObservedSlowScalar(late));
    assert(!Hot::ObservedSlowScalar(late^1u));
    static_assert(Hot::LateScalarConsumer(late));
    static_assert(Hot::ScalarConsumer(late));
    static_assert(!Hot::LateScalarConsumer(late ^ (uint64_t{1} << 32)));
    static_assert(!Hot::ScalarConsumer(Hot::Consumers[0]));
    assert(Hot::Hint(late) == 0); // never trust a guessed address
    assert(Hot::Observe(late,0x2080002a8ull,16) == nullptr);
    assert(Hot::Hint(late) == 0);
    assert(Hot::Observe(late,0x2080002a8ull,4) != nullptr);
    assert(Hot::Hint(late) == 0x2080002a8ull);
    Hot::Claim(0x22e0328668b00aa3ull,0x208000000ull,4096,100);
    assert(Hot::Lookup(late)->writer == 0x22e0328668b00aa3ull);
    assert(Hot::Lookup(late)->tick == 100);
    assert(Hot::WantCode(late));
    assert(Hot::Observe(late,0x2080012a8ull,4) != nullptr);
    assert(Hot::Hint(late) == 0x2080012a8ull);
    assert(Hot::Lookup(late)->writer == 0); // address changes invalidate provenance
    assert(!OrderedWriter(late,99,100)); // legacy predicate unchanged
    assert(OrderedObservedNativeWord(true,99,100));
    assert(OrderedObservedNativeWord(true,100,100));
    assert(!OrderedObservedNativeWord(true,0,100));
    assert(!OrderedObservedNativeWord(true,101,100));
    assert(!OrderedObservedNativeWord(false,99,100));

    constexpr auto witness = Hot::DispatchReadShader;
    constexpr auto address = Hot::DispatchReadAddress;
    constexpr auto writer = uint64_t{0x22e0328668b00aa3ull};
    assert(Hot::WantCode(witness)); // capture even on a cached permutation
    assert(!Hot::Consumer(witness) && !Hot::ScalarConsumer(witness));
    assert(!Hot::BeginDispatchRead(witness ^ 1, 0x15, address, 4));
    assert(!Hot::BeginDispatchRead(witness, 0x16, address, 4));
    assert(!Hot::BeginDispatchRead(witness, 0x15, address + 4, 4));
    assert(!Hot::BeginDispatchRead(witness, 0x15, address, 16));

    assert(Hot::BeginDispatchRead(witness, 0x15, address, 4));
    assert(!Hot::BeginDispatchRead(witness, 0x15, address, 4));
    Hot::CompleteDispatchDownload(address, 4, 2'000'000);
    assert(!Hot::FinishDispatchRead(true, 0)); // no associated download provenance
    Hot::Claim(writer, address + 2, 2, 30);
    assert(Hot::dispatch_binding.ambiguous); // only two of four bytes
    Hot::Claim(writer, address - 16, 32, 31);
    assert(!Hot::dispatch_binding.ambiguous);
    Hot::Claim(writer, address - 16, 32, 31);
    assert(Hot::dispatch_binding.ambiguous); // two claims on the same tick
    Hot::Claim(writer, address - 16, 32, 32);
    Hot::Claim(writer ^ 1, address + 12, 4, 32);
    assert(Hot::dispatch_binding.ambiguous); // a write to the last DWORD matters
    Hot::Claim(writer, address - 16, 32, 32 + 1);
    const std::array<uint32_t, 4> operand {0x0907b020u, 0x00040002u, 9000u, 0x00014004u};
    assert(Hot::BeginDispatchRead(witness, 0x15, address, 4));
    Hot::NoteDispatchRead(address, 4, 33, 38, true, true, 0, true);
    Hot::NoteDispatchPublication(address + 4, operand.data(), sizeof(operand));
    Hot::NoteDispatchPublication(address, operand.data(), sizeof(operand) - 4);
    assert(!Hot::dispatch_read.published_descriptor_available);
    Hot::NoteDispatchPublication(address, operand.data(), sizeof(operand));
    assert(Hot::dispatch_read.published_descriptor_available);
    assert(Hot::dispatch_read.published_descriptor == operand);
    Hot::Claim(writer ^ 1, address - 16, 32, 37);
    Hot::CompleteDispatchDownload(address, 4, 2'000'000);
    assert(Hot::FinishDispatchRead(true, 0x0907b020u));
    assert(!Hot::FinishDispatchRead(true, 0x0907b020u));
    assert(Hot::dispatch_read.covered && Hot::dispatch_read.writer_tick == 33);
    assert(Hot::dispatch_read.descriptor_covered);
    const std::array<uint32_t, 4> stale {0x0907b021u, 0x00040002u, 9000u, 0x00014004u};
    assert(Hot::MatchesDispatchDescriptor(0, operand));
    assert(!Hot::MatchesDispatchDescriptor(1, operand));
    assert(!Hot::MatchesDispatchDescriptor(0, stale));
    assert(!Hot::MatchesDispatchDescriptor(0, std::span(operand).first(3)));
    const std::array<uint32_t, 12> producer_inputs {0, 1, 180, 3, 4, 5, 180, 7, 8, 9, 10, 11};
    Hot::NoteDispatchProducer(33, "exact_snapshot", 180, 180, producer_inputs);
    assert(Hot::FindDispatchProducer(33)->period == 180);
    assert(Hot::FindDispatchProducer(33)->user_data == producer_inputs);
    assert(Hot::FindDispatchProducer(32) == nullptr);
    Hot::NoteDispatchProducer(41, "source_not_authoritative", 180, 0, producer_inputs);
    assert(Hot::FindDispatchProducer(33) == nullptr);
    assert(Hot::FindDispatchProducer(41)->period == 0);
    assert(Hot::dispatch_read.reference_available && Hot::dispatch_read.reference == 0);
    assert(Hot::dispatch_read.candidate.writer == writer); // retained across the wait
    assert(Hot::dispatch_read.candidate.tick == 33);
    for (unsigned sample = 1; sample < Hot::DispatchReadBudget; ++sample) {
        assert(Hot::BeginDispatchRead(witness, 0x15, address, 4));
        Hot::NoteDispatchRead(address, 4, 0, 38, false);
        Hot::CompleteDispatchDownload(address, 4, 2'000'000);
        assert(Hot::FinishDispatchRead(false, operand[0]));
        assert(!Hot::dispatch_read.covered);
        assert(!Hot::dispatch_read.descriptor_covered);
        assert(!Hot::dispatch_read.reference_available);
        assert(!Hot::dispatch_read.published_descriptor_available);
        assert(!Hot::MatchesDispatchDescriptor(sample, operand));
    }
    assert(!Hot::BeginDispatchRead(witness, 0x15, address, 4));

    namespace Clear = Libs::Graphics::DemonsNativeBufferClear;
    namespace Producer = Libs::Graphics::ExactSmallProducer;
    namespace Domain = Libs::Graphics::ProducerSamplerDomain;
    constexpr uint64_t first_reader = 0x1234567812345678ull;
    constexpr uint64_t later_reader = 0x2345678923456789ull;
    assert(!Hot::WorthTryingScalarProof(first_reader, address));
    assert(!Hot::WorthTryingScalarProof(later_reader, address));
    Hot::slow_srt_pages.Observe(address, 16);
    Hot::slow_srt_pages.Observe(address + 1, 4);
    assert(!Hot::WorthTryingScalarProof(later_reader, address));
    Hot::slow_srt_pages.Observe(address, 4);
    assert(Hot::WorthTryingScalarProof(first_reader, address));
    assert(Hot::WorthTryingScalarProof(later_reader, address));
    assert(!Hot::ObservedSlowScalar(later_reader)); // this reader never paid for a wait
    assert(Hot::WorthTryingScalarProof(later_reader, address + 4));
    using Page = Hot::SlowSrtPages;
    assert(Page::CanDefer(Hot::slow_srt_pages.Lookup(address + 4), false));
    assert(!Hot::WorthTryingScalarProof(later_reader, address + Hot::SlowSrtPages::PageSize));
    assert(Producer::MayReadOrdinary(0x15, 4, Hot::WorthTryingScalarProof(later_reader, address)));
    assert(!Producer::MayReadOrdinary(0x16, 4, Hot::WorthTryingScalarProof(later_reader, address)));
    constexpr uint64_t collision_stride = uint64_t{1} << 40;
    for (uint64_t i = 1; i < Hot::SlowSrtPages::ProbeCount; ++i) {
        const auto collision = address + i * collision_stride;
        assert(Hot::SlowSrtPages::FirstSlot(collision) == Hot::SlowSrtPages::FirstSlot(address));
        Hot::slow_srt_pages.Observe(collision, 4);
        assert(Hot::WorthTryingScalarProof(later_reader, collision));
    }
    const auto full_bucket = address + Hot::SlowSrtPages::ProbeCount * collision_stride;
    Hot::slow_srt_pages.Observe(full_bucket, 4);
    assert(!Hot::WorthTryingScalarProof(later_reader, full_bucket));
    assert(Hot::WorthTryingScalarProof(later_reader, address));
    Hot::slow_srt_pages.Observe(address + 4, 16, Page::Use::HostOperand);
    Hot::slow_srt_pages.Observe(address, 4); // A later shader leaf cannot downgrade the CPU dependency.
    assert(Hot::slow_srt_pages.Lookup(address) == Page::Use::HostOperand);
    assert(!Page::CanDefer(Hot::slow_srt_pages.Lookup(address), true));
    assert(Hot::WorthTryingScalarProof(later_reader, address));
    Page span;
    const auto next_page = (address & ~(Page::PageSize - 1)) + Page::PageSize;
    span.Observe(next_page - 4, 8, Page::Use::HostOperand);
    assert(span.Lookup(next_page - 4) == Page::Use::HostOperand);
    assert(span.Lookup(next_page) == Page::Use::HostOperand);
    assert(Page::CanDefer(span.Lookup(next_page + Page::PageSize), true));
    assert(Clear::MatchesCode(Clear::Shader, Clear::Code));
    assert(!Clear::MatchesCode(witness, Clear::Code));
    auto changed = Clear::Code;
    changed[9] ^= 4;
    assert(!Clear::MatchesCode(Clear::Shader, changed));
    assert(!Clear::MatchesCode(Clear::Shader, std::span(Clear::Code).first(27)));
    Hot::dispatch_user_data = std::span(operand);
    Hot::dispatch_operands_complete = true;
    for (size_t i = 0; i < Hot::dispatch_operands.size(); ++i) Hot::NoteDispatchOperand(address, operand, true);
    assert(Hot::dispatch_operands_complete && Hot::dispatch_operand_count == Hot::dispatch_operands.size());
    assert(Hot::dispatch_operands.back().address == address && Hot::dispatch_operands.back().words[3] == operand[3]);
    Hot::NoteDispatchOperand(address, operand, true);
    assert(!Hot::dispatch_operands_complete && Hot::dispatch_operand_count == Hot::dispatch_operands.size());
    Hot::dispatch_user_data = {};
    for (auto flags : {0u, 8u, 16u, 24u, 0x2000u, 0x2008u, 0x2010u, 0x2018u}) {
        for (uint32_t x = 1; x <= 256; ++x) {
            const auto groups = (x + 63) / 64;
            assert(Clear::DispatchInvocations(0x61 | flags, x, groups, 256) == x);
            assert(Clear::DispatchInvocations(0x41 | flags, x, x, 256) == x * 64);
            assert(Clear::DispatchInvocations(0x61 | flags, x, groups + 1, 256) == 0);
        }
    }
    assert(Clear::DispatchInvocations(0x8041, 1, 1, 1) == 0);
    assert(Clear::DispatchInvocations(0x40, 1, 1, 1) == 0);
    assert(Clear::DispatchInvocations(0x61, 0, 1, 1) == 0);
    assert(Clear::DispatchInvocations(0x61, 65, 2, 1) == 0);
    assert(Clear::DispatchInvocations(0x41, UINT32_MAX, UINT32_MAX, UINT32_MAX) == 0);
    const auto tuples = Domain::BuildIndexDomain(180, 168, 180);
    const Domain::Domain expected_tuples {{168, 169, 170, 171},
                                          {Domain::Zero, Domain::Zero, Domain::Zero, Domain::Zero}};
    assert(tuples == expected_tuples);
    Producer::ReadRecord record {};
    record.writer = 42;
    record.destination = {0x208000100ull, 720};
    record.proof = Libs::Graphics::ExactModuloCertificate::Lookup(180);
    const Clear::Descriptor clear_descriptor {0x08001000, 0x00040002, 0x00002421, 0x00014004};
    std::ranges::copy(clear_descriptor, record.source.begin() + Clear::FirstWord);
    Clear::Descriptor bound{};
    const auto descriptor_address = record.destination.address + Clear::FirstWord * 4;
    Hot::slow_srt_pages.Observe(descriptor_address, 4);
    uint32_t value = 0;
    assert(Hot::WorthTryingScalarProof(later_reader, descriptor_address));
    assert(!record.Word(descriptor_address, value)); // two possible producer values still force the fallback
    assert(Clear::WritableCandidate(record, descriptor_address, bound) && bound == clear_descriptor);
    assert(Clear::ScalarAddress(bound[0], bound[1]) == 0x208001000ull);
    assert(!Clear::WritableCandidate(record, descriptor_address - 4, bound));
    record.source[171] ^= 0x1000;
    assert(!Clear::WritableCandidate(record, descriptor_address, bound));
    record.source[171] = clear_descriptor[3];
    record.proof = Libs::Graphics::ExactModuloCertificate::Lookup(179);
    assert(!Clear::WritableCandidate(record, descriptor_address, bound));
}
