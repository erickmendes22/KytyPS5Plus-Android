#pragma once
#include <array>
#include <cstdint>

namespace Libs::Graphics {
// A page certificate includes all three negative ownership checks. A
// refusal is not a positive conflict: fall back to exact subrange probes.
template<class Dirty,class Pending,class Image>
bool SrtCleanOwnership(bool proven,Dirty&& dirty,Pending&& pending,Image&& image) {
    return proven || (!dirty() && !pending() && !image());
}
// Negative ownership proofs only. No guest contents, mappings or pointers
// are retained. A refused proof cannot suppress the ordinary reader.
class SrtCleanPageProof {
public:
    template<class Probe>
    bool Prove(uint64_t page, uint64_t buffer_epoch, uint64_t image_epoch, Probe&& probe) {
        return ProveCold(page,buffer_epoch,image_epoch,[]{return false;},probe);
    }
    template<class Cold,class Probe>
    bool ProveCold(uint64_t page,uint64_t buffer_epoch,uint64_t image_epoch,Cold&& cold,Probe&& probe) {
        auto& e = entries[((page >> 12) ^ (page >> 24)) & (entries.size() - 1)];
        if (!e.state || e.page != page || e.buffer_epoch != buffer_epoch || e.image_epoch != image_epoch) {
            // Never-touched ownership is a proof on the first read, not a
            // speculative full-page search. A touched region keeps old policy.
            const bool clean=cold();
            e = {page, buffer_epoch, image_epoch, static_cast<uint8_t>(clean?3:1)};
            return clean;
        }
        if (e.state == 1) e.state = probe() ? 3 : 2;
        return e.state == 3;
    }
private:
    struct Entry { uint64_t page=0, buffer_epoch=0, image_epoch=0; uint8_t state=0; };
    std::array<Entry, 64> entries {};
};
} // namespace Libs::Graphics
