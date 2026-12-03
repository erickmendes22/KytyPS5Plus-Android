#include "graphics/shader/demonsPcRenderParity.h"
#include "graphics/host_gpu/renderer/demonsRadianceTrace.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/common.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/hostMemory.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/image/renderScale.h"
#include "graphics/host_gpu/renderer/image/textureCommon.h"
#include "graphics/host_gpu/renderer/liveKnobs.h"
#include "graphics/host_gpu/renderer/pipeline/bindMemo.h"
#include "graphics/host_gpu/renderer/pipeline/demonsLightingMemoryPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/sampledDepthMetadataPolicy.h"
#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/ufcPerf.h"
#include "graphics/host_gpu/renderer/demonsSrtHotPolicy.h"
#include "graphics/host_gpu/renderer/demonsCounterGate.h"
#include "graphics/host_gpu/renderer/rtTrace.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/shader/recompiler/ir/BindlessBindings.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/shader.h"
#include "kernel/addressFold.h"
#include "kernel/memory.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <atomic>
#include <bit>
#include <cinttypes>
#include <cstring>
#include <fmt/format.h>
#include <limits>
#include <span>
#include <vector>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace Libs::Graphics {

namespace {

using BindingKind = ShaderRecompiler::IR::DescriptorBindingKind;

} // namespace

vk::DescriptorType NativeDescriptorType(BindingKind kind) {
	const auto image_class = ShaderRecompiler::IR::ImageBindingResourceClass(kind);
	if (image_class == ShaderRecompiler::IR::ImageResourceClass::Sampled) {
		return vk::DescriptorType::eSampledImage;
	}
	if (image_class == ShaderRecompiler::IR::ImageResourceClass::Storage) {
		return vk::DescriptorType::eStorageImage;
	}
	switch (kind) {
		case BindingKind::Samplers: return vk::DescriptorType::eSampler;
		case BindingKind::UniformBuffers: return vk::DescriptorType::eUniformBuffer;
		case BindingKind::Buffers:
		case BindingKind::Gds:
		case BindingKind::BdaPagetable:
		case BindingKind::FaultBuffer:
		case BindingKind::FlattenedSrt:
		case BindingKind::ShaderData:
		case BindingKind::SharedMemory: return vk::DescriptorType::eStorageBuffer;
		case BindingKind::Count: EXIT("invalid native descriptor binding kind");
	}
	EXIT("invalid native descriptor binding kind");
}

vk::DescriptorImageInfo MakeImageInfo(const TextureBinding& texture, uint32_t element) {
	if (!texture.image_id) {
		// Native null descriptor (VK_EXT_robustness2 nullDescriptor).
		EXIT_IF(texture.image_view != nullptr || !texture.mip_views.empty());
		return {nullptr, nullptr, vk::ImageLayout::eGeneral};
	}
	vk::ImageView view = nullptr;
	if (texture.mip_views.empty()) {
		// A placeholder for an unbound texture stands in for every mip element.
		if (element == 0u || texture.placeholder) {
			view = texture.image_view;
		}
	} else if (element < texture.mip_views.size()) {
		view = texture.mip_views[element];
	}
	EXIT_IF(view == nullptr || texture.layout == vk::ImageLayout::eUndefined);
	return {nullptr, view, texture.layout};
}

static Prospero::ImageType TextureType(const ShaderTextureResource& descriptor) {
	const auto type = descriptor.Type();
	return type == Prospero::ImageType::kCube ? Prospero::ImageType::kColor2DArray : type;
}

static Prospero::ImageType TextureBaseType(Prospero::ImageType type) {
	switch (type) {
		case Prospero::ImageType::kColor1DArray: return Prospero::ImageType::kColor1D;
		case Prospero::ImageType::kColor2DArray:
		case Prospero::ImageType::kColor2DMsaa:
		case Prospero::ImageType::kColor2DMsaaArray: return Prospero::ImageType::kColor2D;
		default: return type;
	}
}

static bool IsMultisampledTexture(Prospero::ImageType type) {
	return type == Prospero::ImageType::kColor2DMsaa ||
	       type == Prospero::ImageType::kColor2DMsaaArray;
}

static vk::DescriptorBufferInfo
NativeStorageBuffer(RenderContext& context, const PreparedBindings::BufferSource& source,
                    const ShaderRecompiler::IR::BufferResource& resource, uint32_t& buffer_offset) {
	buffer_offset = 0;

	const auto& [address, size, id] = source;
	if (address == 0 || size == 0) {
		return {context.GetBufferCache().GetBuffer(NULL_BUFFER_ID).Handle(), 0, 16};
	}
	const auto& graphics  = context.GetGraphics();
	const auto& limits    = graphics.GetPhysicalDeviceProperties().limits;
	// Uniform constant buffers (BufferResource::uniform) were specialized for a descriptor size
	// that fits maxUniformBufferRange after the alignment adjustment.
	const auto  alignment = resource.uniform
	                            ? std::max<vk::DeviceSize>(limits.minUniformBufferOffsetAlignment, 1)
	                            : graphics.StorageMinAlignment();
	const auto  max_range = resource.uniform ? limits.maxUniformBufferRange : limits.maxStorageBufferRange;
	if (resource.chunk_bytes == 0 && size > max_range) {
		EXIT("%s buffer range is unsupported\n", resource.uniform ? "uniform" : "storage");
	}
	auto [buffer, offset] = context.GetBufferCache().ObtainBuffer(
	    address, size, resource.written,
	    resource.formatted || (resource.read && Config::SyncRawImageBuffersEnabled()), id);
	const auto aligned_offset = Common::AlignDown(offset, alignment);
	const auto adjustment     = offset - aligned_offset;
	if (adjustment >= 256 || (resource.chunk_bytes == 0 && size > max_range - adjustment)) {
		EXIT("%s buffer offset adjustment is unsupported\n", resource.uniform ? "uniform" : "storage");
	}
	buffer_offset = static_cast<uint32_t>(adjustment);
	if (resource.uniform && (adjustment % 16u) != 0u) {
		// The shader adds the offset byte in whole vec4s (16-byte aligned guest base).
		EXIT("uniform buffer offset adjustment %u is not a multiple of 16\n",
		     static_cast<uint32_t>(adjustment));
	}
	if (resource.uniform && (size % 16u) != 0u) {
		// robustBufferAccess2 zeroes uniform reads only past the 16-byte vector holding the end.
		static std::atomic<bool> warned {false};
		if (!warned.exchange(true)) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "WARNING: uniform constant buffer of {} bytes is not a multiple of 16; reads past "
			    "its end within the last 16 bytes return buffer memory instead of zero\n", size));
		}
	}
	const vk::DescriptorBufferInfo result {buffer->Handle(), aligned_offset, size + adjustment};
	if (resource.written) {
		// Upstream GPU-image ownership fix (Jetsku/KytyPS5 842e708058):
		// a write-only SSBO can alias an image whose GPU pixels are newer
		// than the guest backing. Preserve the full image content into the
		// target buffer BEFORE invalidating image ownership. The write then
		// modifies its intended bytes, leaving all other pixels intact.
		// Existing image/buffer alias publication above covers *read* users,
		// not this pure-write binding. Never introduce CPU readback or waits.
		static const bool ds_preserve_write = [] {
			const char* value = std::getenv("KYTY_DS_GPU_WRITE_PRESERVE");
			return value != nullptr && value[0] == '1' && value[1] == '\0';
		}();
		if (ds_preserve_write &&
		    context.GetTextureCache().IsRegionGpuModified(address, size)) {
			(void)context.GetBufferCache().PreserveGpuImageForWrite(*buffer, address, size);
		}
		context.GetTextureCache().InvalidateMemoryFromGPU(address, size);
	}
	return result;
}

// Reserved and unsupported T# fields must be zero; perf_mod only scales sampler state.
static bool IsCanonicalTextureEncoding(const ShaderTextureResource& descriptor, bool r128) {
	constexpr uint32_t field1_reserved_mask = CanonicalTextureField1ReservedMask;
	constexpr uint32_t field2_reserved_mask = 0xf0003000u;
	const uint32_t     field3_expected = descriptor.DstSelXYZW() |
	                                     (static_cast<uint32_t>(descriptor.BaseLevel()) << 12u) |
	                                     (static_cast<uint32_t>(descriptor.LastLevel()) << 16u) |
	                                     (static_cast<uint32_t>(descriptor.TileMode()) << 20u) |
	                                     (static_cast<uint32_t>(descriptor.Type()) << 28u);
	const uint32_t     field4_expected = descriptor.Depth() | (descriptor.BaseArray5() << 16u);
	const uint32_t     field5_expected = CanonicalTextureField5(
	    static_cast<uint32_t>(descriptor.PerfMod5()), static_cast<uint32_t>(descriptor.MaxMip()),
	    (descriptor.fields[5] & (1u << 25u)) != 0u);
	if ((descriptor.fields[1] & field1_reserved_mask) != 0 ||
	    (descriptor.fields[2] & field2_reserved_mask) != 0 || descriptor.fields[3] != field3_expected) {
		return false;
	}
	if (r128) {
		return descriptor.fields[4] == 0 && descriptor.fields[5] == 0 && descriptor.fields[6] == 0 &&
		       descriptor.fields[7] == 0;
	}
	return descriptor.fields[4] == field4_expected && descriptor.fields[5] == field5_expected;
}

bool IsSupportedDepthTextureEncoding(const ShaderTextureResource& descriptor, bool r128) {
	if (!IsCanonicalTextureEncoding(descriptor, r128)) {
		return false;
	}
	if (r128) {
		return true;
	}
	if (descriptor.MsaaDepth() && !IsMultisampledTexture(descriptor.Type())) {
		return false;
	}
	// Descriptor word 6 bits 0-7 are the mip-stats counter, not HTILE configuration.
	// When COMPRESSION_EN is clear, the metadata controls are inactive; do not reject
	// legitimate sampled depth targets because the counter is nonzero (Demon's Souls).
	if (!IsSupportedDepthMetadataControl(descriptor.fields[6], descriptor.MetaCompress(),
	                                     descriptor.MsaaDepth())) {
		return false;
	}
	if (!descriptor.MetaCompress()) {
		return true;
	}
	const auto metadata_addr = descriptor.MetaAddr() << 8u;
	return GuestRange {metadata_addr, 1}.Valid() && (metadata_addr & 0x7fffu) == 0 &&
	       descriptor.TileMode() == Prospero::TileMode::kDepth;
}

static void ValidateSampledDepthBinding(const ShaderRecompiler::IR::ImageResource& resource,
                                        const ShaderTextureResource& descriptor, const Image& image,
                                        vk::Format view_format, uint64_t size) {
	const bool resource_ok = IsSupportedSampledDepthResource(resource);
	// Comparison sampling changes the host format, not the guest metadata encoding.
	const bool encoding_ok = descriptor.TileMode() != Prospero::TileMode::kDepth ||
	                         IsSupportedDepthTextureEncoding(descriptor, resource.r128);
	const bool view_ok =
	    IsSupportedSampledDepthView(image.info.pixel_format, view_format, descriptor.DstSelXYZW());
	if (resource_ok && encoding_ok && view_ok) {
		return;
	}
	const auto descriptor_pitch =
	    TileGetTexturePitch(descriptor.Format(), static_cast<uint32_t>(descriptor.Width5()) + 1u,
	                        descriptor.TileMode());
	EXIT("unsupported sampled depth image: resource=%d encoding=%d view=%d "
	     "class=%u numeric=%u dimension=%u mip_mode=%u read=%d written=%d atomic=%d compare=%d "
	     "guest_format=%u swizzle=0x%03x image_format=%d view_format=%d image_layers=%u "
	     "descriptor_type=%u base_array=%u depth=%u descriptor_pitch=%u target_pitch=%u "
	     "addr=0x%016" PRIx64 " size=0x%016" PRIx64
	     " dwords=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
	     resource_ok, encoding_ok, view_ok,
	     static_cast<uint32_t>(resource.resource_class),
	     static_cast<uint32_t>(resource.numeric_class), static_cast<uint32_t>(resource.dimension),
	     static_cast<uint32_t>(resource.mip_mode), resource.read, resource.written, resource.atomic,
	     resource.depth_compare, static_cast<uint32_t>(descriptor.Format()),
	     descriptor.DstSelXYZW(), static_cast<int>(image.info.pixel_format),
	     static_cast<int>(view_format), image.info.resources.layers,
	     static_cast<uint32_t>(descriptor.Type()), descriptor.BaseArray5(), descriptor.Depth(),
	     descriptor_pitch, image.info.pitch, descriptor.Base40(), size, descriptor.fields[0],
	     descriptor.fields[1], descriptor.fields[2], descriptor.fields[3], descriptor.fields[4],
	     descriptor.fields[5], descriptor.fields[6], descriptor.fields[7]);
}

static bool IsSupportedStorageTextureDescriptor(const ShaderRecompiler::IR::ImageResource& resource,
                                                const ShaderTextureResource& descriptor) {
	const auto tile              = descriptor.TileMode();
	const bool is_color_1d       = descriptor.Type() == Prospero::ImageType::kColor1D;
	const bool is_color_1d_array = descriptor.Type() == Prospero::ImageType::kColor1DArray;
	const bool valid_1d_slice =
	    (is_color_1d && descriptor.Depth() == 0 && descriptor.BaseArray5() == 0) ||
	    (is_color_1d_array && descriptor.BaseArray5() <= descriptor.Depth());
	const bool is_1d = resource.dimension == ShaderRecompiler::Decoder::ImageDimension::Dim1D &&
	                   descriptor.Height5() == 0 && valid_1d_slice;
	const bool is_1d_array =
	    resource.dimension == ShaderRecompiler::Decoder::ImageDimension::Dim1DArray &&
	    is_color_1d_array && descriptor.Height5() == 0 &&
	    descriptor.BaseArray5() <= descriptor.Depth();
	const bool is_color_2d       = descriptor.Type() == Prospero::ImageType::kColor2D;
	const bool is_color_2d_array = descriptor.Type() == Prospero::ImageType::kColor2DArray;
	const bool valid_2d_slice =
	    (is_color_2d && descriptor.Depth() == 0 && descriptor.BaseArray5() == 0) ||
	    (is_color_2d_array && descriptor.BaseArray5() <= descriptor.Depth());
	const bool is_2d =
	    resource.dimension == ShaderRecompiler::Decoder::ImageDimension::Dim2D && valid_2d_slice;
	// Storage cube coordinates address individual faces, including partial cube views.
	const bool is_cube = resource.cube && descriptor.Type() == Prospero::ImageType::kCube &&
	                     descriptor.Width5() == descriptor.Height5() &&
	                     descriptor.BaseArray5() <= descriptor.Depth();
	const bool is_2d_array =
	    resource.dimension == ShaderRecompiler::Decoder::ImageDimension::Dim2DArray &&
	    ((!resource.cube && is_color_2d_array && descriptor.BaseArray5() <= descriptor.Depth()) ||
	     is_cube);
	const bool is_3d = resource.dimension == ShaderRecompiler::Decoder::ImageDimension::Dim3D &&
	                   descriptor.Type() == Prospero::ImageType::kColor3D &&
	                   descriptor.BaseArray5() == 0;
	TileTextureBlockLayout tile_layout {};
	bool                   supported_tile = false;
	switch (tile) {
		case Prospero::TileMode::kLinear: supported_tile = true; break;
		case Prospero::TileMode::kDepth:
			supported_tile =
			    !resource.read && !Prospero::IsFmaskTextureFormat(descriptor.Format()) &&
			    (is_2d || is_2d_array) &&
			    TileGetTextureBlockLayout(descriptor.Format(), tile, false, tile_layout);
			break;
		case Prospero::TileMode::kStandard256B:
			supported_tile =
			    (is_2d || is_2d_array) &&
			    TileGetTextureBlockLayout(descriptor.Format(), tile, false, tile_layout);
			break;
		case Prospero::TileMode::kStandard4KB:
		case Prospero::TileMode::kStandard64KB:
			supported_tile =
			    TileGetTextureBlockLayout(descriptor.Format(), tile, is_3d, tile_layout);
			break;
		case Prospero::TileMode::kRenderTarget:
			supported_tile =
			    TileGetTextureBlockLayout(descriptor.Format(), tile, false, tile_layout);
			break;
		default: break;
	}
	const auto swizzle = descriptor.DstSelXYZW();
	const bool supported_swizzle =
	    IsValidImageSwizzle(swizzle) &&
	    (swizzle == DstSel(4, 5, 6, 7) || !resource.read || resource.atomic);
	return (is_1d || is_1d_array || is_2d || is_2d_array || is_3d) && supported_tile &&
	       descriptor.BaseLevel() <= descriptor.LastLevel() &&
	       descriptor.MinLod() == 0 && supported_swizzle && descriptor.BCSwizzle() == 0 &&
	       !descriptor.MsaaDepth();
}

