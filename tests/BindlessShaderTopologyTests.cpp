#include "common/emulatorConfig.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "common/logging/log.h"
#include "kernel/memory.h"
#include "graphics/shader/shader.h"
#include "graphics/shader/recompiler/backend/spirv/SpirvEmitter.h"
#include "graphics/shader/recompiler/ir/passes/ShaderInfoCollection.h"
#include <spirv-tools/libspirv.hpp>
#include <spirv/unified1/spirv.hpp>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
using namespace Libs::Graphics;
void Require(const char* name, const char* stage, bool ok, const std::string& message) {
  if (!ok) { std::fprintf(stderr, "%s %s: %s\n", name, stage, message.c_str()); std::abort(); }
}
void ValidateSpirv(const char* name, const std::vector<uint32_t>& words) {
  spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_2);
  tools.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t&, const char* msg) {
    std::fprintf(stderr, "%s\n", msg);
  });
  spvtools::ValidatorOptions options;
  options.SetAllowOffsetTextureOperand(true);
  Require(name, "SPIR-V validation", tools.Validate(words.data(), words.size(), options), "invalid module");
}
void CheckBindlessImageTopology() {
  constexpr const char *name = "BindlessImageTopology";
  constexpr uint32_t mapping_capacity = 1793u;
  using namespace ShaderRecompiler::IR;

  Program program{};
  program.stage = ShaderType::Compute;
  program.wave_size = 32;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  program.shader_info_complete = true;
  program.block_storage.push_back(std::make_unique<Block>());
  auto *block = program.block_storage.back().get();
  program.blocks.push_back(block);

  auto &key = block->AppendNewInst(ValueOpcode::LaneId);
  auto &image =
      block->AppendNewInst(ValueOpcode::GetImageResource,
                           {Value(&key), Value(0u), Value(0u), Value(0u),
                            Value(0u), Value(0u), Value(0u), Value(0u)});
  image.SetFlags<uint32_t>(0u);
  auto &sampler =
      block->AppendNewInst(ValueOpcode::GetSamplerResource,
                           {Value(0u), Value(0u), Value(0u), Value(0u)});
  sampler.SetFlags<uint32_t>(0u);
  auto &address = block->AppendNewInst(
      ValueOpcode::MakeImageAddress,
      {Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u),
       Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u),
       Value(0u)});
  MemoryInfo memory{};
  memory.kind = ResourceKind::Image;
  memory.resource = 0;
  memory.sampler = 0;
  memory.dmask = 0xf;
  memory.image_sample_flags = ShaderRecompiler::Decoder::ImageSampleFlagLod;
  memory.image_dimension = ShaderRecompiler::Decoder::ImageDimension::Dim2D;
  memory.image_address_components = 3;
  program.memory_info.push_back(memory);
  const MemoryFlags memory_flags{0u, 0x10f0u};
  uint64_t memory_flag_bits = 0;
  std::memcpy(&memory_flag_bits, &memory_flags, sizeof(memory_flags));
  auto &sample = block->AppendNewInst(
      ValueOpcode::ImageSampleRaw,
      {Value(&image), Value(&sampler), Value(&address), Value(true)}, memory_flag_bits);
  auto &sample_x = block->AppendNewInst(ValueOpcode::CompositeExtractU32x4,
                                        {Value(&sample), Value(0u)});
  block->AppendNewInst(ValueOpcode::ReferenceU32, {Value(&sample_x)});

  program.descriptor_sources.resize(2);
  program.descriptor_sources[0].dword_count = 8;
  program.descriptor_sources[0].indirect_descriptor =
      DescriptorSource::IndirectDescriptor{
          .selector = DescriptorSource::IndirectDescriptor::SelectorRead{
              .source = 0, .stride = 224, .offset = 12},
          .table_source = 0, .table_stride = 32};
  program.descriptor_sources[1].dword_count = 4;

  ImageResource root{};
  root.source = 0;
  root.first_use_pc = 0x10f0u;
  root.resource_class = ImageResourceClass::Sampled;
  root.numeric_class = Prospero::TextureNumericClass::Float;
  root.dimension = ShaderRecompiler::Decoder::ImageDimension::Dim2D;
  root.read = true;
  root.indirect_root = 0;
  root.indirect_mapping_offset = 0;
	root.indirect_search_iterations = std::bit_width(mapping_capacity);
  root.indirect_resources = {0u, 1u};
  auto candidate = root;
	candidate.indirect_search_iterations = 0;
  candidate.indirect_resources.clear();
  program.info.images = {root, candidate};
  program.info.samplers.push_back({1u, 0x10f0u});
  program.info.sampled_pairs.push_back({0u, 0u, 0x10f0u});

  ShaderComputeInputInfo compute{};
  program.shader_info_complete = false;
  CollectShaderInfo(program, {.compute = &compute});
  program.bindless_images = true;
  program.info.images[0].bindless = true;
  program.info.images[0].indirect_resources.clear();
  program.info.images[1].indirect_root = ImageResource::NoIndirectImage;
  for (const bool second_bindless : {false, true}) {
    program.info.images[1].bindless = second_bindless;
    program.info.images[1].indirect_root = second_bindless ? 1u : ImageResource::NoIndirectImage;
    program.info.images[1].indirect_resources.clear();
    program.shader_info_complete = false;
    CollectShaderInfo(program, {.compute = &compute});
    const auto spirv = ShaderRecompiler::Spirv::EmitProgram(program, {.compute = &compute});
    ValidateSpirv(name, spirv);
    const auto kind = DescriptorBindingForImage(program.info.images[1]);
    Require(name, "local image count", kind.has_value() &&
        program.bindings.descriptor_counts[static_cast<size_t>(*kind)] ==
            (second_bindless ? 0u : 1u),
        "set 1 images consumed stage-local set 0 descriptor slots");
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_2);
    std::string text;
    Require(name, "bindless SPIR-V", tools.Disassemble(spirv, &text) &&
        text.find("RuntimeDescriptorArray") != std::string::npos &&
        text.find("OpImageSampleExplicitLod") != std::string::npos,
        "test did not emit the GPU-indexed bindless sample");
    uint32_t sampled = 0;
    std::vector<uint32_t> nonuniform;
    for (size_t offset = 5; offset < spirv.size();) {
      const auto words = std::span<const uint32_t>(spirv).subspan(offset, spirv[offset] >> 16u);
      const auto op = static_cast<spv::Op>(words[0] & 0xffffu);
      if (op == spv::OpDecorate && words[2] == spv::DecorationNonUniform)
        nonuniform.push_back(words[1]);
      if (op == spv::OpImageSampleExplicitLod) sampled = words[3];
      offset += words.size();
    }
    Require(name, "nonuniform sample operand", sampled != 0 &&
        std::ranges::find(nonuniform, sampled) != nonuniform.end(),
        "bindless sample lost NonUniform after OpSampledImage");
  }
  std::printf("[host]    %-32s ok\n", name);
}


