#!/usr/bin/env python3
"""Execute the SPIR-V sampler fixture on a Vulkan 1.2 device.

Requires the Python vulkan package and shaderSampledImageArrayNonUniformIndexing.
Run bindless_shader_topology_tests producer.spv and use the six binding numbers
it prints, in order, after the SPIR-V path. The download of the final output is
for comparison only. The producer DWORDs are written by a Vulkan command and
the selected sampler is never returned to the CPU.
"""

from pathlib import Path
from struct import pack, unpack
import sys

from vulkan import *

spv, buffers, producer, output, table, sampler, image = sys.argv[1:]
buffers, producer, output, table, sampler, image = map(
    int, (buffers, producer, output, table, sampler, image)
)
nearest = VK_FILTER_NEAREST
stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
instance = vkCreateInstance(
    VkInstanceCreateInfo(
        pApplicationInfo=VkApplicationInfo(apiVersion=VK_MAKE_VERSION(1, 2, 0))
    ),
    None,
)
physical = vkEnumeratePhysicalDevices(instance)[0]
family = next(
    i
    for i, p in enumerate(vkGetPhysicalDeviceQueueFamilyProperties(physical))
    if p.queueFlags & VK_QUEUE_COMPUTE_BIT
)
indexing = VkPhysicalDeviceDescriptorIndexingFeatures(
    shaderSampledImageArrayNonUniformIndexing=VK_TRUE
)
device = vkCreateDevice(
    physical,
    VkDeviceCreateInfo(
        pNext=indexing,
        queueCreateInfoCount=1,
        pQueueCreateInfos=[
            VkDeviceQueueCreateInfo(
                queueFamilyIndex=family, queueCount=1, pQueuePriorities=[1]
            )
        ],
    ),
    None,
)
queue = vkGetDeviceQueue(device, family, 0)
memory = vkGetPhysicalDeviceMemoryProperties(physical)
allocations = []
buffers_to_destroy = []


def allocate(req, flags):
    index = next(
        i
        for i in range(memory.memoryTypeCount)
        if req.memoryTypeBits >> i & 1
        and memory.memoryTypes[i].propertyFlags & flags == flags
    )
    allocated = vkAllocateMemory(
        device,
        VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=index),
        None,
    )
    allocations.append(allocated)
    return allocated


storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
transfer = VK_BUFFER_USAGE_TRANSFER_DST_BIT
coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT


def make_buffer(size, usage, data=None):
    buf = vkCreateBuffer(
        device,
        VkBufferCreateInfo(
            size=size, usage=usage, sharingMode=VK_SHARING_MODE_EXCLUSIVE
        ),
        None,
    )
    buffers_to_destroy.append(buf)
    mem = allocate(vkGetBufferMemoryRequirements(device, buf), coherent)
    vkBindBufferMemory(device, buf, mem, 0)
    if data is not None:
        mapped = vkMapMemory(device, mem, 0, size, 0)
        mapped[:] = data
        vkUnmapMemory(device, mem)
    return buf, mem


actual, _ = make_buffer(796 * 4, storage | transfer)
canary = 0xDEADBEEF
output_size = 7 * 4
out, out_mem = make_buffer(output_size, storage | transfer)
srt, srt_mem = make_buffer(48, storage)
texture = vkCreateImage(
    device,
    VkImageCreateInfo(
        imageType=VK_IMAGE_TYPE_2D,
        format=VK_FORMAT_R32_SFLOAT,
        extent=VkExtent3D(2, 1, 1),
        mipLevels=1,
        arrayLayers=1,
        samples=VK_SAMPLE_COUNT_1_BIT,
        tiling=VK_IMAGE_TILING_OPTIMAL,
        usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        sharingMode=VK_SHARING_MODE_EXCLUSIVE,
    ),
    None,
)
vkBindImageMemory(
    device, texture, allocate(vkGetImageMemoryRequirements(device, texture), 0), 0
)
sub = VkImageSubresourceRange(
    aspectMask=VK_IMAGE_ASPECT_COLOR_BIT,
    baseMipLevel=0,
    levelCount=1,
    baseArrayLayer=0,
    layerCount=1,
)
view = vkCreateImageView(
    device,
    VkImageViewCreateInfo(
        image=texture,
        viewType=VK_IMAGE_VIEW_TYPE_2D,
        format=VK_FORMAT_R32_SFLOAT,
        subresourceRange=sub,
    ),
    None,
)
samplers = [
    vkCreateSampler(
        device,
        VkSamplerCreateInfo(
            magFilter=nearest,
            minFilter=nearest,
            mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST,
            addressModeU=mode,
            addressModeV=mode,
            addressModeW=mode,
            borderColor=VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
            maxLod=1,
        ),
        None,
    )
    for mode in [
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
    ]
]
pool = vkCreateCommandPool(
    device, VkCommandPoolCreateInfo(queueFamilyIndex=family), None
)