void ValidateStorageTexture(const ShaderRecompiler::IR::ImageResource& resource,
                            const ShaderTextureResource& descriptor, uint64_t size) {
	const auto format        = descriptor.Format();
	const bool resource_ok   = IsSupportedStorageImageResource(resource);
	const bool descriptor_ok = IsSupportedStorageTextureDescriptor(resource, descriptor);
	const bool encoding_ok   = IsCanonicalTextureEncoding(descriptor, resource.r128);
	const bool uint_resource    = resource.numeric_class == Prospero::TextureNumericClass::Uint;
	const bool raw_sint_storage = uint_resource &&
	    ShaderRecompiler::IR::RawSignedStorageFormat(resource, format) != Prospero::BufferFormat::kInvalid;
	const auto numeric_class =
	    Prospero::SampledTextureNumericClass(Prospero::RemapTextureFormat(format));
	const bool raw_float_atomic = format == Prospero::BufferFormat::k32Float && uint_resource &&
	                              resource.atomic && !resource.atomic64;
	const bool format_ok =
	    raw_sint_storage || raw_float_atomic ||
	    (numeric_class != Prospero::TextureNumericClass::Unsupported &&
	     numeric_class != Prospero::TextureNumericClass::Sint &&
	     uint_resource == (numeric_class == Prospero::TextureNumericClass::Uint) &&
	     (!resource.atomic || format == (resource.atomic64 ? Prospero::BufferFormat::k32_32UInt
	                                                       : Prospero::BufferFormat::k32UInt)));
	if (resource_ok && descriptor_ok && encoding_ok && format_ok && size != 0) {
		return;
	}
	EXIT("unsupported storage texture: resource=%d descriptor=%d encoding=%d format=%d "
	     "class=%u numeric=%u dimension=%u mip_mode=%u atomic=%d compare=%d "
	     "base_level=%u last_level=%u max_mip=%u min_lod=%u base_array=%u bc=%u msaa=%d "
	     "depth_tile_bpe=%u swizzle_ok=%d "
	     "addr=0x%016" PRIx64 " size=0x%016" PRIx64
	     " extent=%ux%ux%u type=%u format=%u tile=%u swizzle=0x%03x read=%d written=%d "
	     "dwords=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
	     resource_ok, descriptor_ok, encoding_ok, format_ok,
	     static_cast<uint32_t>(resource.resource_class),
	     static_cast<uint32_t>(resource.numeric_class), static_cast<uint32_t>(resource.dimension),
	     static_cast<uint32_t>(resource.mip_mode), resource.atomic, resource.depth_compare,
	     descriptor.BaseLevel(), descriptor.LastLevel(), descriptor.MaxMip(), descriptor.MinLod(),
	     descriptor.BaseArray5(), descriptor.BCSwizzle(), descriptor.MsaaDepth(),
	     Prospero::RenderTargetBytesPerElement(format),
	     IsValidImageSwizzle(descriptor.DstSelXYZW()), descriptor.Base40(), size,
	     static_cast<uint32_t>(descriptor.Width5()) + 1u,
	     static_cast<uint32_t>(descriptor.Height5()) + 1u,
	     static_cast<uint32_t>(descriptor.Depth()) + 1u, static_cast<uint32_t>(descriptor.Type()),
	     static_cast<uint32_t>(format), static_cast<uint32_t>(descriptor.TileMode()),
	     descriptor.DstSelXYZW(), resource.read, resource.written, descriptor.fields[0],
	     descriptor.fields[1], descriptor.fields[2], descriptor.fields[3], descriptor.fields[4],
	     descriptor.fields[5], descriptor.fields[6], descriptor.fields[7]);
}

// The texture's S# comparison functions determine the defined depth of a
// null compare image. Its type *must* be depth for SPIR-V Dref operations.
static uint32_t NullDepthCompareFuncs(
    const ShaderRecompiler::IR::CompiledShaderInfo& program,
    const ShaderRecompiler::IR::ResourceSnapshot& snapshot, uint32_t index) {
	if (index >= program.info.images.size() || !program.info.images[index].depth_compare)
		return 0u;
	uint32_t funcs = 0u;
	for (const auto& pair: program.info.sampled_pairs) {
		if (pair.image != index || pair.sampler >= program.info.samplers.size()) continue;
		const auto slot = program.info.samplers[pair.sampler].snapshot_index;
		if (slot < snapshot.samplers.size())
			funcs |= 1u << ((snapshot.samplers[slot].dwords[0] >> 12u) & 7u);
	}
	return funcs;
}

// Without nullDescriptor, an unbound texture binds a 1x1 placeholder image of the resource's
// numeric class instead (the texture cache keeps one per format).
static TextureCache::ImageDesc NullTextureDesc(const ShaderRecompiler::IR::ImageResource& resource,
                                               TextureCache::BindingType                  binding) {
	TextureCache::ImageDesc desc {};
	switch (resource.numeric_class) {
		case Prospero::TextureNumericClass::Float:
			desc.info.guest_format = Prospero::BufferFormat::k32Float;
			break;
		case Prospero::TextureNumericClass::Uint:
			desc.info.guest_format = resource.atomic64 ? Prospero::BufferFormat::k32_32UInt
			                                         : Prospero::BufferFormat::k32UInt;
			break;
		case Prospero::TextureNumericClass::Sint:
			desc.info.guest_format = Prospero::BufferFormat::k32SInt;
			break;
		default: EXIT("null image has unsupported numeric class\n");
	}
	const bool null_depth_compare = resource.depth_compare &&
	                               binding == TextureCache::BindingType::Texture;
	const bool use_d16=null_depth_compare && !DemonsPcRenderParity::Enabled();
	if (use_d16) desc.info.guest_format = Prospero::BufferFormat::k16UNorm;
	desc.info.pixel_format    = use_d16 ? vk::Format::eD16Unorm :
	    null_depth_compare ? vk::Format::eD32Sfloat : VulkanFormat(desc.info.guest_format);
	desc.info.type            = Prospero::ImageType::kColor2D;
	desc.info.extent          = {1, 1, 1};
	desc.info.resources       = {1, 1};
	desc.info.bytes_per_block = Prospero::NumBytesPerElement(desc.info.guest_format);
	desc.info.samples         = 1;
	desc.info.mip_layout[0]   = {0, 0, 1, 1};
	desc.view_info.format     = resource.atomic64 ? vk::Format::eR64Uint : desc.info.pixel_format;
	desc.view_info.type       = vk::ImageViewType::e2D;
	// A missing guest descriptor must still be bound as the type declared by
	// the shader. A universal 2D null view is not a legal substitute for a
	// 1D/3D/array/MSAA SPIR-V image binding; the host may return zeros or
	// undefined samples without reporting a failed draw. Match Chen's
	// dimensional null-resource policy.
	switch (resource.dimension) {
		case ShaderRecompiler::Decoder::ImageDimension::Dim1D:
			desc.info.type      = Prospero::ImageType::kColor1D;
			desc.view_info.type = vk::ImageViewType::e1D;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim1DArray:
			desc.info.type      = Prospero::ImageType::kColor1D;
			desc.view_info.type = vk::ImageViewType::e1DArray;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim3D:
			desc.info.type      = Prospero::ImageType::kColor3D;
			desc.view_info.type = vk::ImageViewType::e3D;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DArray:
			desc.view_info.type = vk::ImageViewType::e2DArray;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DMsaa:
			desc.info.samples = 4;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DMsaaArray:
			desc.info.samples   = 4;
			desc.view_info.type = vk::ImageViewType::e2DArray;
			break;
		default: break;
	}
	desc.view_info.aspect     = null_depth_compare ? vk::ImageAspectFlagBits::eDepth
	                                                : vk::ImageAspectFlagBits::eColor;
	desc.view_info.usage      = binding == TextureCache::BindingType::Storage
	                                ? vk::ImageUsageFlagBits::eStorage
	                                : vk::ImageUsageFlagBits::eSampled;
	desc.type                 = binding;
	return desc;
}

static ImageViewInfo TextureViewInfo(const ShaderRecompiler::IR::ImageResource& resource,
                                     const ShaderTextureResource& descriptor, vk::Format format,
                                     const SurfaceFormatInfo& surface_format, bool storage,
                                     uint32_t view_levels, uint32_t image_layers) {
	ImageViewInfo view {};
	view.format      = format;
	view.aspect      = vk::ImageAspectFlagBits::eColor;
	view.base_level  = descriptor.BaseLevel();
	view.level_count = view_levels;
	if (descriptor.MinLod() > descriptor.LastLevel() * 256u) {
		EXIT("texture minimum LOD exceeds last mip level: min_lod=%u last_level=%u\n",
		     descriptor.MinLod(), descriptor.LastLevel());
	}
	const auto base_lod = view.base_level * 256u;
	if (descriptor.MinLod() > base_lod) {
		view.min_lod = descriptor.MinLod() - base_lod;
	}
	view.usage = storage ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlagBits::eSampled;
	view.mapping =
	    storage || surface_format.conversion_format != Prospero::BufferFormat::kInvalid
	        ? vk::ComponentMapping {}
	        : TextureGetComponentMapping(descriptor.DstSelXYZW(), surface_format.host_to_storage);
	switch (resource.dimension) {
		case ShaderRecompiler::Decoder::ImageDimension::Dim1D:
			view.type       = vk::ImageViewType::e1D;
			view.base_layer = descriptor.BaseArray5();
			if (view.base_layer >= image_layers) {
				EXIT("texture base layer is out of bounds\n");
			}
			view.layer_count = 1;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim1DArray:
			view.type       = vk::ImageViewType::e1DArray;
			view.base_layer = descriptor.BaseArray5();
			if (view.base_layer >= image_layers) {
				EXIT("texture array base layer is out of bounds\n");
			}
			view.layer_count = image_layers - view.base_layer;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim3D:
			view.type        = vk::ImageViewType::e3D;
			view.base_layer  = 0;
			view.layer_count = 1;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DArray:
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DMsaaArray:
			view.type       = vk::ImageViewType::e2DArray;
			view.base_layer = descriptor.BaseArray5();
			if (view.base_layer >= image_layers) {
				EXIT("texture array base layer is out of bounds\n");
			}
			view.layer_count = image_layers - view.base_layer;
			break;
		case ShaderRecompiler::Decoder::ImageDimension::Dim2D:
		case ShaderRecompiler::Decoder::ImageDimension::Dim2DMsaa:
			view.type       = vk::ImageViewType::e2D;
			view.base_layer = descriptor.BaseArray5();
			if (view.base_layer >= image_layers) {
				EXIT("texture base layer is out of bounds\n");
			}
			view.layer_count = 1;
			break;
		default: EXIT("unsupported texture view dimension\n");
	}
	return view;
}

static bool ResolveTextureMipView(ImageInfo& info, uint32_t physical_levels, bool metadata,
                                  uint32_t view_levels, uint32_t& base_level) {
	if (!info.IsTiled()) {
		return false;
	}
	ImageInfo physical        = info;
	physical.resources.levels = physical_levels;
	physical.UpdateSize();
	info.UpdateSize();
	const auto same_mip = [&](uint32_t target, uint32_t source) {
		const auto& left  = physical.mip_layout[target];
		const auto& right = info.mip_layout[source];
		return left.offset == right.offset && left.size == right.size &&
		       left.pitch == right.pitch && left.height == right.height &&
		       left.tail_x == right.tail_x && left.tail_y == right.tail_y &&
		       left.surface_z == right.surface_z &&
		       physical.MipExtent(target) == info.MipExtent(source);
	};
	if (physical.first_tail_level == info.first_tail_level &&
	    physical.tiled_slice_stride == info.tiled_slice_stride &&
	    physical.data.size == info.data.size) {
		bool matches = true;
		for (uint32_t level = 0; level < physical_levels; ++level) {
			matches &= same_mip(level, level);
		}
		if (matches) {
			return true;
		}
	}
	if (metadata ||
	    (info.TransferLayers() > 1 && physical.tiled_slice_stride != info.tiled_slice_stride)) {
		return false;
	}
	// T# addresses the last mip. A view can select the same stored subresources
	// with different mip indices; inaccessible mips need no host representation.
	for (uint32_t base = 0; base + view_levels <= physical_levels; ++base) {
		bool matches = true;
		for (uint32_t i = 0; i < view_levels; ++i) {
			const auto source = base_level + i;
			const auto target = base + i;
			if (!same_mip(target, source) ||
			    (target >= physical.first_tail_level) != (source >= info.first_tail_level)) {
				matches = false;
				break;
			}
		}
		if (matches) {
			info       = std::move(physical);
			base_level = base;
			return true;
		}
	}
	return false;
}