void CheckProducerSamplerTopology(const char* output_path) {
  constexpr const char* name="ProducerSamplerTopology";
  using namespace ShaderRecompiler::IR;
  Program program{};
  program.stage=ShaderType::Compute;
  program.wave_size=32;
  program.srt_plan_complete=true;
  program.resource_tracking_complete=true;
  program.block_storage.push_back(std::make_unique<Block>());
  auto* block=program.block_storage.back().get();
  program.blocks.push_back(block);
  auto& image=block->AppendNewInst(ValueOpcode::GetImageResource,
      {Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u)});
  auto& sampler=block->AppendNewInst(ValueOpcode::GetSamplerResource,
      {Value(0u),Value(0u),Value(0u),Value(0u)});
  auto& address=block->AppendNewInst(ValueOpcode::MakeImageAddress,
      {Value(0x3fa00000u),Value(0x3f000000u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),
       Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u)});
  MemoryInfo memory{};
  memory.kind=ResourceKind::Image;
  memory.resource=0;
  memory.sampler=0;
  memory.dmask=0xf;
  memory.image_sample_flags=ShaderRecompiler::Decoder::ImageSampleFlagLod;
  memory.image_dimension=ShaderRecompiler::Decoder::ImageDimension::Dim2D;
  memory.image_address_components=3;
  program.memory_info.push_back(memory);
  auto& sample=block->AppendNewInst(ValueOpcode::ImageSampleRaw,
      {Value(&image),Value(&sampler),Value(&address),Value(true)});
  sample.SetFlags(MemoryFlags{.index=0,.pc=0x10f0});
  auto& x=block->AppendNewInst(ValueOpcode::CompositeExtractU32x4,{Value(&sample),Value(0u)});
  auto& output=block->AppendNewInst(ValueOpcode::GetBufferResource,
      {Value(0u),Value(0u),Value(0u),Value(0u)});
  auto& store=block->AppendNewInst(ValueOpcode::StoreBufferU32,
      {Value(&output),Value(0u),Value(0u),Value(0u),Value(&x),Value(true)});
  store.SetFlags(MemoryFlags{.index=1,.pc=0x10f4});
  program.memory_info.push_back({.kind=ResourceKind::Buffer,.resource=1});
  program.descriptor_sources.resize(3);
  program.descriptor_sources[0].dword_count=8;
  program.descriptor_sources[1].dword_count=4;
  ImageResource texture{};
  texture.source=0;
  texture.resource_class=ImageResourceClass::Sampled;
  texture.numeric_class=Prospero::TextureNumericClass::Float;
  texture.dimension=ShaderRecompiler::Decoder::ImageDimension::Dim2D;
  texture.read=true;
  program.info.images.push_back(texture);
  BufferResource native{};
  native.source=UINT32_MAX;
  native.read=true;
  native.vector_access=true;
  native.max_byte_extent=16;
  native.packed_stride=4;
  native.producer_sampler_words=true;
  program.info.buffers.push_back(native);
  BufferResource result{};
  result.source=2;
  result.written=true;
  result.packed_stride=4;
  program.info.buffers.push_back(result);
  SamplerResource root{};
  root.source=1;
  root.snapshot_index=0;
  root.indirect_root=0;
  root.indirect_mapping_offset=0;
  root.producer_buffer=0;
  root.producer_slots={0,1,2,3};
  root.indirect_resources={0,1,2};
  program.info.samplers.push_back(root);
  for(uint32_t i=1;i<3;++i) {
    auto child=root;child.snapshot_index=i;child.indirect_resources.clear();
    child.producer_buffer=UINT32_MAX;child.producer_slots.fill(UINT32_MAX);
    program.info.samplers.push_back(child);
  }
  program.info.sampled_pairs.push_back({0u,0u,0x10f0u});
  ShaderComputeInputInfo compute{};
  CollectShaderInfo(program,{.compute=&compute});
  const auto spirv=ShaderRecompiler::Spirv::EmitProgram(program,{.compute=&compute});
  ValidateSpirv(name,spirv);
  Require(name,"native producer resource",program.info.buffers[0].live &&
      program.info.uses_flattened_srt,"GPU producer SSBO or comparison table lost during layout");
  uint32_t compares=0,selects=0,sampled=0;
  std::vector<uint32_t> nonuniform;
  for(size_t offset=5;offset<spirv.size();) {
    const auto words=std::span<const uint32_t>(spirv).subspan(offset,spirv[offset]>>16u);
    const auto op=static_cast<spv::Op>(words[0]&0xffffu);
    if(op==spv::OpIEqual)++compares;
    if(op==spv::OpSelect)++selects;
    if(op==spv::OpDecorate && words[2]==spv::DecorationNonUniform)nonuniform.push_back(words[1]);
    if(op==spv::OpImageSampleExplicitLod)sampled=words[3];
    offset+=words.size();
  }
  Require(name,"complete descriptor comparisons",compares>=8 && selects>=2,
      "native shader did not compare all four DWORDs for each preceding candidate");
  Require(name,"GPU-selected sampler",sampled!=0 &&
      std::ranges::find(nonuniform,sampled)!=nonuniform.end(),
      "GPU sampler index lost its nonuniform decoration");
  if (output_path) {
    Require(name, "Vulkan fixture push data",
        program.bindings.memory_offset_dword == 0u && program.bindings.UsesPushData(),
        "the fixture requires buffer offsets at the first push DWORD");
    std::ofstream file(output_path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(spirv.data()), spirv.size() * sizeof(uint32_t));
    Require(name, "Vulkan fixture export", file.good(), "could not write native SPIR-V");
    using Kind = DescriptorBindingKind;
    std::printf("bindings buffers=%u producer=%u output=%u table=%u samplers=%u image=%u\n",
        NativeBinding(program.stage, Kind::Buffers), program.info.buffers[0].descriptor_index,
        program.info.buffers[1].descriptor_index, NativeBinding(program.stage, Kind::FlattenedSrt),
        NativeBinding(program.stage, Kind::Samplers),
        NativeBinding(program.stage, *DescriptorBindingForImage(program.info.images[0])));
  }
  std::printf("[host]    %-32s ok\n",name);
}