def record():
    cmd = vkAllocateCommandBuffers(
        device,
        VkCommandBufferAllocateInfo(
            commandPool=pool,
            level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            commandBufferCount=1,
        ),
    )[0]
    vkBeginCommandBuffer(
        cmd, VkCommandBufferBeginInfo(flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)
    )
    return cmd


def execute(cmd):
    vkEndCommandBuffer(cmd)
    vkQueueSubmit(
        queue,
        1,
        [VkSubmitInfo(commandBufferCount=1, pCommandBuffers=[cmd])],
        VK_NULL_HANDLE,
    )
    vkQueueWaitIdle(queue)
    vkFreeCommandBuffers(device, pool, 1, [cmd])


def transit(cmd, src, dst, old, new, src_access, dst_access):
    barrier = VkImageMemoryBarrier(
        srcAccessMask=src_access,
        dstAccessMask=dst_access,
        oldLayout=old,
        newLayout=new,
        srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        image=texture,
        subresourceRange=sub,
    )
    vkCmdPipelineBarrier(cmd, src, dst, 0, 0, None, 0, None, 1, [barrier])


staging, _ = make_buffer(8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, pack("<2f", 2.0, 8.0))
cmd = record()
transit(
    cmd,
    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    VK_IMAGE_LAYOUT_UNDEFINED,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    0,
    VK_ACCESS_TRANSFER_WRITE_BIT,
)
copy = VkBufferImageCopy(
    imageSubresource=VkImageSubresourceLayers(
        aspectMask=VK_IMAGE_ASPECT_COLOR_BIT, layerCount=1
    ),
    imageExtent=VkExtent3D(2, 1, 1),
)
vkCmdCopyBufferToImage(
    cmd, staging, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, [copy]
)
transit(
    cmd,
    VK_PIPELINE_STAGE_TRANSFER_BIT,
    stages,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_ACCESS_TRANSFER_WRITE_BIT,
    VK_ACCESS_SHADER_READ_BIT,
)
execute(cmd)

ssbo, samp, sampled = (
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
    VK_DESCRIPTOR_TYPE_SAMPLER,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
)
layouts = [
    (buffers, ssbo, 2),
    (table, ssbo, 1),
    (sampler, samp, 3),
    (image, sampled, 1),
]
dsl = vkCreateDescriptorSetLayout(
    device,
    VkDescriptorSetLayoutCreateInfo(
        bindingCount=len(layouts),
        pBindings=[
            VkDescriptorSetLayoutBinding(
                binding=b,
                descriptorType=t,
                descriptorCount=n,
                stageFlags=VK_SHADER_STAGE_COMPUTE_BIT,
            )
            for b, t, n in layouts
        ],
    ),
    None,
)
push_range = VkPushConstantRange(
    stageFlags=VK_SHADER_STAGE_COMPUTE_BIT, offset=0, size=128
)
pl = vkCreatePipelineLayout(
    device,
    VkPipelineLayoutCreateInfo(
        setLayoutCount=1,
        pSetLayouts=[dsl],
        pushConstantRangeCount=1,
        pPushConstantRanges=[push_range],
    ),
    None,
)
code = Path(spv).read_bytes()
module = vkCreateShaderModule(
    device, VkShaderModuleCreateInfo(codeSize=len(code), pCode=code), None
)
stage = VkPipelineShaderStageCreateInfo(
    stage=VK_SHADER_STAGE_COMPUTE_BIT, module=module, pName="main"
)
pipeline_info = VkComputePipelineCreateInfo(
    stage=stage, layout=pl, basePipelineIndex=-1
)
pipeline = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, [pipeline_info], None)[0]
dpool = vkCreateDescriptorPool(
    device,
    VkDescriptorPoolCreateInfo(
        maxSets=1,
        poolSizeCount=3,
        pPoolSizes=[
            VkDescriptorPoolSize(type=t, descriptorCount=n)
            for t, n in [(ssbo, 3), (samp, 3), (sampled, 1)]
        ],
    ),
    None,
)
ds = vkAllocateDescriptorSets(
    device,
    VkDescriptorSetAllocateInfo(
        descriptorPool=dpool, descriptorSetCount=1, pSetLayouts=[dsl]
    ),
)[0]
writes = []
for b, index, buf, size in [
    (buffers, output, out, output_size),
    (table, 0, srt, 48),
]:
    writes.append(
        VkWriteDescriptorSet(
            dstSet=ds,
            dstBinding=b,
            dstArrayElement=index,
            descriptorCount=1,
            descriptorType=ssbo,
            pBufferInfo=[VkDescriptorBufferInfo(buffer=buf, offset=0, range=size)],
        )
    )