// The descriptor -> ImageDesc half of ResolveTexture: a pure function of the image resource and
// its descriptor value (TextureDescMemo, bind-memo bit TextureDesc, caches it by exactly those).
static TextureDescEntry ComputeTextureDesc(const ShaderRecompiler::IR::ImageResource& resource,
                                           const ShaderTextureResource&               descriptor) {
	const bool storage = resource.written;
	const auto address         = Kernel::AddressFold::Fold(descriptor.Base40());
	const auto width           = static_cast<uint32_t>(descriptor.Width5()) + 1u;
	const auto height          = static_cast<uint32_t>(descriptor.Height5()) + 1u;
	const auto base_level      = descriptor.BaseLevel();
	const auto last_level      = descriptor.LastLevel();
	const auto type            = TextureType(descriptor);
	const bool multisampled    = IsMultisampledTexture(type);
	const auto max_mip         = resource.r128 ? last_level : descriptor.MaxMip();
	const auto physical_levels = multisampled ? 1u : static_cast<uint32_t>(max_mip) + 1u;
	// IMAGE_STORE addresses BASE_LEVEL; only IMAGE_STORE_MIP selects other view mips.
	const bool single_storage_mip =
	    storage && resource.mip_mode != ShaderRecompiler::IR::ImageMipMode::Dynamic;
	const auto view_levels = multisampled || single_storage_mip
	                             ? 1u
	                             : static_cast<uint32_t>(last_level - base_level) + 1u;
	auto levels =
	    multisampled ? 1u : std::max(physical_levels, base_level + view_levels);
	const auto tile       = descriptor.TileMode();
	const bool depth_tile = tile == Prospero::TileMode::kDepth;
	const bool msaa_tile  = depth_tile || tile == Prospero::TileMode::kRenderTarget;
	const bool msaa_array = type == Prospero::ImageType::kColor2DMsaaArray;
	if ((!multisampled && base_level > last_level) ||
	    (multisampled &&
	     (base_level != 0 || last_level == 0 || last_level > 3 || max_mip != last_level ||
	      !msaa_tile || (descriptor.MsaaDepth() && !depth_tile) ||
	      (!msaa_array && (descriptor.Depth() != 0 || descriptor.BaseArray5() != 0))))) {
		EXIT("unsupported texture mip view: base=%u last=%u levels=%u max=%u type=%u tile=%u "
		     "class=%u numeric=%u dimension=%u mip_mode=%u read=%d written=%d "
		     "dwords=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
		     base_level, last_level, levels, descriptor.MaxMip(),
		     static_cast<uint32_t>(descriptor.Type()), static_cast<uint32_t>(tile),
		     static_cast<uint32_t>(resource.resource_class),
		     static_cast<uint32_t>(resource.numeric_class),
		     static_cast<uint32_t>(resource.dimension), static_cast<uint32_t>(resource.mip_mode),
		     resource.read, resource.written, descriptor.fields[0], descriptor.fields[1],
		     descriptor.fields[2], descriptor.fields[3], descriptor.fields[4], descriptor.fields[5],
		     descriptor.fields[6], descriptor.fields[7]);
	}
	const auto samples = multisampled ? 1u << last_level : 1u;
	const auto depth          = static_cast<uint32_t>(descriptor.Depth()) + 1u;
	const auto format         = descriptor.Format();
	const auto surface_format = TextureGetSurfaceFormatInfo(format);
	const bool shader_conversion =
	    surface_format.conversion_format != Prospero::BufferFormat::kInvalid;
	const bool sampled_numeric_class =
	    storage || resource.numeric_class ==
	                   Prospero::SampledTextureNumericClass(Prospero::RemapTextureFormat(format));
	if (!storage && resource.resource_class == ShaderRecompiler::IR::ImageResourceClass::Sampled &&
	    !sampled_numeric_class) {
		EXIT("sampled image numeric class mismatch: numeric=%u format=%u addr=0x%016" PRIx64 "\n",
		     static_cast<uint32_t>(resource.numeric_class), static_cast<uint32_t>(format), address);
	}

	const bool    volume       = type == Prospero::ImageType::kColor3D;
	const bool    layered      = type == Prospero::ImageType::kColor1DArray ||
	                             type == Prospero::ImageType::kColor2DArray ||
	                             type == Prospero::ImageType::kColor2DMsaaArray;
	const auto    image_layers = layered ? depth : 1u;
	auto          view_base    = static_cast<uint32_t>(base_level);
	auto pixel_format = surface_format.vk_format;
	// OpImageSampleDref requires a sampled *depth* format, not a color
	// R32_SFLOAT view. 2D-array and cube shadow maps are equally valid depth
	// images in Vulkan.  Restricting this conversion to kColor2D left every
	// array/cube comparison bound as color, and depth-filtered lighting reads
	// had undefined results (KytyPS5 #1563). Match the working Chen/Jetsku
	// renderer's descriptor policy for all Vulkan depth-capable dimensions.
	if (resource.depth_compare &&
	    TextureBaseType(type) != Prospero::ImageType::kColor1D &&
	    TextureBaseType(type) != Prospero::ImageType::kColor1DArray &&
	    TextureBaseType(type) != Prospero::ImageType::kColor3D) {
		if (const auto* depth_format = FindGuestDepthFormatPolicy(format)) {
			pixel_format = depth_format->depth_attachment_format;
		}
	}
	const auto raw_sint_format = ShaderRecompiler::IR::RawSignedStorageFormat(resource, format);
	const auto storage_view_format = resource.atomic64 ? vk::Format::eR64Uint
	                                 : storage && resource.atomic ? vk::Format::eR32Uint
	                                 : raw_sint_format != Prospero::BufferFormat::kInvalid
	                                     ? VulkanFormat(raw_sint_format)
	                                     : SrgbStorageViewFormat(pixel_format);
	const auto view_format         = storage && storage_view_format != vk::Format::eUndefined
	                                     ? storage_view_format
	                                     : pixel_format;
	const auto block_bytes = Prospero::BlockCompressedBytesPerBlock(format);
	// BC textures cannot carry delta-colour compression; MetaAddr is
	// undefined when a sampled BC descriptor retains COMPRESSION_EN.
	const bool meta_compress = block_bytes == 0 && !resource.r128 && descriptor.MetaCompress();
	TextureCache::ImageDesc desc {};
	desc.info.data         = {address, 0};
	desc.info.pixel_format = pixel_format;
	desc.info.guest_format = format;
	desc.info.type         = TextureBaseType(type);
	desc.info.extent       = {width, height, volume ? depth : 1u};
	desc.info.resources    = {levels, image_layers};
	desc.info.bytes_per_block =
	    block_bytes != 0 ? block_bytes : Prospero::NumBytesPerElement(format);
	desc.info.samples   = samples;
	desc.info.tile_mode = tile;
	if (meta_compress && tile != Prospero::TileMode::kDepth) {
		desc.info.metadata.kind = ImageMetadataKind::Dcc;
	}
	if (levels > physical_levels) {
		if (!ResolveTextureMipView(desc.info, physical_levels,
		                           meta_compress, view_levels,
		                           view_base)) {
			EXIT("unsupported texture mip view changes physical layout: base=%u last=%u max=%u "
			     "extent=%ux%ux%u tile=%u\n",
			     base_level, last_level, max_mip, width, height, depth,
			     static_cast<uint32_t>(tile));
		}
	} else {
		desc.info.UpdateSize();
	}
	const auto alignment = desc.info.DataAlignment();
	if (desc.info.data.size == 0 || alignment == 0 ||
	    (address & (static_cast<uint64_t>(alignment) - 1u)) != 0) {
		// #745 reached this existing guard after the causal capture had closed.
		// Preserve the failing operands; do not replace the descriptor or relax
		// the layout contract to hide a separate, unclassified failure.
		std::array<uint32_t, 8> raw {};
		std::memcpy(raw.data(), &descriptor, std::min(sizeof(raw), sizeof(descriptor)));
		Log::WriteToConsoleAndLog(fmt::format(
		    "[TEXTURE_LAYOUT_FAILURE] address=0x{:x} bytes={} alignment={} "
		    "extent={}x{}x{} levels={} physical_levels={} layers={} "
		    "format={} type={} tile={} samples={} storage={} "
		    "descriptor={:08x}/{:08x}/{:08x}/{:08x}/{:08x}/{:08x}/{:08x}/{:08x}\n",
		    address, desc.info.data.size, alignment, width, height, depth,
		    levels, physical_levels, image_layers, static_cast<uint32_t>(format),
		    static_cast<uint32_t>(type), static_cast<uint32_t>(tile), samples, storage,
		    raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7]));
	}
	EXIT_NOT_IMPLEMENTED(desc.info.data.size == 0 || alignment == 0 ||
	                     (address & (static_cast<uint64_t>(alignment) - 1u)) != 0);
	if (storage) {
		ValidateStorageTexture(resource, descriptor, desc.info.data.size);
	}
	if (meta_compress && tile != Prospero::TileMode::kDepth) {
		TileSizeAlign metadata_size {};
		(void)TileGetDccSize(width, height, volume ? depth : image_layers,
		                     desc.info.bytes_per_block, physical_levels, tile, metadata_size,
		                     std::countr_zero(samples));
		desc.info.metadata.range         = {Kernel::AddressFold::Fold(descriptor.MetaAddr() << 8u),
		                                    metadata_size.size};
		desc.info.metadata.dcc_alpha_msb = descriptor.DccAlphaPos();
	}
	desc.view_info = TextureViewInfo(resource, descriptor, view_format, surface_format, storage,
	                                 view_levels, desc.info.resources.layers);
	desc.view_info.base_level = view_base;
	desc.type = storage ? TextureCache::BindingType::Storage : TextureCache::BindingType::Texture;
	return {.desc = std::move(desc), .shader_conversion = shader_conversion,
	        .pixel_format = pixel_format, .view_format = view_format};
}

bool LiveTableImageWriteDisjoint(const ShaderRecompiler::IR::ImageResource& resource,
    const ShaderRecompiler::IR::DescriptorValue& value,
    const ProducerSamplerDomain::LiveTable& table) {
    if (value.dword_count != 8 || !table.writer) return false;
    const auto d = DecodeNativeDescriptor<ShaderTextureResource>(value);
    if (d.IsNull()) return true;
    if (!resource.written || !IsSupportedStorageImageResource(resource) ||
        !IsSupportedStorageTextureDescriptor(resource, d) ||
        !IsCanonicalTextureEncoding(d, resource.r128)) return false;
    // ComputeTextureDesc is the renderer's own mip/layer/tile-layout decoder.
    // Restrict the preflight to actual, validated storage descriptors with a
    // physical mip chain; malformed or aliasing cases stay authoritative.
    if (!resource.r128 && d.LastLevel() > d.MaxMip()) return false;
    const auto entry = ComputeTextureDesc(resource, d);
    const auto& info = entry.desc.info;
    uint64_t address = 0;
    const uint64_t bytes = uint64_t(table.words) * sizeof(uint32_t);
    if (!Kernel::AddressFold::FoldSpan(table.address, bytes, &address)) return false;
    const auto disjoint = [&](const GuestRange& range) {
        return range.Empty() || (range.address < address
            ? range.size <= address - range.address
            : range.address - address >= bytes);
    };
    return info.data.size != 0 && disjoint(info.data) && disjoint(info.stencil) &&
        disjoint(info.metadata.range);
}

const char* DeferredDsCounterRefusal(RenderContext& context,
        const ShaderRecompiler::IR::CompiledShaderInfo& program,
        const ShaderRecompiler::IR::ResourceSnapshot& snapshot,uint64_t counter) {
    using namespace ShaderRecompiler::IR;
    using CounterRange=DemonsCounterGate::Range;
    using DemonsCounterGate::Overlaps;
    auto& cache=context.GetBufferCache();auto& images=context.GetTextureCache();
    if(program.shader_hash!=DemonsCounterGate::Shader||program.stage!=ShaderType::Compute||program.has_address_writes||
       program.info.bda_writes||program.info.uses_dma||program.info.uses_gds||
       snapshot.native_srt||!snapshot.bindless_heaps.empty()||
       snapshot.uniform_fill.kind!=UniformFillKind::None||
       snapshot.buffers.size()!=program.info.buffers.size()||snapshot.images.size()!=program.info.images.size())
        return "unsupported_program";
    counter=Kernel::AddressFold::Fold(counter);
    bool counter_bound=false;
    const auto overlaps_read=[&](CounterRange range){
        for(auto [address,size]:snapshot.specialization_reads)
            if(Overlaps(range,{Kernel::AddressFold::Fold(address),size}))return true;
        return false;
    };
    std::vector<CounterRange> buffer_ranges;
    for(size_t i=0;i<program.info.buffers.size();++i){
        const auto& b=program.info.buffers[i];
        if(b.descriptor_index==UINT32_MAX)continue;
        if(b.indirect_root!=BufferResource::NoIndirectBuffer||!b.indirect_resources.empty()||
           b.image_alias!=BufferResource::NoImageAlias||snapshot.buffers[i].dword_count!=4)
            return "buffer_layout";
        const auto d=DecodeNativeDescriptor<ShaderBufferResource>(snapshot.buffers[i]);
        const auto address=Kernel::AddressFold::Fold(d.Base48());auto size=d.GetSize();
        if(size&&d.Stride()==0&&d.OutOfBounds()==2&&!b.scalar)
            size=std::max(size,uint64_t{b.max_byte_extent});
        if(!address||!size)continue; // exactly the already validated null binding
        const CounterRange range{address,size};
        if(!range.Valid()||d.Type()!=0||d.NumRecords()==UINT32_MAX||size>256ull*1024*1024||
           !Libs::LibKernel::Memory::IsMappedRange(d.Base48(),size)||
           cache.HasPendingBackingPublication(address,size)||images.HasCachedImageOverlap(address,size))
            return "buffer_range";
        if(b.source==0&&b.scalar&&!b.written&&address<=UINT64_MAX-4&&address+4==counter&&range.Contains(counter,4))
            counter_bound=true;
        if(b.written&&(!cache.CanPreserveDeferredBuffer(address,size)||overlaps_read(range)))
            return "buffer_write_owner";
        buffer_ranges.push_back(range);
    }
    if(!counter_bound)return "counter_binding";
    for(size_t i=0;i<program.info.images.size();++i){
        const auto& resource=program.info.images[i];
        if(resource.bindless||resource.indirect_root!=ImageResource::NoIndirectImage||
           !resource.indirect_resources.empty()||snapshot.images[i].dword_count!=8)
            return "image_layout";
        const auto d=DecodeNativeDescriptor<ShaderTextureResource>(snapshot.images[i]);
        if(d.IsNull())continue;
        // All descriptor bits and the compiled specialization were matched
        // before calling this routine: the normal descriptor decoder already
        // validated them. It performs no cache mutation.
        const auto entry=ComputeTextureDesc(resource,d);
        const auto& desc=entry.desc;
        const CounterRange range{desc.info.data.address,desc.info.data.size};
        if(!range.Valid())return "image_invalid_range";
        if(const auto* refusal=images.DeferredImageRefusal(desc,entry.shader_conversion)){
            static thread_local unsigned reports=0;
            const auto n = ++reports;
            if(n<=16 || (n & (n-1))==0)Log::WriteToConsoleAndLog(fmt::format(
                "[DS_COUNTER_IMAGE] index={} address=0x{:x} bytes={} storage={} format={} exact={} reason={}\n",
                i,range.address,range.bytes,resource.written,static_cast<uint32_t>(desc.info.pixel_format),
                entry.shader_conversion,refusal));
            return refusal;
        }
        if(resource.written&&(overlaps_read(range)||std::ranges::any_of(buffer_ranges,[&](auto b){return Overlaps(range,b);})))
            return "image_write_alias";
    }
    return nullptr;
}

