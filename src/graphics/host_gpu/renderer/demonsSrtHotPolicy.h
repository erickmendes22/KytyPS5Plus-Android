#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <unordered_set>
namespace Libs::Graphics::DemonsSrtHot {
inline constexpr std::array<uint64_t,5> Consumers {
    0xdbdf1d552109bd9dull,0xd9a54cb7b549b1b9ull,0x1114dd977f3d0adbull,
    0xaff9c7ef505c6253ull,0x3265b01ed00a5c01ull
};
// Full hash recovered from the measured shader, not a prefix match.
inline constexpr bool LateScalarConsumer(uint64_t h){return h==0x87f8e2aba008556dull;}
// A measured slow scalar is a performance hint, not proof of a resource value.
// Each eligible resource plan and each native owner are independently verified.
inline thread_local std::unordered_set<uint64_t> slow_scalar_consumers;
inline void ObserveSlowScalar(uint64_t shader,uint64_t bytes) {
    if(shader && bytes==4)slow_scalar_consumers.insert(shader);
}
inline bool ObservedSlowScalar(uint64_t shader) {
    return slow_scalar_consumers.contains(shader);
}
// A fallback may publish an entire CPU page. Admit other eligible words on
// that page before the CPU wait moves to a neighboring dword or shader.
// This hint conveys no ownership. The native word and CPU proof paths still
// validate the live mapping, backing publications and current GPU version.
struct SlowSrtPages {
    enum class Use : uint8_t { Unseen, ShaderScalar, HostOperand };
    struct Entry {
        uint64_t page = 0;
        Use use = Use::Unseen;
    };

    static constexpr size_t Slots = 128;
    static constexpr size_t ProbeCount = 4;
    static constexpr uint64_t PageSize = 4096;
    std::array<Entry, Slots> pages{};
    size_t size = 0;

    static constexpr size_t FirstSlot(uint64_t page) {
        return ((page >> 12) ^ (page >> 19) ^ (page >> 26)) & (Slots - 1);
    }

    void Observe(uint64_t address, uint64_t bytes, Use use = Use::ShaderScalar) {
        if (!address || (address & 3u) || (bytes & 3u) || bytes == 0 || bytes > 64 ||
            bytes - 1 > UINT64_MAX - address || use == Use::Unseen ||
            (use == Use::ShaderScalar && bytes != 4)) return;
        const auto page = address & ~(PageSize - 1);
        Remember(page, use);
        const auto end_page = (address + bytes - 1) & ~(PageSize - 1);
        if (end_page != page) Remember(end_page, use);
    }

    [[nodiscard]] Use Lookup(uint64_t address) const {
        const auto page = address & ~(PageSize - 1);
        if (!page) return Use::Unseen;
        const auto first = FirstSlot(page);
        for (size_t probe = 0; probe < ProbeCount; ++probe) {
            const auto& slot = pages[(first + probe) & (Slots - 1)];
            if (slot.page == page) return slot.use;
            if (slot.page == 0) break;
        }
        return Use::Unseen;
    }

    [[nodiscard]] bool Contains(uint64_t address) const {
        return Lookup(address) != Use::Unseen;
    }