writes.append(
    VkWriteDescriptorSet(
        dstSet=ds,
        dstBinding=sampler,
        descriptorCount=3,
        descriptorType=samp,
        pImageInfo=[VkDescriptorImageInfo(sampler=s) for s in samplers],
    )
)
writes.append(
    VkWriteDescriptorSet(
        dstSet=ds,
        dstBinding=image,
        descriptorCount=1,
        descriptorType=sampled,
        pImageInfo=[
            VkDescriptorImageInfo(
                imageView=view, imageLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            )
        ],
    )
)
vkUpdateDescriptorSets(device, len(writes), writes, 0, None)


def sync_memory(cmd, source_stage, target_stage, source_access, target_access):
    barrier = VkMemoryBarrier(srcAccessMask=source_access, dstAccessMask=target_access)
    vkCmdPipelineBarrier(
        cmd, source_stage, target_stage, 0, 1, [barrier], 0, None, 0, None
    )


def check_writer_sequence(words, first, differing_word):
    # Real offsets for the two 180-DWORD sampler roots and the 796-DWORD shape.
    # The +680 sampler here is synthetic; the captured vertex shader uses a scalar.
    address = first * 4
    alignment = vkGetPhysicalDeviceProperties(
        physical
    ).limits.minStorageBufferOffsetAlignment
    offset = address // alignment * alignment
    prefix = address - offset
    assert prefix < 256 and address + 16 <= words * 4
    producer_write = VkWriteDescriptorSet(
        dstSet=ds,
        dstBinding=buffers,
        dstArrayElement=producer,
        descriptorCount=1,
        descriptorType=ssbo,
        pBufferInfo=[
            VkDescriptorBufferInfo(buffer=actual, offset=offset, range=prefix + 16)
        ],
    )
    vkUpdateDescriptorSets(device, 1, [producer_write], 0, None)

    # Each pass varies one DWORD. The reference depends on the three distinct
    # VkSampler address modes and the two independently specified texels.
    candidates = []
    for variant in range(3):
        raw = [1, 2, 3, 4]
        raw[differing_word] += variant
        candidates.append(raw)
    mapped = vkMapMemory(device, srt_mem, 0, 48, 0)
    mapped[:] = pack("<12I", *(word for raw in candidates for word in raw))
    vkUnmapMemory(device, srt_mem)
    cmd = record()
    vkCmdFillBuffer(cmd, out, 0, output_size, canary)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline)
    vkCmdBindDescriptorSets(
        cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, [ds], 0, None
    )
    expected = [canary] * (output_size // 4)
    for index, value in enumerate([8.0, 2.0, 1.0]):
        # One submission, three producers writing the same descriptor in turn.
        # Read the final results after all three consumers have run.
        if index:
            sync_memory(
                cmd,
                stages,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT,
            )
        payload = ffi.new("char[]", pack("<4I", *candidates[index]))
        vkCmdUpdateBuffer(cmd, actual, address, 16, payload)
        sync_memory(
            cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            stages,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        )
        output_word = 2 * index + 1
        offsets = (prefix << (8 * producer)) | ((4 * output_word) << (8 * output))
        push = ffi.new("char[128]", pack("<I", offsets))
        vkCmdPushConstants(
            cmd,
            pl,
            VK_SHADER_STAGE_COMPUTE_BIT,
            0,
            128,
            push,
        )
        vkCmdDispatch(cmd, 1, 1, 1)
        expected[output_word] = unpack("<I", pack("<f", value))[0]
    sync_memory(
        cmd,
        stages | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_HOST_READ_BIT,
    )
    execute(cmd)
    mapped = vkMapMemory(device, out_mem, 0, output_size, 0)
    observed = list(unpack("<7I", mapped[:]))
    vkUnmapMemory(device, out_mem)
    case = f"{words} words, descriptor at +{address}, DWORD {differing_word}"
    assert observed == expected, f"{case}: {observed} != {expected}"
    print(f"{case}: 3 sampler results and 4 canaries match")


for words, first in ((180, 40), (180, 48), (796, 170)):
    for differing_word in range(4):
        check_writer_sequence(words, first, differing_word)

vkDestroyCommandPool(device, pool, None)
vkDestroyDescriptorPool(device, dpool, None)
vkDestroyPipeline(device, pipeline, None)
vkDestroyPipelineLayout(device, pl, None)
vkDestroyDescriptorSetLayout(device, dsl, None)
vkDestroyShaderModule(device, module, None)
for vk_sampler in samplers:
    vkDestroySampler(device, vk_sampler, None)
vkDestroyImageView(device, view, None)
vkDestroyImage(device, texture, None)
for buffer in buffers_to_destroy:
    vkDestroyBuffer(device, buffer, None)
for allocation in allocations:
    vkFreeMemory(device, allocation, None)
vkDestroyDevice(device, None)
vkDestroyInstance(instance, None)