TextureBinding RenderExecutor::ResolveTexture(const ShaderRecompiler::IR::ImageResource&   resource,
                                              const ShaderRecompiler::IR::DescriptorValue& value,
                                              TextureDescMemo::Slot*                      slot) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Images);
	// A null comparison mask must never leak into another image or game.
	struct ResetNullDepthCompare {
		~ResetNullDepthCompare() { SetNullCompareFuncs(0u); }
	} reset_null_depth_compare;
	if (resource.atomic64 && !m_context.GetGraphics().shader_image_int64_atomics_enabled) {
		EXIT("64-bit image atomics require shaderImageInt64Atomics\n");
	}
	auto descriptor = DecodeNativeDescriptor<ShaderTextureResource>(value);
	const bool storage = resource.written;
	if (storage) {
		ValidateStorageImageResource(resource);
	}

	auto& texture_cache = m_context.GetTextureCache();
	if (descriptor.IsNull()) {
		if (m_context.GetGraphics().optional_features.null_descriptor &&
		    !resource.depth_compare) {
			return {.layout = vk::ImageLayout::eGeneral};
		}
		auto       desc = NullTextureDesc(resource, storage ? TextureCache::BindingType::Storage
		                                                    : TextureCache::BindingType::Texture);
		const auto id   = texture_cache.FindImage(desc);
		return {.image_id = id, .desc = std::move(desc), .placeholder = true};
	}

	TextureDescEntry        computed;
	const TextureDescEntry* entry = slot != nullptr ? TextureDescMemo::Find(*slot, resource, value) : nullptr;
	if (entry == nullptr) {
		computed = ComputeTextureDesc(resource, descriptor);
		entry    = slot != nullptr ? &TextureDescMemo::Store(*slot, resource, value, std::move(computed))
		                           : &computed;
	}
	auto       desc               = entry->desc;
	const bool shader_conversion  = entry->shader_conversion;
	const auto pixel_format       = entry->pixel_format;
	const auto view_format        = entry->view_format;

	static const bool memo_owner = [] {
		const char* v = std::getenv("KYTY_DS_IMAGE_OWNER_MEMO");
		return v && v[0] == '1' && v[1] == '\0';
	}();
	// View placement and competing GPU writers still go through the full
	// lookup. This also keeps storage, stencil and depth out of the memo.
	auto* owner = memo_owner && slot && !storage && !desc.info.IsDepth() && !desc.info.HasStencil()
	    ? &slot->owner : nullptr;
	auto       id                  = texture_cache.FindImage(desc, shader_conversion, owner);
	auto*      image               = &texture_cache.GetImage(id);
	const bool stencil_association = static_cast<bool>(image->depth_id);
	if (stencil_association) {
		if (!storage) {
			// The guest view is relative to the stencil plane, while the native
			// view is relative to the entire depth/stencil attachment.
			const auto& plane = image->stencil_subresources;
			desc.view_info.base_level += plane.base_level;
			desc.view_info.base_layer += plane.base_layer;
			desc.view_info.aspect = vk::ImageAspectFlagBits::eStencil;
		}
		id = image->depth_id;
	} else if (image->info.IsDepth()) {
		if (storage) {
			EXIT("depth target cannot be bound as a storage image\n");
		}
		ValidateSampledDepthBinding(resource, descriptor, *image, pixel_format,
		                            desc.info.data.size);
	} else if (storage) {
		ValidateStorageColorView(image->info.pixel_format, view_format, descriptor.DstSelXYZW());
	} else {
		(void)SelectSampledColorView(image->info.pixel_format, pixel_format,
		                             descriptor.DstSelXYZW());
	}
	return {id, nullptr, std::move(desc)};
}

static vk::Sampler NativeSampler(RenderContext&                       context,
                                 const ShaderRecompiler::IR::CompiledShaderInfo& program,
                                 uint32_t index,
                                 const ShaderRecompiler::IR::DescriptorValue& value) {
	auto        descriptor = DecodeNativeDescriptor<ShaderSamplerResource>(value);
	const auto& sampler = program.info.samplers[index];
	if (!sampler.depth_compare) {
		descriptor.fields[0] &= ~(0x7u << 12u);
	}
	if (sampler.force_point_filtering) {
		descriptor.SetPointFiltering();
	}
	return context.GetSamplerCache().GetSampler(descriptor, sampler.integer_border,
	                                            sampler.depth_compare);
}

static vk::DescriptorBufferInfo NativeUpload(RenderContext&            context,
                                             std::span<const uint32_t> data,
                                             MetadataUploadReuse& reuse) {
	EXIT_IF(data.empty());
	auto& scheduler = context.GetCommandScheduler();
	auto& command_buffer = scheduler.Current();
	EXIT_IF(command_buffer.IsInvalid());
	auto& buffer = context.GetBufferCache().GetUtilityBuffer(MemoryUsage::Stream);
	static const bool exact_srt = [] {
		const char* value = std::getenv("KYTY_DS_SRT_EXACT");
		return value && std::strcmp(value, "1") == 0;
	}();
	uint64_t reused_offset;
	if (exact_srt && reuse.Find(scheduler.CurrentTick(), data, reused_offset)) {
		UfcPerf::NoteFastPath(UfcPerf::FastPath::MetadataUploadReused);
		return {buffer.Handle(), reused_offset, data.size_bytes()};
	}
	const auto offset = buffer.Copy(data.data(), data.size_bytes(), 256);
	// A ring wrap can submit during Copy. Record the allocation's final tick.
	if (exact_srt) reuse.Remember(scheduler.CurrentTick(), data, offset);
	return {buffer.Handle(), offset, data.size_bytes()};
}

void RenderExecutor::BindImage(ImageId id, bool storage) {
	if (!id) {
		return;
	}
	auto& image = m_context.GetTextureCache().GetImage(id);
	if (image.info.data.Empty()) {
		return;
	}
	if (image.binding.is_bound) {
		image.binding.force_general |= image.binding.shader_write != storage;
	}
	image.binding.is_bound = true;
	image.binding.shader_write |= storage;
	m_bound_images.push_back(id);
}

void RenderExecutor::BindRenderTarget(ImageId id) {
	auto& image             = m_context.GetTextureCache().GetImage(id);
	image.binding.is_target = true;
	m_bound_images.push_back(id);
}

void RenderExecutor::ResetBindings() {
	for (const auto id: m_bound_images) {
		if (auto* image = m_context.GetTextureCache().m_slot_images.try_get(id); image != nullptr) {
			image->binding = {};
		}
	}
	m_bound_images.clear();
	m_pass_scaled = false;
}

static uint32_t BindlessBindingFor(const ShaderRecompiler::IR::ImageResource& resource) {
	using ShaderRecompiler::Decoder::ImageDimension;
	if (resource.cube) {
		return ShaderRecompiler::IR::BindlessImagesCube;
	}
	if (resource.dimension == ImageDimension::Dim3D) {
		return ShaderRecompiler::IR::BindlessImages3D;
	}
	if (resource.dimension == ImageDimension::Dim2DArray ||
	    resource.dimension == ImageDimension::Dim2DMsaaArray) {
		return ShaderRecompiler::IR::BindlessImages2DArray;
	}
	return ShaderRecompiler::IR::BindlessImages2D;
}

// A heap entry the bindless array of this binding can hold: a float-sampled, single-sample
// texture of a matching shape. Anything else stays the placeholder rather than reaching
// ResolveTexture, which exits on descriptors a draw would never bind that way.
static bool BindlessCompatible(const ShaderTextureResource& descriptor, uint32_t binding) {
	if (descriptor.IsNull() ||
	    Prospero::SampledTextureNumericClass(descriptor.Format()) !=
	        Prospero::TextureNumericClass::Float) {
		return false;
	}
	switch (descriptor.Type()) {
		case Prospero::ImageType::kColor2D:
			return binding == ShaderRecompiler::IR::BindlessImages2D ||
			       binding == ShaderRecompiler::IR::BindlessImages2DArray;
		case Prospero::ImageType::kColor2DArray:
			return binding == ShaderRecompiler::IR::BindlessImages2D ||
			       binding == ShaderRecompiler::IR::BindlessImages2DArray;
		case Prospero::ImageType::kCube: return binding == ShaderRecompiler::IR::BindlessImagesCube;
		case Prospero::ImageType::kColor3D: return binding == ShaderRecompiler::IR::BindlessImages3D;
		default: return false;
	}
}

bool RenderExecutor::ResolveBindlessKey(BindlessTable::Heap& heap, uint32_t key) {
	auto&                                 table = m_context.GetBindlessTable();
	ShaderRecompiler::IR::DescriptorValue value {};
	value.dword_count  = 8u;
	const auto address = heap.base + heap.table_offset + static_cast<uint64_t>(key) * 32u;
	heap.settled[key]  = 1;
	heap.descriptors[key] = {};
	if (!Libs::LibKernel::Memory::TryReadBacking(address, value.dwords.data(), 32u)) {
		table.SetTranslation(heap, key, 0u);
		return false;
	}
	std::copy_n(value.dwords.data(), 8, heap.descriptors[key].begin());
	const auto descriptor = DecodeNativeDescriptor<ShaderTextureResource>(value);
	if (!BindlessCompatible(descriptor, heap.binding)) {
		table.SetTranslation(heap, key, 0u);
		return false;
	}
	auto binding = ResolveTexture(heap.resource, value);
	auto& texture_cache = m_context.GetTextureCache();
	auto* image = texture_cache.m_slot_images.try_get(binding.image_id);
	if (image == nullptr || image->info.data.Empty()) {
		// A valid guest T# may be ready before its host texture. Revisit it on
		// the next revalidation pass instead of locking an unchanged T# to null.
		heap.descriptors[key] = {};
		table.SetTranslation(heap, key, 0u);
		return false;
	}
	BindImage(binding.image_id, false);
	const auto view = texture_cache.FindTexture(binding.image_id, binding.desc);
	image           = texture_cache.m_slot_images.try_get(binding.image_id);
	const auto slot = table.AllocateSlot(heap.binding);
	if (image == nullptr || view == nullptr || slot == 0) {
		// Host view creation/slot availability can fail transiently; a future
		// revalidation pass must retry without requiring a guest descriptor rewrite.
		heap.descriptors[key] = {};
		table.SetTranslation(heap, key, 0u);
		return false;
	}
	const auto layout = image->info.IsDepth() ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
	                                          : vk::ImageLayout::eShaderReadOnlyOptimal;
	table.WriteSlot(heap.binding, slot, view, layout);
	heap.slots[key]         = slot;
	heap.images[key]        = binding.image_id;
	image->bindless_pinned  = true;
	// On Android plain sampled images have no ImageUsage::texture bit;
	// bindless_pinned guards their lifetime and the revalidation refreshes LRU.
	heap.resolved.push_back(binding.image_id);
	table.AddImageReference(binding.image_id, heap, key);
	table.SetTranslation(heap, key, slot);
	return true;
}

uint32_t RenderExecutor::RevalidateBindlessKeys(uint32_t budget) {
	// From Senaxx 0563e10e. The guest rewrites heap entries as it streams textures out and others
	// in. A key settled from the old T# kept sampling the old texture and kept it pinned in the
	// texture cache for the rest of the run (Senaxx: 14-21 keys, 44-65 MB in the jungle). Each
	// frame a window of every heap is read in one go and compared; a changed key is settled again
	// into a new slot, and an image no key refers to any more is unpinned so the cache can collect
	// it. A heap of 64 Ki keys is covered in 32 frames.
	constexpr uint32_t Window        = 2048;
	auto&              table         = m_context.GetBindlessTable();
	auto&              texture_cache = m_context.GetTextureCache();
	uint32_t           resolved      = 0;
	for (auto& heap: table.Heaps()) {
		const auto keys = static_cast<uint32_t>(heap.settled.size());
		if (keys == 0) {
			continue;
		}
		const uint32_t begin = heap.revalidate_cursor < keys ? heap.revalidate_cursor : 0u;
		const uint32_t count = std::min(Window, keys - begin);
		m_bindless_window.resize(count);
		const auto address  = heap.base + heap.table_offset + static_cast<uint64_t>(begin) * 32u;
		const bool readable = Libs::LibKernel::Memory::TryReadBacking(
		    address, m_bindless_window.data(), static_cast<uint64_t>(count) * 32u);
		uint32_t next = begin + count;
		for (uint32_t i = 0; readable && i < count; i++) {
			const auto key = begin + i;
			if (heap.settled[key] == 0 || heap.descriptors[key] == m_bindless_window[i]) {
				continue;
			}
			if (resolved >= budget) {
				next = key; // look at it again next frame
				break;
			}
			const auto old_image = heap.images[key];
			if (table.ReleaseKey(heap, key)) {
				if (auto* image = texture_cache.m_slot_images.try_get(old_image);
                    image != nullptr && image->bindless_pinned) {
                    image->bindless_pinned = false;
                }
			}
			resolved += ResolveBindlessKey(heap, key) ? 1u : 0u;
		}
		heap.revalidate_cursor = next >= keys ? 0u : next;
	}
	return resolved;
}

