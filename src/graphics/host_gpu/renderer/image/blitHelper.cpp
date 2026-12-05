#include "graphics/host_gpu/renderer/image/blitHelper.h"

#include "common/assert.h"
#include "gpu_blit_shaders/gpu_blit_color_to_ms_depth_spv.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_metadata_scan_spv.h"
#include "gpu_blit_shaders/gpu_metadata_color_spv.h"
#include "graphics/host_gpu/renderer/cache/streamBuffer.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/image/image.h"
#include "graphics/host_gpu/renderer/renderTarget.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace Libs::Graphics {

BlitHelper::BlitHelper(GraphicContext& graphics, CommandScheduler& scheduler)
    : m_graphics(graphics), m_scheduler(scheduler) {
	vk::DescriptorSetLayoutBinding texture_binding {};
	texture_binding.binding         = 0;
	texture_binding.descriptorType  = vk::DescriptorType::eSampledImage;
	texture_binding.descriptorCount = 1;
	texture_binding.stageFlags      = vk::ShaderStageFlagBits::eFragment;

	vk::DescriptorSetLayoutCreateInfo descriptor_info {};
	descriptor_info.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	descriptor_info.bindingCount = 1;
	descriptor_info.pBindings    = &texture_binding;
	RequireVulkanSuccess(m_graphics.device.createDescriptorSetLayout(&descriptor_info, nullptr,
	                                                                 &m_descriptor_layout),
	                     "create BlitHelper descriptor layout");

	vk::PipelineLayoutCreateInfo layout_info {};
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts    = &m_descriptor_layout;
	RequireVulkanSuccess(
	    m_graphics.device.createPipelineLayout(&layout_info, nullptr, &m_pipeline_layout),
	    "create BlitHelper pipeline layout");

	m_vertex_shader   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, m_graphics.device);
	m_fragment_shader = CompileSPV(GPU_BLIT_COLOR_TO_MS_DEPTH_SPV, m_graphics.device);
}

BlitHelper::~BlitHelper() {
    for(const auto& pipeline:m_metadata_pipelines)m_graphics.device.destroyPipeline(pipeline.handle,nullptr);
    if(m_metadata_fragment)m_graphics.device.destroyShaderModule(m_metadata_fragment,nullptr);
    if(m_metadata_scan)m_graphics.device.destroyPipeline(m_metadata_scan,nullptr);
    if(m_metadata_layout)m_graphics.device.destroyPipelineLayout(m_metadata_layout,nullptr);
	for (const auto& pipeline: m_pipelines) {
		m_graphics.device.destroyPipeline(pipeline.handle, nullptr);
	}
	if (m_fragment_shader != nullptr) {
		m_graphics.device.destroyShaderModule(m_fragment_shader, nullptr);
	}
	if (m_vertex_shader != nullptr) {
		m_graphics.device.destroyShaderModule(m_vertex_shader, nullptr);
	}
	if (m_pipeline_layout != nullptr) {
		m_graphics.device.destroyPipelineLayout(m_pipeline_layout, nullptr);
	}
	if (m_descriptor_layout != nullptr) {
		m_graphics.device.destroyDescriptorSetLayout(m_descriptor_layout, nullptr);
	}
}

