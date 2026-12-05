#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_BLITHELPER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_BLITHELPER_H_

#include "common/common.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <compare>
#include <array>
#include <memory>
#include <vector>

namespace Libs::Graphics {

class CommandScheduler;
class Image;
class Buffer;
struct GraphicContext;

class BlitHelper final {
public:
	inline static constexpr auto ColorToMsDepthLayout =
	    vk::ImageLayout::eDepthStencilAttachmentOptimal;

	BlitHelper(GraphicContext& graphics, CommandScheduler& scheduler);
	~BlitHelper();
	KYTY_CLASS_NO_COPY(BlitHelper);

	void ReinterpretColorAsMsDepth(Image& source, Image& destination);
    // Check all guest metadata bytes on the GPU; dispatch a clear only for a
    // uniform supported code, expanding those same keys in queue order.
    void MaterializeColorMetadata(Image& image,vk::Format format,uint32_t mip,uint32_t layer,
        vk::DeviceAddress metadata,uint32_t words,uint32_t valid_mask,
        const std::array<std::array<float,4>,6>& colors);

private:
	struct PipelineKey {
		uint32_t   samples = 1;
		vk::Format format  = vk::Format::eUndefined;

		auto operator<=>(const PipelineKey&) const = default;
	};

	struct Pipeline {
		PipelineKey  key;
		vk::Pipeline handle = nullptr;
	};

	[[nodiscard]] vk::Pipeline GetPipeline(PipelineKey key);

	GraphicContext&         m_graphics;
	CommandScheduler&       m_scheduler;
	vk::DescriptorSetLayout m_descriptor_layout = nullptr;
	vk::PipelineLayout      m_pipeline_layout   = nullptr;
	vk::ShaderModule        m_vertex_shader     = nullptr;
	vk::ShaderModule        m_fragment_shader   = nullptr;
	std::vector<Pipeline>   m_pipelines;
    void InitMetadataPipelines();
    vk::PipelineLayout m_metadata_layout=nullptr;
    vk::Pipeline m_metadata_scan=nullptr;
    vk::ShaderModule m_metadata_fragment=nullptr;
    std::vector<Pipeline> m_metadata_pipelines;
    vk::Pipeline GetMetadataClearPipeline(PipelineKey key);
    std::unique_ptr<Buffer> m_metadata_scratch;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_BLITHELPER_H_