void RenderExecutor::ResolveBindlessRequests() {
	const auto frame = static_cast<int64_t>(m_context.GetGpu().GetFrameNum());
	if (frame == m_bindless_frame) {
		return;
	}
	auto& table     = m_context.GetBindlessTable();
	auto& scheduler = m_context.GetCommandScheduler();
	// The flags come from a snapshot recorded in an earlier frame. Until the GPU has executed
	// it, check again at the next bindless draw instead of waiting.
	if (table.SnapshotRecorded() && !table.SnapshotReady(scheduler)) {
		return;
	}
	m_bindless_frame = frame;
	m_context.GetBindlessTable().DrainWatchdogReports(frame);
	if (!table.SnapshotRecorded()) {
		table.RecordFeedbackSnapshot(scheduler);
		return;
	}
	table.ConsumeSnapshot();
	// Each texture may upload and detile; spread first sight of a scene over a few frames.
	constexpr uint32_t Budget   = 128;
	// KYTY_BINDLESS_REVALIDATE=0 (live, default 1) leaves changed heap entries settled.
	uint32_t resolved = RevalidateBindlessKeys(Budget);
	m_bindless_used.clear();
	for (auto& heap: m_context.GetBindlessTable().Heaps()) {
		m_bindless_requests.clear();
		m_context.GetBindlessTable().TakeRequests(heap, m_bindless_requests, m_bindless_used);
		for (const auto key: m_bindless_requests) {
			if (heap.settled[key] != 0) {
				continue;
			}
			if (resolved >= Budget) {
				break; // still pending: the next frame flags it again
			}
			resolved += ResolveBindlessKey(heap, key) ? 1u : 0u;
		}
	}
	// Shaders sampled these since the last snapshot; draws never bind them, so this is the only
	// place their age in the texture cache is refreshed.
	for (const auto id: m_bindless_used) {
        if (auto* image = m_context.GetTextureCache().m_slot_images.try_get(id);
            image != nullptr && image->registered) {
            (void)m_context.GetTextureCache().GetImage(id);
        }
    }
	table.RecordFeedbackSnapshot(scheduler);
}

// Bindless samplers: the S# records of each sampler heap a draw indexes are mirrored into the
// sampler array of set 1, once per frame per heap, and the shader gets the region base and record
// count. Keys outside it, and heaps that cannot be read, use the default sampler in slot 0.
void RenderExecutor::PrepareBindlessHeaps(const ShaderStageRuntime& runtime,
                                          PreparedBindings& prepared) {
	prepared.bindless_patches.clear();
	prepared.bindless_heaps.clear();
	const auto& program  = *runtime.program;
	const auto& snapshot = *runtime.resources;
	auto&       table    = m_context.GetBindlessTable();
	if (snapshot.bindless_heaps.empty() ||
	    !table.Enabled()) {
		return;
	}
	if (snapshot.bindless_heaps.empty()) {
		return;
	}
	ResolveBindlessRequests();
	for (const auto& use: snapshot.bindless_heaps) {
		if (use.image >= program.info.images.size()) {
			continue;
		}
		const auto& resource = program.info.images[use.image];
		const uint64_t span  = use.size > use.table_offset ? use.size - use.table_offset : 0;
		const auto entries   = static_cast<uint32_t>(std::min<uint64_t>(span / 32u, 1u << 18u));
		auto* heap = table.FindOrCreateHeap(use.base, use.table_offset, BindlessBindingFor(resource),
		                                    entries, resource);
		if (heap == nullptr) {
			continue; // region 0, count 0: every key samples the placeholder
		}
		prepared.bindless_patches.push_back(
		    {use.mapping_offset, heap->region, std::min(entries, heap->entries)});
		prepared.bindless_heaps.push_back(heap);
	}
}

void RenderExecutor::PrepareBindings(const ShaderStageRuntime& runtime,
                                     PreparedBindings& prepared) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Descriptors);
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(!runtime);
	const auto& program  = *runtime.program;
	const auto& snapshot = *runtime.resources;
	prepared.runtime = &runtime;
	prepared.gds = {nullptr, 0, VK_WHOLE_SIZE};
	prepared.flattened_srt = {};
	prepared.shader_data_buffer = {};
	prepared.shared_memory = {};
	prepared.images.resize(program.info.images.size());
	prepared.samplers.clear();
	prepared.shader_data.clear();
	auto* slots = (BindMemo::Bits() & BindMemo::TextureDesc) != 0
	                  ? m_texture_desc_memo.SlotsFor(&program, program.info.images.size()).data()
	                  : nullptr;
	for (uint32_t i = 0; i < program.info.images.size(); i++) {
        if (program.info.images[i].bindless) {
            prepared.images[i] = {}; // no static descriptor: shared dynamic set1
            continue;
        }
		SetNullCompareFuncs(NullDepthCompareFuncs(program, snapshot, i));
		auto binding = ResolveTexture(program.info.images[i], snapshot.images[i],
		                              slots != nullptr ? &slots[i] : nullptr);
		BindImage(binding.image_id, binding.desc.type == TextureCache::BindingType::Storage);
		binding.mip_views.swap(prepared.images[i].mip_views);
		binding.mip_views.clear();
		prepared.images[i] = std::move(binding);
	}
	prepared.samplers.reserve(program.info.samplers.size());
	for (uint32_t i = 0; i < program.info.samplers.size(); i++) {
		prepared.samplers.push_back(NativeSampler(
		    m_context, program, i, snapshot.samplers[program.info.samplers[i].snapshot_index]));
	}
	PrepareBindlessHeaps(runtime, prepared);
	prepared.shader_data.reserve(program.bindings.ShaderDataDwords());
	for (const auto reg: program.info.user_data_registers) {
		prepared.shader_data.push_back(snapshot.user_data[reg - program.user_data_base]);
	}
	prepared.shader_data.resize(program.bindings.ShaderDataDwords());
	if (program.bindings.descriptor_counts[static_cast<size_t>(BindingKind::Gds)] != 0) {
		prepared.gds.buffer = m_context.GetBufferCache().GetGdsBuffer()->Handle();
	}
	RtTrace::OnStageBindings(program.shader_hash, program.stage, prepared.images);
}

void RenderExecutor::FindBuffers(std::span<PreparedBindings* const> stages) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Buffers);
	KYTY_PROFILER_FUNCTION();
	auto& cache = m_context.GetBufferCache();
	for (auto* stage: stages) {
		auto& prepared = *stage;
		EXIT_IF(prepared.runtime == nullptr || !*prepared.runtime);
		const auto& program  = *prepared.runtime->program;
		const auto& snapshot = *prepared.runtime->resources;
		const auto& layout = program.bindings;
		prepared.buffer_sources.resize(layout.BufferSlotCount());
		if (layout.BufferSlotCount() == 0) {
			continue;
		}
		for (uint32_t resource = 0; resource < program.info.buffers.size(); ++resource) {
			const auto& metadata = program.info.buffers[resource];
			if (metadata.descriptor_index == UINT32_MAX) continue;
			auto& source = prepared.buffer_sources[metadata.descriptor_index];
			const auto descriptor = DecodeNativeDescriptor<ShaderBufferResource>(snapshot.buffers[resource]);
			const auto address = Kernel::AddressFold::Fold(descriptor.Base48());
			auto size = descriptor.GetSize();
			if (size != 0 && descriptor.Stride() == 0 && descriptor.OutOfBounds() == 2 &&
			    !metadata.scalar) {
				// OOB_SELECT=2 only tests NumRecords != 0; a zero-stride fetch
				// still needs its full payload when NumRecords is smaller than it.
				size = std::max(size, uint64_t {metadata.max_byte_extent});
			}
			if (address == 0 || size == 0) {
				source = {};
				continue;
			}
			if (descriptor.NumRecords() == UINT32_MAX) {
				if (program.info.buffers[resource].written) {
					// Sentinel write ranges end before tables captured by any bound stage.
					for (const auto* reader: stages) {
						for (const auto [read_address, read_size]: reader->runtime->resources->specialization_reads) {
							if (read_size == 0) continue;
							if (read_address > address) {
								size = std::min(size, read_address - address);
							} else if (address - read_address < read_size) {
								EXIT("scalar resource reads overlap a shader buffer write\n");
							}
						}
					}
				}
				//  PPSA15246
				const auto& graphics = m_context.GetGraphics();
				const auto  limit =
				    uint64_t {graphics.GetPhysicalDeviceProperties().limits.maxStorageBufferRange} -
				    (graphics.StorageMinAlignment() - 1);
				size = std::min({size, uint64_t {256} * 1024 * 1024, limit});
			}
			// Finite GPU descriptors can span sparse PRT holes; clamp only oversized/sentinel ranges.
			if (size >= (uint64_t {1} << 30u) || descriptor.NumRecords() == UINT32_MAX) {
				size = Libs::LibKernel::Memory::ClampRangeSize(address, size);
			}
			// Demon's Souls light-list and G-buffer compute stages can read an address
			// as a shader buffer after a previous pass wrote it as an image.
			// The buffer's dirty-page ledger does not represent image ownership:
			// without publication FindBuffer/ObtainBuffer can bind stale GPU bytes.
			// Publish only real GPU-modified, downloadable image aliases through
			// TextureCache's existing GPU->GPU detile/copy path, before discovering
			// any buffer. Never fabricate values or substitute a null descriptor.
			// Large sentinel/segmented views cannot be one image and should not
			// cause a scan across the whole guest address space.
			static const bool ds_shader_buffer_alias = [] {
				const char* env = std::getenv("KYTY_DS_SHADER_BUFFER_IMAGE_ALIAS");
				return env && env[0] == '1' && env[1] == '\0';
			}();
			// The existing read-only publication is also required before a
			// *writable* SSBO takes over part of a GPU-authored image. A
			// write-only binding need not start at the same guest base:
			// InvalidateMemoryFromGPU only transfers whole-base owners,
			// so without publication a partial shader store can later be
			// hidden by the stale native image. The publication is an
			// in-order GPU image->buffer copy, not a host readback, and
			// refuses ambiguous/dirty/unsupported aliases. It precedes
			// FindBuffer and the eventual writable buffer bind.
			if (ds_shader_buffer_alias && (metadata.read || metadata.written) &&
			    descriptor.NumRecords() != UINT32_MAX &&
			    size <= (uint64_t {256} << 20u) &&
			    m_context.GetTextureCache().IsRegionGpuModified(address, size) &&
			    ((DemonsPcRenderParity::Enabled() && m_context.GetTextureCache().PublishGpuImagesForBufferAccess(address,size)) ||
			     m_context.GetTextureCache().PublishGpuImageForIndirectArgs(address, size))) {
				static std::atomic_uint32_t published {0};
				const auto n = published.fetch_add(1u, std::memory_order_relaxed);
				if (n < 16u || (n & 4095u) == 4095u) {
					LOGF("[DS_BUFFER_IMAGE_ALIAS] shader=0x%016" PRIx64
					     " addr=0x%016" PRIx64 " bytes=%" PRIu64
					     " published=%u read=%u written=%u\n",
					     program.shader_hash, address, size, n + 1u,
					     metadata.read ? 1u : 0u, metadata.written ? 1u : 0u);
				}
			}
			// A segmented shader needs distinct descriptor bindings, not a single multi-GiB
			// GPU allocation. Defer lookup for page-aligned large ranges: RebindBuffers
			// materializes each already-declared chunk separately, preserving the exact
			// shader-visible address range and allowing the cache to retire chunks.
			const bool split_chunks =
			    metadata.chunk_count > 1 && metadata.chunk_bytes >= BufferCache::CACHING_PAGESIZE &&
			    metadata.chunk_bytes % BufferCache::CACHING_PAGESIZE == 0 &&
			    address % BufferCache::CACHING_PAGESIZE == 0 && size > metadata.chunk_bytes;
			source = {address, size, split_chunks ? BufferId {} : cache.FindBuffer(address, size)};
		}
	}
}

void RenderExecutor::RebindBuffers(PreparedBindings& prepared) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Buffers);
	KYTY_PROFILER_FUNCTION();
	prepared.write_preparation_tick = BufferCache::ShaderWriteRetickEnabled()
	    ? m_context.GetCommandScheduler().CurrentTick() : UINT64_MAX;
	EXIT_IF(prepared.runtime == nullptr || !*prepared.runtime);
	const auto& program   = *prepared.runtime->program;
	const auto& snapshot  = *prepared.runtime->resources;
	const auto& layout    = program.bindings;
	EXIT_IF(prepared.buffer_sources.size() != layout.BufferSlotCount());

	prepared.buffers.resize(layout.BufferSlotCount());
	EXIT_IF(prepared.shader_data.size() != layout.ShaderDataDwords());
	std::fill(prepared.shader_data.begin() + layout.memory_offset_dword,
	          prepared.shader_data.end(), 0);
	auto pack_memory_offset = [&](uint32_t index, uint32_t offset) {
		const auto dword = layout.memory_offset_dword + index / 4u;
		const auto shift = (index % 4u) * 8u;
		prepared.shader_data[dword] |= offset << shift;
	};
	for (const auto& resource: program.info.buffers) {
		const auto index = resource.descriptor_index;
		if (index == UINT32_MAX) continue;
		const auto& source = prepared.buffer_sources[index];
		// This path avoids creating one 2.67-GiB VkBuffer for Wolverine's three
		// 1-GiB SSBO descriptor slots. It is restricted to page-aligned chunks:
		// the page-granularity cache would otherwise merge adjacent, overlapping
		// allocations back into one giant buffer. All shader-visible bytes remain
		// bound; this is not a blind clamp or a skipped draw.
		const bool split_chunks =
		    source.address != 0 && source.size > resource.chunk_bytes &&
		    resource.chunk_count > 1 &&
		    resource.chunk_bytes >= BufferCache::CACHING_PAGESIZE &&
		    resource.chunk_bytes % BufferCache::CACHING_PAGESIZE == 0 &&
		    source.address % BufferCache::CACHING_PAGESIZE == 0;
		if (split_chunks) {
			if (source.size > UINT32_MAX ||
			    source.size > uint64_t {resource.chunk_bytes} * resource.chunk_count) {
				EXIT("segmented storage buffer range exceeds declared shader chunks\\n");
			}
			prepared.shader_data[layout.BufferLengthDword() + index] =
			    static_cast<uint32_t>(source.size);
			auto& cache = m_context.GetBufferCache();
			for (uint32_t chunk = 0; chunk < resource.chunk_count; ++chunk) {
				const uint64_t begin = uint64_t {chunk} * resource.chunk_bytes;
				if (begin >= source.size) {
					prepared.buffers[index + chunk] = {
					    cache.GetBuffer(NULL_BUFFER_ID).Handle(), 0, 16};
					continue;
				}
				const uint64_t address = source.address + begin;
				const uint64_t bytes = std::min<uint64_t>(resource.chunk_bytes, source.size - begin);
				PreparedBindings::BufferSource slice {address, bytes, cache.FindBuffer(address, bytes)};
				uint32_t adjustment = 0;
				const auto native_chunk = NativeStorageBuffer(m_context, slice, resource, adjustment);
				if (adjustment != 0 || native_chunk.range != bytes) {
					EXIT("segmented storage buffer chunk alignment changed unexpectedly\\n");
				}
				prepared.buffers[index + chunk] = native_chunk;
			}
			static std::atomic<uint32_t> reported {0};
			if (reported.fetch_add(1, std::memory_order_relaxed) < 8) {
				std::printf("Kyty split segmented SSBO: hash=0x%016" PRIx64
				            " bytes=%" PRIu64 " chunks=%u chunk_bytes=%u\\n",
				            program.shader_hash, source.size, resource.chunk_count, resource.chunk_bytes);
			}
			continue;
		}
		uint32_t buffer_offset = 0;
        const auto native = NativeStorageBuffer(m_context, source,
                                                resource, buffer_offset);
        if (resource.chunk_bytes == 0) {
            prepared.buffers[index] = native;
        } else {
            if (native.range > UINT32_MAX ||
                native.range > uint64_t {resource.chunk_bytes} * resource.chunk_count) {
                EXIT("segmented storage buffer view unsupported: hash=0x%016" PRIx64
                     " bytes=%" PRIu64 " chunks=%u chunk_bytes=%u\n", program.shader_hash,
                     static_cast<uint64_t>(native.range), resource.chunk_count, resource.chunk_bytes);
            }
            prepared.shader_data[layout.BufferLengthDword() + index] =
                prepared.buffer_sources[index].size == 0 ? 0u : static_cast<uint32_t>(native.range);
            for (uint32_t chunk = 0; chunk < resource.chunk_count; ++chunk) {
                const uint64_t begin = uint64_t {chunk} * resource.chunk_bytes;
                if (begin < native.range) {
                    prepared.buffers[index + chunk] = {native.buffer, native.offset + begin,
                        std::min<uint64_t>(resource.chunk_bytes, native.range - begin)};
                } else {
                    prepared.buffers[index + chunk] = {
                        m_context.GetBufferCache().GetBuffer(NULL_BUFFER_ID).Handle(), 0, 16};
                }
            }
            static std::atomic<uint32_t> logged {0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
                std::printf("Kyty segmented SSBO: hash=0x%016" PRIx64 " bytes=%" PRIu64
                            " chunks=%u chunk_bytes=%u\n", program.shader_hash,
                            static_cast<uint64_t>(native.range), resource.chunk_count, resource.chunk_bytes);
        }
		pack_memory_offset(index, buffer_offset);
	}
	if (layout.descriptor_counts[static_cast<size_t>(BindingKind::FlattenedSrt)] != 0) {
        if (snapshot.native_srt) {
            EXIT_IF(!prepared.bindless_patches.empty());
            const auto& copy = *snapshot.native_srt;
            prepared.flattened_srt = vk::DescriptorBufferInfo{copy.buffer->Handle(), copy.offset, copy.bytes};
        } else if (prepared.bindless_patches.empty()) {
            prepared.flattened_srt = NativeUpload(m_context, snapshot.flattened_srt,
                                                   prepared.flattened_srt_upload);
        } else {
            m_bindless_srt.assign(snapshot.flattened_srt.begin(), snapshot.flattened_srt.end());
            for (const auto& patch: prepared.bindless_patches) {
                if (size_t {patch.mapping_offset} + 1u >= m_bindless_srt.size()) {
                    EXIT("bindless heap mapping exceeds flattened SRT size\\n");
                }
                m_bindless_srt[patch.mapping_offset] = patch.region;
                m_bindless_srt[patch.mapping_offset + 1u] = patch.count;
            }
            prepared.flattened_srt = NativeUpload(m_context, m_bindless_srt,
                                                   prepared.flattened_srt_upload);
        }
	}
	if (layout.descriptor_counts[static_cast<size_t>(BindingKind::ShaderData)] != 0) {
		prepared.shader_data_buffer = NativeUpload(m_context, prepared.shader_data,
		                                           prepared.shader_data_upload);
	}
}

