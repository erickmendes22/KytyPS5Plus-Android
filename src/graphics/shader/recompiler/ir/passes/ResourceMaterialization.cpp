#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/host_gpu/renderer/demonsMixedPixelPolicy.h"
#include "graphics/host_gpu/renderer/demonsNativeLeafCommit.h"
#include "graphics/host_gpu/renderer/demonsCounterGate.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/passes/WalkCost.h"
#include "graphics/host_gpu/renderer/demonsCausalMatrix.h"

#include "common/assert.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/shader/recompiler/BufferFormat.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/shaderBindings.h"
#include "kernel/addressFold.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <functional>
#include <mutex>
#include <numeric>
#include <set>
#include <unordered_set>
#include <utility>

namespace Libs::Graphics::ShaderRecompiler::IR {
namespace {

constexpr uint64_t AddressMask            = 0x0000ffffffffffffull;

thread_local bool t_write_descriptor_trial = false;

bool SpecializationFail(std::string_view message) {
	if (t_write_descriptor_trial || SrtThreadReaderActive()) return false;
	std::fprintf(stderr, "shader resource specialization failed: %.*s\n",
	             static_cast<int>(message.size()), message.data());
	return false;
}

Decoder::ImageDimension DescriptorDimension(const DescriptorValue&  descriptor,
                                            Decoder::ImageDimension requested) {
	const bool is_array = requested == Decoder::ImageDimension::Dim1DArray ||
	                      requested == Decoder::ImageDimension::Dim2DArray ||
	                      requested == Decoder::ImageDimension::Dim2DMsaaArray;
	switch (static_cast<Prospero::ImageType>((descriptor.dwords[3] >> 28u) & 0xfu)) {
		case Prospero::ImageType::kColor1D: return Decoder::ImageDimension::Dim1D;
		case Prospero::ImageType::kColor1DArray:
			if (is_array) {
				return Decoder::ImageDimension::Dim1DArray;
			}
			return Decoder::ImageDimension::Dim1D;
		case Prospero::ImageType::kColor3D: return Decoder::ImageDimension::Dim3D;
		case Prospero::ImageType::kCube: return Decoder::ImageDimension::Dim2DArray;
		case Prospero::ImageType::kColor2DArray:
			if (is_array) {
				return Decoder::ImageDimension::Dim2DArray;
			}
			return Decoder::ImageDimension::Dim2D;
		case Prospero::ImageType::kColor2DMsaaArray:
			if (is_array) {
				return Decoder::ImageDimension::Dim2DMsaaArray;
			}
			return Decoder::ImageDimension::Dim2DMsaa;
		case Prospero::ImageType::kColor2D: return Decoder::ImageDimension::Dim2D;
		case Prospero::ImageType::kColor2DMsaa: return Decoder::ImageDimension::Dim2DMsaa;
		default: return Decoder::ImageDimension::Unknown;
	}
}

bool NullImageDescriptor(const DescriptorValue& descriptor) {
	return descriptor.dwords[0] == 0 && (descriptor.dwords[1] & 0xffu) == 0;
}

bool NullBufferDescriptor(Value value) {
	const auto* handle = value.Resolve().TryInstruction();
	if (handle == nullptr || handle->GetOpcode() != ValueOpcode::GetBufferResource ||
	    handle->NumArgs() != 4u) return false;
	for (size_t index = 0; index < 4u; ++index)
		if (handle->Arg(index).Resolve() != Value(0u)) return false;
	return true;
}

/// Whether the eight dwords are an image descriptor the emulator can bind: reserved bits clear, a
/// known type, a format the encoding defines, and for an r128 load a 1D or 2D type. Rejected values
/// are bound as a null image instead of aborting.
bool ValidImageDescriptor(const DescriptorValue& descriptor, bool r128 = false) {
	const auto& words = descriptor.dwords;
	// Reject texture descriptors with nonzero reserved bits.
	if ((words[1] & 0x20000000u) != 0u || (words[2] & 0x70003000u) != 0u ||
	    (!r128 && ((words[4] & 0xe000e000u) != 0u || (words[5] & 0xf9000000u) != 0u ||
	               (words[6] & 0x00007b00u) != 0u))) {
		return false;
	}
	const auto type   = static_cast<Prospero::ImageType>((descriptor.dwords[3] >> 28u) & 0xfu);
	const auto format = static_cast<Prospero::BufferFormat>((descriptor.dwords[1] >> 20u) & 0x1ffu);
	if (type < Prospero::ImageType::kColor1D || format == Prospero::BufferFormat::kInvalid ||
	    format > Prospero::BufferFormat::kBc7Srgb) {
		return false;
	}
	// The range check above leaves the encoding's gaps open. A value such as 139, which lies
	// between k4_4_4_4UNorm (136) and the FMASK range (156) and names nothing, used to pass here
	// and abort the emulator further down instead of being treated as what it is: eight dwords
	// that are not a descriptor, typically a texture-table slot the guest never filled.
	if (!Prospero::IsDefinedBufferFormat(format)) {
		return false;
	}
	if (r128 && type != Prospero::ImageType::kColor1D && type != Prospero::ImageType::kColor2D &&
	    type != Prospero::ImageType::kColor2DMsaa) {
		return false;
	}
	if (!IsValidImageSwizzle(words[3] & 0xfffu)) return false;
	const bool array = type == Prospero::ImageType::kColor1DArray ||
	                   type == Prospero::ImageType::kColor2DArray ||
	                   type == Prospero::ImageType::kColor2DMsaaArray ||
	                   type == Prospero::ImageType::kCube;
	if (array && ((words[4] >> 16u) & 0x1fffu) > (words[4] & 0x1fffu)) {
		return false;
	}
	const auto base_level = (words[3] >> 12u) & 0xfu;
	const auto last_level = (words[3] >> 16u) & 0xfu;
	if (type == Prospero::ImageType::kColor2DMsaa ||
	    type == Prospero::ImageType::kColor2DMsaaArray) {
		const auto max_mip    = (descriptor.dwords[5] >> 4u) & 0xfu;
		return base_level == 0 && last_level >= 1 && last_level <= 3 &&
		       (r128 || max_mip == last_level);
	}
	return base_level <= last_level;
}

/// Reports an image descriptor that was rejected and bound as a null image. The same slot is
/// reported once per shader so a hot draw call does not flood the log, and the cap keeps a
/// corrupt table from growing the set without limit.
void ReportRejectedImageDescriptor(const ResourcePlan& program, uint32_t index,
                                   const DescriptorValue& descriptor) {
	if (t_write_descriptor_trial) return;
	if (std::all_of(descriptor.dwords.begin(), descriptor.dwords.end(),
	                [](uint32_t w) { return w == 0u; })) {
		return;
	}
	static std::mutex reported_mutex;
	static std::set<std::pair<uint64_t, uint32_t>> reported;
	const std::lock_guard lock(reported_mutex);
	if (reported.size() >= 64u || !reported.emplace(program.shader_hash, index).second) {
		return;
	}
	const auto& words = descriptor.dwords;
	std::fprintf(stderr,
	             "image descriptor %u of shader 0x%016" PRIx64
	             " is not a descriptor, binding null: "
	             "%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
	             index, program.shader_hash, words[0], words[1], words[2], words[3], words[4],
	             words[5], words[6], words[7]);
}

uint32_t DescriptorImageSwizzle(const DescriptorValue& descriptor) {
	return descriptor.dwords[3] & 0xfffu;
}

Prospero::BufferFormat ImageConversionFormat(Prospero::BufferFormat format) {
	return Prospero::RemapTextureFormat(format) != format ? format
	                                                      : Prospero::BufferFormat::kInvalid;
}

bool ValidatePackedUnormSampling(const ResourcePlan& program, const ResourceSnapshot& snapshot,
                                 uint32_t image_index) {
	ShaderTextureResource texture;
	std::copy_n(snapshot.images[image_index].dwords.begin(), std::size(texture.fields),
	            texture.fields);
	if (texture.Type() != Prospero::ImageType::kColor2D ||
	    texture.BaseLevel() != texture.LastLevel() || texture.MinLod() != 0u ||
	    texture.CornerSample()) {
		return SpecializationFail("packed UNorm sampling requires a centered, single-mip 2D image");
	}
	for (const auto& pair: program.info.sampled_pairs) {
		if (pair.image != image_index) continue;
		if (pair.sampler >= snapshot.samplers.size() ||
		    program.descriptor_sources[program.info.samplers[pair.sampler].source].indirect_descriptor) {
			return SpecializationFail("packed UNorm sampling requires a direct sampler");
		}
		ShaderSamplerResource sampler;
		std::copy_n(snapshot.samplers[pair.sampler].dwords.begin(), std::size(sampler.fields),
		            sampler.fields);
		const auto linear = static_cast<uint32_t>(Prospero::SamplerFilter::kBilinear);
		const auto clamp = static_cast<uint32_t>(Prospero::SamplerClampMode::kClampLastTexel);
		if (sampler.XyMagFilter() != linear || sampler.XyMinFilter() != linear ||
		    sampler.ClampX() != clamp || sampler.ClampY() != clamp ||
		    sampler.ForceUnormCoords() || sampler.MaxAnisoRatio() != 0u ||
		    sampler.FilterMode() != 0u || sampler.MinLod() != 0u || sampler.ForceSrgb() ||
		    sampler.TruncCoord() || (sampler.fields[0] & (1u << 19u)) != 0u) { // MC_COORD_TRUNC
			return SpecializationFail(fmt::format(
			    "packed UNorm image {} requires normalized bilinear clamp sampling (sampler {})",
			    image_index, pair.sampler));
		}
	}
	return true;
}

enum class SamplerClass : uint8_t { Float, Integer };

SamplerClass ClassifySampler(const ImageResource& image) {
	return image.numeric_class == Prospero::TextureNumericClass::Uint ||
	               image.numeric_class == Prospero::TextureNumericClass::Sint
	           ? SamplerClass::Integer : SamplerClass::Float;
}

bool DescriptorIsCube(const DescriptorValue& descriptor) {
	return static_cast<Prospero::ImageType>((descriptor.dwords[3] >> 28u) & 0xfu) ==
	       Prospero::ImageType::kCube;
}

uint32_t ImageMipCount(const ImageResource& image, const DescriptorValue& descriptor) {
	if (image.mip_mode != ImageMipMode::Dynamic || NullImageDescriptor(descriptor)) {
		return 1;
	}
	const auto base = (descriptor.dwords[3] >> 12u) & 0xfu;
	const auto last = (descriptor.dwords[3] >> 16u) & 0xfu;
	return last - base + 1u;
}

bool DecodeBufferDescriptor(const DescriptorValue& descriptor, ShaderBufferResource& result) {
	if (descriptor.dword_count != std::size(result.fields)) {
		return false;
	}
	std::copy_n(descriptor.dwords.begin(), std::size(result.fields), result.fields);
	return true;
}

const DescriptorSource* Source(const ResourcePlan& program, uint32_t source) {
	if (source >= program.descriptor_sources.size()) {
		return nullptr;
	}
	return &program.descriptor_sources[source];
}

void MarkCleanReads(const std::unordered_set<const Inst*>& planned_reads,
                    const DescriptorSource* source, Value extra = {}) {
	if (source == nullptr && extra.IsEmpty()) {
		return;
	}
	std::vector<Value> pending;
	if (source != nullptr) {
		pending.assign(source->dwords.begin(), source->dwords.begin() + source->dword_count);
	}
	if (!extra.IsEmpty()) pending.push_back(extra);
	std::vector<const Inst*> visited;
	while (!pending.empty()) {
		auto* inst = pending.back().Resolve().TryInstruction();
		pending.pop_back();
		if (inst == nullptr || std::ranges::find(visited, inst) != visited.end()) {
			continue;
		}
		visited.push_back(inst);
		if (planned_reads.contains(inst)) {
			auto flags = inst->Flags<SrtReadFlags>();
			flags.clean = 1u;
			inst->SetFlags(flags);
		}
		for (size_t arg = 0; arg < inst->NumArgs(); arg++) {
			pending.push_back(inst->Arg(arg));
		}
	}
}

bool ReadTable(uint64_t base, uint64_t size, uint64_t offset,
               const SrtRuntime& runtime, std::span<uint32_t> words) {
	const auto count = std::min<uint64_t>(words.size(), offset < size ? (size - offset) / 4u : 0u);
	std::ranges::fill(words.subspan(count), 0u);
	if (count == 0u) {
		return true;
	}
	if (base > AddressMask || offset > AddressMask - base) {
		return false;
	}
	const auto address = base + offset;
	const auto prefix = words.first(count);
	return prefix.size_bytes() - 1u <= AddressMask - address &&
	       runtime.read_specialization_memory != nullptr &&
	       runtime.read_specialization_memory(runtime.userdata, address, prefix);
}

bool ReadScalarTable(uint64_t base, uint64_t size, uint64_t offset,
                     const SrtRuntime& runtime, std::span<uint32_t> words) {
	return ReadTable(base & AddressMask & ~uint64_t {3}, size, offset & ~uint64_t {3}, runtime, words);
}

bool NormalizeIndirectBuffer(DescriptorValue& value, bool indexed, const BufferResource& resource) {
	ShaderBufferResource descriptor;
	if (!DecodeBufferDescriptor(value, descriptor)) return false;
	const bool formatted_read = resource.formatted && resource.read && !resource.written;
	if (descriptor.Type() != 0u || descriptor.Format() == Prospero::BufferFormat::kInvalid ||
	    (!formatted_read && (descriptor.Base48() == 0u || descriptor.GetSize() == 0u))) {
		value.dwords.fill(0u);
		return true;
	}
	if (descriptor.SwizzleEnabled() || descriptor.AddTid() ||
	    descriptor.OutOfBounds() != (indexed ? 0u : 3u)) {
		return SpecializationFail(fmt::format(
		    "indirect buffers require exact linear index or byte bounds: "
		    "descriptor={:08x},{:08x},{:08x},{:08x} swizzle={} add_tid={} oob={} "
		    "indexed={} formatted={} read={} written={} max_extent={}",
		    value.dwords[0], value.dwords[1], value.dwords[2], value.dwords[3],
		    descriptor.SwizzleEnabled(), descriptor.AddTid(), descriptor.OutOfBounds(), indexed,
		    resource.formatted, resource.read, resource.written, resource.max_byte_extent));
	}
	if (resource.formatted) {
		const auto format = Format::GetFormatInfo(descriptor.Format());
		if (!indexed || format.type == Format::ComponentType::Unknown)
			return SpecializationFail("indirect formatted buffers require a supported indexed format");
		if (!formatted_read) {
			const bool scalar = resource.max_byte_extent == 4u &&
			    (descriptor.Format() == Prospero::BufferFormat::k32UInt ||
			     descriptor.Format() == Prospero::BufferFormat::k8SInt);
			const bool rgba16 = resource.max_byte_extent == 16u &&
			    descriptor.Format() == Prospero::BufferFormat::k16_16_16_16Float;
			if ((!scalar && !rgba16) || descriptor.Stride() != format.byte_size ||
			    descriptor.DstSelXYZW() != (rgba16 ? DstSel(4, 5, 6, 7) : DstSel(4, 0, 0, 0)))
				return SpecializationFail("indirect formatted stores require tight identity SInt8, UInt32 or RGBA16Float records");
		}
		if (formatted_read &&
		    (descriptor.Base48() == 0u || descriptor.Stride() == 0u || descriptor.NumRecords() == 0u)) {
			// Every index is out of bounds. Preserve the format and swizzle constants.
			value.dwords[1] &= ~(0x3fffu << 16u);
			value.dwords[2] = 0u;
			return true;
		}
		const auto alignment = std::min(4u, format.byte_size);
		if (descriptor.Stride() < format.byte_size ||
		    (descriptor.Stride() & (alignment - 1u)) != 0u ||
		    (descriptor.Base48() & (alignment - 1u)) != 0u)
			return SpecializationFail("indirect formatted buffers require aligned full-format records");
	} else if ((!indexed && descriptor.Stride() != 1u) ||
	           (indexed && resource.max_byte_extent != 1u && descriptor.Stride() != 4u)) {
		return SpecializationFail("indirect buffer stores require exact linear DWORD or byte bounds");
	}
	return true;
}

bool IsBoundedDescriptorTable(const ResourcePlan& program,
                              const DescriptorSource::IndirectDescriptor& indirect) {
	const auto* table = Source(program, indirect.table_source);
	return indirect.sources.empty() && !indirect.selector &&
	       (indirect.key_count.IsEmpty() || indirect.table_maximum) && indirect.workgroup_axis == UINT32_MAX &&
	       table != nullptr && table->dword_count == 4u;
}

bool EvaluateIndirectCount(const DescriptorSource::IndirectDescriptor& indirect,
                           const SrtRuntime& runtime, SrtWalker& clean, uint32_t& count) {
	if (indirect.workgroup_axis != UINT32_MAX) {
		if (runtime.workgroup_counts.size() != 3u || indirect.workgroup_axis >= 3u) return false;
		count = std::ranges::find(runtime.workgroup_counts, 0u) != runtime.workgroup_counts.end()
		    ? 0u : runtime.workgroup_counts[indirect.workgroup_axis];
		return true;
	}
	const ScopedSpecializationSite site("key-count");
	if (!clean.Evaluate(indirect.key_count, count)) return false;
	if (indirect.signed_count && std::bit_cast<int32_t>(count) < 0) count = 0;
	return true;
}

bool ResolveSelectorKeys(const DescriptorSource::IndirectDescriptor& indirect,
                         const DescriptorValue& material_value, const SrtRuntime& runtime,
                         SrtWalker& clean, std::vector<uint32_t>& keys) {
	const auto* selector = &*indirect.selector;
	keys.clear();
	const auto read_selector = [&](uint64_t base, uint64_t size, uint64_t offset,
	                               std::span<uint32_t> words) {
		return selector->global ? ReadTable(base, size, offset, runtime, words)
		                        : ReadScalarTable(base, size, offset, runtime, words);
	};
	const auto read_keys = [&](uint64_t base, uint64_t size, uint64_t first,
	                           uint64_t step, uint64_t count) {
		keys.resize(count);
		if (count == 0u) return true;
		if (step == 4u) {
			return read_selector(base, size, first, keys);
		}
		if (step < 4u) return false;
		for (uint64_t copied = 0; copied < count;) {
			const auto offset = first + copied * step;
			// Scalar reads align each strided offset independently.
			const auto bias = selector->global ? 0u : offset & 3u;
			const auto length = std::min(count - copied,
			    1u + (uint64_t {MaxIndirectDescriptorProbes - 1u} * 4u - bias) / step);
			keys.resize(count + (bias + (length - 1u) * step) / 4u + 1u);
			const auto batch = std::span(keys).subspan(count);
			if (!read_selector(base, size, offset, batch)) {
				keys.resize(count);
				return false;
			}
			for (uint64_t index = 0; index < length; ++index)
				keys[copied + index] = batch[(bias + index * step) / 4u];
			copied += length;
		}
		keys.resize(count);
		return true;
	};
	if (selector->rows) {
		const auto& rows = *selector->rows;
		DescriptorValue count_value;
		ShaderBufferResource counts, material;
		if (!clean.EvaluateDescriptor(rows.source, count_value) ||
		    !DecodeBufferDescriptor(count_value, counts) ||
		    !DecodeBufferDescriptor(material_value, material) || selector->stride != 4u ||
		    selector->offset != 0u || rows.stride == 0u || (rows.stride & 3u) != 0u ||
		    counts.GetSize() / 4u > MaxIndirectDescriptorProbes) return false;
		std::vector<uint32_t> lengths(counts.GetSize() / 4u);
		if (!ReadScalarTable(counts.Base48(), counts.GetSize(), 0u, runtime, lengths)) return false;
		uint32_t total = 0;
		for (size_t row = 0; row < lengths.size(); ++row) {
			const auto length = lengths[row];
			if (length > MaxIndirectDescriptorProbes - total ||
			    (length != 0u && uint64_t {row} * rows.stride + uint64_t {length} * 4u >
			                         UINT32_MAX + 1ull)) return false;
			total += length;
		}
		keys.reserve(total);
		std::vector<uint32_t> batch;
		for (size_t row = 0; row < lengths.size();) {
			if (lengths[row] == 0u) { ++row; continue; }
			const auto first = uint64_t {row} * rows.stride / 4u;
			auto end = first + lengths[row];
			size_t next = row + 1u;
			for (; next < lengths.size(); ++next) {
				if (lengths[next] == 0u) continue;
				const auto candidate_end =
				    std::max(end, uint64_t {next} * rows.stride / 4u + lengths[next]);
				if (candidate_end - first > MaxIndirectDescriptorProbes) break;
				end = candidate_end;
			}
			// Coalesce small gaps, but interpret only selected prefixes. The strict
			// reader captures the entire fetched span for writable-alias rejection.
			batch.resize(end - first);
			if (!ReadScalarTable(material.Base48(), material.GetSize(), first * 4u, runtime, batch))
				return false;
			for (; row < next; ++row) {
				if (lengths[row] == 0u) continue;
				const auto begin = batch.begin() + (uint64_t {row} * rows.stride / 4u - first);
				keys.insert(keys.end(), begin, begin + lengths[row]);
			}
		}
	} else if (selector->bitset) {
		ShaderBufferResource material;
		// A PS5 light selector can have four or eight 32-bit mask words.
		// Use the proven record stride; never truncate the 256-key domain.
		std::array<uint32_t, 8> storage {};
		const auto record_words = std::min<size_t>(selector->stride / 4u, storage.size());
		const auto masks = std::span(storage).first(record_words);
		uint32_t first = 0, count = 0;
		if (!DecodeBufferDescriptor(material_value, material) ||
		    !clean.Evaluate(indirect.selector_first, first) ||
		    !EvaluateIndirectCount(indirect, runtime, clean, count) || count != masks.size() * 32u ||
		    selector->stride != masks.size_bytes() || selector->offset != 0u ||
		    material.Type() != 0u || material.Stride() != selector->stride ||
		    material.SwizzleEnabled() || material.AddTid() || material.OutOfBounds() != 0u ||
		    (material.Base48() & 3u) != 0u) return false;
		if (material.Format() != Prospero::BufferFormat::kInvalid) {
			const auto words = material.GetSize() / sizeof(uint32_t);
			// Bitmap storage can grow with resolution while its candidate domain
			// stays at 32 keys per record word (128 or 256 in this code).
			// Bound scratch memory, preserving each coherent read's capture.
			for (uint64_t first_word = 0; first_word < words; first_word += keys.size()) {
				keys.resize(std::min<uint64_t>(words - first_word, MaxIndirectDescriptorProbes));
				if (!ReadScalarTable(material.Base48(), material.GetSize(), first_word * 4u,
				                     runtime, keys)) return false;
				for (size_t word = 0; word < keys.size(); ++word) masks[word % masks.size()] |= keys[word];
				if (std::ranges::all_of(masks, [](uint32_t mask) { return mask == UINT32_MAX; })) break;
			}
			keys.clear();
			for (uint32_t word = 0; word < masks.size(); ++word) {
				auto mask = masks[word];
				while (mask != 0u) {
					const auto rank = word * 32u + std::countr_zero(mask);
					keys.push_back(first + count - 1u - rank);
					mask &= mask - 1u;
				}
			}
		}
	} else if (!selector->byte_ranges.empty()) {
		if (material_value.dword_count != 2u) return false;
		const auto base = (uint64_t {material_value.dwords[1]} << 32u) | material_value.dwords[0];
		std::array<bool, 256> selected {};
		for (const auto [offset, size]: selector->byte_ranges) {
			if (size > MaxIndirectDescriptorProbes || ((offset | size) & 3u) != 0u) return false;
			keys.resize(size / 4u);
			if (!ReadScalarTable(base, UINT64_MAX, offset, runtime, keys)) return false;
			for (const auto word: keys)
				for (uint32_t shift = 0; shift < 32u; shift += 8u)
					selected[(word >> shift) & 255u] = true;
		}
		keys.clear();
		for (uint32_t key = 0; key < selected.size(); ++key)
			if (selected[key]) keys.push_back(key);
	} else if (!indirect.selector_first.IsEmpty()) {
		ShaderBufferResource material;
		uint64_t             base = 0, size = UINT64_MAX;
		uint32_t             first = 0, count = 0;
		if (material_value.dword_count == 2u) {
			if (selector->stride == 0u) return false;
			base = (uint64_t {material_value.dwords[1]} << 32u) | material_value.dwords[0];
		} else {
			if (!DecodeBufferDescriptor(material_value, material)) return false;
			base = material.Base48();
			size = material.GetSize();
		}
		if (!clean.Evaluate(indirect.selector_first, first) ||
		    !EvaluateIndirectCount(indirect, runtime, clean, count) || count > MaxIndirectDescriptorProbes)
			return false;
		// SMEM uses its instruction's byte stride; V# stride only supplies its bounds.
		const auto step = selector->stride != 0u ? selector->stride : material.Stride();
		if (selector->stride == 0u &&
		    (material.Type() != 0u || material.SwizzleEnabled() || material.AddTid() ||
		     material.OutOfBounds() != 0u || uint64_t {selector->offset} + 4u > step ||
		     uint64_t {first} + count > material.NumRecords())) return false;
		const auto last = count != 0u ? uint64_t {first} + count - 1u : 0u;
		if (last > UINT32_MAX) return false;
		const auto end = count != 0u ? last * step + selector->offset + 4u : 0u;
		if (end > uint64_t {UINT32_MAX} + 1u ||
		    (indirect.workgroup_axis == UINT32_MAX && end > size))
			return false;
		if (!read_keys(base, size, uint64_t {first} * step + selector->offset, step, count))
			return false;
	} else if (!indirect.selector_mask.IsEmpty()) {
		uint32_t mask = 0;
		uint32_t count = 0;
		if (material_value.dword_count != 2u ||
		    !clean.Evaluate(indirect.selector_mask, mask) ||
		    !EvaluateIndirectCount(indirect, runtime, clean, count) || count == 0u || count > 32u) {
			return false;
		}
		if (count < 32u) mask &= (1u << count) - 1u;
		const auto material_base =
		    (static_cast<uint64_t>(material_value.dwords[1]) << 32u) | material_value.dwords[0];
		keys.reserve(std::popcount(mask));
		while (mask != 0u) {
			const auto index = std::countr_zero(mask);
			const auto offset = static_cast<uint64_t>(selector->offset) +
			                    static_cast<uint64_t>(index) * selector->stride;
			if (offset > UINT32_MAX) return false;
			uint32_t key = 0;
			if (!read_selector(material_base, UINT64_MAX, static_cast<uint32_t>(offset),
			                   {&key, 1})) return false;
			keys.push_back(key);
			mask &= mask - 1u;
		}
	} else {
		ShaderBufferResource material;
		if (!DecodeBufferDescriptor(material_value, material) || selector->stride < 4u ||
		    !std::has_single_bit(selector->stride) || (selector->offset & 3u) != 0u)
			return false;
		// Empty selector bounds denote the complete U32 congruence class. SMEM
		// adds its aligned immediate after the dynamic offset, without U32 wrap.
		const auto domain_count = (uint64_t {1} << 32u) / selector->stride;
		const auto available = material.GetSize() > selector->offset
		    ? material.GetSize() - selector->offset : 0u;
		const auto count = std::min(domain_count,
		    available < 4u ? 0u : (available - 4u) / selector->stride + 1u);
		if (count > MaxIndirectDescriptorProbes ||
		    !read_keys(material.Base48(), material.GetSize(), selector->offset, selector->stride, count)) return false;
		if (count < domain_count) keys.push_back(0u); // An out-of-bounds scalar read returns zero.
	}
	if (selector->byte_ranges.empty()) {
		if (selector->bit_offset != 0u || selector->bit_mask != UINT32_MAX || selector->maximum != UINT32_MAX)
			for (auto& key: keys)
				key = std::min((key >> selector->bit_offset) & selector->bit_mask, selector->maximum);
		std::ranges::sort(keys);
		keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
	}
	return true;
}

// Deferred GPU-indexed guest texture heap (Wolverine PC parity). Never
// enumerate all material candidates into one Vulkan descriptor-set layout.
bool MaterializeBindlessImage(const DescriptorSource::IndirectDescriptor& indirect,
                              uint32_t index, SrtWalker& walker, ResourceSnapshot& snapshot,
                              ResourceSpecialization& specialization) {
    DescriptorValue table_value;
    if (!walker.EvaluateDescriptor(indirect.table_source, table_value)) return false;
    ShaderBufferResource heap;
    if (table_value.dword_count != 4u || !DecodeBufferDescriptor(table_value, heap) ||
        heap.Type() != 0u) return SpecializationFail("bindless image heap has invalid table descriptor");
    const uint64_t size = heap.GetSize();
    if (size == 0 || indirect.table_offset > size) return SpecializationFail(
        "bindless image heap is outside the guest descriptor table");

    const auto offset = static_cast<uint32_t>(snapshot.flattened_srt.size());
    snapshot.flattened_srt.resize(offset + 2u, 0u);
    snapshot.images[index] = {.dword_count = 8u};
    snapshot.bindless_heaps.push_back({
        .base = heap.Base48(),
        .size = size,
        .table_offset = indirect.table_offset,
        .image = index,
        .mapping_offset = offset,
    });
    auto& image = specialization.images[index];
    image.indirect_root = index;
    image.indirect_mapping_offset = offset;
    image.indirect_search_iterations = 0u;
    image.bindless = true;
    return true;
}

template <typename Specialization, typename Normalize>
bool MaterializeIndirectDescriptor(const ResourcePlan&                         program,
                                   uint32_t source_index,
                                   uint32_t resource_index, uint32_t dword_count, uint32_t read_dwords,
                                   const SrtRuntime& runtime, SrtWalker& clean,
                                   ResourceSnapshot&             snapshot,
                                   std::vector<DescriptorValue>& descriptors,
                                   std::vector<Specialization>&  specializations,
                                   uint32_t maximum_resources, Normalize&& normalize) {
	const auto& indirect = *program.descriptor_sources[source_index].indirect_descriptor;
	const auto  descriptor_bytes = read_dwords * sizeof(uint32_t);
	const auto& sources = indirect.sources;
	const auto* selector = indirect.selector ? &*indirect.selector : nullptr;
	auto& scratch = clean.WalkScratch();
	auto* selector_keys = selector != nullptr
	    ? &scratch.selector_keys[program.selector_groups[source_index]] : nullptr;
	auto& keys = selector_keys != nullptr ? selector_keys->values : scratch.material_keys;
	const auto children_begin = descriptors.size();
	const auto root_resource = specializations[resource_index];
	const auto intern_candidate = [&](const DescriptorValue& candidate, uint32_t& ordinal) {
		ordinal = 0u;
		if (candidate == descriptors[resource_index]) return true;
		const auto found = std::find(descriptors.begin() + children_begin, descriptors.end(), candidate);
		ordinal = static_cast<uint32_t>(found - descriptors.begin() - children_begin + 1u);
		if (found == descriptors.end()) {
			if (descriptors.size() >= maximum_resources) return false;
			descriptors.push_back(candidate);
			auto child = root_resource;
			child.indirect_root = resource_index;
			specializations.push_back(child);
		}
		return true;
	};
	uint64_t table_base = 0;
	uint64_t table_size = UINT64_MAX; // Scalar addresses have no buffer descriptor bounds.
	DescriptorValue table_value;
	ShaderBufferResource table;
	const auto failed = [&](std::string_view reason, std::string_view details = {}) {
		const auto* pointer = indirect.pointer_table ? &*indirect.pointer_table : nullptr;
		return SpecializationFail(fmt::format(
		    "indirect {} resource={} source={} table_source={} words={:08x},{:08x},{:08x},{:08x} "
		    "base={:#x} size={} type={} runtime_stride={} records={} swizzle={} addtid={} oob={} "
		    "maximum={} offset={} immediate={} record_bytes={} child_count={} child_stride={} "
		    "child_offset={} indexed_pointer={} candidates={} capacity={} {}",
		    reason, resource_index, source_index, indirect.table_source,
		    table_value.dwords[0], table_value.dwords[1], table_value.dwords[2], table_value.dwords[3],
		    table_base, table_size, table.Type(), table.Stride(), table.NumRecords(),
		    table.SwizzleEnabled(), table.AddTid(), table.OutOfBounds(),
		    indirect.table_maximum ? fmt::format("{}", *indirect.table_maximum) : "none",
		    indirect.table_offset, indirect.table_immediate, indirect.table_record_bytes,
		    pointer != nullptr ? pointer->count : 1u, pointer != nullptr ? pointer->stride : 0u,
		    pointer != nullptr ? pointer->offset : 0u, pointer != nullptr && pointer->indexed,
		    descriptors.size(), maximum_resources, details));
	};
	const auto read_failed = [&](std::string_view reason, uint32_t row, uint32_t child,
	                             uint64_t base, uint64_t offset, size_t bytes) {
		return failed(reason, fmt::format("row={} child={} read_base={:#x} read_offset={:#x} "
		                                 "read_address={:#x} requested_bytes={}", row, child, base, offset,
		    (base & AddressMask & ~uint64_t {3}) + (offset & ~uint64_t {3}), bytes));
	};
	const auto normalization_failed = [&](uint64_t offset, uint32_t key, uint64_t step,
	                                      std::string_view key_kind) {
		return failed("candidate", fmt::format("candidate_offset={:#x} {}={} stride={} step={}",
		    offset & ~uint64_t {3}, key_kind, key, indirect.table_stride, step));
	};
	if (sources.empty()) {
		if (selector == nullptr) keys.clear();
		DescriptorValue material_value;
		if ((selector != nullptr && !selector_keys->resolved &&
		     !clean.EvaluateDescriptor(selector->source, material_value)) ||
		    !clean.EvaluateDescriptor(indirect.table_source, table_value)) {
			return false;
		}
		if (table_value.dword_count == 2u) {
			table_base = (static_cast<uint64_t>(table_value.dwords[1]) << 32u) | table_value.dwords[0];
		} else if (DecodeBufferDescriptor(table_value, table)) {
			table_base = table.Base48();
			table_size = table.GetSize();
		} else {
			return false;
		}
		if (IsBoundedDescriptorTable(program, indirect)) {
			if (!indirect.table_scalar && table.Format() == Prospero::BufferFormat::kInvalid) {
				descriptors[resource_index] = {.dword_count = dword_count};
				return true;
			}
			if (table_size > UINT32_MAX ||
			    (indirect.table_record_bytes != 0u &&
			     (table.Type() != 0u || table.SwizzleEnabled() || table.AddTid() ||
			      table.OutOfBounds() != 0u || (table_base & 3u) != 0u ||
			      (table.Stride() & 3u) != 0u || table.Stride() < indirect.table_record_bytes)))
				return failed("table geometry");
			const auto* pointer = indirect.pointer_table ? &*indirect.pointer_table : nullptr;
			const bool indexed_pointer = pointer != nullptr && pointer->indexed;
			const auto child_count = pointer != nullptr ? pointer->count : 1u;
			uint64_t domain = indirect.table_maximum ? uint64_t {*indirect.table_maximum} + 1u
			                                       : uint64_t {1} << 32u;
			if (!indirect.key_count.IsEmpty()) {
				uint32_t key_count = 0u;
				if (!EvaluateIndirectCount(indirect, runtime, clean, key_count)) return false;
				domain = std::min(domain, uint64_t {key_count});
			}
			if (indexed_pointer &&
			    (!indirect.table_maximum || table.Type() != 0u || table.SwizzleEnabled() || table.AddTid() ||
			     table.OutOfBounds() != 0u || (table_base & 3u) != 0u || (table.Stride() & 3u) != 0u ||
			     uint64_t {indirect.table_immediate} + 8u > table.Stride() ||
			     domain > table.NumRecords()))
				return failed("indexed pointer geometry", fmt::format("rows={}", domain));
			const bool affine = indirect.table_stride != 0u || indexed_pointer;
			const bool image_heap = dword_count == 8u && pointer == nullptr;
			const uint64_t step = indexed_pointer ? table.Stride()
			    : indirect.table_maximum ? indirect.table_stride
			    : affine ? std::max(uint64_t {1} << std::countr_zero(indirect.table_stride), uint64_t {4})
			             : 4u;
			const uint64_t first = ((indirect.table_maximum ? indirect.table_offset
			    : indirect.table_offset % step) & ~uint64_t {3}) +
			                       (indirect.table_immediate & ~3u);
			if (!indirect.table_maximum) domain /= step;
			const auto count = table_size >= first + 4u
			    ? std::min((table_size - first - 4u) / step + 1u, domain)
			    : 0u;
			if (child_count == 0u || (!image_heap && count * child_count > MaxIndirectDescriptorProbes))
				return failed("candidate count", fmt::format("rows={} limit={}", count, MaxIndirectDescriptorProbes));
			// Affine SMEM offsets wrap in U32 before adding the aligned immediate.
			// Image heaps retain one bulk snapshot and their absolute byte-offset mapping.
			if (image_heap) {
				keys.resize(table_size / 4u);
				if (!ReadScalarTable(table_base, table_size, 0u, runtime, keys))
					return read_failed("image heap read", 0u, 0u, table_base, 0u, keys.size() * sizeof(uint32_t));
			}
			const auto mapping_offset = snapshot.flattened_srt.size();
			descriptors[resource_index] = {.dword_count = dword_count};
			snapshot.flattened_srt.resize(mapping_offset + 2u, 0u);
			for (uint32_t word = 0; word < count; ++word) {
				const auto table_offset = affine ? first + word * step : uint64_t {word} * 4u;
				uint64_t pointer_base = 0u;
				if (pointer != nullptr) {
					std::array<uint32_t, 2> address {};
					if (!ReadScalarTable(table_base, table_size, table_offset, runtime, address))
						return read_failed("parent pointer read", word, 0u, table_base, table_offset, sizeof(address));
					pointer_base = (uint64_t {address[1]} << 32u) | address[0];
				}
				for (uint32_t child = 0; child < child_count; ++child) {
					DescriptorValue candidate {.dword_count = dword_count};
					if (pointer != nullptr) {
						if (!ReadScalarTable(pointer_base, UINT64_MAX,
						        uint64_t {child} * pointer->stride + pointer->offset, runtime,
						        std::span(candidate.dwords).first(read_dwords)))
							return read_failed("child descriptor read", word, child, pointer_base,
							    uint64_t {child} * pointer->stride + pointer->offset, descriptor_bytes);
					} else if (!image_heap) {
						if (!ReadScalarTable(table_base, table_size, table_offset, runtime,
						                     std::span(candidate.dwords).first(read_dwords))) return false;
					} else {
						const auto table_word = table_offset / 4u;
						std::copy_n(keys.begin() + table_word,
						            std::min<size_t>(read_dwords, keys.size() - table_word),
						            candidate.dwords.begin());
					}
					if (!normalize(candidate))
						return normalization_failed(table_offset, word, step,
						                            indirect.table_maximum ? "key" : "probe");
					uint32_t ordinal;
					if (!intern_candidate(candidate, ordinal)) return false;
					if (ordinal == 0u) continue;
					const auto mapping_word = image_heap ? table_offset / 4u : word * child_count + child;
					snapshot.flattened_srt.resize(mapping_offset + 2u + mapping_word, 0u);
					snapshot.flattened_srt[mapping_offset + 1u + mapping_word] = ordinal;
				}
			}

			if (descriptors.size() == children_begin) {
				snapshot.flattened_srt.resize(mapping_offset);
			} else {
				snapshot.flattened_srt[mapping_offset] =
				    static_cast<uint32_t>(snapshot.flattened_srt.size() - mapping_offset - 1u);
				auto& root = specializations[resource_index];
				root.indirect_root = resource_index;
				root.indirect_mapping_offset = static_cast<uint32_t>(mapping_offset);
				root.indirect_search_iterations = 0u;
			}
			return true;
		}
		if (selector == nullptr) {
			uint32_t key_count = 0;
			uint32_t first_key = 0;
			if (!EvaluateIndirectCount(indirect, runtime, clean, key_count)) return false;
			if (!indirect.selector_first.IsEmpty() && !clean.Evaluate(indirect.selector_first, first_key))
				return false;
			if (indirect.table_stride == 0u || key_count > MaxIndirectDescriptorProbes ||
			    (indirect.selector_first.IsEmpty() && key_count != 0u &&
			         uint64_t {indirect.table_offset} + indirect.table_immediate +
			         uint64_t {key_count - 1u} * indirect.table_stride + descriptor_bytes >
			             UINT32_MAX + 1ull)) {
				return false;
			}
			keys.resize(key_count);
			std::iota(keys.begin(), keys.end(), first_key);
			if (!keys.empty() && keys.back() < keys.front())
				std::rotate(keys.begin(), keys.begin() + (UINT32_MAX - first_key + 1ull), keys.end());
		} else {
			if (!indirect.selector_mask.IsEmpty() && table_value.dword_count != 2u) return false;
			if (!selector_keys->resolved) {
				if (!ResolveSelectorKeys(indirect, material_value, runtime, clean, keys)) return false;
				selector_keys->resolved = true;
			}
		}
	}

	const auto mapping_offset = snapshot.flattened_srt.size();
	const auto key_count = sources.empty() ? keys.size() : sources.size();
	snapshot.flattened_srt.resize(mapping_offset + 1u + key_count * 2u);
	snapshot.flattened_srt[mapping_offset] = static_cast<uint32_t>(key_count);
	for (uint32_t entry = 0; entry < key_count; ++entry) {
		const auto key = sources.empty() ? keys[entry] : entry;
		uint64_t table_offset = 0;
		DescriptorValue candidate;
		candidate.dword_count = dword_count;
		if (sources.empty()) {
			table_offset = uint64_t {(key * indirect.table_stride + indirect.table_offset) & ~3u} +
			               (indirect.table_immediate & ~3u);
			if (!ReadScalarTable(table_base, table_size, table_offset, runtime,
			                     std::span(candidate.dwords).first(read_dwords))) {
				return read_failed("table descriptor read", key, 0u, table_base, table_offset, descriptor_bytes);
			}
		} else if (!clean.EvaluateDescriptor(sources[entry], candidate)) {
			return false;
		}
		if (!normalize(candidate))
			return normalization_failed(table_offset, key, indirect.table_stride, "key");
		uint32_t ordinal = 0;
		if (entry == 0) {
			descriptors[resource_index] = candidate;
		} else if (!intern_candidate(candidate, ordinal)) {
			return false;
		}
		snapshot.flattened_srt[mapping_offset + 1u + entry * 2u] = key;
		snapshot.flattened_srt[mapping_offset + 2u + entry * 2u] = ordinal;
	}
	if (descriptors.size() == children_begin) {
		snapshot.flattened_srt.resize(mapping_offset);
	} else {
		auto& root                      = specializations[resource_index];
		root.indirect_root              = resource_index;
		root.indirect_mapping_offset = static_cast<uint32_t>(mapping_offset);
		root.indirect_search_iterations = std::bit_width(key_count);
	}
	return true;
}

} // namespace

struct SamplerPlan {
	struct Binding {
		uint32_t     source;
		SamplerClass type;
	};
	std::array<std::array<uint32_t, 2>, ShaderInfo::MaxSamplers> mapping;
	std::array<Binding, ShaderInfo::MaxSamplers>                bindings;
	uint32_t                                                  sampler_count = 0;
};

template <typename T, typename Keep>
void CompactImages(std::vector<T>& images, Keep&& keep) {
	size_t count = 0;
	for (size_t index = 0; index < images.size(); ++index) {
		if (!keep(index)) continue;
		if (count != index) images[count] = std::move(images[index]);
		++count;
	}
	images.resize(count);
}

struct ImageRemap {
	explicit ImageRemap(const ResourceSpecialization& specialization)
	    : indices(specialization.images.size()),
	      source_count(static_cast<uint32_t>(specialization.images.size())) {
		for (uint32_t index = 0; index < source_count; index++) {
			indices[index] = specialization.images[index].fmask ? UINT32_MAX : count++;
		}
	}

