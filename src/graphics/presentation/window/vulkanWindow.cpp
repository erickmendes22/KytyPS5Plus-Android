#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "common/assert.h"
#include "common/common.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/timer.h"
#include "graphics/host_gpu/gpuFatal.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/shader/realtimeClockPolicy.h"
#include "graphics/host_gpu/renderer/image/ubwcProbe.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineStats.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/demonsP8Capture.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/host_gpu/vulkanDebugLabel.h"
#include "graphics/presentation/presenter.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/window.h"
#include "graphics/presentation/window/vulkanDriverLoader.h"
#include "graphics/presentation/window/vulkanValidation.h"
#include "graphics/presentation/window/windowInternal.h"
#include "kernel/memory.h"
#include "libs/controller.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <vulkan/vk_platform.h>

// IWYU pragma: no_include <intrin.h>

#define KYTY_ENABLE_DEBUG_PRINTF

namespace Libs::Graphics {

struct VulkanExtensions {
	bool enable_validation_layers = false;

	std::vector<const char*>             required_extensions;
	std::vector<vk::ExtensionProperties> available_extensions;
	std::vector<const char*>             required_layers;
	std::vector<vk::LayerProperties>     available_layers;
};

vk::PhysicalDeviceVulkan11Features WindowContext::RequiredVulkan11Features() noexcept {
	vk::PhysicalDeviceVulkan11Features features {};
	features.storageBuffer16BitAccess = VK_TRUE;
	return features;
}

vk::PhysicalDeviceVulkan12Features WindowContext::RequiredVulkan12Features() noexcept {
	vk::PhysicalDeviceVulkan12Features features {};
	features.samplerMirrorClampToEdge  = VK_TRUE;
	features.timelineSemaphore         = VK_TRUE;
	features.shaderOutputLayer         = VK_TRUE;
	features.shaderOutputViewportIndex = VK_TRUE;
	features.bufferDeviceAddress       = VK_TRUE;
	features.shaderBufferInt64Atomics  = VK_TRUE;
	features.storageBuffer8BitAccess   = VK_TRUE;
	features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
	features.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
	features.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
	return features;
}

vk::PhysicalDeviceVulkan13Features WindowContext::RequiredVulkan13Features() noexcept {
	vk::PhysicalDeviceVulkan13Features features {};
	features.dynamicRendering = VK_TRUE;
	features.synchronization2 = VK_TRUE;
	return features;
}

static bool HasExtension(const std::vector<vk::ExtensionProperties>& extensions, const char* name) {
	return std::any_of(extensions.begin(), extensions.end(),
	                   [name](const auto& ext) { return strcmp(ext.extensionName, name) == 0; });
}

static bool HasExtension(const std::vector<const char*>& extensions, const char* name) {
	return std::any_of(extensions.begin(), extensions.end(),
	                   [name](const char* ext) { return strcmp(ext, name) == 0; });
}

// KYTY_VK_DISABLE=name[+name...] forces the fallback of an optional Vulkan capability, so the
// paths other drivers take can be tested on hardware that has it. Names: nullDescriptor,
// storageImageArrayNonUniformIndexing, subgroupVote, subgroupArithmetic.
// KYTY_NATIVE_FP16 unset: native F16 arithmetic on Mesa Turnip only when this is true.
constexpr bool kNativeFp16DefaultTurnip = false;

static bool VulkanFeatureDisabled(std::string_view name) {
	const char* spec = std::getenv("KYTY_VK_DISABLE");
	if (spec == nullptr) {
		return false;
	}
	for (std::string_view rest(spec); !rest.empty();) {
		const auto end = rest.find_first_of(",+ ");
		if (rest.substr(0, end) == name) {
			return true;
		}
		if (end == std::string_view::npos) {
			break;
		}
		rest.remove_prefix(end + 1);
	}
	return false;
}

static bool HasLayer(const std::vector<vk::LayerProperties>& layers, const char* name) {
	return std::any_of(layers.begin(), layers.end(),
	                   [name](const auto& layer) { return strcmp(layer.layerName, name) == 0; });
}

static void GetSurfaceCapabilities(vk::PhysicalDevice physical_device, vk::SurfaceKHR surface,
                                   SurfaceCapabilities& r) {
	RequireVulkanSuccess(physical_device.getSurfaceCapabilitiesKHR(surface, &r.capabilities),
	                     "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

	r.formats = EnumerateVulkan<vk::SurfaceFormatKHR>( // @suppress("Ambiguous problem")
	    "vkGetPhysicalDeviceSurfaceFormatsKHR", [&](uint32_t* count, vk::SurfaceFormatKHR* values) {
		    return physical_device.getSurfaceFormatsKHR(surface, count, values);
	    });
	EXIT_NOT_IMPLEMENTED(r.formats.empty());

	r.present_modes = EnumerateVulkan<vk::PresentModeKHR>( // @suppress("Ambiguous problem")
	    "vkGetPhysicalDeviceSurfacePresentModesKHR",
	    [&](uint32_t* count, vk::PresentModeKHR* values) {
		    return physical_device.getSurfacePresentModesKHR(surface, count, values);
	    });
	EXIT_NOT_IMPLEMENTED(r.present_modes.empty());
}

static bool CheckFormat(vk::PhysicalDevice device, vk::Format format, bool tile,
                        vk::FormatFeatureFlags features) {
	vk::FormatProperties format_props {};
	device.getFormatProperties(format, &format_props);

	const auto supported_features =
	    (tile ? format_props.optimalTilingFeatures : format_props.linearTilingFeatures);
	return (supported_features & features) == features;
}

static uint32_t VulkanFindQueueFamily(vk::PhysicalDevice device, vk::SurfaceKHR surface) {
	EXIT_IF(device == nullptr);
	EXIT_IF(surface == nullptr);

	uint32_t queue_family_count = 0;
	device.getQueueFamilyProperties(&queue_family_count, nullptr);
	std::vector<vk::QueueFamilyProperties> queue_families(queue_family_count);
	device.getQueueFamilyProperties(&queue_family_count, queue_families.data());

	const auto required = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute;
	for (uint32_t family = 0; family < queue_family_count; family++) {
		const auto& properties             = queue_families[family];
		vk::Bool32  presentation_supported = VK_FALSE;
		RequireVulkanSuccess(device.getSurfaceSupportKHR(family, surface, &presentation_supported),
		                     "vkGetPhysicalDeviceSurfaceSupportKHR");

		LOGF("\tqueue family: %s [count = %u], [present = %s]\n",
		     vk::to_string(properties.queueFlags).c_str(), properties.queueCount,
		     (presentation_supported == VK_TRUE ? "true" : "false"));
		if (properties.queueCount != 0 && (properties.queueFlags & required) == required &&
		    presentation_supported == VK_TRUE) {
			LOGF("\tselected universal queue family %u\n", family);
			return family;
		}
	}
	return static_cast<uint32_t>(-1);
}

// On failure out_device is null and out_rejections says why each device was skipped.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
static void VulkanFindPhysicalDevice(vk::Instance instance, vk::SurfaceKHR surface,
                                     const std::vector<const char*>& device_extensions,
                                     SurfaceCapabilities&            out_capabilities,
                                     vk::PhysicalDevice& out_device, uint32_t& out_queue_family,
                                     std::string& out_rejections) {
	EXIT_IF(instance == nullptr);
	EXIT_IF(surface == nullptr);

	auto devices = EnumerateVulkan<vk::PhysicalDevice>(
	    "vkEnumeratePhysicalDevices", [&](uint32_t* count, vk::PhysicalDevice* values) {
		    return instance.enumeratePhysicalDevices(count, values);
	    });
	EXIT_NOT_IMPLEMENTED(devices.empty());

	if (Config::GetGpuIndex() >= 0) {
		if (static_cast<size_t>(Config::GetGpuIndex()) < devices.size()) {
			devices = {devices[Config::GetGpuIndex()]};
		} else {
			LOGF("Vulkan GPU index %d is unavailable; selecting automatically\n",
			     Config::GetGpuIndex());
		}
	}

	vk::PhysicalDevice  best_device       = nullptr;
	uint32_t            best_queue_family = static_cast<uint32_t>(-1);
	SurfaceCapabilities best_capabilities;

	for (const auto& device: devices) {
		bool skip_device = false;

		vk::PhysicalDeviceProperties device_properties {};
		device.getProperties(&device_properties);

		const auto reject = [&](const std::string& reason) {
			LOGF("%s\n", reason.c_str());
			out_rejections +=
			    skip_device ? "; " : fmt::format("\n  {}: ", device_properties.deviceName.data());
			out_rejections += reason;
			skip_device = true;
		};

		LOGF("Vulkan device: %s\n", device_properties.deviceName.data());
		if (device_properties.apiVersion < VULKAN_TARGET_API_VERSION) {
			reject(fmt::format("Vulkan {}.{} is required, but device supports only {}.{}.{}",
			                   VK_VERSION_MAJOR(VULKAN_TARGET_API_VERSION),
			                   VK_VERSION_MINOR(VULKAN_TARGET_API_VERSION),
			                   VK_VERSION_MAJOR(device_properties.apiVersion),
			                   VK_VERSION_MINOR(device_properties.apiVersion),
			                   VK_VERSION_PATCH(device_properties.apiVersion)));
			continue;
		}

		vk::PhysicalDeviceFeatures2 device_features2 {};

		vk::PhysicalDeviceVulkan13Features features13 {};

		// Optional extension features (color write, depth clip enable, min LOD, barycentrics,
		// depth bounds) are probed in VulkanCreateDevice. Only depthClipControl is required here.
		vk::PhysicalDeviceDepthClipControlFeaturesEXT depth_clip_control {};

		vk::PhysicalDeviceVulkan12Features features12 {};
		vk::PhysicalDeviceVulkan11Features features11 {};
		features12.pNext       = &depth_clip_control;
		features11.pNext       = features12.pNext;
		features12.pNext       = &features11;
		features13.pNext       = &features12;
		device_features2.pNext = &features13;

		device.getFeatures2(&device_features2);
		const auto required_features12 = WindowContext::RequiredVulkan12Features();
		const auto required_features13 = WindowContext::RequiredVulkan13Features();

		const auto queue_family = VulkanFindQueueFamily(device, surface);
		if (queue_family == static_cast<uint32_t>(-1)) {
			reject("No universal graphics, compute, and presentation queue");
		}

		const auto check_feature = [&](vk::Bool32 supported, const char* name,
		                               vk::Bool32 required = VK_TRUE) {
			if (required == VK_TRUE && supported != VK_TRUE) {
				reject(fmt::format("{} is not supported", name));
			}
		};

		check_feature(depth_clip_control.depthClipControl, "depthClipControl");
#if !defined(__APPLE__)
		check_feature(device_features2.features.depthClamp, "depthClamp");
#endif

		check_feature(features12.samplerMirrorClampToEdge, "samplerMirrorClampToEdge",
		              required_features12.samplerMirrorClampToEdge);
		check_feature(features11.storageBuffer16BitAccess, "storageBuffer16BitAccess",
		              WindowContext::RequiredVulkan11Features().storageBuffer16BitAccess);
		check_feature(features12.storageBuffer8BitAccess, "storageBuffer8BitAccess",
		              required_features12.storageBuffer8BitAccess);
		check_feature(features12.timelineSemaphore, "timelineSemaphore",
		              required_features12.timelineSemaphore);
		check_feature(features12.shaderOutputLayer, "shaderOutputLayer",
		              required_features12.shaderOutputLayer);
		check_feature(features12.shaderOutputViewportIndex, "shaderOutputViewportIndex",
		              required_features12.shaderOutputViewportIndex);
		check_feature(features12.bufferDeviceAddress, "bufferDeviceAddress",
		              required_features12.bufferDeviceAddress);
		check_feature(features12.shaderBufferInt64Atomics, "shaderBufferInt64Atomics",
		              required_features12.shaderBufferInt64Atomics);
		check_feature(features12.shaderSampledImageArrayNonUniformIndexing,
		              "shaderSampledImageArrayNonUniformIndexing",
		              required_features12.shaderSampledImageArrayNonUniformIndexing);
		// shaderStorageImageArrayNonUniformIndexing is optional (see VulkanCreateDevice).
		check_feature(features12.shaderStorageBufferArrayNonUniformIndexing,
		              "shaderStorageBufferArrayNonUniformIndexing",
		              required_features12.shaderStorageBufferArrayNonUniformIndexing);
		check_feature(features13.robustImageAccess, "robustImageAccess");
		check_feature(features13.dynamicRendering, "dynamicRendering",
		              required_features13.dynamicRendering);
		check_feature(features13.synchronization2, "synchronization2",
		              required_features13.synchronization2);
		check_feature(device_features2.features.sampleRateShading, "sampleRateShading");
		check_feature(device_features2.features.depthBiasClamp, "depthBiasClamp");
		check_feature(device_features2.features.shaderClipDistance, "shaderClipDistance");
		check_feature(device_features2.features.shaderCullDistance, "shaderCullDistance");
		check_feature(device_features2.features.largePoints, "largePoints");
		check_feature(device_features2.features.multiViewport, "multiViewport");
		check_feature(device_features2.features.fillModeNonSolid, "fillModeNonSolid");
		check_feature(device_features2.features.fragmentStoresAndAtomics,
		              "fragmentStoresAndAtomics");

		// Optional: PanVK and some other mobile drivers lack samplerAnisotropy.
		// SamplerCache disables it when this feature is not exposed.
		check_feature(device_features2.features.robustBufferAccess, "robustBufferAccess");
		check_feature(device_features2.features.shaderStorageImageWriteWithoutFormat,
		              "shaderStorageImageWriteWithoutFormat");

		check_feature(device_features2.features.shaderImageGatherExtended,
		              "shaderImageGatherExtended");

		check_feature(device_features2.features.independentBlend, "independentBlend");
		check_feature(device_features2.features.tessellationShader, "tessellationShader");

		if (!skip_device) {
			auto available_extensions = EnumerateVulkan<vk::ExtensionProperties>(
			    "vkEnumerateDeviceExtensionProperties",
			    [&](uint32_t* count, vk::ExtensionProperties* values) {
				    return device.enumerateDeviceExtensionProperties(nullptr, count, values);
			    });
			EXIT_NOT_IMPLEMENTED(available_extensions.empty());

			for (const char* ext: device_extensions) {
				if (!HasExtension(available_extensions, ext)) {
					reject(fmt::format("{} is not supported", ext));
				}
			}

			if (skip_device) {
				for (const auto& ext: available_extensions) {
					LOGF("Vulkan available extension: %s, version = %u\n", ext.extensionName.data(),
					     ext.specVersion);
				}
			}
		}

		SurfaceCapabilities candidate_capabilities;
		if (!skip_device) {
			GetSurfaceCapabilities(device, surface, candidate_capabilities);

			if (!(candidate_capabilities.capabilities.supportedUsageFlags &
			      vk::ImageUsageFlagBits::eTransferDst)) {
				reject("Surface cannot be destination of blit");
			}
		}

		const auto check_format = [&](vk::Format format, vk::FormatFeatureFlags features,
		                              const char* usage) {
			if (!skip_device && !CheckFormat(device, format, true, features)) {
				reject(fmt::format("Format vk::Format::e{} cannot be used as {}",
				                   vk::to_string(format), usage));
			}
		};

		const auto depth_features = vk::FormatFeatureFlagBits::eDepthStencilAttachment;
		const auto texture_features =
		    vk::FormatFeatureFlagBits::eSampledImage | vk::FormatFeatureFlagBits::eTransferDst;
		const auto storage_features =
		    vk::FormatFeatureFlagBits::eStorageImage | vk::FormatFeatureFlagBits::eTransferDst;

		check_format(vk::Format::eD32Sfloat, depth_features, "depth buffer");
		check_format(vk::Format::eD32SfloatS8Uint, depth_features, "depth buffer");
		check_format(vk::Format::eD16Unorm, depth_features, "depth buffer");
		check_format(vk::Format::eBc3SrgbBlock, texture_features, "texture");
		check_format(vk::Format::eR8G8B8A8Srgb, texture_features, "texture");
		check_format(vk::Format::eR8Unorm, texture_features, "texture");
		check_format(vk::Format::eR8G8Unorm, texture_features, "texture");

		if (!skip_device &&
		    !CheckFormat(device, vk::Format::eR8G8B8A8Srgb, true, storage_features)) {
			LOGF("Format vk::Format::eR8G8B8A8Srgb cannot be used as storage image\n");
			check_format(vk::Format::eR8G8B8A8Unorm, storage_features, "storage image");
		}

		if (!skip_device &&
		    !CheckFormat(device, vk::Format::eB8G8R8A8Srgb, true, storage_features)) {
			LOGF("Format vk::Format::eB8G8R8A8Srgb cannot be used as storage image\n");
			check_format(vk::Format::eB8G8R8A8Unorm, storage_features, "storage image");
		}

		if (!skip_device && device_properties.limits.maxSamplerAnisotropy < 16.0f) {
			reject("maxSamplerAnisotropy < 16.0f");
		}

		if (skip_device) {
			continue;
		}

		if (best_device == nullptr ||
		    device_properties.deviceType == vk::PhysicalDeviceType::eDiscreteGpu) {
			best_device       = device;
			best_queue_family = queue_family;
			best_capabilities = std::move(candidate_capabilities);
		}
	}

	out_device       = best_device;
	out_queue_family = best_queue_family;
	if (best_device != nullptr) {
		out_capabilities = std::move(best_capabilities);
	}
}

static vk::Device VulkanCreateDevice(GraphicContext& graphics,
	                                 const std::vector<const char*>& device_extensions) {
	const auto physical_device = graphics.physical_device;
	const auto queue_family    = graphics.queue_family;
	EXIT_IF(physical_device == nullptr);
	EXIT_IF(queue_family == static_cast<uint32_t>(-1));

	const float               queue_priority = 1.0f;
	vk::DeviceQueueCreateInfo queue_create_info {};
	queue_create_info.queueFamilyIndex = queue_family;
	queue_create_info.queueCount       = 1;
	queue_create_info.pQueuePriorities = &queue_priority;

	vk::PhysicalDeviceDepthClipControlFeaturesEXT depth_clip_control {};
	depth_clip_control.depthClipControl = VK_TRUE;

	const bool workgroup_layout_extension =
	    HasExtension(device_extensions, VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME);
	vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR supported_workgroup_layout {};
	vk::PhysicalDeviceVulkan12Features supported_features12 {};
	supported_features12.pNext = workgroup_layout_extension ? &supported_workgroup_layout : nullptr;
	vk::PhysicalDeviceVulkan13Features supported_features13 {};
	supported_features13.pNext = &supported_features12;
	vk::PhysicalDeviceVulkan11Features supported_features11 {};
	supported_features11.pNext = supported_features13.pNext;
	supported_features13.pNext = &supported_features11;

	const auto robustness2_ext_enabled =
	    HasExtension(device_extensions, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);

	vk::PhysicalDeviceRobustness2FeaturesEXT supported_robustness2 {};
	if (robustness2_ext_enabled) {
		supported_robustness2.pNext = supported_features13.pNext;
		supported_features13.pNext = &supported_robustness2;
	}

	const bool mesh_extension = HasExtension(device_extensions, VK_EXT_MESH_SHADER_EXTENSION_NAME);
	vk::PhysicalDeviceMeshShaderFeaturesEXT supported_mesh {};
	supported_mesh.pNext = &supported_features13;
	vk::PhysicalDeviceFeatures2 supported_features2 {};
	supported_features2.pNext = mesh_extension ? static_cast<void*>(&supported_mesh)
	                                           : static_cast<void*>(&supported_features13);
	const bool feedback_extensions =
	    HasExtension(device_extensions, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME) &&
	    HasExtension(device_extensions, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
	vk::PhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT feedback_layout {};
	vk::PhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT feedback_dynamic {};
	if (feedback_extensions) {
		feedback_dynamic.pNext = supported_features2.pNext;
		feedback_layout.pNext  = &feedback_dynamic;
		supported_features2.pNext = &feedback_layout;
	}
	const bool provoking_extension =
	    HasExtension(device_extensions, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
	vk::PhysicalDeviceProvokingVertexFeaturesEXT provoking_vertex {};
	if (provoking_extension) {
		provoking_vertex.pNext = supported_features2.pNext;
		supported_features2.pNext = &provoking_vertex;
	}
	const bool maintenance8_extension =
	    HasExtension(device_extensions, VK_KHR_MAINTENANCE_8_EXTENSION_NAME);
	vk::PhysicalDeviceMaintenance8FeaturesKHR maintenance8 {};
	if (maintenance8_extension) {
		maintenance8.pNext = supported_features2.pNext;
		supported_features2.pNext = &maintenance8;
	}
	// Diagnostics only (KYTY_PIPELINE_STATS / KYTY_UBWC_PROBE): requested by the caller.
	const bool executable_info_extension =
	    HasExtension(device_extensions, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
	vk::PhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable_info {};
	if (executable_info_extension) {
		executable_info.pNext     = supported_features2.pNext;
		supported_features2.pNext = &executable_info;
	}
	const bool compression_control_extension =
	    HasExtension(device_extensions, VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
	vk::PhysicalDeviceImageCompressionControlFeaturesEXT compression_control {};
	if (compression_control_extension) {
		compression_control.pNext = supported_features2.pNext;
		supported_features2.pNext = &compression_control;
	}
	const bool image_atomic_int64_extension =
	    HasExtension(device_extensions, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
	const bool shader_clock_extension = HasExtension(device_extensions, VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
	vk::PhysicalDeviceShaderClockFeaturesKHR shader_clock {};
	if (shader_clock_extension) {
		shader_clock.pNext = supported_features2.pNext;
		supported_features2.pNext = &shader_clock;
	}
	vk::PhysicalDeviceShaderImageAtomicInt64FeaturesEXT image_atomic_int64 {};
	if (image_atomic_int64_extension) {
		image_atomic_int64.pNext = supported_features2.pNext;
		supported_features2.pNext = &image_atomic_int64;
	}
	// Optional extension features are queried only when their extension is enabled for this
	// device, so an absent extension is never placed in a pNext chain.
	const bool color_write_extension =
	    HasExtension(device_extensions, VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME);
	vk::PhysicalDeviceColorWriteEnableFeaturesEXT supported_color_write {};
	if (color_write_extension) {
		supported_color_write.pNext  = supported_features2.pNext;
		supported_features2.pNext    = &supported_color_write;
	}
	const bool depth_clip_enable_extension =
	    HasExtension(device_extensions, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME);
	vk::PhysicalDeviceDepthClipEnableFeaturesEXT supported_depth_clip_enable {};
	if (depth_clip_enable_extension) {
		supported_depth_clip_enable.pNext = supported_features2.pNext;
		supported_features2.pNext         = &supported_depth_clip_enable;
	}
	const bool min_lod_extension =
	    HasExtension(device_extensions, VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME);
	vk::PhysicalDeviceImageViewMinLodFeaturesEXT supported_min_lod {};
	if (min_lod_extension) {
		supported_min_lod.pNext = supported_features2.pNext;
		supported_features2.pNext = &supported_min_lod;
	}
	const bool barycentric_extension =
	    HasExtension(device_extensions, VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
	vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR supported_barycentric {};
	if (barycentric_extension) {
		supported_barycentric.pNext = supported_features2.pNext;
		supported_features2.pNext   = &supported_barycentric;
	}
	physical_device.getFeatures2(&supported_features2);
	graphics.shader_image_int64_atomics_enabled = image_atomic_int64.shaderImageInt64Atomics;

	auto& optional = graphics.optional_features;
	optional.color_write_enable =
	    color_write_extension && supported_color_write.colorWriteEnable == VK_TRUE;
	optional.depth_clip_enable =
	    depth_clip_enable_extension && supported_depth_clip_enable.depthClipEnable == VK_TRUE;
	optional.image_view_min_lod = min_lod_extension && supported_min_lod.minLod == VK_TRUE;
	optional.fragment_shader_barycentric =
	    barycentric_extension && supported_barycentric.fragmentShaderBarycentric == VK_TRUE;
	optional.depth_bounds = supported_features2.features.depthBounds == VK_TRUE;
	// --gpu-indirect: guest records carry a first instance, and the vertex prologue reads the
	// draw parameters.
	optional.gpu_indirect_draws =
	    supported_features11.shaderDrawParameters == VK_TRUE &&
	    supported_features2.features.drawIndirectFirstInstance == VK_TRUE;
	optional.multi_draw_indirect = supported_features2.features.multiDrawIndirect == VK_TRUE;

	auto features12 = WindowContext::RequiredVulkan12Features();
	features12.shaderSharedInt64Atomics = supported_features12.shaderSharedInt64Atomics;
	// PC parity: enable only when this Vulkan device advertises the core 1.2 feature.
	// On unsupported Mali/Turnip drivers samplers remain on ordinary weighted filtering.
	features12.samplerFilterMinmax = supported_features12.samplerFilterMinmax;
    // Vulkan descriptor indexing must be ENABLED at device creation, not
    // merely reported by vkGetPhysicalDeviceFeatures2. Keep it opt-in and
    // require the device to advertise every feature the bindless table uses.
    const char* requested_bindless = std::getenv("KYTY_BINDLESS_IMAGES");
    const bool bindless_requested =
        requested_bindless != nullptr && requested_bindless[0] == '1' &&
        requested_bindless[1] == '\0';
    const bool bindless_supported =
        supported_features12.runtimeDescriptorArray == VK_TRUE &&
        supported_features12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE &&
        supported_features12.descriptorBindingPartiallyBound == VK_TRUE &&
        supported_features12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
        supported_features12.descriptorBindingUpdateUnusedWhilePending == VK_TRUE;
    if (bindless_requested && bindless_supported) {
        features12.runtimeDescriptorArray = VK_TRUE;
        features12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        features12.descriptorBindingPartiallyBound = VK_TRUE;
        features12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        features12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        true; // Vulkan 1.2 uses descriptorBindingSampledImageUpdateAfterBind for samplers
        graphics.bindless_enabled = true;
    } else if (bindless_requested) {
        LOGF("Vulkan bindless request rejected: driver missing mandatory descriptor-indexing features\\n");
    }
	optional.sampler_filter_minmax = features12.samplerFilterMinmax == VK_TRUE;
	// GPU-selected storage images fall back to plain dynamic indexing without it.
	features12.shaderStorageImageArrayNonUniformIndexing =
	    VulkanFeatureDisabled("storageImageArrayNonUniformIndexing")
	        ? VK_FALSE
	        : supported_features12.shaderStorageImageArrayNonUniformIndexing;
	optional.storage_image_array_non_uniform_indexing =
	    features12.shaderStorageImageArrayNonUniformIndexing == VK_TRUE;
	{
		// Native F16 arithmetic (ShaderDeviceFeatures::native_float16, KYTY_NATIVE_FP16): needs
		// shaderFloat16 plus RTE rounding, denormal and signed-zero/inf/NaN preservation at
		// width 16 that a shader can set independently of the other widths.
		vk::PhysicalDeviceFloatControlsProperties half_controls {};
		vk::PhysicalDeviceDriverProperties        half_driver {};
		half_controls.pNext = &half_driver;
		vk::PhysicalDeviceProperties2 half_query {};
		half_query.pNext = &half_controls;
		physical_device.getProperties2(&half_query);
		const bool supported =
		    supported_features12.shaderFloat16 == VK_TRUE &&
		    half_controls.shaderDenormPreserveFloat16 == VK_TRUE &&
		    half_controls.shaderRoundingModeRTEFloat16 == VK_TRUE &&
		    half_controls.shaderSignedZeroInfNanPreserveFloat16 == VK_TRUE &&
		    half_controls.denormBehaviorIndependence == vk::ShaderFloatControlsIndependence::eAll &&
		    half_controls.roundingModeIndependence == vk::ShaderFloatControlsIndependence::eAll;
		const char* env = std::getenv("KYTY_NATIVE_FP16");
		const bool  requested = env != nullptr && *env != '\0'
		                            ? !(env[0] == '0' && env[1] == '\0')
		                            : kNativeFp16DefaultTurnip && half_driver.driverID == vk::DriverId::eMesaTurnip;
		optional.native_float16 = supported && requested;
		if (optional.native_float16) features12.shaderFloat16 = VK_TRUE;
		LOGF("Vulkan native fp16: supported=%d requested=%d (shaderFloat16=%d denormPreserve16=%d "
		     "rte16=%d szinp16=%d independence=%d/%d)\n", supported, requested,
		     supported_features12.shaderFloat16 == VK_TRUE, half_controls.shaderDenormPreserveFloat16 == VK_TRUE,
		     half_controls.shaderRoundingModeRTEFloat16 == VK_TRUE,
		     half_controls.shaderSignedZeroInfNanPreserveFloat16 == VK_TRUE,
		     static_cast<int>(half_controls.denormBehaviorIndependence),
		     static_cast<int>(half_controls.roundingModeIndependence));
	}
	vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR workgroup_layout {};
	workgroup_layout.workgroupMemoryExplicitLayout =
	    supported_workgroup_layout.workgroupMemoryExplicitLayout;
	workgroup_layout.pNext = &depth_clip_control;
	features12.pNext = workgroup_layout_extension ? static_cast<void*>(&workgroup_layout)
	                                             : static_cast<void*>(&depth_clip_control);
	auto features11 = WindowContext::RequiredVulkan11Features();
	// CPU-fallback indirect shaders also use BaseInstance when supported.
	features11.shaderDrawParameters = supported_features11.shaderDrawParameters;
	features11.pNext = features12.pNext;
	features12.pNext = &features11;
	optional.shader_shared_int64_atomics = features12.shaderSharedInt64Atomics == VK_TRUE &&
	                                       workgroup_layout.workgroupMemoryExplicitLayout == VK_TRUE;
	if (!optional.shader_shared_int64_atomics) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "WARNING: Native 64-bit LDS atomics are unavailable: shaderSharedInt64Atomics={}, "
		    "workgroupMemoryExplicitLayout={}. Shaders that need them are rejected.\n",
		    features12.shaderSharedInt64Atomics != VK_FALSE,
		    workgroup_layout.workgroupMemoryExplicitLayout != VK_FALSE));
	}
	graphics.mesh_shader_enabled = mesh_extension && supported_mesh.meshShader;

	vk::PhysicalDeviceSubgroupSizeControlProperties subgroup_size_control {};

	vk::PhysicalDeviceVulkan12Properties properties12 {};
    properties12.pNext = &subgroup_size_control;
    vk::PhysicalDeviceVulkan11Properties properties11 {};
	properties11.pNext = &properties12;

	vk::PhysicalDeviceFloatControlsProperties float_controls {};
	float_controls.pNext = &properties11;
	vk::PhysicalDeviceProperties2 properties2 {};
	properties2.pNext = &float_controls;

	if (graphics.mesh_shader_enabled) {
		subgroup_size_control.pNext = &graphics.mesh_shader_properties;
	}
	physical_device.getProperties2(&properties2);

    // The base Turnip feature set is probed at the physical-device layer.
    // No VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT is requested here:
    // selecting a backend must be transactional with the SPIR-V and host
    // bindless descriptor implementation; unsupported GPUs keep old path.
    graphics.bindless_capability = {
        .runtime_array = supported_features12.runtimeDescriptorArray == VK_TRUE,
        .non_uniform_sampled_image_indexing =
            supported_features12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE,
        .partially_bound = supported_features12.descriptorBindingPartiallyBound == VK_TRUE,
        .sampled_image_update_after_bind =
            supported_features12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE,
        .update_unused_while_pending =
            supported_features12.descriptorBindingUpdateUnusedWhilePending == VK_TRUE,
        .update_after_bind_sampled_limit = std::min(
            properties12.maxDescriptorSetUpdateAfterBindSampledImages,
            properties12.maxPerStageDescriptorUpdateAfterBindSampledImages),
        .update_after_bind_sampler_limit = std::min(
            properties12.maxDescriptorSetUpdateAfterBindSamplers,
            properties12.maxPerStageDescriptorUpdateAfterBindSamplers),
    };
    // Set 1 contains two live storage buffers in every shader stage.
    graphics.bindless_capable = graphics.bindless_capability.Usable() &&
        properties12.maxDescriptorSetUpdateAfterBindStorageBuffers >= 2u &&
        properties12.maxPerStageDescriptorUpdateAfterBindStorageBuffers >= 2u;
    if (!graphics.bindless_capable) {
        graphics.bindless_enabled = false;
        // Clear all feature bits if limits are inadequate, to avoid a feature
        // without a valid table backend on drivers with small sampled limits.
        features12.runtimeDescriptorArray = VK_FALSE;
        features12.shaderSampledImageArrayNonUniformIndexing = VK_FALSE;
        features12.descriptorBindingPartiallyBound = VK_FALSE;
        features12.descriptorBindingSampledImageUpdateAfterBind = VK_FALSE;
        features12.descriptorBindingUpdateUnusedWhilePending = VK_FALSE;

    }
    LOGF("Vulkan bindless: requested=%d enabled=%d driver_capable=%d\\n",
         bindless_requested ? 1 : 0, graphics.bindless_enabled ? 1 : 0,
         graphics.bindless_capable ? 1 : 0);
    graphics.bindless_max_sampled_images = graphics.bindless_capable
        ? graphics.bindless_capability.update_after_bind_sampled_limit : 0;
    graphics.bindless_max_samplers = graphics.bindless_capable
        ? graphics.bindless_capability.update_after_bind_sampler_limit : 0;
    if(bindless_requested) Log::WriteToConsoleAndLog(fmt::format(
        "[BINDLESS_DEVICE] requested=1 enabled={} runtime={} nonuniform={} partial={} update_after_bind={} "
        "update_unused={} sampled={} samplers={} regular_stage_sampled={} regular_set_sampled={}\n",
        graphics.bindless_enabled,graphics.bindless_capability.runtime_array,
        graphics.bindless_capability.non_uniform_sampled_image_indexing,
        graphics.bindless_capability.partially_bound,graphics.bindless_capability.sampled_image_update_after_bind,
        graphics.bindless_capability.update_unused_while_pending,
        graphics.bindless_max_sampled_images,graphics.bindless_max_samplers,
        properties2.properties.limits.maxPerStageDescriptorSampledImages,
        properties2.properties.limits.maxDescriptorSetSampledImages));
    LOGF("Vulkan bindless: hardware=%d sampled_limit=%u sampler_limit=%u "
         "(emulator backend disabled until full host+shader path)\\n",
         graphics.bindless_capable ? 1 : 0, graphics.bindless_max_sampled_images,
         graphics.bindless_max_samplers);

	graphics.subgroup_size                 = properties11.subgroupSize;
	graphics.min_subgroup_size             = subgroup_size_control.minSubgroupSize;
	graphics.max_subgroup_size             = subgroup_size_control.maxSubgroupSize;
	graphics.required_subgroup_size_stages = subgroup_size_control.requiredSubgroupSizeStages;
	graphics.subgroup_supported_stages     = properties11.subgroupSupportedStages;
	graphics.subgroup_supported_operations = properties11.subgroupSupportedOperations;
	// Vote and arithmetic are optional: the shader backend falls back to ballots / DPP lowering.
	if (VulkanFeatureDisabled("subgroupVote")) {
		graphics.subgroup_supported_operations &= ~vk::SubgroupFeatureFlags(vk::SubgroupFeatureFlagBits::eVote);
	}
	if (VulkanFeatureDisabled("subgroupArithmetic")) {
		graphics.subgroup_supported_operations &=
		    ~vk::SubgroupFeatureFlags(vk::SubgroupFeatureFlagBits::eArithmetic);
	}
	graphics.compute_subgroup_size_control_enabled =
	    supported_features13.subgroupSizeControl == VK_TRUE &&
	    (graphics.required_subgroup_size_stages & vk::ShaderStageFlagBits::eCompute) &&
	    subgroup_size_control.minSubgroupSize <= 64 &&
	    subgroup_size_control.maxSubgroupSize >= 64;

	LOGF("Vulkan subgroup: default=%u min=%u max=%u stages=0x%08x supported_stages=0x%08x "
	     "supported_ops=0x%08x size_control=%s wave64=%s max_compute_shared=%u\n",
	     graphics.subgroup_size, graphics.min_subgroup_size, graphics.max_subgroup_size,
	     static_cast<vk::ShaderStageFlags::MaskType>(graphics.required_subgroup_size_stages),
	     static_cast<vk::ShaderStageFlags::MaskType>(graphics.subgroup_supported_stages),
	     static_cast<vk::SubgroupFeatureFlags::MaskType>(graphics.subgroup_supported_operations),
	     graphics.compute_subgroup_size_control_enabled ? "true" : "false",
	     graphics.SupportsComputeWave64() ? "true" : "false",
	     graphics.physical_device_properties.limits.maxComputeSharedMemorySize);
	graphics.provoking_vertex_last_enabled = provoking_extension && provoking_vertex.provokingVertexLast;
	graphics.attachment_feedback_loop_enabled =
	    feedback_extensions && feedback_layout.attachmentFeedbackLoopLayout &&
	    feedback_dynamic.attachmentFeedbackLoopDynamicState;
	graphics.maintenance8_enabled = maintenance8_extension && maintenance8.maintenance8;
	graphics.device_clock_period_ps = RealtimeClock::PeriodPs(
	    shader_clock_extension, shader_clock.shaderDeviceClock == VK_TRUE,
	    graphics.physical_device_properties.limits.timestampPeriod);
	std::printf("[SHADER_CLOCK] shader_device_clock=%d period_ps=%u shift=%u\n",
	            graphics.device_clock_period_ps != 0, graphics.device_clock_period_ps,
	            RealtimeClock::Shift(graphics.device_clock_period_ps));
	LOGF("Vulkan maintenance8 support: %s\n",
	     graphics.maintenance8_enabled ? "true" : "false");
	LOGF("Vulkan depth feedback support: %s\n",
	     graphics.attachment_feedback_loop_enabled ? "true" : "false");
	if (graphics.mesh_shader_enabled) {
		LOGF("Vulkan MeshEXT: invocations=%u vertices=%u primitives=%u shared=%u\n",
		     graphics.mesh_shader_properties.maxMeshWorkGroupInvocations,
		     graphics.mesh_shader_properties.maxMeshOutputVertices,
		     graphics.mesh_shader_properties.maxMeshOutputPrimitives,
		     graphics.mesh_shader_properties.maxMeshSharedMemorySize);
	} else {
		LOGF("Vulkan MeshEXT: unsupported; mesh stages are emulated with compute shaders\n");
	}
	// VulkanFindPhysicalDevice already checked the required creation features. These
	// requirements are specific to this creation path and are not part of device selection.
	EXIT_NOT_IMPLEMENTED(supported_features2.features.shaderInt64 != VK_TRUE);
	EXIT_NOT_IMPLEMENTED(supported_features2.features.vertexPipelineStoresAndAtomics != VK_TRUE);
	EXIT_NOT_IMPLEMENTED(supported_features2.features.dualSrcBlend != VK_TRUE);
	vk::PhysicalDeviceFeatures device_features {};
	device_features.fragmentStoresAndAtomics = VK_TRUE;
	device_features.samplerAnisotropy        = supported_features2.features.samplerAnisotropy;
	graphics.sampler_anisotropy_enabled      = device_features.samplerAnisotropy == VK_TRUE;
	device_features.robustBufferAccess       = VK_TRUE;
	device_features.depthBounds = graphics.optional_features.depth_bounds ? VK_TRUE : VK_FALSE;
#if !defined(__APPLE__)
	device_features.depthClamp = VK_TRUE;
#endif
	device_features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
	device_features.shaderStorageImageArrayDynamicIndexing =
	    supported_features2.features.shaderStorageImageArrayDynamicIndexing;
	device_features.shaderImageGatherExtended            = VK_TRUE;
	device_features.shaderResourceMinLod = supported_features2.features.shaderResourceMinLod;
	optional.shader_resource_min_lod = device_features.shaderResourceMinLod == VK_TRUE;
	device_features.independentBlend                     = VK_TRUE;
	device_features.occlusionQueryPrecise = supported_features2.features.occlusionQueryPrecise;
	graphics.occlusion_query_precise_enabled = device_features.occlusionQueryPrecise == VK_TRUE;
	device_features.dualSrcBlend                         = VK_TRUE;
	device_features.tessellationShader                   = VK_TRUE;
	device_features.sampleRateShading                    = VK_TRUE;
	device_features.depthBiasClamp                       = VK_TRUE;
	device_features.shaderClipDistance                   = VK_TRUE;
	device_features.shaderCullDistance                   = VK_TRUE;
	device_features.largePoints                          = VK_TRUE;
	device_features.multiViewport                        = VK_TRUE;
	device_features.fillModeNonSolid                      = VK_TRUE;
	device_features.vertexPipelineStoresAndAtomics       = VK_TRUE;
	device_features.drawIndirectFirstInstance = optional.gpu_indirect_draws ? VK_TRUE : VK_FALSE;
	device_features.multiDrawIndirect         = optional.multi_draw_indirect ? VK_TRUE : VK_FALSE;
	// The geometry stage only emulates fragment barycentrics, so it is enabled only without them.
	optional.geometry_shader = !optional.fragment_shader_barycentric &&
	                           supported_features2.features.geometryShader == VK_TRUE;
	device_features.geometryShader = optional.geometry_shader ? VK_TRUE : VK_FALSE;
	optional.geometry_point_size =
	    optional.geometry_shader &&
	    supported_features2.features.shaderTessellationAndGeometryPointSize == VK_TRUE;
	device_features.shaderTessellationAndGeometryPointSize =
	    optional.geometry_point_size ? VK_TRUE : VK_FALSE;
	if (optional.geometry_shader) {
		const auto& limits = graphics.physical_device_properties.limits;
		const auto  components =
		    std::min({limits.maxVertexOutputComponents, limits.maxTessellationEvaluationOutputComponents,
		              limits.maxGeometryInputComponents, limits.maxGeometryOutputComponents,
		              limits.maxFragmentInputComponents});
		optional.geometry_varying_locations = components / 4u;
		LOGF("Vulkan geometry stage for emulated fragment barycentrics: varying locations=%u "
		     "total output components=%u point size=%d\n",
		     optional.geometry_varying_locations, limits.maxGeometryTotalOutputComponents,
		     optional.geometry_point_size);
	}
	graphics.sample_rate_shading_enabled                 = true;
	device_features.shaderInt64 = VK_TRUE;
	device_features.shaderFloat64 =
	    supported_features2.features.shaderFloat64 &&
	    float_controls.shaderSignedZeroInfNanPreserveFloat64;
	optional.shader_float64 = device_features.shaderFloat64 == VK_TRUE;
	optional.shader_signed_zero_inf_nan_preserve_f32 =
	    float_controls.shaderSignedZeroInfNanPreserveFloat32 == VK_TRUE;
	// if (device_features.shaderFloat64 && !float_controls.shaderDenormPreserveFloat64) {
	// 	Log::WriteToConsoleAndLog(
	// 	    "WARNING: Vulkan device does not guarantee FP64 denormal preservation; "
	// 	    "continuing with native FP64 arithmetic. Very small values may be flushed to zero.\n");
	// }

	// Fragment barycentrics, when enabled, sit between Vulkan 1.3 / robustness2 and Vulkan 1.2.
	vk::PhysicalDeviceFragmentShaderBarycentricFeaturesKHR fragment_barycentric {};
	void*                                                  features12_predecessor = &features12;
	if (optional.fragment_shader_barycentric) {
		fragment_barycentric.fragmentShaderBarycentric = VK_TRUE;
		fragment_barycentric.pNext                     = &features12;
		features12_predecessor                         = &fragment_barycentric;
	}

	vk::PhysicalDeviceRobustness2FeaturesEXT robustness2 {};
	robustness2.pNext = features12_predecessor;
	if (robustness2_ext_enabled) {
		robustness2.robustBufferAccess2 = supported_robustness2.robustBufferAccess2;
		robustness2.robustImageAccess2  = supported_robustness2.robustImageAccess2;
		robustness2.nullDescriptor      = supported_robustness2.nullDescriptor;
	}
	optional.null_descriptor = robustness2_ext_enabled && robustness2.nullDescriptor == VK_TRUE &&
	                           !VulkanFeatureDisabled("nullDescriptor");
	if (robustness2_ext_enabled && robustness2.robustBufferAccess2 == VK_TRUE) {
		vk::PhysicalDeviceRobustness2PropertiesEXT robustness2_properties {};
		vk::PhysicalDeviceProperties2              robustness2_query {};
		robustness2_query.pNext = &robustness2_properties;
		graphics.physical_device.getProperties2(&robustness2_query);
		optional.robust_buffer_access2_dword =
		    robustness2_properties.robustStorageBufferAccessSizeAlignment <= 4;
		optional.robust_uniform_buffer_access2 =
		    robustness2_properties.robustUniformBufferAccessSizeAlignment <= 16;
		LOGF("Vulkan robustBufferAccess2: storage alignment=%" PRIu64 " uniform alignment=%" PRIu64 "\n",
		     static_cast<uint64_t>(robustness2_properties.robustStorageBufferAccessSizeAlignment),
		     static_cast<uint64_t>(robustness2_properties.robustUniformBufferAccessSizeAlignment));
	}

	auto features13 = WindowContext::RequiredVulkan13Features();
	features13.pNext = robustness2_ext_enabled ? static_cast<void*>(&robustness2)
	                                           : features12_predecessor;
	features13.robustImageAccess   = supported_features13.robustImageAccess;
	features13.subgroupSizeControl =
	    graphics.compute_subgroup_size_control_enabled ? VK_TRUE : VK_FALSE;

	LOGF("Vulkan robustness: robustImageAccess=%s robustImageAccess2=%s\n",
	     features13.robustImageAccess == VK_TRUE ? "true" : "false",
	     robustness2_ext_enabled && robustness2.robustImageAccess2 == VK_TRUE ? "true" : "false");

	{
		const auto& opt = graphics.optional_features;
		LOGF("Vulkan optional features: depthClipEnable=%d colorWriteEnable=%d "
		     "fragmentShaderBarycentric=%d depthBounds=%d imageViewMinLod=%d shaderFloat64=%d "
		     "sharedInt64Atomics=%d signedZeroInfNanPreserveF32=%d nullDescriptor=%d "
		     "storageImageArrayNonUniformIndexing=%d subgroupVote=%d subgroupArithmetic=%d\n",
		     opt.depth_clip_enable, opt.color_write_enable, opt.fragment_shader_barycentric,
		     opt.depth_bounds, opt.image_view_min_lod, opt.shader_float64,
		     opt.shader_shared_int64_atomics, opt.shader_signed_zero_inf_nan_preserve_f32,
		     opt.null_descriptor, opt.storage_image_array_non_uniform_indexing,
		     graphics.SubgroupOperationSupported(vk::SubgroupFeatureFlagBits::eVote),
		     graphics.SubgroupOperationSupported(vk::SubgroupFeatureFlagBits::eArithmetic));
	}
	// Enable only the optional extension features that were probed as supported. They chain
	// behind depthClipControl, which is always enabled.
	vk::PhysicalDeviceColorWriteEnableFeaturesEXT color_write_ext {};
	vk::PhysicalDeviceDepthClipEnableFeaturesEXT  depth_clip_enable {};
	vk::PhysicalDeviceImageViewMinLodFeaturesEXT  image_view_min_lod {};
	void*                                         optional_chain = nullptr;
	if (optional.color_write_enable) {
		color_write_ext.colorWriteEnable = VK_TRUE;
		color_write_ext.pNext            = optional_chain;
		optional_chain                   = &color_write_ext;
	}
	if (optional.depth_clip_enable) {
		depth_clip_enable.depthClipEnable = VK_TRUE;
		depth_clip_enable.pNext           = optional_chain;
		optional_chain                    = &depth_clip_enable;
	}
	if (optional.image_view_min_lod) {
		image_view_min_lod.minLod = VK_TRUE;
		image_view_min_lod.pNext  = optional_chain;
		optional_chain            = &image_view_min_lod;
	}
	depth_clip_control.pNext = optional_chain;

	vk::DeviceCreateInfo create_info {};
	vk::PhysicalDeviceMeshShaderFeaturesEXT mesh_features {};
	mesh_features.pNext                 = &features13;
	mesh_features.meshShader            = graphics.mesh_shader_enabled;
	feedback_dynamic.pNext =
	    mesh_extension ? static_cast<void*>(&mesh_features) : static_cast<void*>(&features13);
	create_info.pNext = graphics.attachment_feedback_loop_enabled
	                        ? static_cast<void*>(&feedback_layout)
	                        : feedback_dynamic.pNext;
	if (graphics.provoking_vertex_last_enabled) {
		provoking_vertex.pNext = const_cast<void*>(create_info.pNext);
		provoking_vertex.transformFeedbackPreservesProvokingVertex = VK_FALSE;
		create_info.pNext = &provoking_vertex;
	}
	if (graphics.shader_image_int64_atomics_enabled) {
		image_atomic_int64.pNext = const_cast<void*>(create_info.pNext);
		image_atomic_int64.sparseImageInt64Atomics = VK_FALSE;
		create_info.pNext = &image_atomic_int64;
	}
	if (graphics.maintenance8_enabled) {
		maintenance8.pNext = const_cast<void*>(create_info.pNext);
		create_info.pNext = &maintenance8;
	}
	if (graphics.device_clock_period_ps != 0u) {
		shader_clock.shaderSubgroupClock = VK_FALSE;
		shader_clock.pNext = const_cast<void*>(create_info.pNext);
		create_info.pNext = &shader_clock;
	}
	if (executable_info_extension && executable_info.pipelineExecutableInfo == VK_TRUE) {
		executable_info.pNext = const_cast<void*>(create_info.pNext);
		create_info.pNext     = &executable_info;
		graphics.pipeline_executable_info_enabled = true;
	}
	vk::PhysicalDeviceFaultFeaturesEXT device_fault {};
	if (graphics.device_fault_enabled) {
		device_fault.deviceFault = VK_TRUE;
		device_fault.pNext       = const_cast<void*>(create_info.pNext);
		create_info.pNext        = &device_fault;
	}
	if (compression_control_extension && compression_control.imageCompressionControl == VK_TRUE) {
		compression_control.pNext = const_cast<void*>(create_info.pNext);
		create_info.pNext         = &compression_control;
		graphics.image_compression_probe_enabled = true;
	}
	create_info.pQueueCreateInfos       = &queue_create_info;
	create_info.queueCreateInfoCount    = 1;
	create_info.enabledExtensionCount   = static_cast<uint32_t>(device_extensions.size());
	create_info.ppEnabledExtensionNames = device_extensions.data();
	create_info.pEnabledFeatures        = &device_features;

	vk::Device device = nullptr;

	auto result = physical_device.createDevice(&create_info, nullptr, &device);
	if (result != vk::Result::eSuccess) {
		LOGF("vkCreateDevice failed: %s\n", vk::to_string(result).c_str());
		return nullptr;
	}

	return device;
}

static void VulkanGetExtensions(VulkanExtensions& r) {
	uint32_t required_extensions_count = 0;

	const char* const* extensions = SDL_Vulkan_GetInstanceExtensions(&required_extensions_count);
	EXIT_NOT_IMPLEMENTED(extensions == nullptr);
	EXIT_NOT_IMPLEMENTED(required_extensions_count == 0);
	r.required_extensions.assign(extensions, extensions + required_extensions_count);

	r.available_extensions =
	    EnumerateVulkan<vk::ExtensionProperties>( // @suppress("Ambiguous problem")
	        "vkEnumerateInstanceExtensionProperties",
	        [](uint32_t* count, vk::ExtensionProperties* values) {
		        return vk::enumerateInstanceExtensionProperties(nullptr, count, values);
	        });

	const auto& vvl            = VulkanValidation::Requested();
	r.enable_validation_layers = Config::VulkanValidationEnabled() || vvl.requested;
	if (Config::HdrEnabled() &&
	    HasExtension(r.available_extensions, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) &&
	    !HasExtension(r.required_extensions, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
		r.required_extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
	}

	if (HasExtension(r.available_extensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
		r.required_extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	} else {
		r.enable_validation_layers = false;
	}

	for (const char* ext: r.required_extensions) {
		LOGF("Vulkan required extension: %s\n", ext);
	}

	for (const auto& ext: r.available_extensions) {
		LOGF("Vulkan available extension: %s, version = %u\n", ext.extensionName.data(),
		     ext.specVersion);
	}

	r.available_layers = EnumerateVulkan<vk::LayerProperties>( // @suppress("Ambiguous problem")
	    "vkEnumerateInstanceLayerProperties", [](uint32_t* count, vk::LayerProperties* values) {
		    return vk::enumerateInstanceLayerProperties(count, values);
	    });

	for (const auto& l: r.available_layers) {
		LOGF("Vulkan available layer: %s, specVersion = %u, implVersion = %u, %s\n",
		     l.layerName.data(), l.specVersion, l.implementationVersion, l.description.data());
	}

	r.required_layers = {"VK_LAYER_KHRONOS_validation"};

	if (r.enable_validation_layers) {
		for (const char* l: r.required_layers) {
			if (!HasLayer(r.available_layers, l)) {
				LOGF("%sno validation layer: %s\n", vvl.requested ? "[vvl] KYTY_VK_VALIDATION: " : "",
				     l);
				r.enable_validation_layers = false;
				break;
			}
		}
	}

	if (r.enable_validation_layers) {
		auto available_extensions = EnumerateVulkan<vk::ExtensionProperties>(
		    "vkEnumerateInstanceExtensionProperties",
		    [](uint32_t* count, vk::ExtensionProperties* values) {
			    return vk::enumerateInstanceExtensionProperties("VK_LAYER_KHRONOS_validation",
			                                                    count, values);
		    });

		for (const auto& ext: available_extensions) {
			LOGF("VK_LAYER_KHRONOS_validation available extension: %s, version = %u\n",
			     ext.extensionName.data(), ext.specVersion);
		}

		if (vvl.requested) {
			// KYTY_VK_VALIDATION configures the layer with VkLayerSettingsCreateInfoEXT.
			if (HasExtension(available_extensions, VK_EXT_LAYER_SETTINGS_EXTENSION_NAME)) {
				r.required_extensions.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
			} else {
				LOGF("[vvl] the layer has no %s; it runs with its default settings\n",
				     VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
			}
		} else if (HasExtension(available_extensions, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) {
			r.required_extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
		} else {
			r.enable_validation_layers = false;
		}
	}
}

static VKAPI_ATTR vk::Bool32 VKAPI_CALL VulkanDebugMessengerCallback(
    vk::DebugUtilsMessageSeverityFlagBitsEXT      message_severity,
    vk::DebugUtilsMessageTypeFlagsEXT             message_types,
    const vk::DebugUtilsMessengerCallbackDataEXT* callback_data, void* /*user_data*/) {
	EXIT_IF(callback_data == nullptr);
	EXIT_IF(callback_data->pMessage == nullptr);

	const char*     severity_str   = nullptr;
	fmt::text_style severity_style = Log::Color::Default;
	bool            skip           = false;
	bool            error          = false;
	bool            debug_printf   = false;
	switch (message_severity) {
		case vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose:
			severity_str   = "V";
			severity_style = Log::Color::BrightWhite;
			skip           = true;
			break;
		case vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo:
			if ((message_types & vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation) &&
			    Config::SpirvDebugPrintfEnabled() && callback_data->pMessageIdName != nullptr &&
			    strcmp(callback_data->pMessageIdName, "UNASSIGNED-DEBUG-PRINTF") == 0) {
				debug_printf   = true;
				severity_style = Log::Color::BrightYellow;
				skip           = true;
			} else {
				severity_str   = "I";
				severity_style = Log::Color::Default;
				skip           = true;
			}
			break;
		case vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning:
			severity_str   = "W";
			severity_style = Log::Color::Red;
			break;
		case vk::DebugUtilsMessageSeverityFlagBitsEXT::eError:
			severity_str   = "E";
			severity_style = Log::Color::BrightRed;
			// Only validation errors are fatal; GENERAL-type errors can come
			// from unrelated loader/layer issues (e.g. a broken overlay).
			error = static_cast<bool>(message_types &
			                          vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation);
			break;
		default: severity_str = "?";
	}

	if (error) {
		EXIT_COLOR(severity_style, "[Vulkan][%s][%u]: %s\n", severity_str,
		           static_cast<uint32_t>(message_types), callback_data->pMessage);
	}

	if (!skip) {
		LOGF_COLOR(severity_style, "[Vulkan][%s][%u]: %s\n", severity_str,
		           static_cast<uint32_t>(message_types), callback_data->pMessage);
	}

	if (debug_printf) {
		auto strs = Common::Split(std::string(callback_data->pMessage), '|');
		if (!strs.empty()) {
			LOGF_COLOR(severity_style, "%s\n", strs[strs.size() - 1].c_str());
		}
	}

	return VK_FALSE;
}

static VKAPI_ATTR vk::Result VKAPI_CALL VulkanCreateDebugUtilsMessengerEXT(
    vk::Instance instance, const vk::DebugUtilsMessengerCreateInfoEXT* create_info,
    const vk::AllocationCallbacks* allocator, vk::DebugUtilsMessengerEXT* messenger) {
	EXIT_IF(instance == nullptr);

	if (auto func = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateDebugUtilsMessengerEXT; func != nullptr) {
		return instance.createDebugUtilsMessengerEXT(create_info, allocator, messenger);
	}
	return vk::Result::eErrorExtensionNotPresent;
}

static void VulkanCheckInstanceVersion() {
	uint32_t version = VK_API_VERSION_1_0;

	if (VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceVersion != nullptr) {
		auto result = vk::enumerateInstanceVersion(&version);
		if (result != vk::Result::eSuccess) {
			EXIT("Could not query Vulkan loader version: %s\n", vk::to_string(result).c_str());
		}
	}

	LOGF("Vulkan loader version: %u.%u.%u\n", VK_VERSION_MAJOR(version), VK_VERSION_MINOR(version),
	     VK_VERSION_PATCH(version));
	if (version < VULKAN_TARGET_API_VERSION) {
		EXIT("Vulkan %u.%u is required, but loader supports only %u.%u.%u\n",
		     VK_VERSION_MAJOR(VULKAN_TARGET_API_VERSION),
		     VK_VERSION_MINOR(VULKAN_TARGET_API_VERSION), VK_VERSION_MAJOR(version),
		     VK_VERSION_MINOR(version), VK_VERSION_PATCH(version));
	}
}

void WindowContext::CreateVulkan() {
	EXIT_IF(window == nullptr);
	EXIT_IF(graphic_ctx.instance != nullptr);
	EXIT_IF(graphic_ctx.physical_device != nullptr);
	EXIT_IF(graphic_ctx.device != nullptr);
	EXIT_IF(surface != nullptr);

	auto get_instance_proc_addr = VulkanDriver::LoadInstanceProcAddr();
	if (get_instance_proc_addr == nullptr) {
		EXIT("Could not load Vulkan: %s\n", SDL_GetError());
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(get_instance_proc_addr);

	VulkanExtensions r;
	VulkanGetExtensions(r);
	VulkanCheckInstanceVersion();

	vk::ApplicationInfo app_info {};
	app_info.pApplicationName   = "Kyty";
	app_info.applicationVersion = 1;
	app_info.pEngineName        = "Kyty";
	app_info.engineVersion      = 1;
	app_info.apiVersion         = VULKAN_TARGET_API_VERSION; // NOLINT

	if (Config::SpirvDebugPrintfEnabled() && Config::GpuAssistedValidationEnabled()) {
		EXIT("--spirv-debug-printf and --gpu-assisted-validation are mutually exclusive\n");
	}

	vk::ValidationFeatureEnableEXT enabled_features[3]    = {};
	uint32_t                       enabled_features_count = 0;
#ifdef KYTY_ENABLE_BEST_PRACTICES
	enabled_features[enabled_features_count++] = vk::ValidationFeatureEnableEXT::eBestPractices;
#endif
#ifdef KYTY_ENABLE_DEBUG_PRINTF
	if (Config::SpirvDebugPrintfEnabled()) {
		enabled_features[enabled_features_count++] = vk::ValidationFeatureEnableEXT::eDebugPrintf;
	}
#endif
	if (Config::GpuAssistedValidationEnabled()) {
		enabled_features[enabled_features_count++] = vk::ValidationFeatureEnableEXT::eGpuAssisted;
		LOGF("Vulkan GPU-assisted validation is enabled; expect a large slowdown\n");
		std::printf("Vulkan GPU-assisted validation is enabled; expect a large slowdown\n");
		std::fflush(stdout);
	}

	vk::ValidationFeaturesEXT validation_features {};
	validation_features.enabledValidationFeatureCount  = enabled_features_count;
	validation_features.pEnabledValidationFeatures     = enabled_features;

	vk::DebugUtilsMessengerCreateInfoEXT dbg_create_info {};
	dbg_create_info.pNext           = &validation_features;
	dbg_create_info.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose |
	                                  vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo |
	                                  vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
	                                  vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
	dbg_create_info.messageType     = vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
	                                  vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
	                                  vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;
	dbg_create_info.pfnUserCallback = VulkanDebugMessengerCallback;

	// KYTY_VK_VALIDATION: layer settings instead of validation features, a non-fatal deduplicating
	// callback, warnings and errors only.
	const bool vvl_active = r.enable_validation_layers && VulkanValidation::Requested().requested;
	std::optional<VulkanValidation::LayerSettings> vvl_settings;
	if (vvl_active) {
		vvl_settings.emplace();
		dbg_create_info.pNext           = vvl_settings->Info();
		dbg_create_info.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
		                                  vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
		dbg_create_info.pfnUserCallback = VulkanValidation::MessengerCallback;
	}

	vk::InstanceCreateInfo inst_info {};
	inst_info.pNext                   = (r.enable_validation_layers ? &dbg_create_info : nullptr);
#if defined(__APPLE__)
	// MoltenVK requires VK_KHR_portability_enumeration + flag to surface
	// portability devices. Without this, enumeratePhysicalDevices hides the
	// MoltenVK adapter on some driver versions.
	if (HasExtension(r.available_extensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
		if (!HasExtension(r.required_extensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
			r.required_extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
		}
		inst_info.flags |= vk::InstanceCreateFlagBits::eEnumeratePortabilityKHR;
		LOGF("Vulkan instance: enabled %s\n", VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
	}
#endif
	inst_info.pApplicationInfo        = &app_info;
	inst_info.enabledExtensionCount   = static_cast<uint32_t>(r.required_extensions.size());
	inst_info.ppEnabledExtensionNames = r.required_extensions.data();
    std::vector<const char*> active_layers;
    if(r.enable_validation_layers)active_layers=r.required_layers;
    const bool p8_layer=DemonsP8Capture::Configure(
        HasLayer(r.available_layers,DemonsP8Capture::Layer),
        HasExtension(r.required_extensions,VK_EXT_DEBUG_UTILS_EXTENSION_NAME));
    if(p8_layer)active_layers.push_back(DemonsP8Capture::Layer);
    inst_info.enabledLayerCount=static_cast<uint32_t>(active_layers.size());
    inst_info.ppEnabledLayerNames=active_layers.empty()?nullptr:active_layers.data();

	vk::Result result = vk::createInstance(&inst_info, nullptr, &graphic_ctx.instance);
	if (result != vk::Result::eSuccess && p8_layer) {
        DemonsP8Capture::available.store(false);
        DemonsP8Capture::Status("layer_instance_creation_failed");
        // Keep the original driver rather than silently changing the experimental backend.
        active_layers.pop_back();
        inst_info.enabledLayerCount=static_cast<uint32_t>(active_layers.size());
        inst_info.ppEnabledLayerNames=active_layers.empty()?nullptr:active_layers.data();
        result=vk::createInstance(&inst_info,nullptr,&graphic_ctx.instance);
    }
	if (result != vk::Result::eSuccess) {
		// A custom driver (--gpu-driver) that loads but cannot create an instance falls back to the
		// system driver once, with the same instance parameters.
		if (auto system_gipa = VulkanDriver::FallBackToSystemDriver(); system_gipa != nullptr) {
			LOGF("vkCreateInstance with the custom driver failed: %s\n", vk::to_string(result).c_str());
			VULKAN_HPP_DEFAULT_DISPATCHER.init(system_gipa);
			result = vk::createInstance(&inst_info, nullptr, &graphic_ctx.instance);
		}
	}
	switch (result) {
		case vk::Result::eSuccess: break;
		case vk::Result::eErrorIncompatibleDriver:
			EXIT("Unable to find a compatible Vulkan Driver");
		default: EXIT("Could not create a Vulkan instance (for unknown reasons)");
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(graphic_ctx.instance);

	if (r.enable_validation_layers) {
		dbg_create_info.pNext = nullptr;
		if (VulkanCreateDebugUtilsMessengerEXT(graphic_ctx.instance, &dbg_create_info, nullptr,
		                                       &graphic_ctx.debug_messenger) !=
		    vk::Result::eSuccess) {
			EXIT("Could not create debug messenger");
		}
		if (vvl_active) {
			AddGpuFatalHook([](vk::Result /*result*/) { VulkanValidation::LogSummary("GPU fatal"); });
			SetDebugLabelsEnabled(true);
			LOGF("[vvl] KYTY_VK_VALIDATION active: core=%d sync=%d gpuav=%d\n",
			     VulkanValidation::Requested().core ? 1 : 0, VulkanValidation::Requested().sync ? 1 : 0,
			     VulkanValidation::Requested().gpuav ? 1 : 0);
		}
	}

	vk::SurfaceKHR::CType native_surface = VK_NULL_HANDLE;
	if (!VulkanDriver::CreateSurface(window, graphic_ctx.instance, &native_surface)) {
		EXIT("Could not create a Vulkan surface: %s\n", SDL_GetError());
	}
	surface = native_surface;

	// Optional extensions (VK_EXT_depth_clip_enable, VK_EXT_color_write_enable,
	// VK_EXT_image_view_min_lod, VK_KHR_fragment_shader_barycentric) are requested per device in
	// VulkanCreateDevice's caller when advertised; their absence never rejects a device.
	std::vector<const char*> device_extensions = {
	    VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME,
	    VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, "VK_KHR_maintenance1"};

#if defined(__APPLE__)
	// MoltenVK requires VK_KHR_portability_subset per the Vulkan portability spec.
	device_extensions.push_back("VK_KHR_portability_subset");
#endif

#ifdef KYTY_ENABLE_DEBUG_PRINTF
	if (Config::SpirvDebugPrintfEnabled()) {
		device_extensions.push_back(VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME);
	}
#endif

	std::string rejected_devices;
	VulkanFindPhysicalDevice(graphic_ctx.instance, surface, device_extensions, surface_capabilities,
	                         graphic_ctx.physical_device, graphic_ctx.queue_family,
	                         rejected_devices);

	if (graphic_ctx.physical_device == nullptr) {
		EXIT("Could not find suitable device:%s", rejected_devices.c_str());
	}

	vk::PhysicalDeviceDriverProperties         driver_properties {};
	vk::PhysicalDevicePushDescriptorProperties push_descriptor_properties {};
	push_descriptor_properties.pNext = &driver_properties;
	vk::PhysicalDeviceProperties2              physical_device_properties {};
	physical_device_properties.pNext = &push_descriptor_properties;
	graphic_ctx.physical_device.getProperties2(&physical_device_properties);
	graphic_ctx.driver_id = driver_properties.driverID;
	graphic_ctx.physical_device_properties = physical_device_properties.properties;
	graphic_ctx.max_push_descriptors       = push_descriptor_properties.maxPushDescriptors;
	graphic_ctx.physical_device.getMemoryProperties(&graphic_ctx.physical_device_memory_properties);
	const auto& device_properties = graphic_ctx.GetPhysicalDeviceProperties();

	LOGF("Select device: %s\n", device_properties.deviceName.data());
	VulkanDriver::LogDeviceCaps(graphic_ctx.physical_device);

	const vk::PhysicalDeviceImageFormatInfo2 block_texel_view_info {
	    .format = vk::Format::eBc1RgbaUnormBlock,
	    .type = vk::ImageType::e2D,
	    .tiling = vk::ImageTiling::eOptimal,
	    .usage = vk::ImageUsageFlagBits::eSampled,
	    .flags = vk::ImageCreateFlagBits::eBlockTexelViewCompatible,
	};
	const auto block_texel_view_props =
	    graphic_ctx.physical_device.getImageFormatProperties2(block_texel_view_info);
	graphic_ctx.supports_block_texel_view = block_texel_view_props.result == vk::Result::eSuccess;
	LOGF("Block Texel View support: %s\n", graphic_ctx.supports_block_texel_view ? "Yes" : "No");

	{
		auto available_extensions = EnumerateVulkan<vk::ExtensionProperties>(
		    "vkEnumerateDeviceExtensionProperties",
		    [&](uint32_t* count, vk::ExtensionProperties* values) {
			    return graphic_ctx.physical_device.enumerateDeviceExtensionProperties(
			        nullptr, count, values);
		    });

		if (HasExtension(available_extensions, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
			device_extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
			graphic_ctx.memory_budget_ext_enabled = true;
		}
		for (const auto* extension: {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
		                             VK_KHR_MAINTENANCE_8_EXTENSION_NAME,
		                             VK_KHR_SHADER_CLOCK_EXTENSION_NAME,
		                             VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME,
		                             VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME,
		                             VK_EXT_MESH_SHADER_EXTENSION_NAME,
		                             VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME,
		                             VK_EXT_DEPTH_RANGE_UNRESTRICTED_EXTENSION_NAME,
		                             VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME,
		                             VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME,
		                             VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME,
		                             VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME}) {
			if (HasExtension(available_extensions, extension)) {
				device_extensions.push_back(extension);
			}
		}
		if (PipelineStats::Requested() &&
		    HasExtension(available_extensions,
		                 VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
			device_extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
		}
		if (UbwcProbe::Requested() &&
		    HasExtension(available_extensions, VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME)) {
			device_extensions.push_back(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME);
		}
		if (HasExtension(available_extensions, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME) &&
		    HasExtension(available_extensions, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME)) {
			device_extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
			device_extensions.push_back(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
		}
		if (HasExtension(available_extensions, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
			vk::PhysicalDeviceFaultFeaturesEXT fault {};
			vk::PhysicalDeviceFeatures2        features {};
			features.pNext = &fault;
			graphic_ctx.physical_device.getFeatures2(&features);
			if (fault.deviceFault == VK_TRUE) {
				device_extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
				graphic_ctx.device_fault_enabled = true;
			}
		}
		LOGF("Vulkan device fault reports: %s\n", graphic_ctx.device_fault_enabled ? "on" : "off");
	}

	graphic_ctx.device = VulkanCreateDevice(graphic_ctx, device_extensions);
	if (graphic_ctx.device == nullptr) {
		EXIT("Could not create device");
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(graphic_ctx.device);
	if (graphic_ctx.device_fault_enabled) {
		EnableDeviceFaultReport(graphic_ctx.device);
	}
	graphic_ctx.device.getQueue(graphic_ctx.queue_family, 0, &graphic_ctx.queue);
	EXIT_IF(graphic_ctx.queue == nullptr);

	if (!graphic_ctx.CreateAllocator()) {
		EXIT("Could not create Vulkan memory allocator");
	}

	render_context = std::make_unique<RenderContext>(graphic_ctx);
	LibKernel::Memory::InstallGpuResources(render_context.get());
	presenter = std::make_unique<Presenter>(*this);
}

void WindowContext::RefreshSurfaceCapabilities() {
	EXIT_IF(graphic_ctx.physical_device == nullptr || surface == nullptr);
	GetSurfaceCapabilities(graphic_ctx.physical_device, surface, surface_capabilities);
}

void WindowContext::DestroySurface() {
	if (surface != nullptr) {
		graphic_ctx.instance.destroySurfaceKHR(surface, nullptr);
		surface = nullptr;
	}
}

bool WindowContext::RecreateSurface() {
	EXIT_IF(window == nullptr || graphic_ctx.instance == nullptr);
	DestroySurface();
	vk::SurfaceKHR::CType native_surface = VK_NULL_HANDLE;
	if (!VulkanDriver::CreateSurface(window, graphic_ctx.instance, &native_surface)) {
		// Android: no ANativeWindow while the app is in the background. Not fatal; the presenter
		// drops frames and tries again after the app returns.
		LOGF("Could not recreate the Vulkan surface: %s\n", SDL_GetError());
		return false;
	}
	surface = native_surface;
	return true;
}

WindowContext::~WindowContext() {
	ShutdownSystemOverlayInput();
	presenter.reset();
	LibKernel::Memory::InstallGpuResources(nullptr);
	render_context.reset();

	if (graphic_ctx.device != nullptr) {
		RequireVulkanSuccess(graphic_ctx.device.waitIdle(), "wait for Vulkan device shutdown");
		graphic_ctx.DestroyAllocator();
		graphic_ctx.device.destroy(nullptr);
		graphic_ctx.device = nullptr;
		graphic_ctx.queue  = nullptr;
	}
	if (surface != nullptr) {
		graphic_ctx.instance.destroySurfaceKHR(surface, nullptr);
		surface = nullptr;
	}
	if (graphic_ctx.debug_messenger != nullptr) {
		graphic_ctx.instance.destroyDebugUtilsMessengerEXT(graphic_ctx.debug_messenger, nullptr);
		graphic_ctx.debug_messenger = nullptr;
	}
	if (graphic_ctx.instance != nullptr) {
		graphic_ctx.instance.destroy(nullptr);
		graphic_ctx.instance        = nullptr;
		graphic_ctx.physical_device = nullptr;
	}
	if (window != nullptr) {
		SDL_DestroyWindow(window);
		window = nullptr;
	}
	SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
}

} // namespace Libs::Graphics