void RenderExecutor::RebindImages(PreparedBindings& prepared) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Images);
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(prepared.runtime == nullptr || !*prepared.runtime);
	const auto& program  = *prepared.runtime->program;
	const auto& snapshot = *prepared.runtime->resources;
	auto&       images   = prepared.images;
	EXIT_IF(images.size() != program.info.images.size());
	auto& texture_cache = m_context.GetTextureCache();
	// The Chen Demon's Souls renderer retries resource bindings after
	// resolving image aliases. Discovering an overlapping texture later in
	// this list may retire an earlier owner; one forward pass can therefore
	// submit an invalid image view. Keep normal behavior for other games.
	static const bool ds_stable_image_bindings = [] {
		const char* v = std::getenv("KYTY_DS_STABLE_IMAGE_BINDINGS");
		return v != nullptr && v[0] == '1' && v[1] == '\0';
	}();
	const auto binding_still_valid = [&](uint32_t i) {
		if (program.info.images[i].bindless || !images[i].image_id) return true;
		const auto* owner = texture_cache.m_slot_images.try_get(images[i].image_id);
		return owner != nullptr && !owner->binding.needs_rebind &&
		       (owner->info.data.Empty() || (owner->registered && !owner->depth_id));
	};
	const auto all_valid = [&] {
		for (uint32_t i = 0; i < images.size(); ++i) {
			if (!binding_still_valid(i)) return false;
		}
		return true;
	};
	// A cached view can remain registered after the descriptor lookup switches
	// to another owner (e.g. a storage image supersedes a sampled snapshot).
	// Hash-only coverage missed lighting variants generated for other
	// material and scene settings. Rescan sampled compute and composite views.
	const auto sampled = static_cast<uint32_t>(std::count_if(
	    program.info.images.begin(), program.info.images.end(), [](const auto& image) {
		    return image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Sampled;
	    }));
	const bool verify_lighting_images = ds_stable_image_bindings &&
	    DemonsLightingMemoryPolicy::NeedsStableSampledImages(
	        program.shader_hash, program.stage == ShaderType::Compute,
	        program.stage == ShaderType::Pixel, sampled);
	// The gameplay light atlas is a 360-layer RGBA16F storage image. Its
	// producer uses the same address through multiple guest frames while
	// sampled/attachment owners can be retired during resource discovery.
	// The stable-view pass previously refreshed readers only; revalidate
	// this producer's storage destinations too, with the final owner.
	const bool verify_light_atlas_storage = ds_stable_image_bindings &&
	    program.shader_hash == 0xc03afccb96a13c5dull;
	const uint32_t passes = ds_stable_image_bindings ? 8u : 1u;
	for (uint32_t attempt = 0; attempt < passes; ++attempt) {
		for (uint32_t i = 0; i < program.info.images.size(); i++) {
	        if (program.info.images[i].bindless) continue;
			if (!images[i].image_id) continue;
			const auto old_image = texture_cache.m_slot_images.try_get(images[i].image_id);
			const bool retired = old_image == nullptr ||
			    (!old_image->registered && !old_image->info.data.Empty()) ||
			    (old_image != nullptr && old_image->binding.needs_rebind) ||
			    (old_image != nullptr && ds_stable_image_bindings && old_image->depth_id);
			const bool verify = !images[i].placeholder && (
			    (verify_lighting_images &&
			     program.info.images[i].resource_class ==
			         ShaderRecompiler::IR::ImageResourceClass::Sampled) ||
			    (verify_light_atlas_storage &&
			     program.info.images[i].resource_class ==
			         ShaderRecompiler::IR::ImageResourceClass::Storage));
			if (retired || verify) {
				// A fresh lookup does NOT mean the old native view is invalid.
				// Only reset binding state when an actual retirement was observed.
				if (retired && old_image != nullptr) {
					old_image->binding = {};
				}
				auto* slots = (BindMemo::Bits() & BindMemo::TextureDesc) != 0
				                  ? m_texture_desc_memo.SlotsFor(&program, program.info.images.size()).data()
				                  : nullptr;
				SetNullCompareFuncs(NullDepthCompareFuncs(program, snapshot, i));
				images[i] = ResolveTexture(program.info.images[i], snapshot.images[i],
				                           slots != nullptr ? &slots[i] : nullptr);
				// NullDescriptor-capable devices may legitimately resolve a missing
				// guest image to VkDescriptorImageInfo without a cache image.
				if (images[i].image_id) {
					BindImage(images[i].image_id,
					          images[i].desc.type == TextureCache::BindingType::Storage);
				}
			}
			if (!images[i].image_id) continue;
			auto& binding = images[i];
			binding.mip_views.clear();
			const auto& resource = program.info.images[i];
			{
				// --render-scale: only pixel and compute stages rescale texel coordinates and size
				// queries (ShaderIR PushData::Rescale*). A scaled image fetched by texel from another
				// stage returns to guest size for good.
				auto& image = texture_cache.GetImage(binding.image_id);
				if (image.scaled && resource.texel_access &&
				    !ShaderRecompiler::IR::PushData::RescaleStage(program.stage)) {
					image.BlockScaling();
				}
			}
			if (resource.mip_mode == ShaderRecompiler::IR::ImageMipMode::Dynamic) {
				EXIT_IF(resource.mip_count == 0u ||
				        resource.mip_count != binding.desc.view_info.level_count);
				binding.mip_views.reserve(resource.mip_count);
				for (uint32_t mip = 0; mip < resource.mip_count; mip++) {
					auto desc = binding.desc;
					desc.view_info.base_level += mip;
					desc.view_info.level_count = 1;
					// The shader selects the mip after applying the guest minimum LOD.
					desc.view_info.min_lod = 0;
					binding.mip_views.push_back(texture_cache.FindTexture(binding.image_id, desc));
				}
				binding.image_view = binding.mip_views.front();
			} else {
				binding.image_view = texture_cache.FindTexture(binding.image_id, binding.desc);
			}
			auto&      image   = texture_cache.GetImage(binding.image_id);
			const bool storage = binding.desc.type == TextureCache::BindingType::Storage;
			image.usage.storage |= storage;
		}
		if (!ds_stable_image_bindings || all_valid()) {
			if (attempt != 0) {
				static std::atomic_uint32_t recovered {0};
				const uint32_t n = recovered.fetch_add(1, std::memory_order_relaxed);
				if (n < 32u || (n % 4096u) == 0u) {
					Log::WriteToConsoleAndLog(fmt::format(
					    "[DS_IMAGE_BIND_REPAIRED] shader=0x{:016x} attempts={} images={}\n",
					    program.shader_hash, attempt + 1u, images.size()));
				}
			}
			return;
		}
	}
	// A permanently conflicting alias should not submit a retired native
	// view. Resolve it to the existing 1x1 null placeholder, matching Chen's
	// bounded fallback for nonsettling game textures.
	static std::atomic_uint32_t unresolved {0};
	for (uint32_t i = 0; i < images.size(); ++i) {
		if (binding_still_valid(i)) continue;
		const auto& resource = program.info.images[i];
		const uint32_t n = unresolved.fetch_add(1u, std::memory_order_relaxed);
		if (n < 32u || (n % 4096u) == 0u) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_IMAGE_BIND_UNRESOLVED] shader=0x{:016x} slot={} limit={}\n",
			    program.shader_hash, i, passes));
		}
		// Dynamic-mip resources require several host views, and the existing
		// null image only has one mip. Leave their fallback unchanged.
		if (resource.mip_mode == ShaderRecompiler::IR::ImageMipMode::Dynamic) continue;
		const bool storage = resource.written;
		auto desc = NullTextureDesc(resource, storage ? TextureCache::BindingType::Storage
		                                           : TextureCache::BindingType::Texture);
		const auto id = texture_cache.FindImage(desc);
		BindImage(id, storage);
		auto& binding = images[i];
		binding = {.image_id = id, .desc = std::move(desc), .placeholder = true};
		binding.image_view = texture_cache.FindTexture(id, binding.desc);
	}
}

void RenderExecutor::RefreshBindingViews(std::span<PreparedBindings* const> stages) {
	if (!RenderScale::Active(Config::GetRenderScale())) {
		return;
	}
	auto& cache = m_context.GetTextureCache();
	const auto refresh = [&](const TextureBinding& binding, Image& image, vk::ImageView& view) {
		const auto current = image.CurrentBackingView(view);
		if (current == nullptr) {
			EXIT("render scale: a bound view of image 0x%016" PRIx64 " belongs to neither of its "
			     "backings\n",
			     image.info.data.address);
		}
		if (current == view) {
			return;
		}
		static std::atomic_uint32_t s_logged = 0;
		if (s_logged.fetch_add(1, std::memory_order_relaxed) < 8) {
			LOGF("render scale: binding of image 0x%016" PRIx64 " moved to the %s backing "
			     "(type=%u)\n",
			     image.info.data.address, image.scaled ? "scaled" : "guest-size",
			     static_cast<uint32_t>(binding.desc.type));
		}
		view = current;
	};
	for (auto* stage: stages) {
		for (auto& binding: stage->images) {
			if (!binding.image_id) {
				continue;
			}
			auto& image = cache.GetImage(binding.image_id);
			if (!image.scalable) {
				continue; // one backing only
			}
			refresh(binding, image, binding.image_view);
			for (auto& mip_view: binding.mip_views) {
				refresh(binding, image, mip_view);
			}
		}
	}
}

// Re-resolve bindings retired by overlapping buffer joins before recording work.
// Adapted from Jetsku/KytyPS5 d93c804e (chenxiao07 ed6f063e1).
bool RebindAfterJoinEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("KYTY_REBIND_AFTER_JOIN");
        return value != nullptr && value[0] == '1' && value[1] == '\0';
    }();
    return enabled;
}
void NoteRebindAfterJoin(const char* kind, const char* name) {
    static std::atomic<uint32_t> count {0};
    const auto n = count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0)
        std::printf("Kyty rebind after join: %s (%s; %u)\n", kind, name ? name : "-", n);
}

void PrefaultDmaPointers(BufferCache& cache, const ShaderStageRuntime& stage) {
	// Default off for other games. Only the Demon's Souls Android launcher
	// enables 4 KiB, matching the upstream PC light-probe page-fault fix.
	static const uint64_t span = [] {
		const char* v = std::getenv("KYTY_DS_DMA_PREFAULT_KB");
		return v && v[0] != '\0' ? std::min<uint64_t>(std::strtoull(v, nullptr, 10), 16u) * 1024u : 0u;
	}();
	if (span == 0 || !stage || !stage.program->info.uses_dma) return;
	const auto& program = *stage.program;
	const auto& user = stage.resources->user_data;
	for (size_t reg = program.user_data_base % 2u; reg + 1u < user.size(); reg += 2u) {
		const uint32_t low = user[reg], high = user[reg + 1u];
		if ((low & 3u) != 0u || high == 0u || high > 0xffffu) continue;
		const uint64_t addr = uint64_t {low} | (uint64_t {high} << 32u);
		const uint32_t added = cache.MakeResident(addr, span);
		if (added == 0) continue;
		static std::atomic_uint64_t total {0};
		const uint64_t n = total.fetch_add(added, std::memory_order_relaxed) + added;
		if (n <= 32u || (n & (n - 1u)) == 0u) {
			Log::WriteToConsoleAndLog(fmt::format(
			    "[DS_DMA_PREFAULT] shader=0x{:016x} sgpr={}-{} addr=0x{:x} "
			    "pages={} total={}\\n", program.shader_hash, program.user_data_base + reg,
			    program.user_data_base + reg + 1u, addr, added, n));
		}
	}
}