	uint32_t operator[](uint32_t index) const {
		EXIT_IF(index >= source_count);
		return indices[index];
	}

	template <typename T>
	void Apply(std::vector<T>& images) const {
		EXIT_IF(images.size() != source_count);
		if (count == source_count) {
			return;
		}
		CompactImages(images, [&](size_t index) { return indices[index] != UINT32_MAX; });
	}

private:
	std::vector<uint32_t> indices;
	uint32_t                                    source_count;
	uint32_t                                    count = 0;
};

static bool BuildResourceSpecialization(const ResourcePlan& program, ResourceSnapshot& snapshot,
                                        ResourceSpecialization& specialization) {
	for (uint32_t i = 0; i < specialization.images.size(); i++) {
		const auto& descriptor = snapshot.images[i];
		auto&       image      = specialization.images[i];
		const auto  base_index = i < program.info.images.size() ? i : image.indirect_root;
		if (base_index >= program.info.images.size()) {
			return SpecializationFail(fmt::format("image resource {} has an invalid root", i));
		}
		const auto& base = program.info.images[base_index];
		if (base.resource_class == ImageResourceClass::None ||
		    (base.atomic && base.resource_class != ImageResourceClass::Storage)) {
			return SpecializationFail(fmt::format("image resource {} has an invalid class", i));
		}
		if (image.bindless) {
            // A GPU key, not any one enumerated image, supplies type/descriptor at draw time.
            image.numeric_class = Prospero::TextureNumericClass::Float;
            image.dimension = base.dimension;
            image.cube = base.cube;
            image.mip_count = 1u;
            continue;
        }
		image.mip_count = ImageMipCount(base, descriptor);
		if (NullImageDescriptor(descriptor)) {
			image.numeric_class = base.atomic ? Prospero::TextureNumericClass::Uint
			                                  : Prospero::TextureNumericClass::Float;
			image.dimension     = Decoder::ImageDimension::Dim2D;
			image.cube          = false;
			continue;
		}
		const auto descriptor_dimension = DescriptorDimension(descriptor, base.dimension);
		if (descriptor_dimension == Decoder::ImageDimension::Unknown) {
			return SpecializationFail(fmt::format(
			    "image descriptor {} has unsupported type {}: {:08x},{:08x},{:08x},{:08x},"
			    "{:08x},{:08x},{:08x},{:08x}",
			    i, (descriptor.dwords[3] >> 28u) & 0xfu, descriptor.dwords[0], descriptor.dwords[1],
			    descriptor.dwords[2], descriptor.dwords[3], descriptor.dwords[4],
			    descriptor.dwords[5], descriptor.dwords[6], descriptor.dwords[7]));
		}
		image.dimension = descriptor_dimension;
		image.cube      = DescriptorIsCube(descriptor);
		const auto format =
		    static_cast<Prospero::BufferFormat>((descriptor.dwords[1] >> 20u) & 0x1ffu);
		if (base.atomic &&
		    (base.atomic64 ? format != Prospero::BufferFormat::k32_32UInt
		                   : format != Prospero::BufferFormat::k32UInt &&
		                         format != Prospero::BufferFormat::k32SInt &&
		                         format != Prospero::BufferFormat::k32Float)) {
			return SpecializationFail(
			    fmt::format("atomic image descriptor {} uses unsupported format {}", i,
			                static_cast<uint32_t>(format)));
		}
		const bool storage      = base.resource_class == ImageResourceClass::Storage;
		image.fmask             = Prospero::IsFmaskTextureFormat(format);
		if (image.fmask) {
			if (storage || base.depth_compare ||
			    image.indirect_root != ImageResource::NoIndirectImage ||
			    std::ranges::any_of(program.info.sampled_pairs,
			                        [&](const auto& pair) { return pair.image == i; })) {
				return SpecializationFail("FMASK requires a direct image load");
			}
		}
		image.conversion_format = ImageConversionFormat(format);
		if (storage || image.conversion_format != Prospero::BufferFormat::kInvalid) {
			image.shader_swizzle = DescriptorImageSwizzle(descriptor);
		}
		const auto raw_sint_format = RawSignedStorageFormat(base, format);
		const bool raw_sint_storage = raw_sint_format != Prospero::BufferFormat::kInvalid;
		if (raw_sint_format == Prospero::BufferFormat::k16UInt) image.conversion_format = format;
		image.numeric_class = Prospero::SampledTextureNumericClass(
		    Prospero::RemapTextureFormat(format));
		if (!storage && (format == Prospero::BufferFormat::k11_11_10UNorm ||
		                 format == Prospero::BufferFormat::k2_10_10_10UNorm)) {
			if (image.indirect_root != ImageResource::NoIndirectImage) {
				return SpecializationFail("packed UNorm sampling requires a direct image");
			}
			if (std::ranges::any_of(program.info.sampled_pairs,
			                       [&](const auto& pair) { return pair.image == i; }) &&
			    !ValidatePackedUnormSampling(program, snapshot, i)) return false;
		}
		if (storage) {
			if ((!raw_sint_storage && image.numeric_class == Prospero::TextureNumericClass::Sint) ||
			    image.numeric_class == Prospero::TextureNumericClass::Unsupported) {
				return SpecializationFail(
				    fmt::format("storage image descriptor {} uses unsupported format {}", i,
				                static_cast<uint32_t>(format)));
			}
			if (raw_sint_storage || base.atomic) {
				image.numeric_class = Prospero::TextureNumericClass::Uint;
			}
		} else if (image.numeric_class == Prospero::TextureNumericClass::Unsupported ||
		           (base.depth_compare &&
		            image.numeric_class != Prospero::TextureNumericClass::Float)) {
			auto message = fmt::format(
			    "sampled image descriptor {} uses unsupported format {}: root={} source={} "
			    "first_use_pc={:#x} r128={} words={:08x},{:08x},{:08x},{:08x},"
			    "{:08x},{:08x},{:08x},{:08x}",
			    i, static_cast<uint32_t>(format), base_index, base.source, base.first_use_pc,
			    base.r128, descriptor.dwords[0], descriptor.dwords[1], descriptor.dwords[2],
			    descriptor.dwords[3], descriptor.dwords[4], descriptor.dwords[5],
			    descriptor.dwords[6], descriptor.dwords[7]);
			const auto* source = Source(program, base.source);
			if (i >= program.info.images.size() && source != nullptr &&
			    source->indirect_descriptor &&
			    IsBoundedDescriptorTable(program, *source->indirect_descriptor) &&
			    !source->indirect_descriptor->pointer_table) {
				const auto& indirect = *source->indirect_descriptor;
				const size_t mapping = specialization.images[base_index].indirect_mapping_offset;
				const auto& flat = snapshot.flattened_srt;
				if (mapping < flat.size() && flat[mapping] <= flat.size() - mapping - 1u) {
					uint32_t ordinal = 0;
					for (size_t child = program.info.images.size(); child <= i; ++child)
						ordinal += specialization.images[child].indirect_root == base_index;
					uint32_t matches = 0;
					uint64_t first_offset = 0;
					for (uint32_t probe = 0; probe < flat[mapping]; ++probe) {
						if (flat[mapping + 1u + probe] != ordinal) continue;
						if (matches++ == 0u) first_offset = uint64_t {probe} * 4u;
					}
					message += fmt::format(" table_source={} ordinal={} dense_matches={} "
					                       "first_candidate_offset={:#x}",
					                       indirect.table_source, ordinal, matches, first_offset);
				}
			}
			return SpecializationFail(message);
		}
	}
	for (uint32_t root_index = 0; root_index < specialization.images.size(); root_index++) {
		auto& root = specialization.images[root_index];
		if (root.indirect_root != root_index || root.bindless) {
			continue;
		}
		uint32_t exemplar       = ImageResource::NoIndirectImage;
		uint32_t resource_count = 0;
		for (uint32_t resource = 0; resource < specialization.images.size(); resource++) {
			if (specialization.images[resource].indirect_root != root_index) {
				continue;
			}
			resource_count++;
			if (exemplar == ImageResource::NoIndirectImage &&
			    !NullImageDescriptor(snapshot.images[resource])) {
				exemplar = resource;
			}
		}
		if (resource_count < 2u || exemplar == ImageResource::NoIndirectImage) {
			return SpecializationFail("indirect image specialization has no typed candidate");
		}
        const auto mapping = static_cast<size_t>(root.indirect_mapping_offset);
        if (root.live_srt_word != UINT32_MAX) {
            if (specialization.live_srt_buffer == UINT32_MAX ||
                mapping + 8ull * resource_count > snapshot.flattened_srt.size())
                return SpecializationFail("live image specialization has an incomplete T# domain");
        } else {
            const auto key_count = mapping < snapshot.flattened_srt.size()
                ? snapshot.flattened_srt[mapping] : 0u;
            if (!key_count || mapping + 1ull + uint64_t{key_count} *
                (root.indirect_search_iterations == 0u ? 1u : 2u) > snapshot.flattened_srt.size())
                return SpecializationFail("indirect image specialization has an invalid key mapping");
        }
		const auto& image_class = specialization.images[exemplar];
		const auto& base = program.info.images[root_index];
		const bool storage_swizzle = base.unfiltered_access_only &&
		    base.resource_class == ImageResourceClass::Storage;
		const auto is_2d = [](Decoder::ImageDimension dimension) {
			return dimension == Decoder::ImageDimension::Dim2D ||
			       dimension == Decoder::ImageDimension::Dim2DArray;
		};
		const auto is_1d_or_2d = [](Decoder::ImageDimension dimension) {
			return dimension == Decoder::ImageDimension::Dim1D ||
			       dimension == Decoder::ImageDimension::Dim2D;
		};
		for (uint32_t candidate = 0; candidate < specialization.images.size(); candidate++) {
			auto& image = specialization.images[candidate];
			if (image.indirect_root != root_index) {
				continue;
			}
			if (NullImageDescriptor(snapshot.images[candidate])) {
				image.numeric_class     = image_class.numeric_class;
				image.dimension         = image_class.dimension;
				image.mip_count         = image_class.mip_count;
				image.conversion_format = image_class.conversion_format;
				image.shader_swizzle    = image_class.shader_swizzle;
				image.cube              = image_class.cube;
			}
			const bool same_coordinates = image.dimension == image_class.dimension &&
			                              image.cube == image_class.cube;
			const bool unfiltered_coordinates = base.unfiltered_access_only &&
			    base.dimension == Decoder::ImageDimension::Dim2D &&
			    !image.cube && !image_class.cube && is_1d_or_2d(image.dimension) &&
			    is_1d_or_2d(image_class.dimension);
			if ((!same_coordinates && !(is_2d(image.dimension) && is_2d(image_class.dimension)) &&
			     !unfiltered_coordinates) ||
			    image.mip_count != image_class.mip_count ||
			    image.conversion_format != image_class.conversion_format ||
			    (!storage_swizzle && image.shader_swizzle != image_class.shader_swizzle)) {
				return SpecializationFail(
				    fmt::format("indirect image table at pc 0x{:08x} has incompatible candidates",
				                program.info.images[root_index].first_use_pc));
			}
		}
	}
	CompactImages(snapshot.images, [&](size_t index) { return !specialization.images[index].fmask; });
	return true;
}

bool BuildSamplerPlan(const ShaderInfo& base, SamplerPlan& plan) {
	if (base.samplers.size() > plan.mapping.size()) {
		return false;
	}
	std::array<uint8_t, ShaderInfo::MaxSamplers> usage {};
	plan.sampler_count = static_cast<uint32_t>(base.samplers.size());
	for (const auto& pair: base.sampled_pairs) {
		if (pair.image >= base.images.size() || pair.sampler >= base.samplers.size()) {
			return false;
		}
		usage[pair.sampler] |= 1u << static_cast<uint32_t>(ClassifySampler(base.images[pair.image]));
		for (const auto candidate: base.images[pair.image].indirect_resources) {
			if (candidate >= base.images.size()) return false;
			usage[pair.sampler] |= 1u << static_cast<uint32_t>(ClassifySampler(base.images[candidate]));
		}
		for (const auto candidate: base.samplers[pair.sampler].indirect_resources) {
			if (candidate >= base.samplers.size()) return false;
			usage[candidate] |= usage[pair.sampler];
		}
	}
	for (uint32_t index = 0; index < base.samplers.size(); index++) {
		auto& mapping = plan.mapping[index];
		mapping.fill(UINT32_MAX);
		const auto classes = usage[index] == 0u ? 1u : usage[index];
		bool       first   = true;
		for (uint32_t type = 0; type < mapping.size(); type++) {
			if ((classes & (1u << type)) == 0u) continue;
			const auto target = first ? index : plan.sampler_count++;
			if (target >= ShaderInfo::MaxSamplers) return false;
			mapping[type]         = target;
			plan.bindings[target] = {index, static_cast<SamplerClass>(type)};
			first                = false;
		}
	}
	return true;
}

template <typename Predicate>
static std::vector<ResourceBlock> ResourceControlFlow(const Program& program, const Predicate& predicate) {
	// The renderer checks captured scalar reads against final buffer and image write ranges.
	if (program.has_address_writes) {
		return {};
	}
	std::unordered_map<const Block*, uint32_t> indices;
	for (uint32_t i = 0; i < program.blocks.size(); i++) {
		if (!indices.emplace(program.blocks[i], i).second) {
			return {};
		}
	}
	std::vector<ResourceBlock> blocks(program.blocks.size());
	for (uint32_t i = 0; i < blocks.size(); i++) {
		auto&                 block      = blocks[i];
		const auto&             info       = *program.blocks[i];
		const auto&           terminator = info.terminator;
		const std::array        targets {terminator.true_block, terminator.false_block};
		std::span<Block* const> successors;
		switch (terminator.kind) {
			case CFG::TerminatorKind::Branch: successors = std::span(targets).first(1); break;
			case CFG::TerminatorKind::ConditionalBranch:
				successors      = targets;
				block.condition = info.condition;
				break;
			case CFG::TerminatorKind::IndirectBranch: successors = info.ImmSuccessors(); break;
			case CFG::TerminatorKind::Return: break;
			default: return {};
		}
		for (const auto successor: successors) {
			const auto found = indices.find(successor);
			if (found == indices.end()) {
				return {};
			}
			block.successors.push_back(found->second);
		}
		for (const auto& inst: *program.blocks[i]) {
			const auto op     = inst.GetOpcode();
			if (op == ValueOpcode::ReadConst) {
				block.srt_reads.push_back(inst.Arg(1).Resolve().U32());
				continue;
			}
			const auto buffer = BufferAccessOf(op);
			const auto image  = ImageOpcodeInfoOf(op);
			if (buffer == BufferAccess::None && image.access == ImageAccess::None) {
				continue;
			}
			const auto& memory = program.memory_info.at(inst.Flags<MemoryFlags>().index);
			if (memory.planning_only || memory.kind == ResourceKind::IndirectBuffer) {
				continue;
			}
			if (buffer != BufferAccess::None) {
				block.sources.push_back(program.info.buffers.at(memory.resource).source);
			} else {
				block.sources.push_back(program.info.images.at(memory.resource).source);
				if (image.needs_sampler) {
					block.sources.push_back(program.info.samplers.at(memory.sampler).source);
				}
			}
		}
		std::ranges::sort(block.sources);
		block.sources.erase(std::unique(block.sources.begin(), block.sources.end()),
		                    block.sources.end());
	}
	for (auto& block: blocks) block.condition = predicate(block.condition);
	if (std::ranges::none_of(
	        blocks, [](const ResourceBlock& block) { return !block.condition.IsEmpty(); })) {
		return {};
	}
	return blocks;
}

// ResolveComputeBufferFill proves complete workgroups and matching requested extents, so every
// dispatch-bound predicate accepted here is true for every invocation covered by the fill.
static bool IsFullDispatchPredicate(Value value, uint32_t depth = 0) {
	value = value.Resolve();
	if (value == Value(true)) return true;
	const auto* inst = value.TryInstruction();
	if (inst == nullptr || depth > 32) return false;
	if (inst->GetOpcode() == ValueOpcode::LogicalAnd) {
		return IsFullDispatchPredicate(inst->Arg(0), depth + 1) &&
		       IsFullDispatchPredicate(inst->Arg(1), depth + 1);
	}
	if (inst->GetOpcode() != ValueOpcode::ULessThan32) return false;
	const auto* global = inst->Arg(0).Resolve().TryInstruction();
	const auto* extent = inst->Arg(1).Resolve().TryInstruction();
	if (global == nullptr || global->GetOpcode() != ValueOpcode::GetBuiltin ||
	    global->Arg(0).Resolve() != Value(static_cast<uint32_t>(StageInputKind::GlobalInvocationId)) ||
	    extent == nullptr || extent->GetOpcode() != ValueOpcode::GetDispatchThreadExtent)
		return false;
	const auto axis = global->Arg(1).Resolve();
	return axis.IsImmediate() && axis.U32() < 3 && extent->Arg(0).Resolve() == axis;
}

static std::optional<std::array<uint64_t, 3>> FillIndex(Value value, uint32_t axis, Value guard) {
	return AffineIndex<3>(value, [&](Value at) { return ResolveActiveU32(at, guard); },
	    [&](Value at) -> std::optional<size_t> {
		    const auto* inst = at.TryInstruction();
		    if (inst == nullptr || inst->GetOpcode() != ValueOpcode::GetBuiltin ||
		        inst->Arg(1) != Value(axis)) return {};
		    if (inst->Arg(0) == Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId))) return 1u;
		    if (inst->Arg(0) == Value(static_cast<uint32_t>(StageInputKind::WorkgroupId))) return 2u;
		    return {};
	    });
}

