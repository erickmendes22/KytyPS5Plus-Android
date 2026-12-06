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
inline constexpr std::array<Site,25> Sites {{
    {0x04a634ceull, "83bf180e0000000f8447030000", "83bf180e00000090e947030000"},
    {0x04a63e94ull, "83bf180e0000000f8453010000", "83bf180e00000090e953010000"},
    {0x04a642a5ull, "83bf180e0000000f84ab010000", "83bf180e00000090e9ab010000"},
    {0x04a65da5ull, "83bf180e0000000f84a0010000", "83bf180e00000090e9a0010000"},
    {0x04a65fdeull, "8b838462000085c00f8491060000", "8b838462000085c090e991060000"},
    {0x04a6d4ecull, "0fb7496a668548507409488b7828e901774900c3", "0fb7496a66854850eb09488b7828e901774900c3"},
    {0x04a6d430ull, "488bbf200300008bb680620000488b07488b4038ffe0", "c38bbf200300008bb680620000488b07488b4038ffe0"},
    {0x075ca672ull, "80b860080000017512", "80b86008000001eb12"},
    {0x075cb11dull, "80b860080000010f85a0000000", "80b8600800000190e9a0000000"},
    // Graphics settings reflection: ShadowmapsEnable +0x221,
    // TransparencyShadowmapsEnable +0x235. Six copy sites force false;
    // five conditional sites take the existing disabled branch.
    {0x03e63a69ull, "0fb68321020000418886210200008b836c0100004189", "b8000000006690418886210200008b836c0100004189"},
    {0x074252acull, "0fb6832102000041888621020000c5f8108320010000", "b800000000669041888621020000c5f8108320010000"},
    {0x07cf97a3ull, "0fb68321020000418886210200000fb683b102000041", "b8000000006690418886210200000fb683b102000041"},
    {0x02c7c7f1ull, "0fb68335020000418886350200004883c4085b415c41", "b8000000006690418886350200004883c4085b415c41"},
    {0x03e64162ull, "0fb68335020000418886350200000fb6831902000041", "b8000000006690418886350200000fb6831902000041"},
    {0x07cf97cdull, "0fb68335020000418886350200000fb6838f02000041", "b8000000006690418886350200000fb6838f02000041"},
    {0x07a49705ull, "4180bd21020000010f84bd000000", "4180bd2102000001660f1f440000"},
    {0x07a49720ull, "4180bd21020000010f85a4010000", "4180bd210200000190e9a4010000"},
    {0x07a497c2ull, "4180bd21020000010f8502010000", "4180bd210200000190e902010000"},
    {0x07a498c1ull, "4180bd35020000017420", "4180bd35020000016690"},
    {0x07a498e1ull, "4180bd350200000175e0", "4180bd3502000001ebe0"},
    // UfcTransformSpaceSettings: type-specific copy/assignment. Force
    // only InGameOnReferee (+0x3c) or InGameOnSidelines (+0x41) false.
    // MOV (not XOR) preserves flags; all fighter/replay fields remain intact.
    {0x06d004b8ull, "34894334418b4638894338410fb6463c88433c410fb6463d88433d410fb6463e88433e", "34894334418b4638894338b80000000088433c410fb6463d88433d410fb6463e88433e"},
    {0x06d005b0ull, "410fb644243c88433c410fb644243d88433d", "b8000000009088433c410fb644243d88433d"},
    {0x06d004dbull, "410fb6463f88433f410fb64640884340410fb64641884341410fb646428843424889d84883", "410fb6463f88433f410fb64640884340b800000000884341410fb646428843424889d84883"},
    {0x06d005a7ull, "410fb6442441884341", "b80000000090884341"},
    // EmitterSpotLightsEnable (+0x8a5): take the existing disabled branch.
    // Do not modify the separately reflected global, punctual, or quad light gates.
    // Coordinate convention: guest RVA 0x021f9081 + common UFC source base 0x3c1d0.
    // The mixed RVA/source-address plan otherwise rejects every selected mod.
    {0x02235251ull, "80b9a50800000175b7", "80b9a508000001ebb7"},
}};
inline constexpr unsigned Shadowmaps = 0xffe00u;
inline constexpr unsigned RefereeRig = 0x300000u, SidelineRig = 0xc00000u;
inline constexpr unsigned EmitterSpot = 0x1000000u;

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
        if (version == "@ufc6-shadowmaps-signatures-v1") return seen == Shadowmaps;
        if (version == "@ufc6-referee-rig-signatures-v1") return seen == RefereeRig;
        if (version == "@ufc6-sideline-rig-signatures-v1") return seen == SidelineRig;
        if (version == "@ufc6-emitter-spot-signatures-v1") return seen == EmitterSpot;
    }
    if(version=="@ufc6-effects-combined-v4") {
        if(!(seen&EmitterSpot) || mods<2 || mods>6)return false;
        const auto crowd=seen&0x7fu;
        // The retired animation profile must not be reintroduced by this patch.
        if(crowd && crowd!=old && crowd!=preparation)return false;
        size_t groups=crowd?1u:0u;
        for(unsigned mask:{flare,Shadowmaps,RefereeRig,SidelineRig,EmitterSpot}) {
            const auto bits=seen&mask;
            if(bits && bits!=mask)return false;
            if(bits)++groups;
        }
        return groups==mods;
    }
    if(version=="@ufc6-effects-combined-v3") {
        if(!(seen&(RefereeRig|SidelineRig)) || mods<2 || mods>5)return false;
        const auto crowd=seen&0x7fu;
        if(crowd && crowd!=old && crowd!=preparation && crowd!=animation)return false;
        size_t groups=crowd?1u:0u;
        for(unsigned mask:{flare,Shadowmaps,RefereeRig,SidelineRig}) {
            const auto bits=seen&mask;
            if(bits && bits!=mask)return false;
            if(bits)++groups;
        }
        return groups==mods;
    }
    if (mods == 2 && version == "@ufc6-effects-combined-v1")
        return seen == (old | flare) || seen == (preparation | flare) || seen == (animation | flare);
    if (version == "@ufc6-effects-combined-v2") {
        // Each complete group contributes exactly one mod. No partial group,
        // duplicate crowd variant, unknown byte, or signature bypass.
        if ((seen & Shadowmaps) != Shadowmaps) return false;
        const auto rest=seen & ~Shadowmaps;
        if (mods==2) return rest==old || rest==preparation || rest==animation || rest==flare;
        if (mods==3) return rest==(old|flare) || rest==(preparation|flare) || rest==(animation|flare);
    }
    return false;
}
}
#endif