void RenderExecutor::PrepareGraphicsBindings(std::span<PreparedBindings* const> stages,
                                             std::span<RenderColorInfo> colors) {
	bool uses_dma = false;
	for (auto* stage: stages) {
		if (stage->runtime->program->info.uses_dma)
			PrefaultDmaPointers(m_context.GetBufferCache(), *stage->runtime);
	}
	FindBuffers(stages);
	for (auto* stage: stages) {
		uses_dma |= stage->runtime->program->info.uses_dma;
	}
	if (uses_dma) {
		m_context.PrepareBda();
	}
	for (auto* stage: stages) {
		RebindImages(*stage);
	}
	auto& cache = m_context.GetTextureCache();
	for (auto& target: colors) {
		EXIT_IF(!target.image_id);
		const auto old_image = cache.m_slot_images.try_get(target.image_id);
		if (old_image == nullptr || (!old_image->registered && !old_image->info.data.Empty()) ||
		    old_image->binding.needs_rebind) {
			if (old_image != nullptr) {
				old_image->binding = {};
			}
			target.desc.view_info.base_level = target.guest_mip_level;
			target.desc.view_info.base_layer = target.guest_array_layer;
			target.image_id = cache.FindImage(target.desc);
			BindRenderTarget(target.image_id);
		}
	}
	// Discovery can read back PS5 metadata and submit the scheduler. Reserve draw buffers only
	// after image identities are final; attachment layout transitions follow buffer alias copies.
	m_rebind_epoch = m_context.GetBufferCache().UnregisterEpoch();
	for (auto* stage: stages) {
		RebindBuffers(*stage);
	}
}

void RenderExecutor::CommitBindings(CommandBuffer&                     buffer,
                                    vk::PipelineBindPoint              pipeline_bind_point,
                                    const PipelineCache::Pipeline&     pipeline,
                                    std::span<PreparedBindings* const> prepared_bindings) {
	PrepareBindingWrites(buffer, pipeline_bind_point, pipeline, prepared_bindings);
	RecordBindings(buffer.Handle(), pipeline_bind_point, pipeline);
}

void RenderExecutor::PrepareBindingWrites(CommandBuffer&                     buffer,
                                          vk::PipelineBindPoint              pipeline_bind_point,
                                          const PipelineCache::Pipeline&     pipeline,
                                          std::span<PreparedBindings* const> prepared_bindings) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Descriptors);
	KYTY_PROFILER_FUNCTION();
	const UfcPerf::Scoped descriptor_prep(UfcPerf::Site::DescriptorPrepare);
	m_pending_native_srt.clear();
	static const bool trace_probe_rays = [] {
		const auto* flag = std::getenv("KYTY_DS_FRAME_TRACE");
		return flag && std::strcmp(flag, "1") == 0;
	}();
	if (trace_probe_rays) {
		auto& cache = m_context.GetBufferCache();
		for (const auto* prepared: prepared_bindings) {
			const auto& program = *prepared->runtime->program;
			if (program.shader_hash == 0xbcbcc6ba1e68c974ull && program.info.buffers.size() > 1) {
				const auto slot = program.info.buffers[1].descriptor_index;
				if (slot < prepared->buffer_sources.size()) {
					const auto& source = prepared->buffer_sources[slot];
					if (source.size == 92160ull * 256u * 8u)
						cache.WatchProbeRays(source.address, source.size);
				}
			}
			for (const auto& resource: program.info.buffers) {
				if (!resource.written || resource.descriptor_index >= prepared->buffer_sources.size()) continue;
				const auto& source = prepared->buffer_sources[resource.descriptor_index];
				cache.NoteProbeRayWrite(source.address, source.size, "shader_binding", 0, program.shader_hash);
			}
		}
	}
	if (BufferCache::ShaderWriteRetickEnabled()) {
		const auto tick = m_context.GetCommandScheduler().CurrentTick();
		for (auto* prepared: prepared_bindings) {
			EXIT_IF(prepared == nullptr || prepared->runtime == nullptr || !*prepared->runtime);
			if (prepared->write_preparation_tick == UINT64_MAX ||
			    prepared->write_preparation_tick == tick) continue;
			for (const auto& resource: prepared->runtime->program->info.buffers) {
				if (!resource.written || resource.descriptor_index == UINT32_MAX ||
				    resource.descriptor_index >= prepared->buffer_sources.size()) continue;
				const auto& source = prepared->buffer_sources[resource.descriptor_index];
				if (source.address == 0 || source.size == 0) continue;
				m_context.GetBufferCache().RetagShaderWrite(
				    source.address, source.size, prepared->write_preparation_tick);
			}
			prepared->write_preparation_tick = tick;
		}
	}
	if(DemonsSrtHot::Enabled()){
		const auto tick=m_context.GetCommandScheduler().CurrentTick();
		for(const auto* prepared:prepared_bindings){
			if(!prepared||!prepared->runtime||!*prepared->runtime)continue;
			const auto& program=*prepared->runtime->program;
			for(const auto& resource:program.info.buffers){
				if(!resource.written||resource.descriptor_index>=prepared->buffer_sources.size())continue;
				const auto& source=prepared->buffer_sources[resource.descriptor_index];
				if(source.address&&source.size)DemonsSrtHot::Claim(program.shader_hash,source.address,source.size,tick);
			}
		}
	}
	// Transitions below may end the open render pass; they always target the primary buffer.
	auto   vk_buffer        = buffer.Handle();
	size_t image_descriptor_count = 0;
	size_t write_count      = 0;
	auto&  push_data        = m_pending_push_data;
	bool   has_push_data    = false;
	constexpr auto                 GraphicsStages =
	    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eMeshEXT |
	    vk::ShaderStageFlagBits::eTessellationControl |
	    vk::ShaderStageFlagBits::eTessellationEvaluation | vk::ShaderStageFlagBits::eFragment;
	// Push data reaches every stage of the layout's range, including generated stages.
	vk::ShaderStageFlags push_stages = pipeline.push_constant_stages;
	for (const auto* prepared: prepared_bindings) {
		EXIT_IF(prepared == nullptr || prepared->runtime == nullptr || !*prepared->runtime);
		const auto& program = *prepared->runtime->program;
		write_count += std::popcount(program.bindings.descriptor_mask);
		for (auto mask = program.bindings.descriptor_mask; mask != 0; mask &= mask - 1) {
			const auto index = std::countr_zero(mask);
			const auto count = program.bindings.descriptor_counts[index];
			if (index >= ShaderRecompiler::IR::FirstImageBinding &&
			    index <= static_cast<size_t>(BindingKind::Samplers)) {
				image_descriptor_count += count;
			}
		}
		const auto shader_stage = NativeShaderStage(program);
		EXIT_IF((pipeline_bind_point == vk::PipelineBindPoint::eGraphics &&
		         (shader_stage & GraphicsStages) == vk::ShaderStageFlags {}) ||
		        (pipeline_bind_point == vk::PipelineBindPoint::eCompute &&
		         shader_stage != vk::ShaderStageFlagBits::eCompute));
	}
	// The scalar-read overlap test below is a per-draw fatal assertion, not a
	// Vulkan dependency, hazard barrier, image binding or coherency operation.
	// The U59 derived fork removed it after specialization reads were captured
	// before the draw (fxandrei/KytyPS5-ufc6 eb3cb47296). UFC6 performs tens
	// of thousands of draws/second; skip this O(reads * resource writes) audit
	// strictly for that title. The sentinel sizing proof in FindBuffers stays.
	static const bool ufc_skip_overlap_audit = [] {
		const char* value = std::getenv("KYTY_UFC6_SKIP_SCALAR_OVERLAP_AUDIT");
		return value != nullptr && value[0] == '1' && value[1] == '\0';
	}();
	if (!ufc_skip_overlap_audit) {
	// Scalar (specialization) reads must not overlap anything this draw writes. The written
	// ranges are gathered once per call: the per-read rescan of every bound image's slot (deque
	// lookups) cost ~5% of the GPU thread's CPU in Astro Bot gameplay (hundreds of reads x ~550
	// draws a frame).
	auto& written_ranges = m_written_ranges;
	written_ranges.clear();
	bool have_reads = false;
	for (const auto* reader: prepared_bindings) {
		if (reader->runtime->resources->specialization_reads.empty()) continue;
		have_reads = true;
		for (const auto* writer: prepared_bindings) {
			if (writer->runtime->program->has_address_writes) {
				EXIT("scalar resource reads cannot be proven disjoint from shader address writes\n");
			}
		}
	}
	if (have_reads) {
		for (const auto id: m_bound_images) {
			const auto* image = m_context.GetTextureCache().m_slot_images.try_get(id);
			if (image == nullptr ||
			    (!image->binding.shader_write && !image->binding.is_target)) continue;
			for (const auto written: {image->info.data, image->info.stencil,
			                          image->info.metadata.range}) {
				if (written.size != 0) {
					written_ranges.push_back({written.address, written.size, false});
				}
			}
		}
		for (const auto* writer: prepared_bindings) {
			const auto& program = *writer->runtime->program;
			const auto& snapshot = *writer->runtime->resources;
			for (uint32_t i = 0; i < program.info.buffers.size(); ++i) {
				const auto& resource = program.info.buffers[i];
				if (!resource.written || resource.descriptor_index == UINT32_MAX) continue;
				const auto& bound = writer->buffer_sources[resource.descriptor_index];
				if (bound.size == 0) continue;
				uint64_t address = bound.address;
				uint64_t size = bound.size;
				const auto descriptor =
				    DecodeNativeDescriptor<ShaderBufferResource>(snapshot.buffers[i]);
				const uint64_t slack = resource.written_slack;
				if (!resource.written_dynamic && resource.written_begin < resource.written_end &&
				    !descriptor.AddTid() && !descriptor.SwizzleEnabled() &&
				    uint64_t {resource.written_end} + slack <= bound.size &&
				    bound.address >= slack) {
					// Expand constant-offset writes by the word-alignment slack, retaining
					// the conservative whole-descriptor check if the proof is incomplete.
					address = bound.address + resource.written_begin - slack;
					size = uint64_t {resource.written_end} - resource.written_begin + 2u * slack;
				}
				written_ranges.push_back({address, size, true});
			}
		}
	}
	// KYTY_OVERLAP_SORT=0 (live knob overlap_sort=0): the previous all-pairs scan.
	static const int64_t overlap_sort_start = [] {
		const char* value = std::getenv("KYTY_OVERLAP_SORT");
		return value != nullptr && value[0] == '0' ? int64_t {0} : int64_t {1};
	}();
	if (!written_ranges.empty() && LiveKnobs::Int("overlap_sort", overlap_sort_start) == 0) {
		for (const auto* reader: prepared_bindings) {
			for (const auto [address, size]: reader->runtime->resources->specialization_reads) {
				for (const auto& written: written_ranges) {
					if (ImageRangeOverlaps(address, size, written.address, written.size)) {
						EXIT(written.buffer ? "scalar resource reads overlap a shader buffer write\n"
						                    : "scalar resource reads overlap an image or attachment write\n");
					}
				}
			}
		}
	} else if (!written_ranges.empty()) {
		// Sorted by start with a running maximum of the ends, each read checks only the ranges
		// that start before its end and can still reach it (the all-pairs scan was ~3% of the GPU
		// thread in Astro Bot gameplay). Same exits as ImageRangeOverlaps on every pair.
		std::sort(written_ranges.begin(), written_ranges.end(),
		          [](const WrittenRange& a, const WrittenRange& b) { return a.address < b.address; });
		auto& max_end = m_written_max_end;
		max_end.resize(written_ranges.size());
		uint64_t running = 0;
		for (size_t i = 0; i < written_ranges.size(); i++) {
			const auto& written = written_ranges[i];
			if (written.size == 0 || written.address > UINT64_MAX - written.size) {
				EXIT("invalid image overlap range\n");
			}
			running    = std::max(running, written.address + written.size);
			max_end[i] = running;
		}
		for (const auto* reader: prepared_bindings) {
			for (const auto [address, size]: reader->runtime->resources->specialization_reads) {
				if (size == 0 || address > UINT64_MAX - size) {
					EXIT("invalid image overlap range\n");
				}
				const auto end   = address + size;
				auto       index = static_cast<size_t>(
                    std::lower_bound(written_ranges.begin(), written_ranges.end(), end,
                                     [](const WrittenRange& w, uint64_t value) { return w.address < value; }) -
                    written_ranges.begin());
				while (index > 0 && max_end[index - 1] > address) {
					const auto& written = written_ranges[--index];
					if (written.address + written.size > address) {
						EXIT(written.buffer ? "scalar resource reads overlap a shader buffer write\n"
						                    : "scalar resource reads overlap an image or attachment write\n");
					}
				}
			}
		}
	}
	} // UFC6: retain all real resource transitions and barriers after audit.
	// Rebound G-buffer images may have different owners than their original
	// descriptor snapshots. Reconstruct sampled/storage feedback from the FINAL
	// identities across every stage (VS/PS as well as a single compute stage).
	// Collect only storage writers first: most draws have none or very few.
	// Avoid the previous nested all-image-pairs scan on each draw; it could
	// perform hundreds of comparisons per stage even with no feedback.
	std::vector<ImageId> storage_writers;
	for (const auto* stage: prepared_bindings) {
		for (const auto& binding: stage->images) {
			if (binding.image_id &&
			    binding.desc.type == TextureCache::BindingType::Storage) {
				storage_writers.push_back(binding.image_id);
			}
		}
	}
	if (!storage_writers.empty()) {
		for (const auto* stage: prepared_bindings) {
			for (const auto& binding: stage->images) {
				if (!binding.image_id ||
				    binding.desc.type != TextureCache::BindingType::Texture ||
				    std::ranges::find(storage_writers, binding.image_id) == storage_writers.end()) {
					continue;
				}
				auto* image = m_context.GetTextureCache().m_slot_images.try_get(binding.image_id);
				if (image != nullptr && !image->info.IsDepth()) {
					image->binding.is_bound = true;
					image->binding.shader_write = true;
					image->binding.force_general = true;
				}
			}
		}
	}
	RefreshBindingViews(prepared_bindings);
	m_descriptor_images.resize(image_descriptor_count);
	m_descriptor_writes.clear();
	m_descriptor_writes.reserve(write_count);
	size_t image_cursor = 0;
	// Referenced by m_descriptor_writes until RecordBindings, so it must outlive this call.
	auto& address_buffers = m_address_buffers;

	for (auto* prepared: prepared_bindings) {
		const auto& program       = *prepared->runtime->program;
		auto&       descriptors   = *prepared;
		const auto  shader_stage  = NativeShaderStage(program);
		const auto  shader_stages = ShaderPipelineStages(shader_stage);
		if (descriptors.gds.buffer != nullptr) {
			buffer.EndRendering(PassEnd::ShaderWrite);
			const auto barrier = MakeGdsDependency(descriptors.gds.buffer);
			vk_buffer.pipelineBarrier(
			    vk::PipelineStageFlagBits::eHost | vk::PipelineStageFlagBits::eTransfer |
			        vk::PipelineStageFlagBits::eAllGraphics |
			        vk::PipelineStageFlagBits::eComputeShader,
			    shader_stages, vk::DependencyFlags {}, 0, nullptr, 1, &barrier, 0, nullptr);
		}

        // A resident bindless image persists beyond any one draw's regular
        // binding list. Revalidate its Vulkan layout before sampling from set1
        // instead of assuming the image never became an attachment later.
        for (auto* heap: descriptors.bindless_heaps) {
            for (const auto id: heap->resolved) {
                auto* image = m_context.GetTextureCache().m_slot_images.try_get(id);
                if (!image || !image->registered || image->info.data.Empty() ||
                    image->binding.is_target) continue;
                const auto layout = image->info.IsDepth()
                    ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
                    : vk::ImageLayout::eShaderReadOnlyOptimal;
                if (image->backing.state.layout != layout) {
                    image->Transit(layout, vk::AccessFlagBits2::eShaderRead, {}, vk_buffer);
                }
            }
        }
		if (DemonsRadianceTrace::Enabled()) {
			for (const auto& resource: program.info.buffers) {
				if (!resource.written || resource.descriptor_index >= descriptors.buffer_sources.size())
					continue;
				const auto& range = descriptors.buffer_sources[resource.descriptor_index];
				const bool data = DemonsRadianceTrace::Data(range.address, range.size);
				const bool metadata = DemonsRadianceTrace::Metadata(range.address, range.size);
				if (!data && !metadata) continue;
				Log::WriteToConsoleAndLog(fmt::format(
				    "[DS_RADIANCE_BUFFER_WRITER] frame={} tick={} shader=0x{:016x} "
				    "stage={} slot={} guest=0x{:x} bytes={} data={} metadata={} dynamic={}\n",
				    m_context.GetGpu().GetFrameNum(), m_context.GetCommandScheduler().CurrentTick(),
				    program.shader_hash, vk::to_string(shader_stage),
				    resource.descriptor_index, range.address, range.size, data, metadata,
				    resource.written_dynamic));
			}
		}
		for (uint32_t i = 0; i < program.info.images.size(); i++) {
            if (program.info.images[i].bindless) continue;
			auto& binding = descriptors.images[i];
			if (!binding.image_id) continue;
			auto& image = m_context.GetTextureCache().GetImage(binding.image_id);
			const auto&                 view = binding.desc.view_info;
			const ImageSubresourceRange range {view.base_level, view.level_count, view.base_layer,
			                                   view.layer_count};
			const bool storage = binding.desc.type == TextureCache::BindingType::Storage;
			if (storage && program.info.images[i].written)
				RememberDsAtlasWriter(binding.image_id, binding.desc.info, view,
				                     program.shader_hash,
					                     pipeline_bind_point == vk::PipelineBindPoint::eCompute
					                         ? "compute_storage" : "graphics_storage");
			if (image.info.data.Empty()) {
				image.Transit(vk::ImageLayout::eGeneral,
				              storage ? vk::AccessFlagBits2::eShaderRead |
				                            vk::AccessFlagBits2::eShaderWrite
				                      : vk::AccessFlagBits2::eShaderRead,
				              range, vk_buffer);
			} else if (image.binding.is_target) {
				const auto layout = image.binding.attachment_layout;
				EXIT_IF(layout == vk::ImageLayout::eUndefined);
				if (image.info.IsDepth()) {
					const auto host_view =
					    std::ranges::find(image.views, binding.image_view, &CachedImageView::view);
					EXIT_IF(storage || host_view == image.views.end());
					const auto aspect = host_view->info.aspect;
					if (aspect & ~DepthReadableAspects(layout)) {
						EXIT("sampling a writable depth/stencil attachment aspect\n");
					}
				}
				image.Transit(layout,
				              image.binding.attachment_access | vk::AccessFlagBits2::eShaderRead |
				                  (image.binding.shader_write ? vk::AccessFlagBits2::eShaderWrite
				                                              : vk::AccessFlags2 {}),
				              {}, vk_buffer);
			} else if (image.binding.force_general && !image.info.IsDepth()) {
				const vk::AccessFlags2 storage_access = image.binding.shader_write
				                                            ? vk::AccessFlagBits2::eShaderWrite
				                                            : vk::AccessFlags2 {};
				image.Transit(vk::ImageLayout::eGeneral,
				              vk::AccessFlagBits2::eShaderRead | storage_access, {}, vk_buffer);
			} else if (storage) {
				image.Transit(vk::ImageLayout::eGeneral,
				              vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite,
				              range, vk_buffer);
			} else {
				image.Transit(image.info.IsDepth() ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
				                                   : vk::ImageLayout::eShaderReadOnlyOptimal,
				              vk::AccessFlagBits2::eShaderRead, range, vk_buffer);
			}
			binding.layout = image.backing.state.layout;
		}

		std::array<size_t, ShaderRecompiler::IR::ImageBindingCount> image_starts {};
		for (auto mask = program.bindings.descriptor_mask; mask != 0; mask &= mask - 1) {
			const auto index = std::countr_zero(mask);
			const auto kind = static_cast<BindingKind>(index);
			vk::WriteDescriptorSet write {};
			write.dstBinding = ShaderRecompiler::IR::NativeBinding(program.stage, kind);
			write.descriptorType = NativeDescriptorType(kind);
			write.descriptorCount = program.bindings.descriptor_counts[index];
			const auto image_start = image_cursor;
			if (ShaderRecompiler::IR::ImageBindingResourceClass(kind) !=
			    ShaderRecompiler::IR::ImageResourceClass::None) {
				image_starts[ShaderRecompiler::IR::ImageBindingIndex(kind)] = image_start;
				image_cursor += write.descriptorCount;
			} else {
				switch (kind) {
					case BindingKind::Buffers:
					case BindingKind::UniformBuffers: {
						// Storage-buffer slots come first, then uniform buffers.
						EXIT_IF(descriptors.buffers.size() != program.bindings.BufferSlotCount());
						const auto first = kind == BindingKind::Buffers
						                       ? 0u
						                       : program.bindings.descriptor_counts[static_cast<size_t>(BindingKind::Buffers)];
						for (uint32_t i = 0; i < write.descriptorCount; ++i) {
							EXIT_IF(descriptors.buffers[first + i].buffer == nullptr);
						}
						write.pBufferInfo = descriptors.buffers.data() + first;
						break;
					}
					case BindingKind::BdaPagetable:
					case BindingKind::FaultBuffer: {
						auto& cache = m_context.GetBufferCache();
						const auto* bda_buffer = kind == BindingKind::BdaPagetable
						                             ? cache.GetBdaPageTableBuffer()
						                             : cache.GetFaultBuffer();
						auto& view = address_buffers[kind == BindingKind::FaultBuffer];
						view = {bda_buffer->Handle(), 0, bda_buffer->Size()};
						write.pBufferInfo = &view;
						break;
					}
					case BindingKind::FlattenedSrt:
					case BindingKind::ShaderData:
					case BindingKind::SharedMemory:
					case BindingKind::Gds: {
						const vk::DescriptorBufferInfo* view = &descriptors.gds;
						if (kind == BindingKind::FlattenedSrt) {
							if (prepared->runtime->resources->native_srt) {
								m_pending_native_srt.push_back(prepared->runtime->resources->native_srt);
							}
							view = &descriptors.flattened_srt;
						} else if (kind == BindingKind::ShaderData) {
							view = &descriptors.shader_data_buffer;
						} else if (kind == BindingKind::SharedMemory) {
							view = &descriptors.shared_memory;
						}
						EXIT_IF(view->buffer == nullptr);
						write.pBufferInfo = view;
						break;
					}
					case BindingKind::Samplers:
						for (const auto sampler: descriptors.samplers) {
							EXIT_IF(sampler == nullptr);
							m_descriptor_images[image_cursor++] = {sampler, nullptr, vk::ImageLayout::eUndefined};
						}
						break;
					case BindingKind::Count: EXIT("invalid descriptor binding kind");
				}
			}
			if (image_cursor != image_start) {
				write.pImageInfo = m_descriptor_images.data() + image_start;
			}
			m_descriptor_writes.push_back(write);
		}
		for (uint32_t i = 0; i < program.info.images.size(); ++i) {
            if (program.info.images[i].bindless) continue;
			const auto& resource = program.info.images[i];
			const auto& texture = descriptors.images[i];
			EXIT_IF(texture.image_id && !texture.placeholder &&
			        resource.mip_count != (texture.mip_views.empty() ? 1u : texture.mip_views.size()));
			const auto kind = *ShaderRecompiler::IR::DescriptorBindingForImage(resource);
			const auto start = image_starts[ShaderRecompiler::IR::ImageBindingIndex(kind)] +
			                   resource.descriptor_index;
			for (uint32_t mip = 0; mip < resource.mip_count; ++mip) {
				m_descriptor_images[start + mip] = MakeImageInfo(texture, mip);
			}
		}

		const auto shader_data_dwords = program.bindings.ShaderDataDwords();
		EXIT_IF(prepared->shader_data.size() != shader_data_dwords);
		if (program.bindings.UsesPushData()) {
			std::ranges::copy(prepared->shader_data,
			                  push_data.dwords.begin() + program.bindings.push_data_start_dword);
			has_push_data = true;
		}
	}
	if (const float render_scale = Config::GetRenderScale(); RenderScale::Active(render_scale)) {
		has_push_data = true;
		WriteRescalePushData(prepared_bindings, render_scale);
	}

	m_pending_push        = has_push_data;
	m_pending_push_stages = push_stages;
}