static UniformFillPlan AnalyzeUniformFill(const Program& program) {
	if (program.stage != ShaderType::Compute || program.blocks.empty() || program.info.uses_dma ||
	    !program.info.samplers.empty()) {
		return {};
	}
	std::unordered_set<const Block*> visited;
	const auto*                      block = program.blocks.front();
	const Inst*                      store = nullptr;
	for (;;) {
		if (block == nullptr || !visited.insert(block).second) return {};
		for (const auto& inst: *block) {
			if (AddressOpcodeInfoOf(inst.GetOpcode()).access != AddressAccess::None) return {};
			if (!inst.MayHaveSideEffects()) continue;
			if (store != nullptr || (BufferAccessOf(inst.GetOpcode()) != BufferAccess::Write &&
			                         inst.GetOpcode() != ValueOpcode::ImageWrite))
				return {};
			store = &inst;
		}
		const auto& term = block->terminator;
		if (term.kind == CFG::TerminatorKind::Return) break;
		if (term.kind != CFG::TerminatorKind::Branch) return {};
		block = term.true_block;
	}
	if (store == nullptr || visited.size() != program.blocks.size()) return {};
	for (const auto& buffer: program.info.buffers) {
		if (buffer.read && (!buffer.scalar || buffer.written)) return {};
	}
	const auto& memory = program.memory_info.at(store->Flags<MemoryFlags>().index);
	UniformFillPlan result;
	result.fill.resource = memory.resource;
	Value data;
	Value guard(true);
	if (store->GetOpcode() == ValueOpcode::ImageWrite) {
		if (program.info.images.size() != 1 || memory.dmask != 1 || memory.data_bits != 32 ||
		    memory.image_has_mip || memory.image_sample_flags != 0 || memory.image_r128 ||
		    memory.image_dimension != Decoder::ImageDimension::Dim2DArray ||
		    store->Arg(3).Resolve() != Value(true)) return {};
		const auto& image = program.info.images[memory.resource];
		if (image.read || image.atomic || image.mip_mode != ImageMipMode::None) return {};
		const auto* address = store->Arg(1).ResolveInstruction();
		if (address == nullptr || address->GetOpcode() != ValueOpcode::MakeImageAddress) return {};
		for (uint32_t axis = 0; axis < 3; ++axis) {
			const auto index = FillIndex(address->Arg(axis), axis, guard);
			if (!index || (*index)[0] != 0) return {};
			if (axis < 2) {
				if ((*index)[1] != 1 || (*index)[2] == 0) return {};
			} else if ((*index)[1] != 0 || (*index)[2] != 1) {
				return {};
			}
			result.fill.group_stride[axis] = static_cast<uint32_t>((*index)[2]);
		}
		const auto* values = store->Arg(2).ResolveInstruction();
		if (values == nullptr || values->GetOpcode() != ValueOpcode::CompositeConstructU32x4)
			return {};
		result.fill.kind  = UniformFillKind::Image;
		result.fill.words = 1;
		data = values->Arg(0);
	} else {
		if (!program.info.images.empty()) return {};
		const auto           op = store->GetOpcode();
		constexpr std::array stores {ValueOpcode::StoreBufferU32, ValueOpcode::StoreBufferU32x2,
		                             ValueOpcode::StoreBufferU32x3, ValueOpcode::StoreBufferU32x4};
		const auto           store_op = std::ranges::find(stores, op);
		if (store_op == stores.end() || store->Arg(2).Resolve() != Value(0u) ||
		    store->Arg(3).Resolve() != Value(0u))
			return {};
		guard = store->Arg(5).Resolve();
		if (!IsFullDispatchPredicate(guard)) return {};
		if (!memory.formatted || memory.typed || !memory.idxen || memory.offen || memory.offset != 0 ||
		    memory.data_bits != 32 ||
		    memory.data_dwords != static_cast<uint32_t>(store_op - stores.begin() + 1))
			return {};
		const auto address = FillIndex(store->Arg(1), 0, guard);
		if (!address || (*address)[0] != 0 || (*address)[1] != 1 || (*address)[2] == 0) return {};
		result.fill.kind = UniformFillKind::Buffer;
		result.fill.group_stride[0] = static_cast<uint32_t>((*address)[2]);
		result.fill.words = memory.data_dwords;
		data = store->Arg(4);
	}
	data = ResolveActiveU32(data, guard);
	const auto*          vector = data.TryInstruction();
	constexpr std::array composites {ValueOpcode::CompositeConstructU32x2,
	                                 ValueOpcode::CompositeConstructU32x3,
	                                 ValueOpcode::CompositeConstructU32x4};
	if (result.fill.words > 1 &&
	    (vector == nullptr || vector->GetOpcode() != composites[result.fill.words - 2]))
		return {};
	for (uint32_t i = 0; i < result.fill.words; ++i) {
		const auto word = ResolveActiveU32(result.fill.words == 1 ? data : vector->Arg(i), guard);
		if (word.GetType() != Type::U32 ||
		    !ValidateRuntimeValue(program, word, RuntimeValueType::Integer))
			return {};
		result.values[i] = word;
	}
	return result;
}