vk::Pipeline BlitHelper::GetPipeline(PipelineKey key) {
	const auto cached = std::ranges::find(m_pipelines, key, &Pipeline::key);
	if (cached != m_pipelines.end()) {
		return cached->handle;
	}

	const auto samples = vulkan_sample_count(key.samples);
	EXIT_IF(samples == vk::SampleCountFlagBits {} || key.format == vk::Format::eUndefined);

	std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
	stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
	stages[0].module = m_vertex_shader;
	stages[0].pName  = "main";
	stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
	stages[1].module = m_fragment_shader;
	stages[1].pName  = "main";

	vk::PipelineVertexInputStateCreateInfo vertex_input {};
	vk::PipelineInputAssemblyStateCreateInfo input_assembly {};
	input_assembly.topology = vk::PrimitiveTopology::eTriangleList;
	vk::PipelineViewportStateCreateInfo viewport {};
	viewport.viewportCount = 1;
	viewport.scissorCount  = 1;
	vk::PipelineRasterizationStateCreateInfo rasterization {};
	rasterization.lineWidth = 1.0f;
	vk::PipelineMultisampleStateCreateInfo multisample {};
	multisample.rasterizationSamples = samples;
	vk::PipelineDepthStencilStateCreateInfo depth {};
	depth.depthTestEnable  = VK_TRUE;
	depth.depthWriteEnable = VK_TRUE;
	depth.depthCompareOp   = vk::CompareOp::eAlways;
	vk::PipelineColorBlendStateCreateInfo color_blend {};
	const std::array dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
	vk::PipelineDynamicStateCreateInfo dynamic {};
	dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
	dynamic.pDynamicStates    = dynamic_states.data();

	vk::PipelineRenderingCreateInfo rendering {};
	rendering.depthAttachmentFormat = key.format;

	vk::GraphicsPipelineCreateInfo create {};
	create.pNext               = &rendering;
	create.stageCount          = static_cast<uint32_t>(stages.size());
	create.pStages             = stages.data();
	create.pVertexInputState   = &vertex_input;
	create.pInputAssemblyState = &input_assembly;
	create.pViewportState      = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState   = &multisample;
	create.pDepthStencilState  = &depth;
	create.pColorBlendState    = &color_blend;
	create.pDynamicState       = &dynamic;
	create.layout              = m_pipeline_layout;

	vk::Pipeline pipeline = nullptr;
	RequireVulkanSuccess(
	    m_graphics.device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &pipeline),
	    "create color-to-MS-depth pipeline");
	m_pipelines.push_back({key, pipeline});
	return pipeline;
}

void BlitHelper::ReinterpretColorAsMsDepth(Image& source, Image& destination) {
	const auto& source_info      = source.info;
	const auto& destination_info = destination.info;
	EXIT_IF(DepthAspectTransferFormat(source_info.pixel_format) != vk::Format::eUndefined ||
	        DepthAspectTransferFormat(destination_info.pixel_format) == vk::Format::eUndefined ||
	        source_info.samples != 1 || destination_info.samples <= 1 ||
	        destination_info.samples > 4 || source.backing.image_type != vk::ImageType::e2D ||
	        destination.backing.image_type != vk::ImageType::e2D ||
	        source_info.extent.width != destination_info.extent.width ||
	        source_info.extent.height != destination_info.extent.height ||
	        source_info.extent.depth != 1 || destination_info.extent.depth != 1 ||
	        source.backing.image == nullptr || destination.backing.image == nullptr);
	m_scheduler.EndRendering(PassEnd::ImageCopy);

	ImageViewInfo source_view_info {};
	source_view_info.format = source_info.pixel_format;
	source_view_info.type   = vk::ImageViewType::e2D;
	source_view_info.aspect = vk::ImageAspectFlagBits::eColor;
	source_view_info.usage  = vk::ImageUsageFlagBits::eSampled;
	const auto source_view  = source.FindView(source_view_info);

	ImageViewInfo destination_view_info {};
	destination_view_info.format = destination_info.pixel_format;
	destination_view_info.type   = vk::ImageViewType::e2D;
	destination_view_info.aspect = vk::ImageAspectFlagBits::eDepth;
	destination_view_info.usage  = vk::ImageUsageFlagBits::eDepthStencilAttachment;
	const auto destination_view  = destination.FindView(destination_view_info);

	auto& command_buffer = m_scheduler.Current();
	auto  command        = command_buffer.Handle();
	source.Transit(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead, {},
	               command);
	destination.Transit(ColorToMsDepthLayout, vk::AccessFlagBits2::eDepthStencilAttachmentWrite, {},
	                    command);

	vk::RenderingAttachmentInfo depth_attachment {};
	depth_attachment.imageView               = destination_view;
	depth_attachment.imageLayout             = ColorToMsDepthLayout;
	depth_attachment.loadOp                  = vk::AttachmentLoadOp::eClear;
	depth_attachment.storeOp                 = vk::AttachmentStoreOp::eStore;
	depth_attachment.clearValue.depthStencil = {0.0f, 0};

	vk::RenderingInfo rendering {};
	rendering.renderArea.extent = {destination_info.extent.width, destination_info.extent.height};
	rendering.layerCount        = 1;
	rendering.pDepthAttachment  = &depth_attachment;
	command.beginRendering(&rendering);

	vk::DescriptorImageInfo descriptor_image {};
	descriptor_image.imageView   = source_view;
	descriptor_image.imageLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
	vk::WriteDescriptorSet descriptor_write {};
	descriptor_write.dstBinding      = 0;
	descriptor_write.descriptorCount = 1;
	descriptor_write.descriptorType  = vk::DescriptorType::eSampledImage;
	descriptor_write.pImageInfo      = &descriptor_image;
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, m_pipeline_layout, 0, 1,
	                             &descriptor_write);
	command.bindPipeline(vk::PipelineBindPoint::eGraphics,
	                     GetPipeline({destination_info.samples, destination_info.pixel_format}));

	const vk::Viewport viewport {0.0f,
	                             0.0f,
	                             static_cast<float>(destination_info.extent.width),
	                             static_cast<float>(destination_info.extent.height),
	                             0.0f,
	                             1.0f};
	const vk::Rect2D   scissor {{0, 0},
	                            {destination_info.extent.width, destination_info.extent.height}};
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &scissor);
	command.draw(3, 1, 0, 0);
	command.endRendering();
	// The helper pipeline has static state that invalidates the guest draw's dynamic state.
	m_scheduler.GetDynamicState().Invalidate();
}