// --render-scale: the flags, scale and per-image "scaled" bits the pixel or compute stage of
// this pipeline reads (ShaderIR PushData::Rescale*). Only one of those stages binds images
// with texel access per pipeline, so they share the mask dwords.
void RenderExecutor::WriteRescalePushData(std::span<PreparedBindings* const> prepared_bindings,
                                          float                              render_scale) {
	using ShaderRecompiler::IR::PushData;
	auto&    dwords = m_pending_push_data.dwords;
	uint64_t mask   = 0;
	for (const auto* prepared: prepared_bindings) {
		const auto& program = *prepared->runtime->program;
		if (!PushData::RescaleStage(program.stage)) {
			continue;
		}
		for (uint32_t i = 0; i < prepared->images.size() && i < 64u; i++) {
			const auto& binding = prepared->images[i];
			if (!binding.image_id) {
				continue;
			}
			const auto* image = m_context.GetTextureCache().m_slot_images.try_get(binding.image_id);
			if (image != nullptr && image->scaled) {
				mask |= uint64_t {1} << i;
			}
		}
	}
	dwords[PushData::RescaleFlagsDword] = m_pass_scaled ? PushData::RescaleFlagAttachmentsScaled : 0u;
	dwords[PushData::RescaleScaleDword] = std::bit_cast<uint32_t>(render_scale);
	dwords[PushData::RescaleImageMaskDword]      = static_cast<uint32_t>(mask);
	dwords[PushData::RescaleImageMaskDword + 1u] = static_cast<uint32_t>(mask >> 32u);
}

void RenderExecutor::RecordBindings(vk::CommandBuffer              target,
                                    vk::PipelineBindPoint          pipeline_bind_point,
                                    const PipelineCache::Pipeline& pipeline) {
	const ::Libs::Graphics::UfcPerf::StageScope measured_stage(::Libs::Graphics::UfcPerf::Stage::Descriptors);
	for (auto& copy: m_pending_native_srt) {
		m_context.GetCommandScheduler().DeferOperation([pin = std::move(copy)] {});
	}
	m_pending_native_srt.clear();
	if (m_pending_push) {
		target.pushConstants(pipeline.pipeline_layout, m_pending_push_stages, 0,
		                     sizeof(m_pending_push_data), m_pending_push_data.dwords.data());
		m_pending_push = false;
	}

	if (!m_descriptor_writes.empty()) {
		EXIT_IF(pipeline.descriptor_set_layout == nullptr);
		// KYTY_BDA_TABLE: a buffer registered after PrepareBindingWrites may have grown (replaced)
		// the page table; bind the current one (BdaPagetable writes point at m_address_buffers[0]).
		if (const auto* table = m_context.GetBufferCache().GetBdaPageTableBuffer();
		    m_address_buffers[0].buffer != nullptr && m_address_buffers[0].buffer != table->Handle()) {
			m_address_buffers[0] = vk::DescriptorBufferInfo {table->Handle(), 0, table->Size()};
		}
		if (pipeline.uses_push_descriptors) {
			target.pushDescriptorSetKHR(pipeline_bind_point, pipeline.pipeline_layout, 0,
			                            static_cast<uint32_t>(m_descriptor_writes.size()),
			                            m_descriptor_writes.data());
		} else {
			// Jetsku U59: retain a previously written descriptor set only when
			// every layout, binding, image/sampler and buffer descriptor matches.
			// One recording tick is the maximum lifetime of a cached entry.
			// The array is direct-mapped and bounded (64 entries).
			static const bool reuse = [] {
				const char* v = std::getenv("KYTY_UFC6_DESCRIPTOR_REUSE");
				return v != nullptr && v[0] == '1' && v[1] == '\0';
			}();
			const auto tick = m_context.GetCommandScheduler().CurrentTick();
			const auto hash = reuse
			    ? DescriptorSetReuse::Hash(pipeline.descriptor_set_layout, m_descriptor_writes)
			    : uint64_t {0};
			auto set = reuse
			    ? m_descriptor_set_reuse.Find(tick, pipeline.descriptor_set_layout,
			                                  m_descriptor_writes, hash)
			    : vk::DescriptorSet {};
			const bool hit = set != nullptr;
			UfcPerf::NoteDescriptor(hit);
			if (!hit) {
				set = m_context.GetDescriptorHeap().Commit(pipeline.descriptor_set_layout,
				                                                pipeline.descriptor_pool_requirements);
				for (auto& write: m_descriptor_writes) {
					write.dstSet = set;
				}
				{
					const UfcPerf::Scoped update(UfcPerf::Site::DescriptorUpdate);
					m_context.GetGraphics().device.updateDescriptorSets(
					    static_cast<uint32_t>(m_descriptor_writes.size()),
					    m_descriptor_writes.data(), 0, nullptr);
				}
				if (reuse) m_descriptor_set_reuse.Insert(
				    tick, pipeline.descriptor_set_layout, m_descriptor_writes, hash, set);
			}
			target.bindDescriptorSets(pipeline_bind_point, pipeline.pipeline_layout, 0, 1, &set, 0,
			                          nullptr);
		}
	}
    if (pipeline.uses_bindless) {
        const auto set = m_context.GetGraphics().bindless_set;
        EXIT_IF(set == nullptr);
        target.bindDescriptorSets(pipeline_bind_point, pipeline.pipeline_layout,
                                  1, 1, &set, 0, nullptr);
    }
}

} // namespace Libs::Graphics