namespace {

// Read-only S_BUFFER_LOAD-only buffers with constant offsets whose descriptor size fits a uniform
// buffer binding. GLC loads, writes, vector access, dynamic offsets and GPU-selected (indirect)
// descriptors stay storage buffers.
// The base must be 16-byte aligned: the binding then starts a multiple of 16 bytes before it, so
// every constant offset keeps a constant vec4 component. (Requiring minUniformBufferOffsetAlignment
// instead, for offsets ir3 could push into its constant file, multiplied the shader permutations:
// constant buffer bases change alignment from draw to draw.)
bool UniformConstantBuffer(const ResourcePlan& program, const BufferResource& base,
                           const ShaderBufferResource& descriptor) {
	const auto size = descriptor.GetSize();
	if (program.uniform_buffer_limit == 0u || !base.scalar || base.vector_access || base.written ||
	    base.atomic || base.scalar_glc || base.scalar_dynamic_offset ||
	    base.indirect_root != BufferResource::NoIndirectBuffer || size == 0u ||
	    size > program.uniform_buffer_limit || (descriptor.Base48() & 15u) != 0u) {
		return false;
	}
	const auto* source = base.source < program.descriptor_sources.size()
	                         ? &program.descriptor_sources[base.source] : nullptr;
	return source != nullptr && !source->indirect_descriptor.has_value();
}

} // namespace

bool BufferSpecializedAsUniform(const ResourcePlan& program, uint32_t buffer, const DescriptorValue& value) {
	ShaderBufferResource descriptor;
	return buffer < program.info.buffers.size() && DecodeBufferDescriptor(value, descriptor) &&
	       descriptor.Type() == 0 && UniformConstantBuffer(program, program.info.buffers[buffer], descriptor);
}

static ResourcePlan::DirectAddressRead LiveDescriptorRead(const ResourcePlan& plan, Value value) {
    auto* leaf = value.Resolve().TryInstruction();
    if (leaf && leaf->GetOpcode() == ValueOpcode::ReadConst) {
        const auto key = leaf->Arg(1).Resolve();
        if (!key.IsImmediate() || key.GetType() != Type::U32 || key.U32() >= plan.srt_reads.size())
            return {};
        leaf = plan.srt_reads[key.U32()].value.Resolve().TryInstruction();
    }
    return DecodeDirectSrtRead(plan, leaf);
}

