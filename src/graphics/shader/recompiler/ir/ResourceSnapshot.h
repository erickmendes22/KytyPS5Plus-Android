#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCESNAPSHOT_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCESNAPSHOT_H_

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace Libs::Graphics {
class Buffer;
struct NativeSrtWord { uint64_t address = 0; uint32_t slot = 0; };
struct NativeSrtSnapshot {
	std::shared_ptr<Buffer> buffer;
	uint64_t offset = 0;
	uint64_t bytes = 0;
};
}

namespace Libs::Graphics::ShaderRecompiler::IR {

struct DescriptorValue {
	std::array<uint32_t, 8> dwords      = {};
	uint32_t                dword_count = 0;

	bool operator==(const DescriptorValue& other) const {
		return dword_count == other.dword_count && dwords == other.dwords;
	}
};

enum class UniformFillKind { None, Buffer, Image };

struct UniformFill {
	UniformFillKind          kind         = UniformFillKind::None;
	uint32_t                 resource     = 0;
	std::array<uint32_t, 3> group_stride {};
	uint32_t                 words        = 0;
	uint32_t                 value        = 0;
	uint32_t                 bounded_elements = 0;

	bool operator==(const UniformFill&) const = default;
};

// Per-draw guest descriptor heap with GPU dynamic key; host binder maps keys
// to persistent descriptor slots and safely invalidates rewritten textures.
struct BindlessHeapUse {
    uint64_t base = 0;
    uint64_t size = 0;
    uint32_t table_offset = 0;
    uint32_t image = 0;
    uint32_t mapping_offset = 0;
    bool operator==(const BindlessHeapUse&) const = default;
};

struct ResourceSnapshot {
	std::vector<DescriptorValue> buffers;
	std::vector<DescriptorValue> images;
	std::vector<BindlessHeapUse> bindless_heaps;
	std::vector<DescriptorValue> samplers;
	std::vector<uint32_t>        flattened_srt;
	std::shared_ptr<const NativeSrtSnapshot> native_srt;
	std::vector<uint32_t>        user_data;
	std::vector<std::pair<uint64_t, uint64_t>> specialization_reads;
	// Only used by direct compute. The original shader runs if this GPU V# matches.
	struct WriteDescriptorGate {
		uint64_t address = 0;
		std::array<uint32_t, 4> expected{};
	};
	WriteDescriptorGate write_descriptor_gate;
	// F capture: values returned by the SRT walk, at their original addresses.
	// This is observation of the consumed read, never a later CPU re-read.
	struct ScalarRead {
		uint64_t address = 0;
		uint8_t kind = 0;
		std::vector<uint32_t> words;
	};
	std::vector<ScalarRead> diagnostic_scalar_reads;
	bool diagnostic_scalar_complete = false;
	uint32_t diagnostic_user_data_base = 0;
	UniformFill                 uniform_fill;
	// DS relight only: descriptor ordinal 3, before inactive-source/format decisions.
	struct TransitionDescriptor {bool captured=false,active=false,normalized=false;uint32_t source=UINT32_MAX;DescriptorValue raw;};
	TransitionDescriptor ds_transition_descriptor{};
};

} // namespace Libs::Graphics::ShaderRecompiler::IR

#endif // EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCESNAPSHOT_H_
