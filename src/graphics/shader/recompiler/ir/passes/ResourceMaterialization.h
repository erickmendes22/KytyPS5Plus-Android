#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCEMATERIALIZATION_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCEMATERIALIZATION_H_

#include "graphics/shader/recompiler/ir/passes/SrtWalker.h"

namespace Libs::Graphics::ShaderRecompiler::IR {

// Canonical module-affecting resource state. Runtime addresses and descriptor payloads remain in
// ResourceSnapshot and therefore do not create shader permutations.
struct ResourceSpecialization {
	struct Buffer {
		uint32_t chunk_bytes = 0;
		uint32_t chunk_count = 1;
		uint32_t               packed_stride                   = 0;
		Prospero::BufferFormat descriptor_format               = Prospero::BufferFormat::kInvalid;
		uint32_t               descriptor_swizzle              = DstSel(4, 5, 6, 7);
		bool                   zero_stride_oob                 = false;
		bool                   null_write_target               = false;
		bool                   scalar_empty                    = false;
		// Read-only scalar buffer small enough to bind as a uniform buffer (BufferResource::uniform).
		bool                   uniform                         = false;
		uint32_t               indirect_root                   = BufferResource::NoIndirectBuffer;
		uint32_t               indirect_mapping_offset         = 0;
		uint32_t               indirect_search_iterations      = 0;
        uint32_t               live_srt_word = UINT32_MAX;
		bool                   producer_sampler_words = false;
		bool                   operator==(const Buffer&) const = default;
	};

	struct Image {
		Prospero::TextureNumericClass numeric_class = Prospero::TextureNumericClass::Unsupported;
		Decoder::ImageDimension       dimension     = Decoder::ImageDimension::Unknown;
		uint32_t                      mip_count     = 1;
		Prospero::BufferFormat        conversion_format          = Prospero::BufferFormat::kInvalid;
		uint32_t                      shader_swizzle             = ShaderImageIdentitySwizzle;
		uint32_t                      indirect_root              = ImageResource::NoIndirectImage;
		uint32_t                      indirect_mapping_offset    = 0;
		uint32_t                      indirect_search_iterations = 0;
		uint32_t                      live_srt_word = UINT32_MAX;
		bool                          cube                       = false;
		bool                          bindless                   = false;
		bool                          fmask                      = false;
		bool                          operator==(const Image&) const = default;
	};

	struct Sampler {
		uint32_t indirect_root = SamplerResource::NoIndirectSampler;
		uint32_t indirect_mapping_offset = 0;
		uint32_t indirect_search_iterations = 0;
		uint32_t producer_buffer = UINT32_MAX;
		uint32_t producer_word = 0;
		std::array<uint32_t,4> producer_slots{UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
		bool operator==(const Sampler&) const = default;
	};

	std::vector<Buffer> buffers;
	std::vector<Image>  images;
	std::vector<Sampler> samplers;
	uint32_t live_srt_buffer = UINT32_MAX;
	std::vector<uint32_t> live_srt_words;

	bool operator==(const ResourceSpecialization&) const = default;
};

// Extracts the descriptor/SRT value graph before resource specialization. The returned plan owns
// its values and is independent of the translated shader CFG.
ResourcePlan ExtractResourcePlan(const Program& program);
bool MaterializeLiveProducerTable(const ResourcePlan& program, const SrtRuntime& runtime,
                                  ResourceSnapshot& snapshot, ResourceSpecialization& specialization);

// Refreshes cached resources and specialization in place. A failed refresh must not be used.
// Call only on a plan with a single guest-visible write destination. All
// callbacks used for the trial must be non-publishing and must never wait.
bool MaterializeGatedWriteDescriptor(const ResourcePlan& program, ResourcePlan::Scratch& scratch,
    const SrtRuntime& runtime, bool (*candidate)(uint64_t, std::array<uint32_t, 4>&),
    ResourceSnapshot& snapshot, ResourceSpecialization& specialization);

bool MaterializeResources(const ResourcePlan& program, const SrtRuntime& runtime,
                          ResourceSnapshot& snapshot, ResourceSpecialization& specialization);
// The same on caller-owned walk state: walks of one plan may run on several threads at once when
// each has its own scratch and outputs and the runtime's readers (and the SRT host read) are safe
// on that thread. The plan itself is only read.
bool MaterializeResources(const ResourcePlan& program, ResourcePlan::Scratch& scratch,
                          const SrtRuntime& runtime, ResourceSnapshot& snapshot,
                          ResourceSpecialization& specialization);

// Whether MaterializeResources would specialize direct buffer `buffer` with raw descriptor `value`
// as a uniform buffer (ResourceSpecialization::Buffer::uniform; depends on base alignment).
bool BufferSpecializedAsUniform(const ResourcePlan& program, uint32_t buffer, const DescriptorValue& value);

// Applies an already-derived specialization to native IR before layout and emission.
void ApplyResourceSpecialization(Program& program, const ResourceSpecialization& specialization);

} // namespace Libs::Graphics::ShaderRecompiler::IR

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_RESOURCEMATERIALIZATION_H_ */