ResourcePlan ExtractResourcePlan(const Program& program) {
	ResourcePlan plan;
	plan.stage                      = program.stage;
	plan.shader_hash                = program.shader_hash;
	plan.user_data_base             = program.user_data_base;
	plan.user_data_count            = program.user_data_count;
	plan.info                       = program.info;
	plan.memory_info                = program.memory_info;
	plan.source_reads               = program.source_reads;
	plan.srt_plan_complete          = program.srt_plan_complete;
	plan.resource_tracking_complete = program.resource_tracking_complete;
	plan.bindless_images           = program.bindless_images;
	plan.uniform_buffer_limit       = program.uniform_buffer_limit;
	plan.storage_buffer_chunk_bytes = program.storage_buffer_chunk_bytes;

	std::unordered_map<const Inst*, Inst*> cloned;
	std::function<Value(Value)>            Clone = [&](Value value) -> Value {
		value              = value.Resolve();
		const auto* source = value.TryInstruction();
		if (source == nullptr) {
			return value;
		}
		if (source->GetOpcode() == ValueOpcode::ReadConst) {
			const auto slot = source->Arg(1).Resolve();
			EXIT_IF(!slot.IsImmediate() || slot.GetType() != Type::U32 ||
			        slot.U32() >= program.srt_reads.size());
			return Clone(program.srt_reads[slot.U32()].value);
		}
		if (source->GetOpcode() == ValueOpcode::ReadFirstLane &&
		    ValidateRuntimeValue(program, source->Arg(0))) {
			// Uniform values need no new EXEC context; preserve their shared evaluation memo.
			return Clone(source->Arg(0));
		}
		if (source->GetOpcode() == ValueOpcode::Phi) {
			const auto invariant = ResolveInvariantPhi(program, value);
			if (!invariant.IsEmpty() && invariant != value) {
				return Clone(invariant);
			}
		}
		if (const auto found = cloned.find(source); found != cloned.end()) {
			return Value(found->second);
		}
		if (source->GetOpcode() == ValueOpcode::LoadBufferU32) {
			plan.requires_specialization_memory = true;
			plan.capture_specialization_reads   = true;
		}
		auto& target =
		    plan.value_storage.emplace_back(source->GetOpcode(), source->Flags<uint64_t>());
		if (source->GetOpcode() == ValueOpcode::LoadAddressU32 ||
		    source->GetOpcode() == ValueOpcode::ReadConstBuffer ||
		    source->GetOpcode() == ValueOpcode::LoadBufferU32) {
			target.SetFlags(SrtReadFlags {.index = source->Flags<MemoryFlags>().index});
		}
		cloned.emplace(source, &target);
		if (source->GetOpcode() == ValueOpcode::Phi) {
			for (size_t index = 0; index < source->NumArgs(); index++) {
				target.AddPhiOperand(nullptr, Clone(source->Arg(index)));
			}
		} else {
			for (size_t index = 0; index < source->NumArgs(); index++) {
				target.SetArg(index, Clone(source->Arg(index)));
			}
		}
		return Value(&target);
	};

	bool capture_indirect_reads = false;
	plan.resource_uses_dispatch_counts = false;
	plan.descriptor_sources.reserve(program.descriptor_sources.size());
	for (const auto& source: program.descriptor_sources) {
		auto& target          = plan.descriptor_sources.emplace_back();
		target.dword_count    = source.dword_count;
		target.indirect_descriptor = source.indirect_descriptor;
		plan.resource_uses_dispatch_counts |= source.UsesDispatchCount();
		if (target.indirect_descriptor.has_value()) {
			plan.requires_specialization_memory = true;
			capture_indirect_reads = true;
			target.indirect_descriptor->key_count = Clone(target.indirect_descriptor->key_count);
			target.indirect_descriptor->selector_first =
			    Clone(target.indirect_descriptor->selector_first);
			target.indirect_descriptor->selector_mask =
			    Clone(target.indirect_descriptor->selector_mask);
		}
		for (uint32_t dword = 0; dword < source.dword_count; dword++) {
			target.dwords[dword] = Clone(source.dwords[dword]);
		}
	}
	// Destination tables share keys when their complete selector domains agree.
	// Resolve those domains lazily at dispatch time, without repeated guest reads.
	plan.selector_groups.resize(plan.descriptor_sources.size(), UINT32_MAX);
	for (uint32_t source = 0; source < plan.descriptor_sources.size(); ++source) {
		const auto& descriptor = program.descriptor_sources[source].indirect_descriptor;
		if (!descriptor || !descriptor->selector) continue;
		const auto& a = *descriptor;
		uint32_t group = 0;
		for (; group < plan.selector_keys.size(); ++group) {
			const auto& b = *program.descriptor_sources[plan.selector_keys[group].source].indirect_descriptor;
			if (EquivalentSelectorDomain(program, a, b)) break;
		}
		if (group == plan.selector_keys.size()) plan.selector_keys.push_back({.source = source});
		plan.selector_groups[source] = group;
	}
	plan.srt_reads.reserve(program.srt_reads.size());
	for (const auto& read: program.srt_reads) {
		plan.srt_reads.push_back({Clone(read.value), read.flat_offset});
	}
	// Retain integer control expressions with opaque varying leaves. Their identities
	// matter when an EXEC factor also guards a selected value; never clone float work.
	bool capture_control_reads = false;
	bool uniform_control = false;
	const auto control_value_count = plan.value_storage.size();
	struct ControlValue {
		Value value;
		bool complete = false;
	};
	std::unordered_map<const Inst*, ControlValue> predicates;

	// KytyPS5 PR #1630 (Nawid3333): A predicate that reads a buffer written
	// by the same dispatch is not a draw-time constant. This exact regression
	// is verified in Demon's Souls PPSA01341: projecting a branch on
	// BUFFER_LOAD_DWORD+BUFFER_ATOMIC_ADD captured an invalid specialization read.
	const auto reads_written_buffer = [&](Value value) {
		std::vector<Value>              pending {value};
		std::unordered_set<const Inst*> visited;
		while (!pending.empty()) {
			const auto* inst = pending.back().Resolve().TryInstruction();
			pending.pop_back();
			if (inst == nullptr || !visited.insert(inst).second) continue;
			if (inst->GetOpcode() == ValueOpcode::LoadBufferU32) {
				const auto& memory = program.memory_info.at(inst->Flags<MemoryFlags>().index);
				if (memory.kind == ResourceKind::Buffer &&
				    memory.resource < program.info.buffers.size() &&
				    program.info.buffers[memory.resource].written)
					return true;
			}
			for (size_t index = 0; index < inst->NumArgs(); ++index)
				pending.push_back(inst->Arg(index));
		}
		return false;
	};
	std::function<Value(Value)> ClonePredicate = [&](Value value) -> Value {
		value = value.Resolve();
		if (value.IsEmpty()) return {};
		const auto* inst = value.TryInstruction();
		if (inst == nullptr) {
			uniform_control |= value.GetType() == Type::U1;
			return ValidateRuntimeValue(program, value, RuntimeValueType::Integer) ? value : Value {};
		}
		const auto [found, inserted] = predicates.try_emplace(inst);
		auto& entry = found->second;
		auto& result = entry.value;
		const auto opaque = [&]() -> Value {
			if (value.GetType() != Type::U1 && value.GetType() != Type::U32) return {};
			return result = Value(&plan.value_storage.emplace_back(
			    value.GetType() == Type::U1 ? ValueOpcode::UndefU1 : ValueOpcode::UndefU32));
		};
		// A recursive projection remains opaque, including unstructured loop Phis.
		if (!inserted) return entry.complete || !result.IsEmpty() ? result : opaque();
		const auto finish = [&](Value projected) {
			entry.complete = true;
			return result = projected;
		};
		if (ValidateRuntimeValue(program, value, RuntimeValueType::Integer) &&
		    !reads_written_buffer(value)) {
			uniform_control = true;
			capture_control_reads |=
			    !ValidateRuntimeValue(program, value, RuntimeValueType::ImmutableInteger);
			return finish(Clone(value));
		}
		const auto op = inst->GetOpcode();
		if (op == ValueOpcode::ConditionRef) return finish(ClonePredicate(inst->Arg(0)));
		if (op == ValueOpcode::Phi) {
			if (inst->Parent() == nullptr || inst->Parent()->terminator.loop_header ||
			    inst->NumPhiBlocks() != inst->NumArgs() || inst->NumArgs() == 0u ||
			    (value.GetType() != Type::U1 && value.GetType() != Type::U32)) return finish(opaque());
			std::vector<uint32_t> predecessors;
			for (size_t index = 0; index < inst->NumArgs(); ++index) {
				const auto predecessor = std::ranges::find(program.blocks, inst->PhiBlock(index));
				if (predecessor == program.blocks.end()) return finish(opaque());
				predecessors.push_back(static_cast<uint32_t>(predecessor - program.blocks.begin()));
			}
			auto& node = plan.value_storage.emplace_back(op, inst->Flags<uint64_t>());
			plan.control_phi_predecessors.emplace(&node, std::move(predecessors));
			for (size_t index = 0; index < inst->NumArgs(); ++index)
				node.AddPhiOperand(nullptr, ClonePredicate(inst->Arg(index)));
			return finish(Value(&node));
		}
		if (op != ValueOpcode::LogicalAnd && op != ValueOpcode::LogicalOr &&
		    op != ValueOpcode::LogicalNot && op != ValueOpcode::IEqual32 &&
		    op != ValueOpcode::INotEqual32 && op != ValueOpcode::ULessThan32 &&
		    op != ValueOpcode::ULessThanEqual32 &&
		    op != ValueOpcode::SelectU1 && op != ValueOpcode::SelectU32) return finish(opaque());
		auto& node = plan.value_storage.emplace_back(op);
		for (size_t index = 0; index < inst->NumArgs(); ++index)
			node.SetArg(index, ClonePredicate(inst->Arg(index)));
		return finish(Value(&node));
	};
	plan.control_flow = ResourceControlFlow(program, ClonePredicate);
	if (!uniform_control) {
		plan.control_flow.clear();
		plan.control_phi_predecessors.clear();
		auto first = std::next(plan.value_storage.begin(), control_value_count);
		for (auto it = first; it != plan.value_storage.end(); ++it) it->Invalidate();
		plan.value_storage.erase(first, plan.value_storage.end());
	}
	// Verify the exact captured plan AND that its counter still has a native
	// GPU scalar-buffer load at guest PC 0x1c. A flattened/planning-only
	// counter, changed graph or retained control Phi cannot use this policy.
	if (plan.shader_hash == DemonsCounterGate::Shader && plan.stage == ShaderType::Compute &&
	    !program.has_address_writes && !plan.info.bda_writes && !plan.info.uses_dma &&
	    plan.source_reads.empty() && plan.control_phi_predecessors.empty() &&
	    !plan.bindless_images &&
	    DemonsCounterGate::MatchesPlan(plan.control_flow,plan.descriptor_sources.size(),plan.srt_reads.size()) &&
	    std::ranges::none_of(plan.descriptor_sources,[](const auto& s){return s.indirect_descriptor.has_value();})) {
		const Inst* counter=nullptr;
		for(const auto* block:program.blocks)for(const auto& inst:*block) {
			if(inst.GetOpcode()!=ValueOpcode::ReadConstBuffer)continue;
			const auto flags=inst.Flags<MemoryFlags>();
			if(flags.pc!=0x1cu||flags.index>=program.memory_info.size())continue;
			const auto& mem=program.memory_info[flags.index];
			const auto offset=inst.Arg(1).Resolve();
			if(mem.planning_only||mem.kind!=ResourceKind::ScalarBuffer||mem.resource>=program.info.buffers.size()||
			   !offset.IsImmediate()||offset.GetType()!=Type::U32||uint64_t{mem.offset}+offset.U32()!=4)continue;
			const auto& b=program.info.buffers[mem.resource];
			if(b.source!=0||!b.scalar||b.written)continue;
			counter=&inst;
		}
		if(counter)if(auto it=cloned.find(counter);it!=cloned.end()){
			std::vector<Value> pending{plan.control_flow[1].condition};
			std::unordered_set<const Inst*> visited;
			while(!pending.empty()){
				const auto* inst=pending.back().Resolve().TryInstruction();pending.pop_back();
				if(!inst||!visited.insert(inst).second)continue;
				if(inst==it->second){plan.ds_counter_gate=true;break;}
				for(size_t i=0;i<inst->NumArgs();++i)pending.push_back(inst->Arg(i));
			}
		}
	}
	plan.uniform_fill = program.uniform_fill.fill.kind != UniformFillKind::None
	    ? program.uniform_fill : AnalyzeUniformFill(program);
	for (auto& value: plan.uniform_fill.values) value = Clone(value);
	plan.uniform_fill.pattern_size = Clone(plan.uniform_fill.pattern_size);
	plan.uniform_fill.element_count = Clone(plan.uniform_fill.element_count);
	plan.capture_specialization_reads |=
	    capture_indirect_reads || capture_control_reads || !plan.source_reads.empty();
	if (plan.capture_specialization_reads) {
		// Every former flat alias now targets its retained raw read. Mark those reads
		// on the normalized graph, so discarded Phi/EXEC dependencies stay discarded.
		std::unordered_set<const Inst*> planned_reads;
		for (const auto& read: plan.srt_reads) {
			auto* inst = read.value.ResolveInstruction();
			EXIT_IF(inst == nullptr || (inst->GetOpcode() != ValueOpcode::LoadAddressU32 &&
			                           inst->GetOpcode() != ValueOpcode::ReadConstBuffer));
			planned_reads.insert(inst);
		}
		for (const auto& source: plan.descriptor_sources) {
			if (!source.indirect_descriptor.has_value()) continue;
			const auto& indirect = *source.indirect_descriptor;
			if (indirect.selector) {
				MarkCleanReads(planned_reads, Source(plan, indirect.selector->source));
				if (indirect.selector->rows)
					MarkCleanReads(planned_reads, Source(plan, indirect.selector->rows->source));
			}
			MarkCleanReads(planned_reads, nullptr, indirect.selector_mask);
			MarkCleanReads(planned_reads, nullptr, indirect.selector_first);
			MarkCleanReads(planned_reads, nullptr, indirect.key_count);
			if (indirect.sources.empty()) {
				MarkCleanReads(planned_reads, Source(plan, indirect.table_source));
			} else {
				for (const auto candidate: indirect.sources) {
					MarkCleanReads(planned_reads, Source(plan, candidate));
				}
			}
		}
		// Clean writable addresses prove that shader writes cannot overlap captured reads.
		for (const auto& buffer: plan.info.buffers) {
			if (buffer.written) MarkCleanReads(planned_reads, Source(plan, buffer.source));
		}
		for (const auto& image: plan.info.images) {
			if (image.written) MarkCleanReads(planned_reads, Source(plan, image.source));
		}
	}
	if (capture_indirect_reads || !plan.source_reads.empty())
		plan.resource_tracking_complete &= !program.has_address_writes;
	plan.srt_clean_slots.reserve(plan.srt_reads.size());
	for (const auto& read: plan.srt_reads) {
		const auto* inst = read.value.ResolveInstruction();
		plan.srt_clean_slots.push_back(inst != nullptr && inst->Flags<SrtReadFlags>().clean != 0u);
	}
	if (!plan.control_flow.empty()) {
		plan.sources_outside_blocks.assign(plan.descriptor_sources.size(), 1u);
		for (const auto& block: plan.control_flow)
			for (const auto source: block.sources) plan.sources_outside_blocks.at(source) = 0u;
	}
	CompileSrtWalker(plan);
	if (plan.srt_plan_complete && plan.resource_tracking_complete && !plan.srt_reads.empty()) {
		for (const auto& source : plan.descriptor_sources) {
			if (source.indirect_descriptor || (source.dword_count != 4u && source.dword_count != 8u)) continue;
			const auto first = LiveDescriptorRead(plan, source.dwords[0]);
			if (first.inst && std::ranges::all_of(std::span(source.dwords).subspan(1, source.dword_count - 1),
			        [&](Value word) { return LiveDescriptorRead(plan, word).inst != nullptr; })) {
				plan.srt_live_descriptor_starts.push_back(first);
			}
		}
	}
	if (DemonsSrtHot::Enabled() && plan.stage == ShaderType::Compute &&
	    plan.srt_plan_complete && plan.resource_tracking_complete && !program.has_address_writes &&
	    !plan.info.uses_dma && !plan.info.bda_writes && plan.info.images.empty() &&
	    plan.info.samplers.empty() && plan.source_reads.empty() &&
	    std::ranges::none_of(plan.descriptor_sources, [](const auto& s) { return s.indirect_descriptor.has_value(); }) &&
	    std::ranges::count_if(plan.info.buffers, &BufferResource::written) == 1) {
		const auto output = std::ranges::find_if(plan.info.buffers, &BufferResource::written);
		const auto writes_only_output = [&](const auto* block) {
			return std::ranges::all_of(*block, [&](const auto& inst) {
				const auto op = inst.GetOpcode();
				if (!HasSideEffects(op)) return true;
				// These IR anchors have no guest-visible effects.
				if (op == ValueOpcode::Reference || op == ValueOpcode::ReferenceU32) return true;
				const auto access = BufferAccessOf(op);
				if (access != BufferAccess::Write && access != BufferAccess::Atomic) return false;
				const auto flags = inst.template Flags<MemoryFlags>();
				return flags.index < program.memory_info.size() &&
				    program.memory_info[flags.index].kind == ResourceKind::Buffer &&
				    program.memory_info[flags.index].resource == output - plan.info.buffers.begin();
			});
		};
		if (output->source < plan.descriptor_sources.size() &&
		    std::ranges::all_of(program.blocks, writes_only_output)) {
			const auto& desc = plan.descriptor_sources[output->source];
			const auto first = DecodeDirectSrtRead(plan, desc.dwords[0].Resolve().TryInstruction());
			if (desc.dword_count == 4 && first.inst) {
				const auto direct_words = [&](uint32_t word) {
					const auto read = DecodeDirectSrtRead(plan, desc.dwords[word].Resolve().TryInstruction());
					return read.inst && read.relative == first.relative + 4 * word &&
					    EquivalentValue(plan, read.low, first.low) && EquivalentValue(plan, read.high, first.high);
				};
				if (direct_words(1) && direct_words(2) && direct_words(3)) {
					plan.sole_write_buffer = output - plan.info.buffers.begin();
					plan.sole_write_descriptor = first;
				}
			}
		}
	}
    // A direct S# can remain in its producer's native buffer when every
    // retained host use is the complete sampler root. Match the actual SSA
    // leaves and address operands, not a hash prefix or a guessed slot.
    if ((DemonsMixedPixel::Consumer(plan.shader_hash) || DemonsSrtHot::Enabled()) &&
        (plan.stage==ShaderType::Pixel || plan.stage==ShaderType::Compute) &&
        plan.resource_tracking_complete && plan.srt_plan_complete && !program.has_address_writes &&
        !plan.info.bda_writes && !plan.bindless_images && plan.source_reads.empty() &&
        plan.control_phi_predecessors.empty() &&
        std::ranges::none_of(plan.descriptor_sources, [](const auto& source){return source.indirect_descriptor.has_value();}) &&
        std::ranges::none_of(plan.value_storage, [](const auto& inst){return inst.GetOpcode()==ValueOpcode::ReadConst;}) &&
        plan.srt_direct_reads.size()==plan.srt_reads.size() && plan.srt_clean_slots.size()==plan.srt_reads.size()) {
        constexpr std::array<uint32_t,4> absent{UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX};
        plan.producer_sampler_slots.resize(plan.info.samplers.size(),absent);
        plan.producer_sampler_slot_owner.assign(plan.srt_reads.size(),UINT32_MAX);
        for(uint32_t sampler=0;sampler<plan.info.samplers.size();++sampler) {
            const auto source=plan.info.samplers[sampler].source;
            if(source>=plan.descriptor_sources.size() ||
               std::ranges::any_of(plan.info.buffers,[&](const auto& b){return b.source==source;}) ||
               std::ranges::any_of(plan.info.images,[&](const auto& b){return b.source==source;}))continue;
            const auto& desc=plan.descriptor_sources[source];
            if(desc.dword_count!=4 || desc.indirect_descriptor)continue;
            // The existing backend's finite sampler dispatch supports ordinary
            // samples. Do not reinterpret query/gather or sample-adjust semantics.
            bool used=false, supported=true;
            for(const auto* block:program.blocks)for(const auto& inst:*block) {
                if(!ImageOpcodeInfoOf(inst.GetOpcode()).needs_sampler)continue;
                const auto flags=inst.Flags<MemoryFlags>();
                if(flags.index>=program.memory_info.size()){supported=false;continue;}
                const auto& mem=program.memory_info[flags.index];
                if(mem.sampler!=sampler)continue;
                used=true;
                if(inst.GetOpcode()!=ValueOpcode::ImageSampleRaw ||
                   (mem.image_sample_flags&Decoder::ImageSampleFlagAdjust))supported=false;
            }
            if(!used || !supported)continue;
            auto slots=absent;
            bool valid=true;
            for(uint32_t w=0;w<4 && valid;++w) {
                const auto* leaf=desc.dwords[w].Resolve().TryInstruction();
                if(!leaf || leaf->HasUses() ||
                   std::ranges::any_of(plan.descriptor_sources,[&](const auto& other){
                       return &other!=&desc && std::ranges::any_of(other.dwords,[&](Value v){
                           return v.Resolve().TryInstruction()==leaf;});}) ||
                   std::ranges::any_of(plan.control_flow,[&](const auto& block){
                       return block.condition.Resolve().TryInstruction()==leaf;}) ||
                   plan.uniform_fill.pattern_size.Resolve().TryInstruction()==leaf ||
                   plan.uniform_fill.element_count.Resolve().TryInstruction()==leaf ||
                   std::ranges::any_of(plan.uniform_fill.values,[&](Value v){
                       return v.Resolve().TryInstruction()==leaf;})) {valid=false;break;}
                const auto direct=std::ranges::find_if(plan.srt_direct_reads,[&](const auto& d){return d.inst==leaf;});
                if(direct==plan.srt_direct_reads.end()){valid=false;break;}
                const auto slot=static_cast<uint32_t>(direct-plan.srt_direct_reads.begin());
                if(plan.srt_clean_slots[slot] || plan.srt_reads[slot].flat_offset!=slot ||
                   plan.producer_sampler_slot_owner[slot]!=UINT32_MAX ||
                   std::ranges::count_if(plan.srt_reads,[&](const auto& r){
                       return r.value.Resolve().TryInstruction()==leaf;})!=1) {valid=false;break;}
                if(w) {
                    const auto& first=plan.srt_direct_reads[slots[0]];
                    valid=direct->relative==first.relative+4*w &&
                        EquivalentValue(plan,direct->low,first.low) &&
                        EquivalentValue(plan,direct->high,first.high);
                }
                slots[w]=slot;
            }
            if(!valid)continue;
            plan.producer_sampler_slots[sampler]=slots;
            for(auto slot:slots)plan.producer_sampler_slot_owner[slot]=sampler;
        }
        if(std::ranges::none_of(plan.producer_sampler_slot_owner,[](auto x){return x!=UINT32_MAX;})) {
            plan.producer_sampler_slots.clear();plan.producer_sampler_slot_owner.clear();
        }
    }
	// Keep host descriptor and control consumers on the scalar path. A
	// direct dword root has no SSA user, so check those roots explicitly too.
	if ((plan.stage == ShaderType::Vertex || plan.stage == ShaderType::Pixel) &&
	    !plan.bindless_images && !plan.capture_specialization_reads && plan.control_flow.empty() &&
	    plan.uniform_fill.fill.kind == UniformFillKind::None && !plan.srt_reads.empty() &&
	    plan.srt_direct_reads.size() == plan.srt_reads.size()) {
		const auto& first = plan.srt_direct_reads.front();
		plan.srt_native_snapshot = first.inst && first.user_pair != UINT32_MAX &&
		    first.run_length == plan.srt_reads.size();
		for (size_t slot = 0; plan.srt_native_snapshot && slot < plan.srt_reads.size(); ++slot) {
			const auto* inst = plan.srt_direct_reads[slot].inst;
			plan.srt_native_snapshot = inst && !inst->HasUses() && plan.srt_reads[slot].flat_offset == slot &&
			    std::ranges::none_of(plan.descriptor_sources, [&](const DescriptorSource& source) {
				    return std::ranges::any_of(source.dwords, [&](Value word) {
					    return word.Resolve().TryInstruction() == inst;
				    });
			    });
		}
	}
	// A mixed snapshot may leave only GPU-consumed leaves unresolved. No
	// retained CPU operand, address, predicate, descriptor or indirect mapping
	// can observe a staging placeholder.
	if (DemonsSrtHot::Enabled() &&
	    (plan.stage == ShaderType::Vertex || plan.stage == ShaderType::Pixel || plan.stage == ShaderType::Compute) &&
	    plan.resource_tracking_complete && plan.srt_plan_complete && !plan.bindless_images &&
	    !program.has_address_writes && !plan.info.bda_writes && plan.source_reads.empty() &&
	    plan.control_phi_predecessors.empty() && plan.uniform_fill.fill.kind == UniformFillKind::None &&
	    plan.uniform_fill.pattern_size.IsEmpty() && plan.uniform_fill.element_count.IsEmpty() &&
	    std::ranges::all_of(plan.uniform_fill.values, [](Value v){return v.IsEmpty();}) &&
	    !plan.srt_reads.empty() && plan.srt_reads.size() <= 256 &&
	    plan.srt_direct_reads.size() == plan.srt_reads.size() &&
	    std::ranges::none_of(plan.descriptor_sources, [](const auto& s){return s.indirect_descriptor.has_value();}) &&
	    std::ranges::none_of(plan.value_storage, [](const auto& i){return i.GetOpcode()==ValueOpcode::ReadConst;}) &&
	    std::ranges::none_of(plan.info.buffers, [](const auto& b){return b.indirect_root!=BufferResource::NoIndirectBuffer || !b.indirect_resources.empty();}) &&
	    std::ranges::none_of(plan.info.images, [](const auto& b){return b.bindless || b.indirect_root!=ImageResource::NoIndirectImage || !b.indirect_resources.empty();}) &&
	    std::ranges::none_of(plan.info.samplers, [](const auto& b){return b.indirect_root!=SamplerResource::NoIndirectSampler || !b.indirect_resources.empty();})) {
		plan.srt_native_leaf_slots.resize(plan.srt_reads.size());
		for(size_t slot=0;slot<plan.srt_reads.size();++slot) {
			const auto* inst=plan.srt_direct_reads[slot].inst;
			if(!inst || inst->HasUses() || plan.srt_reads[slot].flat_offset!=slot ||
			   std::ranges::count_if(plan.srt_reads,[&](const auto& r){return r.value.Resolve().TryInstruction()==inst;})!=1 ||
			   std::ranges::any_of(plan.descriptor_sources,[&](const auto& s){
			       return std::ranges::any_of(s.dwords,[&](Value v){return v.Resolve().TryInstruction()==inst;});}) ||
			   std::ranges::any_of(plan.control_flow,[&](const auto& b){return b.condition.Resolve().TryInstruction()==inst;})) continue;
			plan.srt_native_leaf_slots[slot]=1;
		}
		for(size_t slot=0;slot<plan.srt_reads.size();++slot)
			if(plan.srt_reads[slot].flat_offset!=slot) {plan.srt_native_leaf_slots.clear();break;}
		if(std::ranges::none_of(plan.srt_native_leaf_slots,[](uint8_t v){return v!=0;}))
			plan.srt_native_leaf_slots.clear();
	}
	// Every memo slot now, so walks only read the indices (they may run concurrently).
	plan.resource_user_data_mask = 0;
	for (const auto& inst: plan.value_storage) {
		(void)inst.EvaluationIndex(plan.evaluation_value_count);
		if (inst.GetOpcode() != ValueOpcode::GetUserData) continue;
		if (inst.NumArgs() != 1 || inst.Arg(0).GetType() != Type::ScalarReg) {
			plan.resource_user_data_mask = UINT64_MAX;
			continue;
		}
		const auto reg = RegIndex(inst.Arg(0).ScalarRegister());
		const auto index = reg - plan.user_data_base;
		if (reg >= plan.user_data_base && index < 64u)
			plan.resource_user_data_mask |= uint64_t{1} << index;
	}
	// Match the renderer's exact-SRT policy at preparation time too: other
	// runtimes keep empty vectors rather than retaining programs they never use.
	static const bool exact_srt = [] {
		const char* value = std::getenv("KYTY_DS_SRT_EXACT");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	if (exact_srt && DemonsCausalMatrix::Mode() == DemonsCausalMatrix::Control)
		CompileSrtArithmeticProgram(plan);
	return plan;
}

bool MaterializeResources(const ResourcePlan& program, const SrtRuntime& runtime,
                          ResourceSnapshot& snapshot, ResourceSpecialization& specialization) {
	return MaterializeResources(program, program.scratch, runtime, snapshot, specialization);
}

bool MaterializeGatedWriteDescriptor(const ResourcePlan& program, ResourcePlan::Scratch& scratch,
    const SrtRuntime& runtime, bool (*candidate)(uint64_t, std::array<uint32_t, 4>&),
    ResourceSnapshot& snapshot, ResourceSpecialization& specialization) {
	if (!program.sole_write_descriptor.inst || !runtime.read_clean_memory ||
	    !runtime.mapped || !candidate) return false;
	struct Trial {
		const SrtRuntime& original;
		ResourceSnapshot::WriteDescriptorGate gate;
		bool failed = false;
		static bool Read(void* data, uint64_t address, std::span<uint32_t> values) {
			auto& trial = *static_cast<Trial*>(data);
			if (trial.gate.address && address >= trial.gate.address) {
				const auto offset = address - trial.gate.address;
				if ((offset & 3u) == 0 && offset < sizeof(trial.gate.expected) &&
				    values.size_bytes() <= sizeof(trial.gate.expected) - offset) {
					std::ranges::copy(std::span(trial.gate.expected).subspan(offset / 4, values.size()), values.begin());
					return true;
				}
			}
			const bool ok = trial.original.read_clean_memory(trial.original.userdata, address, values);
			trial.failed |= !ok;
			return ok;
		}
	} trial{runtime, {}};
	auto pure = runtime;
	pure.userdata = &trial;
	pure.read_memory = pure.read_specialization_memory = pure.read_clean_memory = pure.read_branch_memory = Trial::Read;
	pure.read_clean_run = pure.read_scalar_run = pure.read_completed_ordinary = nullptr;
	pure.compare_clean_batch = nullptr;
	pure.capture_native_srt = nullptr;
	pure.can_native_word = nullptr;
	pure.capture_mixed_srt = nullptr;
	pure.get_producer_sampler_mirror = nullptr;
	pure.native_words = nullptr;
	pure.elide_invariant_guards = false;
	uint64_t address = 0;
	{
		SrtWalker walker(program, scratch, pure);
		if (!walker.ResolveDirectAddress(program.sole_write_descriptor, address) || trial.failed ||
		    !pure.mapped(address, sizeof(trial.gate.expected)) || !candidate(address, trial.gate.expected)) return false;
	}
	trial.gate.address = address;
	struct ScopedTrial {
		const bool previous = std::exchange(t_write_descriptor_trial, true);
		~ScopedTrial() { t_write_descriptor_trial = previous; }
	} scoped_trial;
	if (!MaterializeResources(program, scratch, pure, snapshot, specialization) || trial.failed ||
	    program.sole_write_buffer >= snapshot.buffers.size()) return false;
	const auto& desc = snapshot.buffers[program.sole_write_buffer];
	if (desc.dword_count != trial.gate.expected.size() ||
	    !std::ranges::equal(trial.gate.expected, std::span(desc.dwords).first(desc.dword_count))) return false;
	snapshot.write_descriptor_gate = trial.gate;
	return true;
}

static bool LiveBufferWritesDisjoint(const ResourcePlan& program, const ResourceSnapshot& snapshot,
                                     const ResourceSpecialization& specialization,
                                     const ProducerSamplerDomain::LiveTable& table) {
    const auto bytes = uint64_t{table.words} * sizeof(uint32_t);
    uint64_t begin = 0;
    if (!Kernel::AddressFold::FoldSpan(table.address, bytes, &begin)) return false;
    for (size_t i = 0; i < snapshot.buffers.size(); ++i) {
        const auto root = i < program.info.buffers.size() ? i : specialization.buffers[i].indirect_root;
        if (root >= program.info.buffers.size() || !program.info.buffers[root].written) continue;
        const auto& resource = program.info.buffers[root];
        ShaderBufferResource descriptor;
        if (!DecodeBufferDescriptor(snapshot.buffers[i], descriptor)) return false;
        auto size = descriptor.GetSize();
        if (!size) continue;
        // FindBuffers expands a zero-stride vector view with OOB_SELECT=2 to
        // cover the payload, even when NumRecords names a shorter interval.
        if (!resource.scalar && descriptor.Stride() == 0 && descriptor.OutOfBounds() == 2)
            size = std::max(size, uint64_t{resource.max_byte_extent});
        uint64_t address = 0;
        if (!Kernel::AddressFold::FoldSpan(descriptor.Base48(), size, &address) ||
            (address >= begin ? address - begin < bytes : begin - address < size)) return false;
    }
    return true;
}

// Called after BuildResourceSpecialization has established the image type.
static bool LiveImageWritesDisjoint(const ResourcePlan& program, const SrtRuntime& runtime,
                                    const ResourceSnapshot& snapshot, const ResourceSpecialization& specialization,
                                    const ProducerSamplerDomain::LiveTable& table) {
    for (size_t i = 0; i < snapshot.images.size(); ++i) {
        const auto root = i < program.info.images.size() ? i : specialization.images[i].indirect_root;
        if (root >= program.info.images.size()) return false;
        auto resource = program.info.images[root];
        if (!resource.written && !resource.atomic) continue;
        if (!runtime.live_image_write_disjoint || resource.bindless) return false;
        const auto& spec = specialization.images[i];
        resource.numeric_class = spec.numeric_class;
        resource.dimension = spec.dimension;
        resource.mip_count = spec.mip_count;
        resource.conversion_format = spec.conversion_format;
        resource.shader_swizzle = spec.shader_swizzle;
        resource.cube = spec.cube;
        if (!runtime.live_image_write_disjoint(resource, snapshot.images[i], table)) return false;
    }
    return true;
}

bool MaterializeLiveProducerTable(const ResourcePlan& program, const SrtRuntime& original,
                                  ResourceSnapshot& snapshot, ResourceSpecialization& specialization) {
    if (!original.get_live_producer_table ||
        !original.read_clean_memory || !program.srt_plan_complete ||
        program.srt_reads.empty() || !program.source_reads.empty() ||
        !program.resource_tracking_complete || program.info.bda_writes ||
        (!original.live_image_write_disjoint &&
         std::ranges::any_of(program.info.images, [](const auto& i) { return i.written || i.atomic; })))
        return false;
    const bool descriptor_probe = original.live_leaves_single_pass && program.control_flow.empty();
    if (descriptor_probe && program.srt_live_descriptor_starts.empty()) return false;
    struct Trial {
        const SrtRuntime& original;
        SrtRuntime runtime;
        LiveSrtWalk live;
        bool refused = false;

        static bool Read(void* opaque, uint64_t address, std::span<uint32_t> words) {
            auto& trial = *static_cast<Trial*>(opaque);
            if (SelectLiveProducerTable(trial.runtime, address, words.size_bytes())) {
                trial.refused = true;
                return false;
            }
            const bool ok = trial.original.read_clean_memory(trial.original.userdata, address, words);
            trial.refused |= !ok;
            return ok;
        }
        static bool ReadBranch(void* opaque, uint64_t address, std::span<uint32_t> words) {
            auto& trial = *static_cast<Trial*>(opaque);
            // The shader branches on the live table. Both successors must
            // contribute their resource requirements to this preparation.
            if (SelectLiveProducerTable(trial.runtime, address, words.size_bytes())) return false;
            return trial.original.read_clean_memory(trial.original.userdata, address, words);
        }
    } trial {original, original, {}};
    if (original.get_live_producer_ranges) {
        trial.live.probe.ranges = original.get_live_producer_ranges();
        trial.live.probe.indexed = true;
        if (std::ranges::none_of(trial.live.probe.ranges, [](const auto& r) { return r.writer != 0; }))
            return false;
    }
    struct ScopedTrial {
        const bool previous = std::exchange(t_write_descriptor_trial, true);
        ~ScopedTrial() { t_write_descriptor_trial = previous; }
    } scoped_trial;
    auto& runtime = trial.runtime;
    runtime.userdata = &trial;
    runtime.live_srt = &trial.live;
    runtime.read_memory = runtime.read_specialization_memory = runtime.read_clean_memory = Trial::Read;
    runtime.read_branch_memory = Trial::ReadBranch;
    runtime.read_clean_run = runtime.read_scalar_run = runtime.read_completed_ordinary = nullptr;
    runtime.compare_clean_batch = nullptr;
    runtime.capture_native_srt = nullptr;
    runtime.capture_mixed_srt = nullptr;
    runtime.elide_invariant_guards = false;
    runtime.skip_uniform_fill = true;
    {
        SrtWalker probe(program, program.scratch, CleanRuntime(runtime));
        const auto inspect = [&](const ResourcePlan::DirectAddressRead& direct) {
            uint64_t address = 0;
            return probe.ResolveDirectAddress(direct, address) &&
                SelectLiveProducerTable(runtime, address, sizeof(uint32_t));
        };
        if (descriptor_probe) {
            (void)std::ranges::any_of(program.srt_live_descriptor_starts, inspect);
        } else {
            for (size_t slot = 0; slot < program.srt_reads.size(); ++slot) {
                if (original.live_leaves_single_pass && slot < program.srt_native_leaf_slots.size() &&
                    program.srt_native_leaf_slots[slot]) continue;
                const auto direct = slot < program.srt_direct_reads.size() && program.srt_direct_reads[slot].inst
                    ? program.srt_direct_reads[slot]
                    : DecodeDirectSrtRead(program, program.srt_reads[slot].value.Resolve().TryInstruction());
                if (inspect(direct)) break;
            }
        }
        if (!trial.live.table.writer) return false;
        trial.refused = false;
    }
    if (!MaterializeResources(program, program.scratch, runtime, snapshot, specialization) ||
        trial.refused || trial.live.incompatible || specialization.live_srt_buffer == UINT32_MAX) {
        return false;
    }
    // A draw/dispatch that also writes the table cannot use a version frozen
    // during host preparation.
    const auto& table = trial.live.table;
    const auto table_size = uint64_t{table.words} * sizeof(uint32_t);
    if (!LiveBufferWritesDisjoint(program, snapshot, specialization, table) ||
        !LiveImageWritesDisjoint(program, original, snapshot, specialization, table)) return false;
    ProducerSamplerDomain::LiveTable verified;
    return original.get_live_producer_table(table.address, table_size, verified) && verified == table;
}

bool MaterializeResources(const ResourcePlan& program, ResourcePlan::Scratch& scratch,
                          const SrtRuntime& incoming_runtime, ResourceSnapshot& snapshot,
                          ResourceSpecialization& specialization) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Materialize);
	snapshot.write_descriptor_gate = {};
	const bool diagnostic = DemonsCausalMatrix::Mode()==DemonsCausalMatrix::Trace;
	SrtReadLog diagnostic_log;
	std::optional<ScopedSrtReadLog> diagnostic_scope;
	if (diagnostic) {
		diagnostic_log.max_value_bytes = 256u * 1024u;
		diagnostic_scope.emplace(diagnostic_log, incoming_runtime, true);
	}
	auto runtime = diagnostic ? diagnostic_scope->Runtime() : incoming_runtime;
    specialization.live_srt_buffer = UINT32_MAX;
    specialization.live_srt_words.clear();
    LiveSrtWalk authoritative_leaves;
    const auto scalar_owner = runtime.get_live_scalar_table
        ? runtime.get_live_scalar_table : runtime.get_live_producer_table;
    const auto scalar_ranges = runtime.get_live_scalar_ranges
        ? runtime.get_live_scalar_ranges : runtime.get_live_producer_ranges;
    if (!diagnostic && !runtime.live_srt && runtime.live_leaves_single_pass &&
        scalar_owner && scalar_ranges && !program.info.bda_writes &&
        runtime.read_memory && program.srt_plan_complete && program.resource_tracking_complete &&
        program.source_reads.empty() && !program.srt_native_leaf_slots.empty() &&
        (runtime.live_image_write_disjoint ||
         std::ranges::none_of(program.info.images, [](const auto& i) { return i.written || i.atomic; }))) {
        authoritative_leaves.authoritative_leaves = true;
        authoritative_leaves.probe.ranges = scalar_ranges();
        authoritative_leaves.probe.indexed = true;
        if (std::ranges::any_of(authoritative_leaves.probe.ranges, [](const auto& r) { return r.writer != 0; }))
            runtime.live_srt = &authoritative_leaves;
    }
    std::vector<ProducerSamplerUse> producer_uses;
    if(!diagnostic && (!runtime.live_srt || runtime.live_srt->authoritative_leaves) && runtime.get_producer_sampler_mirror && runtime.producer_sampler_limit && !program.producer_sampler_slots.empty()) {
        producer_uses.resize(program.info.samplers.size());
        runtime.producer_sampler_uses=&producer_uses;
        // No CPU replay may consume placeholders. The four live words are
        // read from the native storage binding by the generated shader.
        runtime.capture_native_srt=nullptr;
    }
    std::vector<NativeSrtWord> deferred_leaves;
    if(!diagnostic && runtime.capture_mixed_srt && runtime.can_native_word &&
        runtime.read_memory && !runtime.native_words && !program.srt_native_leaf_slots.empty()) {
        runtime.native_words=&deferred_leaves;
    }
	snapshot.diagnostic_scalar_reads.clear();
	snapshot.diagnostic_scalar_complete = false;
	snapshot.diagnostic_user_data_base = program.user_data_base;
	struct SaveConsumedReads {
		ResourceSnapshot& snapshot;
		const SrtReadLog& log;
		bool enabled;
		~SaveConsumedReads() {
			if (!enabled) return;
			snapshot.diagnostic_scalar_complete = log.complete;
			for (const auto& entry: log.entries) {
				if (entry.kind==SrtReadLog::Kind::Mapped) continue;
				if (!entry.ok) {snapshot.diagnostic_scalar_complete=false;continue;}
				if ((entry.bytes & 3u) || entry.value_offset>log.values.size() ||
				    entry.bytes>log.values.size()-entry.value_offset) {
					snapshot.diagnostic_scalar_complete=false; continue;
				}
				ResourceSnapshot::ScalarRead read;
				read.address=entry.address;read.kind=static_cast<uint8_t>(entry.kind);
				read.words.resize(entry.bytes/4u);
				std::memcpy(read.words.data(),log.values.data()+entry.value_offset,entry.bytes);
				snapshot.diagnostic_scalar_reads.push_back(std::move(read));
			}
		}
	} save_consumed_reads{snapshot,diagnostic_log,diagnostic};
	const WalkCost::Scope walk_cost; // KYTY_GPU_FAN=auto
	if (scratch.selector_keys.size() != program.selector_keys.size()) scratch.selector_keys = program.selector_keys;
	for (auto& keys: scratch.selector_keys) keys.resolved = false;
	if (!program.resource_tracking_complete ||
	    ((program.requires_specialization_memory || !program.source_reads.empty()) &&
	     runtime.read_specialization_memory == nullptr)) {
		return false;
	}
	const bool read_dispatch_counts = runtime.indirect_args_address != 0u &&
	    program.resource_uses_dispatch_counts;
	const bool capture_reads = program.capture_specialization_reads || !program.source_reads.empty() ||
	    (read_dispatch_counts && std::ranges::any_of(program.descriptor_sources,
	                                               &DescriptorSource::UsesDispatchCount));
	auto& reads = snapshot.specialization_reads;
	reads = program.source_reads;
	SrtReadCapture capture {runtime, reads};
	auto observed = capture_reads ? capture.ObservedRuntime() : runtime;
	SrtWalker clean(program, scratch, CleanRuntime(observed));
	SrtWalker walker(program, scratch, observed,
	                 capture_reads || program.requires_specialization_memory ? &clean : nullptr);
	const ScopedSpecializationSite site("materialize");
	snapshot.native_srt = diagnostic ? nullptr : walker.CaptureNativeSrt();
	if (snapshot.native_srt) {
		snapshot.flattened_srt.clear();
		scratch.active_sources.clear();
	} else if (!walker.RefreshFlatBuffer(snapshot.flattened_srt)) {
		return SpecializationFail(fmt::format("SRT refresh complete={} reads={} user_data={}",
		    program.srt_plan_complete, program.srt_reads.size(), runtime.user_data.size()));
	}
	const auto active = std::span<const uint8_t>(scratch.active_sources);
	std::array<uint32_t, 3> workgroup_counts {};
	if (read_dispatch_counts) {
		for (uint32_t source = 0; source < program.descriptor_sources.size(); ++source) {
			if ((!active.empty() && !active[source]) ||
			    !program.descriptor_sources[source].UsesDispatchCount()) continue;
			const ScopedSpecializationSite site("dispatch-args");
			if ((runtime.indirect_args_address & 3u) != 0u ||
			    !ReadTable(runtime.indirect_args_address, sizeof(workgroup_counts), 0u,
			               observed, workgroup_counts)) return false;
			observed.workgroup_counts = workgroup_counts;
			break;
		}
	}
	snapshot.uniform_fill = {};
	const auto& fill = program.uniform_fill;
	// Only DispatchDirect consumes this optional host clear. An indirect
	// dispatch always runs the shader; don't resolve its unused fill inputs.
	if (!runtime.skip_uniform_fill || diagnostic) {
		const ScopedSpecializationSite fill_site("fill");
		auto words = fill.fill.words;
		std::array<uint32_t, 4> stored {};
		bool uniform_fill = words != 0;
		if (uniform_fill && !fill.pattern_size.IsEmpty())
			uniform_fill = clean.Evaluate(fill.pattern_size, words) && words >= 1 && words <= 4;
		uint32_t elements = 0;
		if (uniform_fill && !fill.element_count.IsEmpty())
			uniform_fill = clean.Evaluate(fill.element_count, elements) && elements != 0;
		for (uint32_t i = 0; i < words && uniform_fill; ++i)
			uniform_fill = clean.Evaluate(fill.values[i], stored[i]) && stored[i] == stored[0];
		if (uniform_fill) {
			snapshot.uniform_fill = fill.fill;
			snapshot.uniform_fill.value = stored[0];
			snapshot.uniform_fill.bounded_elements = elements;
		}
	} else if (fill.fill.words != 0) {
		::Libs::Graphics::UfcPerf::NoteFastPath(::Libs::Graphics::UfcPerf::FastPath::IndirectFillElided);
	}
	const auto evaluate = [&](uint32_t source, DescriptorValue& value, bool written = false) {
		if (source >= program.descriptor_sources.size()) {
			return false;
		}
		if (active.empty() || active[source]) {
			const ScopedSpecializationSite site(written ? "desc-written" : "desc");
			return (capture_reads && written ? clean : walker).EvaluateDescriptor(source, value) ||
			    SpecializationFail(fmt::format("descriptor evaluation source={}", source));
		}
		value = {};
		value.dword_count = program.descriptor_sources[source].dword_count;
		return true;
	};
	const auto resource_failed = [&](std::string_view kind, uint32_t resource, uint32_t source,
	                                 size_t candidates, uint32_t capacity) {
		return SpecializationFail(fmt::format("indirect {} resource={} source={} candidates={} capacity={}",
		    kind, resource, source, candidates, capacity));
	};
    const auto live_descriptor_address = [&](const DescriptorSource& source, uint64_t& address) {
        if (!runtime.live_srt || runtime.live_srt->authoritative_leaves || !runtime.live_srt->table.writer ||
            source.indirect_descriptor || !source.dword_count) return false;
        const auto& table = runtime.live_srt->table;
        for (size_t word = 0; word < source.dword_count; ++word) {
            const auto direct = LiveDescriptorRead(program, source.dwords[word]);
            uint64_t current = 0;
            if (!clean.ResolveDirectAddress(direct, current) || (current % sizeof(uint32_t)) ||
                !table.Contains(current, sizeof(uint32_t)) ||
                (word && current != address + 4 * word)) return false;
            if (!word) address = current;
        }
        return true;
    };
	snapshot.ds_transition_descriptor={};
	const bool trace_transition=program.shader_hash==0xbcbcc6ba1e68c974ull && program.info.buffers.size()==9;
	snapshot.buffers.resize(program.info.buffers.size());
	specialization.buffers.assign(program.info.buffers.size(), {});
	for (uint32_t i = 0; i < snapshot.buffers.size(); ++i) {
		const auto base_index =
		    i < program.info.buffers.size() ? i : specialization.buffers[i].indirect_root;
		if (base_index >= program.info.buffers.size()) return false;
		const auto& base = program.info.buffers[base_index];
		if (i < program.info.buffers.size()) {
			const auto* source = Source(program, base.source);
			if (source == nullptr) return false;
			if (source->indirect_descriptor.has_value()) {
				snapshot.buffers[i] = {.dword_count = 4u};
				if (active.empty() || active[base.source]) {
					if (!MaterializeIndirectDescriptor(
					        program, base.source, i, 4u, 4u, observed, clean, snapshot,
					        snapshot.buffers, specialization.buffers, UINT32_MAX,
					        [&](DescriptorValue& value) {
						        return NormalizeIndirectBuffer(
						            value, source->indirect_descriptor->indexed, base);
					        }))
						return resource_failed("buffer", i, base.source, snapshot.buffers.size(), UINT32_MAX);
				}
            } else {
                uint64_t address = 0;
                if ((active.empty() || active[base.source]) && source->dword_count == 4u &&
                    live_descriptor_address(*source, address)) {
                    // V# is a complete four-DWORD record. Enumerate the joint
                    // domain, then select the exact value from native memory.
                    ProducerSamplerDomain::Samplers candidates;
                    if (!runtime.get_producer_sampler_mirror ||
                        !runtime.get_producer_sampler_mirror(address, candidates) ||
                        candidates.empty() ||
                        snapshot.buffers.size() + candidates.size() > ShaderInfo::MaxBufferRoots ||
                        base.image_alias != BufferResource::NoImageAlias) return false;
                    auto& root = specialization.buffers[i];
                    if (candidates.size() > 1) {
                        root.indirect_root = i;
                        root.live_srt_word = uint32_t((address - runtime.live_srt->table.address) / 4);
                        root.indirect_mapping_offset = uint32_t(snapshot.flattened_srt.size());
                        for (const auto& raw : candidates)
                            snapshot.flattened_srt.insert(snapshot.flattened_srt.end(), raw.begin(), raw.end());
                    }
                    for (size_t j = 0; j < candidates.size(); ++j) {
                        DescriptorValue value{.dword_count = 4};
                        std::ranges::copy(candidates[j], value.dwords.begin());
                        if (j == 0) snapshot.buffers[i] = value;
                        else {
                            snapshot.buffers.push_back(value);
                            ResourceSpecialization::Buffer child;
                            child.indirect_root = i;
                            specialization.buffers.push_back(child);
                        }
                    }
                } else if (!evaluate(base.source, snapshot.buffers[i], base.written)) {
                    return false;
                }
            }
		}
		auto&                descriptor_value = snapshot.buffers[i];
		ShaderBufferResource descriptor;
		if (!DecodeBufferDescriptor(descriptor_value, descriptor)) {
			return SpecializationFail(fmt::format("buffer descriptor {} has invalid width", i));
		}
		if(trace_transition&&i==3){
			auto& trace=snapshot.ds_transition_descriptor;trace.captured=true;trace.source=base.source;
			trace.active=active.empty()||(base.source<active.size()&&active[base.source]);trace.raw=descriptor_value;trace.normalized=descriptor.Type()!=0;
		}
		if (descriptor.Type() != 0) {
			descriptor_value.dwords.fill(0);
			descriptor = {};
		}
		auto       packed_stride = descriptor.PackedStride();
		const auto stride        = packed_stride & 0x3fffu;
		const bool swizzle       = stride != 0u && ((packed_stride >> 14u) & 1u) != 0u;
		if (stride == 0u) {
			packed_stride &= ~((1u << 14u) | (3u << 16u));
		} else if (!swizzle) {
			packed_stride &= ~(3u << 16u);
		}
		auto& buffer         = specialization.buffers[i];
		buffer.packed_stride = packed_stride;
        // Each Vulkan descriptor is bounded by the device limit. Reserve enough
        // slices for any cache-buffer alignment prefix (the packed offset is a byte).
        auto bytes = descriptor.GetSize();
        // Match FindBuffers: only OOB_SELECT=2 zero-stride vector accesses
        // need a payload larger than NumRecords. A large instruction offset
        // on a strided descriptor must remain an OOB access, not enlarge its view.
        if (bytes != 0 && descriptor.Stride() == 0 && descriptor.OutOfBounds() == 2 && !base.scalar)
            bytes = std::max(bytes, uint64_t {base.max_byte_extent});
        if (descriptor.NumRecords() == UINT32_MAX)
            bytes = std::min(bytes, uint64_t {256} * 1024 * 1024);
        const uint64_t chunk = program.storage_buffer_chunk_bytes;
        if (chunk != 0 && bytes + 255u > chunk) {
            // Native buffer byte offsets are 32-bit. Reserve every addressable
            // slice, even for a huge raw record-count product. FindBuffers may
            // reduce such a view to its mapped extent; do not reject it before
            // that existing mapping check or alter the guest descriptor here.
            const auto addressable = std::min(bytes, uint64_t {1} << 32u);
            buffer.chunk_bytes = static_cast<uint32_t>(chunk);
            buffer.chunk_count = static_cast<uint32_t>((addressable + 255u + chunk - 1u) / chunk);
        }
		buffer.descriptor_format =
		    base.formatted ? descriptor.Format() : Prospero::BufferFormat::kInvalid;
		buffer.descriptor_swizzle = base.formatted ? descriptor.DstSelXYZW() : DstSel(4, 5, 6, 7);
		buffer.zero_stride_oob    = descriptor.OutOfBounds() == 0u && stride == 0u;
		buffer.null_write_target  = i == program.sole_write_buffer &&
		    std::ranges::all_of(descriptor_value.dwords, [](uint32_t word) { return word == 0; });
		buffer.scalar_empty       = base.scalar && descriptor.GetSize() == 0u;
		buffer.uniform            = i < program.info.buffers.size() &&
                                buffer.indirect_root == BufferResource::NoIndirectBuffer &&
		                            UniformConstantBuffer(program, base, descriptor);
	}
	snapshot.bindless_heaps.clear();
	snapshot.images.resize(program.info.images.size());
	specialization.images.assign(program.info.images.size(), {});
    const auto bind_live_table = [&](const LiveSrtWalk& live) {
        const auto& table = live.table;
        if (snapshot.buffers.size() >= ShaderInfo::MaxBufferRoots) return false;
        specialization.live_srt_buffer = static_cast<uint32_t>(snapshot.buffers.size());
        specialization.live_srt_words = live.slots;
        DescriptorValue buffer{.dword_count = 4};
        buffer.dwords[0] = uint32_t(table.address);
        buffer.dwords[1] = uint32_t(table.address >> 32) | (4u << 16);
        buffer.dwords[2] = table.words;
        buffer.dwords[3] = 0x00014004u;
        snapshot.buffers.push_back(buffer);
        ResourceSpecialization::Buffer native;
        native.packed_stride = 4;
        native.producer_sampler_words = true;
        specialization.buffers.push_back(native);
        snapshot.specialization_reads.emplace_back(table.address, table.words * 4ull);
        return true;
    };
    if (runtime.live_srt && !runtime.live_srt->authoritative_leaves && runtime.live_srt->table.writer &&
        !bind_live_table(*runtime.live_srt)) return false;

	for (uint32_t i = 0; i < program.info.images.size(); ++i) {
		const auto& image = program.info.images[i];
		specialization.images[i] = {
		    .numeric_class = image.numeric_class,
		    .dimension = image.dimension,
		    .mip_count = image.mip_count,
		    .conversion_format = image.conversion_format,
		    .shader_swizzle = image.shader_swizzle,
		    .indirect_root = image.indirect_root,
		    .indirect_mapping_offset = image.indirect_mapping_offset,
		    .indirect_search_iterations = image.indirect_search_iterations,
		    .cube = image.cube,
		    .bindless = image.bindless,
		};
		const auto* source = Source(program, image.source);
		if (source == nullptr) {
			return false;
		}
		if (source->indirect_descriptor.has_value()) {
			snapshot.images[i] = {.dword_count = 8u};
			if (!active.empty() && !active[image.source]) {
				continue;
			}
			const auto& indirect = *source->indirect_descriptor;
            if (indirect.bindless) {
                if (!MaterializeBindlessImage(indirect, i, clean, snapshot, specialization))
                    return resource_failed("bindless image", i, image.source, snapshot.images.size(), UINT32_MAX);
                continue;
            }
			const bool bounded_table = IsBoundedDescriptorTable(program, indirect);
			if (!MaterializeIndirectDescriptor(
			        program, image.source, i, 8u, image.r128 ? 4u : 8u, observed, clean, snapshot, snapshot.images,
			        specialization.images, UINT32_MAX, [&](DescriptorValue& value) {
				        // A broad heap also contains resources for other typed image operations.
				        if (NullImageDescriptor(value) || !ValidImageDescriptor(value, image.r128) ||
				            (bounded_table && DescriptorDimension(value, image.dimension) != image.dimension))
					        value.dwords.fill(0u);
				        return true;
			        })) {
				return resource_failed("image", i, image.source, snapshot.images.size(), UINT32_MAX);
			}
		} else {
            uint64_t address = 0;
            if ((active.empty() || active[image.source]) && source->dword_count == 8u &&
                live_descriptor_address(*source, address)) {
                    const auto& table = runtime.live_srt->table;
                    if (image.resource_class != ImageResourceClass::Sampled || image.r128 ||
                        image.written || image.atomic || image.texel_access) return false;
                    ProducerSamplerDomain::RecordDomain<8> candidates;
                    if (!runtime.get_live_producer_images || !runtime.live_image_limit ||
                        !runtime.get_live_producer_images(address, table, candidates) ||
                        candidates.empty() ||
                        snapshot.images.size() - 1 + candidates.size() > runtime.live_image_limit)
                        return false;
                    auto& root = specialization.images[i];
                    if (candidates.size() > 1) {
                        root.indirect_root = i;
                        root.live_srt_word = static_cast<uint32_t>((address - table.address) / 4);
                        root.indirect_mapping_offset = static_cast<uint32_t>(snapshot.flattened_srt.size());
                        for (const auto& raw : candidates)
                            snapshot.flattened_srt.insert(snapshot.flattened_srt.end(), raw.begin(), raw.end());
                    }
                    const auto candidate_type = root;
                    for (size_t j = 0; j < candidates.size(); ++j) {
                        DescriptorValue value{.dword_count = 8};
                        value.dwords = candidates[j];
                        if (!ValidImageDescriptor(value)) value.dwords.fill(0);
                        if (j == 0) snapshot.images[i] = value;
                        else {
                            snapshot.images.push_back(value);
                            auto child = candidate_type;
                            child.live_srt_word = UINT32_MAX;
                            specialization.images.push_back(child);
                        }
                    }
                    continue;
            }
			if (!evaluate(image.source, snapshot.images[i], image.written)) {
				return false;
			}
			if (!ValidImageDescriptor(snapshot.images[i], image.r128)) {
				// A null image keeps the draw alive, but the walk read something that is not a
				// descriptor, so say so once per slot instead of hiding it. All-zero dwords are
				// an unbound slot rather than a wrong read and stay quiet.
				ReportRejectedImageDescriptor(program, i, snapshot.images[i]);
				snapshot.images[i].dwords.fill(0);
			}
		}
	}
	// Budget the actual typed sampler variants of these direct sampled image roots.
    // A native candidate table is never truncated, and capacity is decided
    // before allocating any VkSampler. Unsupported packed-image paths use the
    // original descriptor read exactly once, not a second materialization.
    const bool dynamic_samplers = std::ranges::any_of(producer_uses, [](const auto& use) {
        return use.descriptors.size() > 1;
    });
    uint32_t producer_buffer_count = 0;
    std::vector<uint8_t> producer_uses_requiring_read;
    if (dynamic_samplers) {
        std::vector<uint8_t> sampler_classes(program.info.samplers.size(), 0);
        std::vector<uint8_t> packed_sampler(program.info.samplers.size(), 0);
        for(const auto& pair:program.info.sampled_pairs) {
            if(pair.sampler>=sampler_classes.size() || pair.image>=snapshot.images.size())return false;
            const auto& image=snapshot.images[pair.image];
            const auto format=static_cast<Prospero::BufferFormat>((image.dwords[1]>>20u)&0x1ffu);
            const auto numeric=NullImageDescriptor(image)?Prospero::TextureNumericClass::Float:
                Prospero::SampledTextureNumericClass(Prospero::RemapTextureFormat(format));
            const bool integer=numeric==Prospero::TextureNumericClass::Uint ||
                               numeric==Prospero::TextureNumericClass::Sint;
            sampler_classes[pair.sampler]|=integer?2u:1u;
            packed_sampler[pair.sampler]|=format==Prospero::BufferFormat::k11_11_10UNorm ||
                                          format==Prospero::BufferFormat::k2_10_10_10UNorm;
        }
        const auto classes_for = [&](uint32_t i) {
            return std::max(1, std::popcount(static_cast<unsigned>(sampler_classes[i])));
        };
        uint32_t sampler_budget = 0;
        for (uint32_t i = 0; i < sampler_classes.size(); ++i) sampler_budget += classes_for(i);
        producer_uses_requiring_read.resize(producer_uses.size());
        for (uint32_t i = 0; i < producer_uses.size(); ++i) {
            auto& use = producer_uses[i];
            if (use.descriptors.size() < 2) continue;
            const auto extra = (use.descriptors.size() - 1u) * classes_for(i);
            const bool native_capacity = sampler_budget <= runtime.producer_sampler_limit &&
                extra <= runtime.producer_sampler_limit - sampler_budget;
            if (!native_capacity || packed_sampler[i]) {
                producer_uses_requiring_read[i] = 1;
                use.descriptors.clear();
                continue;
            }
            sampler_budget += static_cast<uint32_t>(extra);
            ++producer_buffer_count;
        }
    }
	 snapshot.samplers.resize(program.info.samplers.size());
	 specialization.samplers.assign(program.info.samplers.size(), {});
    snapshot.buffers.reserve(snapshot.buffers.size()+producer_buffer_count);
    specialization.buffers.reserve(specialization.buffers.size()+producer_buffer_count);
	for (uint32_t i = 0; i < snapshot.samplers.size(); ++i) {
		const auto base_index =
		    i < program.info.samplers.size() ? i : specialization.samplers[i].indirect_root;
		if (base_index >= program.info.samplers.size()) return false;
		if (i < program.info.samplers.size()) {
			auto source = program.info.samplers[i].source;
			const auto* descriptor = Source(program, source);
			if (descriptor == nullptr) return false;
            uint64_t address = 0;
            if ((active.empty() || active[source]) && descriptor->dword_count == 4 &&
                live_descriptor_address(*descriptor, address)) {
                ProducerSamplerDomain::Samplers candidates;
                if (!runtime.get_producer_sampler_mirror || !runtime.producer_sampler_limit ||
                    program.info.samplers[i].gather_lod ||
                    !runtime.get_producer_sampler_mirror(address, candidates) ||
                    candidates.empty() ||
                    snapshot.samplers.size() - 1 + candidates.size() > runtime.producer_sampler_limit)
                    return false;
                auto& root = specialization.samplers[i];
                if (candidates.size() > 1) {
                    root.producer_buffer = specialization.live_srt_buffer;
                    root.producer_word = static_cast<uint32_t>((address - runtime.live_srt->table.address) / 4);
                    root.indirect_root = i;
                    root.indirect_mapping_offset = static_cast<uint32_t>(snapshot.flattened_srt.size());
                    for (const auto& raw : candidates)
                        snapshot.flattened_srt.insert(snapshot.flattened_srt.end(), raw.begin(), raw.end());
                }
                for (uint32_t j = 0; j < candidates.size(); ++j) {
                    DescriptorValue value{.dword_count = 4};
                    std::ranges::copy(candidates[j], value.dwords.begin());
                    if (!j) snapshot.samplers[i] = value;
                    else {
                        snapshot.samplers.push_back(value);
                        ResourceSpecialization::Sampler child;
                        child.indirect_root = i;
                        specialization.samplers.push_back(child);
                    }
                }
                continue;
            }
            if(i<producer_uses_requiring_read.size() && producer_uses_requiring_read[i]) {
                // The only refusal here is an existing Vulkan/backend resource
                // limit, not a speculative arithmetic test. Restore exactly
                // the deferred slots using the ordinary authoritative reader.
                if(!evaluate(source,snapshot.samplers[i]))return false;
                for(uint32_t w=0;w<4;++w)
                    snapshot.flattened_srt.at(program.producer_sampler_slots[i][w])=snapshot.samplers[i].dwords[w];
                continue;
            }
            if(i<producer_uses.size() && !producer_uses[i].descriptors.empty()) {
                const auto& use=producer_uses[i];
                const auto& candidates=use.descriptors;
                if (candidates.size() == 1) {
                    snapshot.samplers[i] = {.dword_count = 4};
                    std::ranges::copy(candidates.front(), snapshot.samplers[i].dwords.begin());
                    continue;
                }
                const auto address=use.address;
                // Use the guest's original native buffer, not a GPU->CPU->GPU
                // copy. The standard read-only SSBO binding owns its barriers.
                DescriptorValue native{.dword_count=4};
                native.dwords[0]=uint32_t(address);
                native.dwords[1]=uint32_t(address>>32u)|(4u<<16u);
                native.dwords[2]=4u;
                native.dwords[3]=0x00014004u;
                const auto buffer=static_cast<uint32_t>(snapshot.buffers.size());
                snapshot.buffers.push_back(native);
                ResourceSpecialization::Buffer native_spec;
                native_spec.packed_stride=4;
                native_spec.producer_sampler_words=true;
                specialization.buffers.push_back(native_spec);
                snapshot.specialization_reads.emplace_back(address,16);
                auto& root=specialization.samplers[i];
                root.producer_buffer=buffer;
                root.producer_slots=program.producer_sampler_slots[i];
                root.indirect_root=i;
                root.indirect_mapping_offset=static_cast<uint32_t>(snapshot.flattened_srt.size());
                for(const auto& raw:candidates)
                    snapshot.flattened_srt.insert(snapshot.flattened_srt.end(),raw.begin(),raw.end());
                for(uint32_t c=0;c<candidates.size();++c) {
                    DescriptorValue value{.dword_count=4};
                    std::copy_n(candidates[c].begin(),4,value.dwords.begin());
                    if(c==0)snapshot.samplers[i]=value;
                    else {
                        snapshot.samplers.push_back(value);
                        ResourceSpecialization::Sampler child;
                        child.indirect_root=i;
                        specialization.samplers.push_back(child);
                    }
                }
                continue;
            }
			const auto* indirect = descriptor->indirect_descriptor ? &*descriptor->indirect_descriptor : nullptr;
			if (indirect != nullptr && indirect->sources.empty()) {
				snapshot.samplers[i] = {.dword_count = 4u};
				if ((active.empty() || active[source]) && !MaterializeIndirectDescriptor(
				        program, source, i, 4u, 4u, observed, clean, snapshot, snapshot.samplers,
				        specialization.samplers, ShaderInfo::MaxSamplers,
				        [](DescriptorValue&) { return true; }))
					return resource_failed("sampler", i, source, snapshot.samplers.size(), ShaderInfo::MaxSamplers);
			} else {
				if (indirect != nullptr) source = indirect->sources[0];
				if (!evaluate(source, snapshot.samplers[i])) return false;
			}
		}
		if (program.info.samplers[base_index].gather_lod) {
			const auto control = snapshot.samplers[i].dwords[2];
			const auto filter = (control >> 26u) & 3u;
			const auto perf_mip = (snapshot.samplers[i].dwords[1] >> 24u) & 15u;
			// MipNone always selects the base level. Point/linear selection requires zero
			// primary/secondary bias; linear mip snapping is not implemented.
			if (filter > 2u || (filter != 0u && (control & 0xfffffu) != 0u) ||
			    (filter == 2u && perf_mip != 0u)) {
				return SpecializationFail(
				    "explicit-LOD gather requires None, unbiased Point, or unbiased Linear without mip snapping");
			}
		}
	}
	snapshot.user_data.assign(runtime.user_data.begin(), runtime.user_data.end());
	if(!BuildResourceSpecialization(program, snapshot, specialization))return false;
    // The real CPU walk is complete. Unlike the strict whole-table trial,
    // unrelated dirty inputs have already been consumed exactly once. A
    // GPU-only leaf has no host observer of its deferred flat value.
    if (authoritative_leaves.table.writer && !authoritative_leaves.slots.empty()) {
        const auto& table = authoritative_leaves.table;
        const auto bytes = uint64_t{table.words} * sizeof(uint32_t);
        ProducerSamplerDomain::LiveTable verified;
        const bool usable = scalar_owner(table.address, bytes, verified) && verified == table &&
            LiveBufferWritesDisjoint(program, snapshot, specialization, table) &&
            LiveImageWritesDisjoint(program, runtime, snapshot, specialization, table);
        if (!usable || !bind_live_table(authoritative_leaves)) {
            // A genuine owner/capacity change restores only the affected
            // leaves. Never repeat the resource graph, descriptor work or
            // already-consumed external reads.
            for (size_t slot = 0; slot < authoritative_leaves.slots.size(); ++slot) {
                const auto word = authoritative_leaves.slots[slot];
                if (word == UINT32_MAX) continue;
                const auto address = table.address + uint64_t{word} * sizeof(uint32_t);
                uint32_t value = 0;
                if ((!runtime.mapped || runtime.mapped(address, sizeof(value))) &&
                    !runtime.read_memory(runtime.userdata, address, std::span<uint32_t>{&value, 1}))
                    return false;
                snapshot.flattened_srt.at(slot) = value;
            }
        }
    }
    if(!deferred_leaves.empty()) {
        namespace Commit=DemonsNativeLeafCommit;
        const ScopedSpecializationSite native_site("srt");
        const auto result=Commit::Finish<NativeSrtWord>(snapshot.flattened_srt,deferred_leaves,
            [&](auto flat,auto words) {
                snapshot.native_srt=runtime.capture_mixed_srt(flat,words);
                return bool(snapshot.native_srt);
            },
            [&](uint64_t address,uint32_t& value) {
                if(runtime.mapped && !runtime.mapped(address,4)) {value=0;return true;}
                return runtime.read_memory(runtime.userdata,address,std::span<uint32_t>{&value,1});
            });
        if(result==Commit::Result::Invalid)return false;
        static thread_local uint64_t admitted=0,restored=0;
        const bool native=result==Commit::Result::Native;
        const auto n=native?++admitted:++restored;
        if(n<=8||(n&(n-1u))==0)std::printf(
            "[DS_SRT_SINGLE_PASS] shader=%016llx native=%d count=%llu words=%zu\n",
            static_cast<unsigned long long>(program.shader_hash),int(native),
            static_cast<unsigned long long>(n),deferred_leaves.size());
        if(native)snapshot.flattened_srt.clear();
    }
    return true;
}

