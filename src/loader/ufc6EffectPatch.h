#ifndef KYTY_LOADER_UFC6_EFFECT_PATCH_H
#define KYTY_LOADER_UFC6_EFFECT_PATCH_H

#include <array>
#include <cstdint>
#include <cstddef>
#include <string_view>

namespace Loader::GamePatch::Ufc6Effects {
struct Site {
    uint64_t address;
    std::string_view off, on;
};
// Exact signatures, coordinates in the original loader convention. All must
// independently match guest bytes at a single slide before ApplyWrites.
inline constexpr std::array<Site,9> Sites {{
    {0x04a634ceull, "83bf180e0000000f8447030000", "83bf180e00000090e947030000"},
    {0x04a63e94ull, "83bf180e0000000f8453010000", "83bf180e00000090e953010000"},
    {0x04a642a5ull, "83bf180e0000000f84ab010000", "83bf180e00000090e9ab010000"},
    {0x04a65da5ull, "83bf180e0000000f84a0010000", "83bf180e00000090e9a0010000"},
    {0x04a65fdeull, "8b838462000085c00f8491060000", "8b838462000085c090e991060000"},
    {0x04a6d4ecull, "0fb7496a668548507409488b7828e901774900c3", "0fb7496a66854850eb09488b7828e901774900c3"},
    {0x04a6d430ull, "488bbf200300008bb680620000488b07488b4038ffe0", "c38bbf200300008bb680620000488b07488b4038ffe0"},
    {0x075ca672ull, "80b860080000017512", "80b86008000001eb12"},
    {0x075cb11dull, "80b860080000010f85a0000000", "80b8600800000190e9a0000000"},
}};

constexpr unsigned Nibble(char c) {
    return c >= '0' && c <= '9' ? unsigned(c - '0') : unsigned(c - 'a' + 10);
}
template<class Bytes>
bool Equal(const Bytes& bytes, std::string_view hex) {
    if (bytes.size() * 2u != hex.size()) return false;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] != ((Nibble(hex[2*i]) << 4u) | Nibble(hex[2*i+1]))) return false;
    return true;
}

template<class Writes>
bool Validate(std::string_view title, std::string_view process, std::string_view version,
              std::size_t mods, const Writes& writes) {
    if (title != "PPSA23566" || process != "eboot.bin") return false;
    unsigned seen = 0;
    for (const auto& w: writes) {
        bool matched = false;
        for (std::size_t i = 0; i < Sites.size(); ++i) {
            const auto& s = Sites[i];
            if (w.source_address != s.address) continue;
            const auto bit = 1u << i;
            if ((seen & bit) || !Equal(w.off,s.off) || !Equal(w.on,s.on)) return false;
            seen |= bit;
            matched = true;
            break;
        }
        if (!matched) return false;
    }
    constexpr unsigned old = 0x0fu, preparation = 0x3fu, animation = 0x7fu, flare = 0x180u;
    if (mods == 1) {
        if (version == "@ufc6-crowd-signatures-v1") return seen == old;
        if (version == "@ufc6-crowd-signatures-v2") return seen == preparation;
        if (version == "@ufc6-crowd-signatures-v3") return seen == animation;
        if (version == "@ufc6-lensflare-signatures-v1") return seen == flare;
    }
    if (mods == 2 && version == "@ufc6-effects-combined-v1")
        return seen == (old | flare) || seen == (preparation | flare) || seen == (animation | flare);
    return false;
}
}
#endif