void CheckLiveProducerResourceTopology(const char* output_path) {
  constexpr const char* name = "LiveProducerResourceTopology";
  using namespace ShaderRecompiler::IR;
  Program program{};
  program.stage = ShaderType::Compute;
  program.wave_size = 32;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  program.block_storage.push_back(std::make_unique<Block>());
  auto* block = program.block_storage.back().get();
  program.blocks.push_back(block);
  auto& image = block->AppendNewInst(ValueOpcode::GetImageResource,
      {Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u)});
  auto& sampler = block->AppendNewInst(ValueOpcode::GetSamplerResource,
      {Value(0u), Value(0u), Value(0u), Value(0u)});
  auto& coords = block->AppendNewInst(ValueOpcode::MakeImageAddress,
      {Value(0xbf800000u), Value(0x3f000000u), Value(0x3f000000u), Value(0u), Value(0u), Value(0u),
       Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u)});
  program.memory_info.push_back({.kind = ResourceKind::Image, .resource = 0, .sampler = 0});
  auto& sample_info = program.memory_info[0];
  sample_info.dmask = 0xf;
  sample_info.image_sample_flags = ShaderRecompiler::Decoder::ImageSampleFlagLod;
  sample_info.image_dimension = ShaderRecompiler::Decoder::ImageDimension::Dim3D;
  sample_info.image_address_components = 4;
  auto& sample = block->AppendNewInst(ValueOpcode::ImageSampleRaw,
      {Value(&image), Value(&sampler), Value(&coords), Value(true)});
  sample.SetFlags(MemoryFlags{.index = 0});
  auto& x = block->AppendNewInst(ValueOpcode::CompositeExtractU32x4, {Value(&sample), Value(0u)});
  auto& output = block->AppendNewInst(ValueOpcode::GetBufferResource,
      {Value(0u), Value(0u), Value(0u), Value(0u)});
  output.SetFlags<uint32_t>(1u);
  auto& srt = block->AppendNewInst(ValueOpcode::GetSrtResource);
  auto& condition = block->AppendNewInst(ValueOpcode::ReadConst, {Value(&srt), Value(0u)});
  program.srt_reads.push_back({Value(0u), 0});
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 1});
  const auto store = [&](uint32_t offset, Inst& value) {
    block->AppendNewInst(ValueOpcode::StoreBufferU32,
        {Value(&output), Value(offset), Value(0u), Value(0u), Value(&value), Value(true)})
        .SetFlags(MemoryFlags{.index = 1});
  };
  store(0, x);
  store(4, condition);
  auto& input = block->AppendNewInst(ValueOpcode::GetBufferResource,
      {Value(0u), Value(0u), Value(0u), Value(0u)});
  input.SetFlags<uint32_t>(2u);
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 2});
  auto& vector_word = block->AppendNewInst(ValueOpcode::LoadBufferU32,
      {Value(&input), Value(0u), Value(0u), Value(0u), Value(true)});
  vector_word.SetFlags(MemoryFlags{.index = 2});
  program.memory_info.push_back({.kind = ResourceKind::ScalarBuffer, .resource = 2});
  auto& scalar_word = block->AppendNewInst(ValueOpcode::ReadConstBuffer,
      {Value(&input), Value(4u)});
  scalar_word.SetFlags(MemoryFlags{.index = 3});
  store(8, vector_word);
  store(12, scalar_word);
  block->AppendNewInst(ValueOpcode::StoreBufferU32,
      {Value(&input), Value(2u), Value(0u), Value(0u), Value(&condition), Value(true)})
      .SetFlags(MemoryFlags{.index = 2});
  program.descriptor_sources.resize(4);
  program.descriptor_sources[0].dword_count = 8;
  program.descriptor_sources[1].dword_count = 4;
  program.descriptor_sources[2].dword_count = 4;
  program.descriptor_sources[3].dword_count = 4;
  ImageResource texture{};
  texture.source = 0;
  texture.resource_class = ImageResourceClass::Sampled;
  texture.numeric_class = Prospero::TextureNumericClass::Float;
  texture.dimension = ShaderRecompiler::Decoder::ImageDimension::Dim3D;
  texture.read = true;
  texture.indirect_root = 0;
  texture.live_srt_word = 760;
  texture.indirect_resources = {0, 1};
  program.info.images.push_back(texture);
  texture.live_srt_word = UINT32_MAX;
  texture.indirect_resources.clear();
  program.info.images.push_back(texture);
  BufferResource native{};
  native.source = UINT32_MAX;
  native.read = true;
  native.vector_access = true;
  native.max_byte_extent = 796 * 4;
  native.packed_stride = 4;
  native.producer_sampler_words = true;
  program.info.buffers.push_back(native);
  BufferResource result{};
  result.source = 2;
  result.written = true;
  result.packed_stride = 4;
  program.info.buffers.push_back(result);
  BufferResource candidate{};
  candidate.source = 3;
  candidate.packed_stride = 4;
  candidate.read = candidate.written = candidate.vector_access = candidate.scalar = true;
  candidate.indirect_root = 2;
  candidate.indirect_mapping_offset = 24;
  candidate.live_srt_word = 48;
  candidate.indirect_resources = {2u, 3u};
  program.info.buffers.push_back(candidate);
  candidate.live_srt_word = UINT32_MAX;
  candidate.indirect_resources.clear();
  program.info.buffers.push_back(candidate);
  SamplerResource sampling{};
  sampling.source = 1;
  sampling.indirect_root = 0;
  sampling.indirect_mapping_offset = 16;
  sampling.indirect_resources = {0u, 1u};
  sampling.producer_buffer = 0;
  sampling.producer_word = 160;
  program.info.samplers.push_back(sampling);
  program.info.samplers.push_back({.source = 1, .snapshot_index = 1, .indirect_root = 0});
  program.info.sampled_pairs.push_back({0u, 0u, 0u});
  program.info.live_srt_buffer = 0;
  program.info.live_srt_words = {196};
  ShaderComputeInputInfo compute{};
  CollectShaderInfo(program, {.compute = &compute});
  const auto spirv = ShaderRecompiler::Spirv::EmitProgram(program, {.compute = &compute});
  ValidateSpirv(name, spirv);
  uint32_t compares = 0;
  uint32_t samples = 0;
  uint32_t switches = 0;
  for (size_t offset = 5; offset < spirv.size(); offset += spirv[offset] >> 16u) {
    const auto op = static_cast<spv::Op>(spirv[offset] & 0xffffu);
    compares += op == spv::OpIEqual;
    samples += op == spv::OpImageSampleExplicitLod;
    switches += op == spv::OpSwitch;
  }
  Require(name, "live scalar, V#, T# and S#", compares >= 24 && samples == 2 && switches >= 4,
          "the runtime descriptors must compare complete records and preserve both resource alternatives");
  if (output_path) {
    Require(name, "Vulkan fixture push offsets",
        program.bindings.memory_offset_dword == 0u && program.bindings.UsesPushData(),
        "live buffer test requires zero offsets in push data");
    std::ofstream file(output_path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(spirv.data()), spirv.size() * sizeof(uint32_t));
    Require(name, "Vulkan fixture export", file.good(), "could not write native SPIR-V");
    using Kind = DescriptorBindingKind;
    std::printf("buffers=%u producer=%u output=%u input0=%u input1=%u table=%u samplers=%u image=%u\n",
        NativeBinding(program.stage, Kind::Buffers), program.info.buffers[0].descriptor_index,
        program.info.buffers[1].descriptor_index, program.info.buffers[2].descriptor_index,
        program.info.buffers[3].descriptor_index, NativeBinding(program.stage, Kind::FlattenedSrt),
        NativeBinding(program.stage, Kind::Samplers),
        NativeBinding(program.stage, *DescriptorBindingForImage(program.info.images[0])));
  }
}

int main(int argc, char** argv) {
  Common::InitializeThreads();
  Common::Subsystems subsystems;
  subsystems.Initialize<Config::Lifecycle>();
  Config::ConfigOptions options;
  options.printf_direction = Config::LogDirection::Silent;
  Config::Load(options);
  subsystems.Initialize<Log::Lifecycle>();
  subsystems.Initialize<Libs::LibKernel::Memory::Lifecycle>();
  ShaderInit();
  CheckBindlessImageTopology();
  CheckProducerSamplerTopology(argc >= 2 ? argv[1] : nullptr);
  CheckLiveProducerResourceTopology(argc == 3 ? argv[2] : nullptr);
}