void ApplyResourceSpecialization(Program& program, const ResourceSpecialization& specialization) {
	EXIT_IF(!program.resource_tracking_complete || program.shader_info_complete);
	EXIT_IF(program.info.buffers.size() > specialization.buffers.size() ||
	        program.info.images.size() > specialization.images.size() ||
	        program.info.samplers.size() > specialization.samplers.size());

	program.info.live_srt_buffer = specialization.live_srt_buffer;
	program.info.live_srt_words = specialization.live_srt_words;
	auto& buffers = program.info.buffers;
	const auto original_buffer_count = buffers.size();
	buffers.reserve(specialization.buffers.size());
	for (uint32_t index = 0; index < specialization.buffers.size(); ++index) {
		const auto& source = specialization.buffers[index];
		if (index >= buffers.size()) {
            if(source.producer_sampler_words) {
                BufferResource native;
                native.source=UINT32_MAX;
                native.read=true;
                native.vector_access=true;
                native.max_byte_extent=16u;
                native.producer_sampler_words=true;
                buffers.push_back(native);
            } else {
			    EXIT_IF(source.indirect_root >= original_buffer_count);
			    buffers.push_back(buffers[source.indirect_root]);
            }
		}
		auto& buffer                      = buffers[index];
		buffer.chunk_bytes = source.chunk_bytes;
		buffer.chunk_count = source.chunk_count;
		buffer.packed_stride              = source.packed_stride;
		buffer.descriptor_format          = source.descriptor_format;
		buffer.descriptor_swizzle         = source.descriptor_swizzle;
		buffer.uniform                    = source.uniform;
		buffer.indirect_root              = source.indirect_root;
		buffer.indirect_mapping_offset    = source.indirect_mapping_offset;
		buffer.indirect_search_iterations = source.indirect_search_iterations;
        buffer.live_srt_word = source.live_srt_word;
		buffer.indirect_resources.clear();
	}
	for (uint32_t index = 0; index < buffers.size(); ++index) {
		const auto root = buffers[index].indirect_root;
		if (root != BufferResource::NoIndirectBuffer) {
			EXIT_IF(root >= buffers.size());
			buffers[root].indirect_resources.push_back(index);
		}
	}
	auto& images = program.info.images;
	const auto original_image_count = images.size();
	images.reserve(specialization.images.size());
	for (uint32_t index = 0; index < specialization.images.size(); index++) {
		const auto& source = specialization.images[index];
		if (index >= images.size()) {
			EXIT_IF(source.indirect_root >= original_image_count);
			images.push_back(images[source.indirect_root]);
		}
		auto& image                      = images[index];
		image.numeric_class              = source.numeric_class;
		image.dimension                  = source.dimension;
		image.mip_count                  = source.mip_count;
		image.conversion_format          = source.conversion_format;
		image.shader_swizzle             = source.shader_swizzle;
		image.indirect_root              = source.indirect_root;
		image.indirect_mapping_offset    = source.indirect_mapping_offset;
		image.indirect_search_iterations = source.indirect_search_iterations;
		image.live_srt_word              = source.live_srt_word;
		image.cube                       = source.cube;
		image.bindless                   = source.bindless;
		image.indirect_resources.clear();
	}
	for (uint32_t index = 0; index < images.size(); index++) {
		const auto root = images[index].indirect_root;
		if (root != ImageResource::NoIndirectImage) {
			EXIT_IF(root >= images.size());
			images[root].indirect_resources.push_back(index);
		}
	}

	auto& samplers      = program.info.samplers;
	auto& sampled_pairs = program.info.sampled_pairs;
	const auto base_sampler_count = samplers.size();
	samplers.reserve(specialization.samplers.size());
	for (uint32_t index = 0; index < specialization.samplers.size(); ++index) {
		const auto& source = specialization.samplers[index];
		if (index >= samplers.size()) {
			EXIT_IF(source.indirect_root >= base_sampler_count);
			samplers.push_back(samplers[source.indirect_root]);
			samplers.back().indirect_resources.clear();
		}
		samplers[index].indirect_root = source.indirect_root;
		samplers[index].indirect_mapping_offset = source.indirect_mapping_offset;
		samplers[index].indirect_search_iterations = source.indirect_search_iterations;
        samplers[index].producer_buffer=source.producer_buffer;
        samplers[index].producer_word=source.producer_word;
        samplers[index].producer_slots=source.producer_slots;
	}
	for (uint32_t index = 0; index < samplers.size(); ++index) {
		const auto root = samplers[index].indirect_root;
		if (root != SamplerResource::NoIndirectSampler) {
			EXIT_IF(root >= samplers.size());
			samplers[root].indirect_resources.push_back(index);
		}
	}
	SamplerPlan sampler_plan;
	EXIT_IF(!BuildSamplerPlan(program.info, sampler_plan));
	const auto original_sampler_count = samplers.size();
	samplers.reserve(sampler_plan.sampler_count);
	for (uint32_t index = 0; index < sampler_plan.sampler_count; index++) {
		const auto& binding = sampler_plan.bindings[index];
		if (index >= original_sampler_count) {
			samplers.push_back(samplers[binding.source]);
		}
		samplers[index].snapshot_index = binding.source;
		samplers[index].force_point_filtering = binding.type == SamplerClass::Integer;
		samplers[index].integer_border        = binding.type != SamplerClass::Float;
	}
	for (uint32_t index = 0; index < sampler_plan.sampler_count; index++) {
		const auto& binding = sampler_plan.bindings[index];
		for (auto& candidate: samplers[index].indirect_resources) {
			candidate = sampler_plan.mapping[candidate][static_cast<uint32_t>(binding.type)];
			EXIT_IF(candidate == UINT32_MAX);
		}
	}
	for (auto& pair: sampled_pairs) {
		const auto type = static_cast<uint32_t>(ClassifySampler(images[pair.image]));
		pair.sampler = sampler_plan.mapping[pair.sampler][type];
		EXIT_IF(pair.sampler == UINT32_MAX);
		samplers[pair.sampler].depth_compare |= images[pair.image].depth_compare;
		for (const auto candidate: samplers[pair.sampler].indirect_resources)
			samplers[candidate].depth_compare |= images[pair.image].depth_compare;
	}

	auto& memory_info = program.memory_info;
	// Resolve empty scalar-table words before folding the indirect descriptors that use them.
	for (auto* block: program.blocks) {
		for (auto& inst: *block) {
			if (inst.GetOpcode() != ValueOpcode::ReadConstBuffer) continue;
			const auto& memory = memory_info[inst.Flags<MemoryFlags>().index];
			if (memory.kind == ResourceKind::ScalarBuffer &&
			    specialization.buffers[memory.resource].scalar_empty &&
			    buffers[memory.resource].indirect_root == BufferResource::NoIndirectBuffer)
				inst.ReplaceUsesWith(Value(0u));
		}
	}
	const ImageRemap image_remap(specialization);
	for (auto* block: program.blocks) {
		for (auto it = block->begin(); it != block->end(); ++it) {
			auto& inst = *it;
			if (inst.GetOpcode() == ValueOpcode::GetImageResource) {
				inst.SetFlags(image_remap[inst.Flags<uint32_t>()]);
				continue;
			}
			const auto access = BufferAccessOf(inst.GetOpcode());
			if (access == BufferAccess::Write || access == BufferAccess::Atomic) {
				const auto& memory = memory_info[inst.Flags<MemoryFlags>().index];
				if (memory.kind == ResourceKind::Buffer && specialization.buffers[memory.resource].null_write_target) {
					// The Vulkan placeholder is shared. A guest null V# cannot write to it.
					inst.SetArg(inst.NumArgs() - 1, Value(false));
				}
			}
			if (BufferAccessOf(inst.GetOpcode()) == BufferAccess::Read) {
				const auto& memory = memory_info[inst.Flags<MemoryFlags>().index];
				const bool native_oob = memory.kind == ResourceKind::Buffer &&
				    specialization.buffers[memory.resource].zero_stride_oob &&
				    buffers[memory.resource].indirect_root == BufferResource::NoIndirectBuffer;
				const bool null_indirect = memory.kind == ResourceKind::IndirectBuffer &&
				    NullBufferDescriptor(inst.Arg(0));
				if (native_oob || null_indirect) {
					// Bounds mode 0 checks offset >= stride, so zero stride
					// makes every vector read out of bounds. An all-zero V# is unbound.
					const auto count = BufferComponentCount(inst.GetOpcode());
					std::array<Value, 4> values {Value(0u), Value(0u), Value(0u), Value(0u)};
					if (native_oob && memory.formatted && !memory.typed) {
						const auto& buffer = buffers[memory.resource];
						const auto format = Format::GetFormatInfo(buffer.descriptor_format);
						const bool d16 = memory.data_bits == 16u;
						const auto components = d16 ? memory.component_count : count;
						std::array<uint32_t, 4> constants {};
						for (uint32_t component = 0; component < components; component++) {
							if (format.type == Format::ComponentType::Unknown ||
							    GetDstSel(buffer.descriptor_swizzle, component) != 1u) continue;
							auto one = Format::FormattedConstantBits(
							    format, Format::FormattedSourceKind::One);
							if (d16 && one == 0x3f800000u) one = 0x3c00u;
							constants[d16 ? component / 2u : component] |=
							    one << (d16 ? (component % 2u) * 16u : 0u);
						}
						for (uint32_t component = 0; component < count; component++) {
							if (constants[component] == 0u) continue;
							values[component] = Value(&*block->PrependNewInst(
							    it, ValueOpcode::SelectU32,
							    {inst.Arg(inst.NumArgs() - 1), Value(constants[component]), Value(0u)}));
						}
					}
					Value result = values[0];
					switch (inst.GetType()) {
						case Type::U8: result = Value(uint8_t {0}); break;
						case Type::U16: result = Value(uint16_t {0}); break;
						case Type::U32x2:
							result = Value(&*block->PrependNewInst(it, ValueOpcode::CompositeConstructU32x2,
							                                      {values[0], values[1]}));
							break;
						case Type::U32x3:
							result = Value(&*block->PrependNewInst(it, ValueOpcode::CompositeConstructU32x3,
							                                      {values[0], values[1], values[2]}));
							break;
						case Type::U32x4:
							result = Value(&*block->PrependNewInst(it, ValueOpcode::CompositeConstructU32x4,
							                                      {values[0], values[1], values[2], values[3]}));
							break;
						default: break;
					}
					inst.ReplaceUsesWith(result);
				}
				continue;
			}
			const auto image_opcode = ImageOpcodeInfoOf(inst.GetOpcode());
			if (image_opcode.access == ImageAccess::None) {
				continue;
			}
			const auto index = inst.Flags<MemoryFlags>().index;
			EXIT_IF(index >= memory_info.size());
			auto& memory = memory_info[index];
			EXIT_IF(memory.resource >= images.size());
			const auto& image = images[memory.resource];
			if (specialization.images[memory.resource].fmask) {
				EXIT_IF(inst.GetOpcode() != ValueOpcode::ImageRead || memory.data_bits != 32u);
				// Vulkan MSAA stores each sample directly; FMASK's four-bit fragment indices
				// therefore map each coverage sample to the same host sample.
				constexpr uint32_t indices[] = {0x76543210u, 0xfedcba98u};
				std::array<Value, 2> fragments;
				for (uint32_t component = 0; component < fragments.size(); component++) {
					const auto selected = block->PrependNewInst(
					    it, ValueOpcode::SelectU32, {inst.Arg(2), Value(indices[component]), Value(0u)});
					fragments[component] = Value(&*selected);
				}
				const auto result = block->PrependNewInst(
				    it, ValueOpcode::CompositeConstructU32x4,
				    {fragments[0], fragments[1], Value(0u), Value(0u)});
				inst.ReplaceUsesWith(Value(&*result));
				continue;
			}
			if (image_opcode.needs_sampler &&
			    memory.sampler < original_sampler_count) {
				const auto type = static_cast<uint32_t>(ClassifySampler(image));
				memory.sampler = sampler_plan.mapping[memory.sampler][type];
				EXIT_IF(memory.sampler == UINT32_MAX);
			}
			// The SPIR-V backend handles indirect image samples, reads, writes and
			// ImageQueryDimensions through the candidate table. Only unsupported
			// image operations still take the legacy direct-root fallback.
			// Treating a dimension query as a direct root can interpret the
			// table header as texture data (Wolverine PPSA03671, opcode 306).
			if (image.indirect_root == memory.resource &&
			    inst.GetOpcode() != ValueOpcode::ImageSampleRaw &&
			    inst.GetOpcode() != ValueOpcode::ImageGatherRaw &&
			    inst.GetOpcode() != ValueOpcode::ImageRead &&
			    inst.GetOpcode() != ValueOpcode::ImageWrite &&
			    inst.GetOpcode() != ValueOpcode::ImageQueryDimensions) {
				static std::atomic<uint32_t> reported {0};
				if (reported.fetch_add(1, std::memory_order_relaxed) < 16) {
					std::printf("ResourceMaterialization: root image %u used by opcode %u\n",
					            memory.resource, static_cast<uint32_t>(inst.GetOpcode()));
				}
				// The marker is cleared rather than merely tolerated. The emitter picks the
				// table-root path from this field alone (spirvEmitterImage.cpp), so leaving it set
				// while the check above says this use is not a sample is what would leave the two
				// halves disagreeing about the same descriptor -- a shader reading a table header
				// as if it were the image. Cleared, every consumer takes the direct-image path,
				// which is what it would get if the marker had never been set.
				images[memory.resource].indirect_root = ImageResource::NoIndirectImage;
			}
		}
	}
	for (auto& memory: memory_info) {
		if (memory.kind == ResourceKind::Image && !memory.planning_only) {
			memory.resource = image_remap[memory.resource];
		}
	}
	for (auto& buffer: buffers) {
		if (buffer.image_alias != BufferResource::NoImageAlias) {
			buffer.image_alias = image_remap[buffer.image_alias];
		}
	}
	for (auto& pair: sampled_pairs) {
		pair.image = image_remap[pair.image];
	}
	for (auto& image: images) {
		if (image.indirect_root != ImageResource::NoIndirectImage) {
			image.indirect_root = image_remap[image.indirect_root];
		}
		for (auto& resource: image.indirect_resources) {
			resource = image_remap[resource];
		}
	}
	image_remap.Apply(images);
}

} // namespace Libs::Graphics::ShaderRecompiler::IR