    // A blocking host operand on this page has demonstrated that deferring
    // shader leaves alone can move the wait and add a GPU snapshot copy.
    [[nodiscard]] static constexpr bool CanDefer(Use use, bool observed_shader) {
        return use != Use::HostOperand && (use == Use::ShaderScalar || observed_shader);
    }

private:
    void Remember(uint64_t page, Use use) {
        if (!page) return;
        const auto first = FirstSlot(page);
        for (size_t probe = 0; probe < ProbeCount; ++probe) {
            auto& slot = pages[(first + probe) & (Slots - 1)];
            if (slot.page == page) {
                if (use == Use::HostOperand) slot.use = use;
                return;
            }
            if (slot.page == 0) {
                slot = {page, use};
                ++size;
                return;
            }
        }
    }
};
inline thread_local SlowSrtPages slow_srt_pages;
inline constexpr bool Consumer(uint64_t h){for(auto v:Consumers)if(v==h)return true;return LateScalarConsumer(h);}
inline constexpr bool ScalarConsumer(uint64_t h){return Consumer(h)&&h!=Consumers[0];}
inline bool WorthTryingScalarProof(uint64_t shader, uint64_t address) {
    return ScalarConsumer(shader) || ObservedSlowScalar(shader) || slow_srt_pages.Contains(address);
}
inline bool Enabled(){static const bool enabled=[] {const char* v=std::getenv("KYTY_DS_PERF");return v&&std::strcmp(v,"1")==0;}();return enabled;}
struct Reader {
    uint64_t address=0,writer=0,begin=0,size=0,tick=0;
    unsigned reports=0;bool measured=false,ambiguous=false;
};
// The normal-mode 0x15 witness. Its diagnostics do not grant admission to
// any of the native SRT paths.
inline constexpr uint64_t DispatchReadShader = 0x699189988ff38285ull;
inline constexpr uint64_t DispatchReadAddress = 0x20ed7ff50ull;
inline constexpr unsigned DispatchReadBudget = 4;
inline constexpr uint64_t DispatchDescriptorBytes = 16;

struct DispatchProducerEvidence {
    uint64_t tick = 0;
    const char* reason = nullptr;
    uint32_t words = 0, period = 0;
    std::array<uint32_t, 12> user_data{};
};
inline thread_local std::array<DispatchProducerEvidence, 8> dispatch_producers{};
inline void NoteDispatchProducer(uint64_t tick, const char* reason, uint32_t words, uint32_t period,
                                 std::span<const uint32_t, 12> user_data) {
    auto& record = dispatch_producers[tick % dispatch_producers.size()];
    record = {tick, reason, words, period, {}};
    for (size_t i = 0; i < user_data.size(); ++i) record.user_data[i] = user_data[i];
}
inline const DispatchProducerEvidence* FindDispatchProducer(uint64_t tick) {
    const auto& record = dispatch_producers[tick % dispatch_producers.size()];
    return tick != 0 && record.tick == tick ? &record : nullptr;
}

struct DispatchReadEvidence {
    Reader candidate;
    uint64_t writer_tick = 0, reader_tick = 0, elapsed_ns = 0;
    bool covered = false;
    bool reference_available = false;
    uint32_t reference = 0;
    bool descriptor_covered = false;
    bool read_ok = false;
    uint32_t observed_word = 0;
    uint32_t flat_slot = UINT32_MAX;
    bool published_descriptor_available = false;
    bool source_descriptor_available = false;
    std::array<uint32_t, 4> published_descriptor{};
    std::array<uint32_t, 4> source_descriptor{};
};
inline thread_local Reader dispatch_binding;
inline thread_local DispatchReadEvidence dispatch_read;
inline thread_local unsigned dispatch_read_reports = 0;
inline thread_local bool dispatch_read_pending = false;
inline thread_local std::span<const uint32_t> dispatch_user_data;
struct DispatchOperand {
    uint64_t address = 0;
    uint32_t count = 0;
    bool ok = false;
    std::array<uint32_t, 16> words{};
};
inline thread_local std::array<DispatchOperand, 64> dispatch_operands;
inline thread_local size_t dispatch_operand_count = 0;
inline thread_local bool dispatch_operands_complete = false;
inline void NoteDispatchOperand(uint64_t address, std::span<const uint32_t> words, bool ok) {
    if (dispatch_user_data.empty() || !dispatch_operands_complete) return;
    if (words.empty() || words.size() > DispatchOperand{}.words.size() ||
        dispatch_operand_count == dispatch_operands.size()) {
        dispatch_operands_complete = false;
        return;
    }
    auto& operand = dispatch_operands[dispatch_operand_count++];
    operand.address = address;
    operand.count = static_cast<uint32_t>(words.size());
    operand.ok = ok;
    for (size_t i = 0; i < words.size(); ++i) operand.words[i] = ok ? words[i] : 0;
}

inline bool BeginDispatchRead(uint64_t shader, uint32_t opcode, uint64_t address, uint64_t bytes) {
    if (address != DispatchReadAddress || bytes != 4 || opcode != 0x15 ||
        shader != DispatchReadShader || dispatch_read_pending ||
        dispatch_read_reports >= DispatchReadBudget)
        return false;
    dispatch_read = {};
    dispatch_read_pending = true;
    return true;
}
inline void NoteDispatchRead(uint64_t address, uint64_t bytes, uint64_t writer, uint64_t reader,
                             bool covered, bool reference_available = false, uint32_t reference = 0,
                             bool descriptor_covered = false) {
    if (!dispatch_read_pending || address != DispatchReadAddress || bytes != 4) return;
    dispatch_read = {dispatch_binding, writer, reader, 0, covered, reference_available, reference,
                     descriptor_covered};
}
inline void CompleteDispatchDownload(uint64_t address, uint64_t bytes, uint64_t elapsed_ns) {
    if (dispatch_read_pending && address == DispatchReadAddress && bytes == 4 &&
        dispatch_read.reader_tick != 0)
        dispatch_read.elapsed_ns = elapsed_ns;
}
// Observe bytes the existing readback publishes from its own mapped copy.
inline void NoteDispatchPublication(uint64_t begin, const void* data, uint64_t bytes) {
    auto& read = dispatch_read;
    if (!dispatch_read_pending || !read.descriptor_covered || !data || begin > DispatchReadAddress ||
        bytes < DispatchDescriptorBytes || DispatchReadAddress - begin > bytes - DispatchDescriptorBytes) return;
    std::memcpy(read.published_descriptor.data(), static_cast<const uint8_t*>(data) + (DispatchReadAddress - begin),
                DispatchDescriptorBytes);
    read.published_descriptor_available = true;
}
inline bool FinishDispatchRead(bool read_ok, uint32_t observed_word) {
    if (!dispatch_read_pending) return false;
    dispatch_read_pending = false;
    if (dispatch_read.elapsed_ns < 1'000'000) return false;
    dispatch_read.read_ok = read_ok;
    dispatch_read.observed_word = observed_word;
    ++dispatch_read_reports;
    return true;
}
inline bool MatchesDispatchDescriptor(unsigned before, std::span<const uint32_t> raw) {
    return dispatch_read_reports == before + 1 && dispatch_read.read_ok &&
           raw.size_bytes() == DispatchDescriptorBytes && raw.front() == dispatch_read.observed_word;
}
// Seed observed addresses only for diagnostic provenance, never correctness.
inline thread_local std::array<Reader,6> readers=[]{
    std::array<Reader,6> a{};
    a[0].address=0x20ec7ff44ull;a[1].address=0x20ed7fd70ull;
    a[2].address=a[3].address=0x2088800d0ull;a[4].address=0x20ed7fd50ull;
    return a;
}();
inline Reader* Lookup(uint64_t h){for(size_t i=0;i<Consumers.size();++i)if(Consumers[i]==h)return &readers[i];return LateScalarConsumer(h)?&readers.back():nullptr;}
inline uint64_t Hint(uint64_t h){const auto* r=Lookup(h);return r&&r->measured?r->address:0;}

// #942: the repeatedly measured 0x35 VS reads the matrix at +0xc0 of
// the 796-DWORD producer. The address is a performance scope, not proof
// of contents. Every actual native leaf still needs the SSA, mapping,
// exact writer, dirty ownership and publication checks.
inline constexpr uint64_t MatrixReaderShader = 0xaff9c7ef505c6253ull;
inline constexpr uint64_t MatrixProducerShader = 0x22e0328668b00aa3ull;
inline constexpr uint64_t MatrixBegin = 0x208880010ull;
inline constexpr uint64_t MatrixBytes = 3184;
inline constexpr uint64_t MatrixHotWord = MatrixBegin + 192;
// Scope only: the caller must prove its writer, mapping, native owner and SSA leaf.
constexpr bool SharedMatrixLeaf(uint64_t shader,uint32_t opcode,uint64_t address) {
    return shader && (opcode==0x15u || opcode==0x25u || opcode==0x2du || opcode==0x35u || opcode==0x38u) &&
        !(address&3u) && address>=MatrixBegin && address-MatrixBegin<=MatrixBytes-4;
}
// #962 late 0x15 scalar on the 180-DWORD table. This is permission
// to attempt a GPU-only SSA leaf, not a proof of its numerical value.
constexpr bool HotSamplerLeaf(uint64_t shader,uint32_t opcode,uint64_t address) {
    return shader==0x71e0e2994d683e35ull && opcode==0x15u && address==0x20ed7ff20ull;
}
constexpr bool SharedProducerLeaf(uint64_t shader,uint32_t opcode,uint64_t address) {
    return SharedMatrixLeaf(shader,opcode,address)||HotSamplerLeaf(shader,opcode,address);
}
constexpr bool MatrixRun(uint64_t shader,uint32_t opcode,uint64_t address,uint64_t bytes) {
    return shader == MatrixReaderShader && opcode == 0x35u && bytes && bytes <= 64 &&
        !((address | bytes) & 3u) && address >= MatrixBegin &&
        address - MatrixBegin <= MatrixBytes - bytes;
}
constexpr bool MatrixCurrentProducer(const Reader& reader,uint64_t shader,uint32_t opcode,
                                     uint64_t address,uint64_t writer,uint64_t current) {
    return MatrixRun(shader,opcode,address,4) && writer && writer == current &&
        reader.measured && !reader.ambiguous && reader.address == MatrixHotWord &&
        reader.writer == MatrixProducerShader && reader.begin == MatrixBegin &&
        reader.size == MatrixBytes && reader.tick == writer;
}
inline bool MatrixCurrentProducer(uint64_t shader,uint32_t opcode,uint64_t address,
                                  uint64_t writer,uint64_t current) {
    const auto* reader = Lookup(shader);
    return reader && MatrixCurrentProducer(*reader,shader,opcode,address,writer,current);
}
inline void Claim(uint64_t shader,uint64_t address,uint64_t size,uint64_t tick){
    if(!shader||!size||size>UINT64_MAX-address)return;
    if (address < DispatchReadAddress + DispatchDescriptorBytes && address + size > DispatchReadAddress &&
        dispatch_read_reports < DispatchReadBudget) {
        auto& binding = dispatch_binding;
        const bool partial = address > DispatchReadAddress ||
                             address + size < DispatchReadAddress + DispatchDescriptorBytes;
        binding.ambiguous = partial || (binding.writer && binding.tick == tick);
        binding.writer = shader;
        binding.begin = address;
        binding.size = size;
        binding.tick = tick;
    }
    for(auto& r:readers){
        if(!r.address||r.address<address||r.address-address>=size)continue;
        r.ambiguous=r.tick==tick&&(r.ambiguous||(r.writer&&r.writer!=shader));
        r.writer=shader;r.begin=address;r.size=size;r.tick=tick;
    }
}
inline Reader* Observe(uint64_t shader,uint64_t address,uint64_t bytes){
    auto* r=Lookup(shader);if(!r||bytes!=4)return nullptr;
    if(r->address!=address){*r=Reader{};r->address=address;}
    r->measured=true;if(r->reports>=8192)return nullptr;const auto n=++r->reports;return n<=8||(n&(n-1u))==0?r:nullptr;
}
inline constexpr bool Producer(uint64_t shader){return shader==0x1cb7de463e98c8d1ull||shader==0x22e0328668b00aa3ull;}
inline bool WantCode(uint64_t shader) {
    if (Consumer(shader) || Producer(shader) || shader == DispatchReadShader ||
        shader == 0xc32e209b1c986a3bull || shader == 0xb358b44018ddbcafull) return true;
    for (const auto& reader: readers) if (shader && reader.writer == shader) return true;
    return shader && dispatch_binding.writer == shader && dispatch_read_reports < DispatchReadBudget;
}
}