void BlitHelper::InitMetadataPipelines() {
    if(m_metadata_scan)return;
    // Separate non-overlapping stage declarations share the same push data.
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute|vk::ShaderStageFlagBits::eFragment,0,128};
    vk::PipelineLayoutCreateInfo layout{};
    layout.pushConstantRangeCount=1;layout.pPushConstantRanges=&push;
    RequireVulkanSuccess(m_graphics.device.createPipelineLayout(&layout,nullptr,&m_metadata_layout),"metadata pipeline layout");
    const auto module=CompileSPV(GPU_METADATA_SCAN_SPV,m_graphics.device);
    vk::ComputePipelineCreateInfo info{};
    info.stage.stage=vk::ShaderStageFlagBits::eCompute;info.stage.module=module;info.stage.pName="main";
    info.layout=m_metadata_layout;
    const auto result=m_graphics.device.createComputePipelines(nullptr,1,&info,nullptr,&m_metadata_scan);
    m_graphics.device.destroyShaderModule(module,nullptr);
    RequireVulkanSuccess(result,"metadata compute scan pipeline");
    m_metadata_fragment=CompileSPV(GPU_METADATA_COLOR_SPV,m_graphics.device);
    m_metadata_scratch=std::make_unique<Buffer>(m_graphics,m_scheduler,MemoryUsage::DeviceLocal,0,
        vk::BufferUsageFlagBits::eStorageBuffer|vk::BufferUsageFlagBits::eShaderDeviceAddress|
        vk::BufferUsageFlagBits::eIndirectBuffer,64);
}
vk::Pipeline BlitHelper::GetMetadataClearPipeline(PipelineKey key) {
    const auto cached=std::ranges::find(m_metadata_pipelines,key,&Pipeline::key);
    if(cached!=m_metadata_pipelines.end())return cached->handle;
    std::array<vk::PipelineShaderStageCreateInfo,2> stages{};
    stages[0].stage=vk::ShaderStageFlagBits::eVertex;stages[0].module=m_vertex_shader;stages[0].pName="main";
    stages[1].stage=vk::ShaderStageFlagBits::eFragment;stages[1].module=m_metadata_fragment;stages[1].pName="main";
    vk::PipelineVertexInputStateCreateInfo vertex{};
    vk::PipelineInputAssemblyStateCreateInfo assembly{};assembly.topology=vk::PrimitiveTopology::eTriangleList;
    vk::PipelineViewportStateCreateInfo viewport{};viewport.viewportCount=1;viewport.scissorCount=1;
    vk::PipelineRasterizationStateCreateInfo raster{};raster.lineWidth=1.0f;
    vk::PipelineMultisampleStateCreateInfo samples{};samples.rasterizationSamples=vulkan_sample_count(key.samples);
    vk::PipelineDepthStencilStateCreateInfo depth{};
    vk::PipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask=vk::ColorComponentFlagBits::eR|vk::ColorComponentFlagBits::eG|
        vk::ColorComponentFlagBits::eB|vk::ColorComponentFlagBits::eA;
    vk::PipelineColorBlendStateCreateInfo blend{};blend.attachmentCount=1;blend.pAttachments=&attachment;
    const std::array dynamic_states{vk::DynamicState::eViewport,vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamic{};dynamic.dynamicStateCount=static_cast<uint32_t>(dynamic_states.size());dynamic.pDynamicStates=dynamic_states.data();
    vk::PipelineRenderingCreateInfo rendering{};rendering.colorAttachmentCount=1;rendering.pColorAttachmentFormats=&key.format;
    vk::GraphicsPipelineCreateInfo create{};
    create.pNext=&rendering;create.stageCount=static_cast<uint32_t>(stages.size());create.pStages=stages.data();
    create.pVertexInputState=&vertex;create.pInputAssemblyState=&assembly;create.pViewportState=&viewport;
    create.pRasterizationState=&raster;create.pMultisampleState=&samples;create.pDepthStencilState=&depth;
    create.pColorBlendState=&blend;create.pDynamicState=&dynamic;create.layout=m_metadata_layout;
    vk::Pipeline pipeline=nullptr;
    RequireVulkanSuccess(m_graphics.device.createGraphicsPipelines(nullptr,1,&create,nullptr,&pipeline),"metadata color attachment clear pipeline");
    m_metadata_pipelines.push_back({key,pipeline});
    return pipeline;
}
void BlitHelper::MaterializeColorMetadata(Image& image,vk::Format format,uint32_t mip,uint32_t layer,
        vk::DeviceAddress metadata,uint32_t words,uint32_t valid_mask,
        const std::array<std::array<float,4>,6>& colors) {
    InitMetadataPipelines();
    m_scheduler.EndRendering(PassEnd::ImageCopy);
    auto command=m_scheduler.Current().Handle();
    const uint32_t width=std::max(image.backing.extent.width>>mip,1u);
    const uint32_t height=std::max(image.backing.extent.height>>mip,1u);
    ImageViewInfo view{};view.format=format;view.type=vk::ImageViewType::e2D;
    view.aspect=vk::ImageAspectFlagBits::eColor;view.base_level=mip;view.base_layer=layer;
    view.layer_count=1;view.level_count=1;view.usage=vk::ImageUsageFlagBits::eColorAttachment;
    const auto native_view=image.FindView(view);
    const auto pipeline=GetMetadataClearPipeline({image.backing.samples,format});
    image.Transit(vk::ImageLayout::eColorAttachmentOptimal,
        vk::AccessFlagBits2::eColorAttachmentRead|vk::AccessFlagBits2::eColorAttachmentWrite,
        ImageSubresourceRange{mip,1,layer,1},command);
    struct alignas(16) Params {
        uint64_t metadata,result;
        uint32_t words,width,height,mask;
        std::array<std::array<float,4>,6> colors;
    };
    static_assert(sizeof(Params)==128 && offsetof(Params,colors)==32);
    const Params params{metadata,m_metadata_scratch->BufferDeviceAddress(),words,width,height,valid_mask,colors};
    constexpr auto push_stages=vk::ShaderStageFlagBits::eCompute|vk::ShaderStageFlagBits::eFragment;
    // GPU-only scratch reuse; order previous indirect/fragment readers and
    // all producers of the metadata before the scan.
    vk::MemoryBarrier2 barrier{};
    barrier.srcStageMask=vk::PipelineStageFlagBits2::eAllCommands;
    barrier.srcAccessMask=vk::AccessFlagBits2::eMemoryRead|vk::AccessFlagBits2::eMemoryWrite;
    barrier.dstStageMask=vk::PipelineStageFlagBits2::eComputeShader;
    barrier.dstAccessMask=vk::AccessFlagBits2::eShaderRead|vk::AccessFlagBits2::eShaderWrite;
    vk::DependencyInfo dep{};dep.memoryBarrierCount=1;dep.pMemoryBarriers=&barrier;
    command.pipelineBarrier2(dep);
    command.bindPipeline(vk::PipelineBindPoint::eCompute,m_metadata_scan);
    command.pushConstants(m_metadata_layout,push_stages,0,sizeof(params),&params);
    command.dispatch(1,1,1);
    barrier.srcStageMask=vk::PipelineStageFlagBits2::eComputeShader;
    barrier.srcAccessMask=vk::AccessFlagBits2::eShaderWrite;
    barrier.dstStageMask=vk::PipelineStageFlagBits2::eFragmentShader|vk::PipelineStageFlagBits2::eDrawIndirect;
    barrier.dstAccessMask=vk::AccessFlagBits2::eShaderRead|vk::AccessFlagBits2::eIndirectCommandRead;
    command.pipelineBarrier2(dep);
    // Zero vertices for unsupported/nonuniform keys. LOAD/STORE preserves
    // every old pixel in this case; otherwise the full-screen triangle
    // performs exactly the decoded color clear using the attachment format.
    vk::RenderingAttachmentInfo attachment{};
    attachment.imageView=native_view;attachment.imageLayout=vk::ImageLayout::eColorAttachmentOptimal;
    attachment.loadOp=vk::AttachmentLoadOp::eLoad;attachment.storeOp=vk::AttachmentStoreOp::eStore;
    vk::RenderingInfo rendering{};rendering.renderArea.extent=vk::Extent2D{width,height};
    rendering.layerCount=1;rendering.colorAttachmentCount=1;rendering.pColorAttachments=&attachment;
    command.beginRendering(&rendering);
    command.bindPipeline(vk::PipelineBindPoint::eGraphics,pipeline);
    const vk::Viewport viewport{0.0f,0.0f,static_cast<float>(width),static_cast<float>(height),0.0f,1.0f};
    const vk::Rect2D scissor{{0,0},{width,height}};
    command.setViewport(0,1,&viewport);command.setScissor(0,1,&scissor);
    command.pushConstants(m_metadata_layout,push_stages,0,sizeof(params),&params);
    command.drawIndirect(m_metadata_scratch->Handle(),0,1,sizeof(vk::DrawIndirectCommand));
    command.endRendering();
    barrier.srcStageMask=vk::PipelineStageFlagBits2::eAllCommands;
    barrier.srcAccessMask=vk::AccessFlagBits2::eMemoryWrite;
    barrier.dstStageMask=vk::PipelineStageFlagBits2::eAllCommands;
    barrier.dstAccessMask=vk::AccessFlagBits2::eMemoryRead|vk::AccessFlagBits2::eMemoryWrite;
    command.pipelineBarrier2(dep);
    m_scheduler.GetDynamicState().Invalidate();
    m_scheduler.NoteWork();
}

} // namespace Libs::Graphics
