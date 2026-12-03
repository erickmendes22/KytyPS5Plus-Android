#include "common/hostArch.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "graphics/host_gpu/renderer/pipeline/walkReader.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMemo.h"

#include <atomic>
#include <bit>
#include <cstring>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>

namespace {

void Check(bool value, const char *text) {
  if (!value) {
    std::fprintf(stderr, "ResourceMaterializationTests: failed: %s\n", text);
    std::abort();
  }
}

bool RejectSpecializationRead(void *userdata, uint64_t, std::span<uint32_t>) {
  ++*static_cast<uint32_t *>(userdata);
  return false;
}

Libs::Graphics::ShaderRecompiler::IR::Block &
AddValueBlock(Libs::Graphics::ShaderRecompiler::IR::Program &program) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto block = std::make_unique<Block>();
  auto *result = block.get();
  program.blocks.push_back(result);
  result->id = static_cast<uint32_t>(program.blocks.size() - 1u);
  program.block_storage.push_back(std::move(block));
  return *result;
}

Libs::Graphics::ShaderRecompiler::IR::Program SrtProgram(uint64_t address) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  auto &value_block = AddValueBlock(program);

  MemoryInfo memory;
  memory.kind = ResourceKind::ScalarAddress;
  memory.planning_only = true;
  program.memory_info.push_back(memory);
  const auto low = Value(static_cast<uint32_t>(address));
  const auto high = Value(static_cast<uint32_t>(address >> 32u));
  auto &handle =
      value_block.AppendNewInst(ValueOpcode::GetAddressResource, {low, high});
  auto &raw = value_block.AppendNewInst(
      ValueOpcode::LoadAddressU32,
      {Value(&handle), Value(0u), Value(0u), Value(true)});
  raw.SetFlags(MemoryFlags{.index = 0, .pc = 0x40});
  program.srt_reads.push_back({Value(&raw), 0});

  auto &srt = value_block.AppendNewInst(ValueOpcode::GetSrtResource);
  auto &flat = value_block.AppendNewInst(ValueOpcode::ReadConst,
                                         {Value(&srt), Value(0u)});
  DescriptorSource source;
  source.dwords[0] = Value(&flat);
  source.dwords[1] = Value(0u);
  source.dword_count = 2;
  program.descriptor_sources.push_back(source);
  return program;
}

Libs::Graphics::ShaderRecompiler::IR::ResourcePlan UnbasedFlatPlan() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  AddValueBlock(program);
  program.info.uses_dma = true;
  return ExtractResourcePlan(program);
}

Libs::Graphics::ShaderRecompiler::IR::ResourcePlan UserDataBufferPlan() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  auto &value_block = AddValueBlock(program);

  auto &user_data = value_block.AppendNewInst(
      ValueOpcode::GetUserData, {Value(static_cast<ScalarReg>(0))});
  DescriptorSource source;
  source.dwords[0] = Value(&user_data);
  source.dwords[1] = Value(0u);
  source.dwords[2] = Value(0u);
  source.dwords[3] = Value(0u);
  source.dword_count = 4;
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0});
  return ExtractResourcePlan(program);
}

Libs::Graphics::ShaderRecompiler::IR::Program MixedSamplerProgram() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  auto &block = AddValueBlock(program);

  const auto AddSource = [&program](uint32_t dword_count) {
    DescriptorSource source;
    source.dword_count = dword_count;
    for (uint32_t i = 0; i < dword_count; i++) {
      source.dwords[i] = Value(0u);
    }
    program.descriptor_sources.push_back(source);
    return static_cast<uint32_t>(program.descriptor_sources.size() - 1u);
  };

  const auto image0 = AddSource(8);
  const auto image1 = AddSource(8);
  const auto sampler0 = AddSource(4);
  const auto sampler1 = AddSource(4);
  program.descriptor_sources[image1].dwords[0] = Value(1u);
  program.descriptor_sources[image1].dwords[1] = Value(static_cast<uint32_t>(
      Libs::Graphics::Prospero::BufferFormat::k11_11_10UInt) << 20u);
  program.descriptor_sources[image1].dwords[3] = Value(static_cast<uint32_t>(
      Libs::Graphics::Prospero::ImageType::kColor2D) << 28u);
  for (uint32_t index = 0; index < 2; ++index) {
    auto &value = block.AppendNewInst(
        ValueOpcode::GetUserData, {Value(static_cast<ScalarReg>(index))});
    program.descriptor_sources[sampler0 + index].dwords[0] = Value(&value);
  }
  program.info.images.push_back(
      {.source = image0,
       .resource_class = ImageResourceClass::Sampled,
       .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
       .dimension =
           Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  program.info.images.push_back(
      {.source = image1,
       .resource_class = ImageResourceClass::Sampled,
       .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
       .dimension =
           Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  program.info.samplers.push_back({.source = sampler0});
  program.info.samplers.push_back({.source = sampler1});
  program.info.sampled_pairs.push_back({.image = 0, .sampler = 0});
  program.info.sampled_pairs.push_back({.image = 0, .sampler = 1});
  program.info.sampled_pairs.push_back({.image = 1, .sampler = 1});
  return program;
}

// A sampled image whose 8-dword descriptor carries `format` in the T# format field. Every other
// dword is a plausible 2D color texture so only the format decides the outcome.
Libs::Graphics::ShaderRecompiler::IR::Program
UndefinedFormatImageProgram(uint32_t format) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  AddValueBlock(program);

  DescriptorSource source;
  source.dword_count = 8;
  for (uint32_t i = 0; i < source.dword_count; ++i) {
    source.dwords[i] = Value(0u);
  }
  source.dwords[0] = Value(0x1234000u);
  source.dwords[1] = Value(format << 20u);
  source.dwords[3] = Value(static_cast<uint32_t>(
                            Libs::Graphics::Prospero::ImageType::kColor2D)
                        << 28u);
  program.descriptor_sources.push_back(source);
  program.info.images.push_back(
      {.source = 0,
       .resource_class = ImageResourceClass::Sampled,
       .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
       .dimension =
           Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  return program;
}

bool g_memo_mapped = true;

// ResourceMemo reuses a result only while the user-data words the walk read and every memory
// access it made (values and mapping probes) are unchanged.
void TestResourceMemoRereadsMemory() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  std::array<uint32_t, 2> memory{0x11111111u, 0x22222222u};
  const auto plan = ExtractResourcePlan(SrtProgram(reinterpret_cast<uint64_t>(memory.data())));
  Check(plan.srt_code == nullptr, "memo test expects the interpreted walk");
  const std::array<uint32_t, 2> user_data{7u, 9u};
  const SrtRuntime runtime{.user_data = user_data,
                           .mapped = +[](uint64_t, uint64_t) { return g_memo_mapped; }};
  ResourceMemo::SetEnabled(true);
  (void)ResourceMemo::TakeStats();
  ResourceMemo memo;
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  const auto materialize = [&](uint32_t expected, const char *text) {
    Check(memo.Materialize(plan, runtime, snapshot, specialization) &&
              snapshot.flattened_srt == std::vector<uint32_t>{expected},
          text);
  };
  materialize(memory[0], "memo first walk");
  materialize(memory[0], "memo reuse");
  auto stats = ResourceMemo::TakeStats();
  Check(stats.misses == 1 && stats.hits == 1 && stats.stale == 0, "memo did not reuse an unchanged walk");
  memory[0] = 0x33333333u;
  materialize(memory[0], "memo kept a stale value after the memory changed");
  stats = ResourceMemo::TakeStats();
  Check(stats.stale == 1 && stats.hits == 0, "memo did not notice the changed memory");
  materialize(memory[0], "memo reuse after a re-walk");
  g_memo_mapped = false;
  materialize(0u, "memo reused a read of memory that is no longer mapped");
  stats = ResourceMemo::TakeStats();
  Check(stats.hits == 1 && stats.stale == 1, "memo did not re-probe the mapping");
  g_memo_mapped = true;
  ResourceMemo::SetEnabled(false);
  materialize(memory[0], "disabled memo did not walk");
  Check(ResourceMemo::TakeStats().uncached == 1, "disabled memo was used");
}

void TestResourceMemoKeysOnReadUserData() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  const auto plan = UserDataBufferPlan();
  std::array<uint32_t, 2> user_data{0x1000u, 5u};
  const SrtRuntime runtime{.user_data = user_data};
  ResourceMemo::SetEnabled(true);
  ResourceMemo::SetRebase(false); // word 0 stays keyed (it is a value word: see the rebase test)
  (void)ResourceMemo::TakeStats();
  ResourceMemo memo;
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const auto [word0, word1] : {std::pair{0x1000u, 5u}, std::pair{0x1000u, 6u}, std::pair{0x2000u, 6u}}) {
    user_data = {word0, word1};
    ResourceSnapshot direct;
    ResourceSpecialization direct_specialization;
    Check(MaterializeResources(plan, runtime, direct, direct_specialization), "direct walk failed");
    Check(memo.Materialize(plan, runtime, snapshot, specialization), "memo walk failed");
    Check(snapshot.buffers == direct.buffers && snapshot.user_data == direct.user_data &&
              specialization == direct_specialization,
          "memo result differs from a fresh walk");
  }
  const auto stats = ResourceMemo::TakeStats();
  Check(stats.misses == 2 && stats.hits == 1, "memo keyed on a user-data word the walk did not read");

  // Two slots, three keys in turn: the clock evicts, and every result still equals a fresh walk.
  ResourceMemo::SetSlots(2);
  ResourceMemo small;
  for (int round = 0; round < 4; ++round) {
    for (const uint32_t word0 : {0x1000u, 0x2000u, 0x3000u, 0x3000u}) {
      user_data = {word0, 5u};
      ResourceSnapshot direct;
      ResourceSpecialization direct_specialization;
      Check(MaterializeResources(plan, runtime, direct, direct_specialization) &&
                small.Materialize(plan, runtime, snapshot, specialization) &&
                snapshot.buffers == direct.buffers && specialization == direct_specialization,
            "evicting memo returned a result that differs from a fresh walk");
    }
  }
  const auto evicting = ResourceMemo::TakeStats();
  Check(small.Size() == 2 && evicting.evicted > 0 && evicting.hits >= 4,
        "memo did not stay within its slots or did not reuse the repeated key");
  ResourceMemo::SetSlots(ResourceMemo::SlotsStartValue());
  ResourceMemo::SetRebase(true);
  ResourceMemo::SetEnabled(false);
}

// Rebased hits: a user-data word that only feeds a buffer base is left out of the key; a hit
// patches the base, and every result equals a fresh walk.
void TestResourceMemoRebasesValueWords() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  const auto plan = UserDataBufferPlan();
  const auto classes = ClassifyUserData(plan);
  Check(classes.IsValueWord(0) && classes.value_sources == std::vector<uint32_t>{0},
        "buffer base user data not classified as a value word");
  std::array<uint32_t, 1> user_data{0x1000u};
  const SrtRuntime runtime{.user_data = user_data};
  ResourceMemo::SetEnabled(true);
  ResourceMemo::SetRebase(true);
  (void)ResourceMemo::TakeStats();
  ResourceMemo memo;
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const uint32_t base : {0x1000u, 0x2000u, 0x3000u, 0x3000u, 0x1004u, 0x2004u, 0u, 0x4000u}) {
    user_data = {base};
    ResourceSnapshot direct;
    ResourceSpecialization direct_specialization;
    Check(MaterializeResources(plan, runtime, direct, direct_specialization), "direct walk failed");
    Check(memo.Materialize(plan, runtime, snapshot, specialization), "memo walk failed");
    Check(snapshot.buffers == direct.buffers && snapshot.user_data == direct.user_data &&
              snapshot.flattened_srt == direct.flattened_srt && specialization == direct_specialization,
          "rebased memo result differs from a fresh walk");
  }
  const auto stats = ResourceMemo::TakeStats();
  // 0x1000 walks; 0x2000/0x3000/0x3000/0x1004/0x2004 hit, rebased (this plan never specializes a
  // uniform buffer, so the 16-byte alignment does not matter); 0 changes the null-ness and walks,
  // and 0x4000 walks again from the null base.
  Check(stats.misses == 1 && stats.hits == 5 && stats.rebased == 5 && stats.rebase_fail == 2,
        "rebase counts unexpected");
  ResourceMemo::SetEnabled(false);
}

void TestExactMemoAdmissionAndCooldown() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  const auto plan = UserDataBufferPlan();
  std::array<uint32_t, 2> user_data{0x1000u, 0u};
  SrtRuntime runtime{.user_data = user_data,
                     .read_clean_memory = +[](void*, uint64_t, std::span<uint32_t>) {
                       return true; // This plan consumes only user data.
                     }};
  ResourceMemo::SetEnabled(true);
  ResourceMemo::SetSlots(8);
  (void)ResourceMemo::TakeStats();
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  const auto materialize = [&](ResourceMemo& memo, uint32_t key) {
    user_data = {0x1000u + key * 32u, key};
    ResourceSnapshot direct;
    ResourceSpecialization direct_specialization;
    Check(MaterializeResources(plan, runtime, direct, direct_specialization) &&
              memo.Materialize(plan, runtime, snapshot, specialization),
          "exact memo lifecycle materialization failed");
    Check(snapshot.buffers == direct.buffers && snapshot.user_data == direct.user_data &&
              snapshot.flattened_srt == direct.flattened_srt &&
              specialization == direct_specialization,
          "exact memo lifecycle differs from the uncached materializer");
  };
  ResourceMemo full;
  for (uint32_t key = 0; key < 8; ++key) materialize(full, key);
  materialize(full, 0);
  auto stats = ResourceMemo::TakeStats();
  Check(stats.misses == 8 && stats.hits == 1 && full.Size() == 8,
        "exact memo cold/hot lookup changed");
  materialize(full, 8); // Full cache: first sighting is not admitted.
  stats = ResourceMemo::TakeStats();
  Check(stats.admission_skips == 1 && stats.uncached == 1 && full.Size() == 8,
        "exact memo admitted a one-shot key");
  materialize(full, 8);
  materialize(full, 8);
  stats = ResourceMemo::TakeStats();
  Check(stats.misses == 1 && stats.evicted == 1 && stats.hits == 1 && full.Size() == 8,
        "exact memo second-sighting admission changed");

  ResourceMemo cooling;
  materialize(cooling, 0);
  materialize(cooling, 0); // Preserve this useful entry through backoff.
  for (uint32_t key = 1; key <= 62; ++key) materialize(cooling, key);
  (void)ResourceMemo::TakeStats();
  materialize(cooling, 0); // The 65th call enters cooldown and still hits.
  materialize(cooling, 1000);
  stats = ResourceMemo::TakeStats();
  Check(stats.cooldown_hits == 1 && stats.hits == 1 && stats.cooldown_skips == 1 &&
            stats.uncached == 1 && stats.misses == 0,
        "exact memo cooldown lost a useful entry or collected a rejected miss");
  ResourceMemo::SetSlots(ResourceMemo::SlotsStartValue());
  ResourceMemo::SetEnabled(false);
}

void TestExactMemoProjectsResourceUserData(bool retain) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;

  uint32_t tables[2]{0x11111111u, 0x22222222u};
  auto program = SrtProgram(0);
  auto& block = *program.blocks[0];
  auto& address = *program.srt_reads[0].value.Instruction()->Arg(0).Instruction();
  address.SetArg(0, Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(5))})));
  address.SetArg(1, Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(11))})));
  const auto plan = ExtractResourcePlan(program);
  Check(plan.resource_user_data_mask == ((1ull << 5) | (1ull << 11)), "missing sparse address SGPR");
  struct State {
    uint32_t ordinary = 0, clean = 0;
    bool refuse = false;
  } state;
  std::array<uint32_t, 16> user{};
  const auto use_table = [&](size_t index) {
    const auto pointer = reinterpret_cast<uint64_t>(&tables[index]);
    user[5] = static_cast<uint32_t>(pointer);
    user[11] = static_cast<uint32_t>(pointer >> 32u);
  };
  SrtRuntime runtime{
      .user_data = user,
      .read_memory = +[](void* data, uint64_t addr, std::span<uint32_t> words) {
        ++static_cast<State*>(data)->ordinary;
        std::memcpy(words.data(), reinterpret_cast<const void*>(addr), words.size_bytes());
        return true;
      },
      .userdata = &state,
      .mapped = +[](uint64_t, uint64_t) { return true; },
      .read_clean_memory = +[](void* data, uint64_t addr, std::span<uint32_t> words) {
        auto& s = *static_cast<State*>(data);
        ++s.clean;
        if (s.refuse) return false;
        std::memcpy(words.data(), reinterpret_cast<const void*>(addr), words.size_bytes());
        return true;
      },
      .project_exact_user_data = true};
  ResourceMemo memo;
  const auto output = retain ? ResourceMemo::Output::Retain : ResourceMemo::Output::Copy;
  ResourceSnapshot snapshot;
  ResourceSpecialization spec;
  ResourceMemo::SetEnabled(true);
  (void)ResourceMemo::TakeStats();
  const auto check = [&](uint32_t expected, bool walks) {
    const auto ordinary = state.ordinary;
    Check(memo.Materialize(plan, runtime, snapshot, spec, output), "projected exact memo failed");
    Check(state.ordinary == ordinary + static_cast<uint32_t>(walks),
          "projected exact memo performed the wrong walk");
    Check(snapshot.flattened_srt == std::vector<uint32_t>{expected}, "projected exact memo used stale bytes");
    Check(std::ranges::equal(snapshot.user_data, user), "emitted SGPRs differ from the current draw");
  };
  use_table(0);
  check(tables[0], true);
  user[2] = 42;
  user[15] = 99;
  check(tables[0], false);
  Check(state.clean == 1, "a memory-backed hit skipped validation");
  tables[0] = 0;
  check(0, true);
  state.refuse = true;
  check(0, true);
  state.refuse = false;
  check(0, false); // A single refusal must not delay a subsequent clean hit.
  state.refuse = true;
  check(0, true);
  check(0, true); // A second consecutive refusal delays only this key.
  state.refuse = false;
  use_table(1);
  check(tables[1], true);
  check(tables[1], false);
  use_table(0);
  const auto clean_before_retry = state.clean;
  user[2] = 11;
  check(0, true);
  Check(state.clean == clean_before_retry, "refused key kept repeating the ownership proof");
  check(0, false);
  const auto stats = ResourceMemo::TakeStats();
  Check(stats.hits == 4 && stats.stale == 4 && stats.misses == 2 && stats.uncached == 1,
        "projected key confused used and unused SGPR changes");
  Check(stats.retained == (retain ? 2u : 0u), "reused outputs after a different materialization");

  memo.InvalidateOutput();
  snapshot.flattened_srt[0] = 0xDEADBEEFu;
  check(0, false);
  Check(ResourceMemo::TakeStats().retained == 0, "reused a replaced output");

  ResourceMemo::SetEnabled(false);
  tables[0] = 0x33333333u;
  check(tables[0], true);
  ResourceMemo::SetEnabled(true);
  tables[0] = 0;
  check(0, false);
  Check(ResourceMemo::TakeStats().retained == 0, "uncached materialization did not invalidate retention");

  const auto register_plan = UserDataBufferPlan();
  ResourceMemo register_memo;
  const State before = state;
  user[0] = 0x1000;
  for (uint32_t i = 0; i < 24; ++i) {
    user[3] = i;
    ResourceSnapshot direct;
    ResourceSpecialization direct_spec;
    Check(register_memo.Materialize(register_plan, runtime, snapshot, spec, output) &&
              MaterializeResources(register_plan, runtime, direct, direct_spec) &&
              snapshot.buffers == direct.buffers && snapshot.user_data == direct.user_data && spec == direct_spec,
          "register-only memo did not reproduce the current draw");
  }
  Check(state.clean == before.clean && state.ordinary == before.ordinary,
        "a register-only hit accessed guest memory");
  const auto register_stats = ResourceMemo::TakeStats();
  Check(register_stats.misses == 1 && register_stats.hits == 23,
        "register-only memo missed when only an unused SGPR changed");
  Check(register_stats.retained == (retain ? 23u : 0u), "memory-free outputs were not retained");
  ResourceMemo::SetEnabled(false);
}

void TestNativeSrtSnapshot() {
  using namespace Libs::Graphics;
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t base = 0x210340000ull;
  auto program = SrtProgram(base);
  program.stage = ShaderType::Vertex;
  program.descriptor_sources.clear();
  auto& block = *program.blocks[0];
  auto& first = *program.srt_reads.front().value.Instruction();
  auto& handle = *first.Arg(0).Instruction();
  for (uint32_t index = 0; index < 2; ++index) {
    handle.SetArg(index, Value(&block.AppendNewInst(ValueOpcode::GetUserData,
        {Value(ScalarReg(index))})));
  }
  auto& second = block.AppendNewInst(ValueOpcode::LoadAddressU32,
      {Value(&handle), Value(4u), Value(0u), Value(true)});
  second.SetFlags(MemoryFlags{.index = 0});
  program.srt_reads.push_back({Value(&second), 1});
  const auto eligible = ExtractResourcePlan(program);
  Check(eligible.srt_native_snapshot, "shader-only direct table refused");

  program.descriptor_sources.push_back({.dwords = {Value(&first)}, .dword_count = 1});
  const auto host_descriptor = ExtractResourcePlan(program);
  Check(!host_descriptor.srt_native_snapshot, "host descriptor root omitted");
  program.descriptor_sources.clear();
  second.SetArg(1, Value(8u));
  Check(!ExtractResourcePlan(program).srt_native_snapshot, "gapped table treated as contiguous");
  second.SetArg(1, Value(4u));
  program.stage = ShaderType::Compute;
  Check(!ExtractResourcePlan(program).srt_native_snapshot, "compute host metadata consumers bypassed");

  struct State {
    uint32_t cpu_reads = 0;
    uint32_t captures = 0;
    bool ready = true;
    std::array<uint32_t, 2> words{0, 0x87654321u};
    std::array<uint32_t, 2> gpu_snapshot{};
  } state;
  static State* current;
  current = &state;
  std::array<uint32_t,2> user{static_cast<uint32_t>(base), static_cast<uint32_t>(base >> 32)};
  SrtRuntime runtime {
      .user_data = user,
      .read_memory = +[](void* data, uint64_t addr, std::span<uint32_t> words) {
        auto& s = *static_cast<State*>(data);
        ++s.cpu_reads;
        Check(addr >= base && addr - base + words.size_bytes() <= sizeof(s.words), "wrong host address");
        std::memcpy(words.data(), reinterpret_cast<const uint8_t*>(s.words.data()) + addr - base,
                    words.size_bytes());
        return true;
      },
      .userdata = &state,
      .mapped = +[](uint64_t addr, uint64_t bytes) { return addr >= base && addr + bytes <= base + 8; },
      .capture_native_srt = +[](uint64_t addr, uint64_t bytes) -> std::shared_ptr<const NativeSrtSnapshot> {
        ++current->captures;
        Check(addr == base && bytes == 8, "wrong GPU capture range");
        if (!current->ready) return {};
        current->gpu_snapshot = current->words;
        return std::make_shared<NativeSrtSnapshot>(NativeSrtSnapshot{.bytes = bytes});
      }};
  ResourceSnapshot original, native;
  ResourceSpecialization original_spec, native_spec;
  auto baseline = runtime;
  baseline.capture_native_srt = nullptr;
  Check(MaterializeResources(eligible, baseline, original, original_spec), "host reference failed");
  Check(state.cpu_reads == 2 && original.flattened_srt == std::vector<uint32_t>{0, 0x87654321u},
        "baseline did not read the two words");

  ResourceMemo::SetEnabled(true);
  ResourceMemo memo;
  for (unsigned draw = 0; draw < 2; ++draw) {
    Check(memo.Materialize(eligible, runtime, native, native_spec) && native.native_srt &&
          native.flattened_srt.empty() && native_spec == original_spec && native.user_data == original.user_data &&
          std::ranges::equal(state.gpu_snapshot, original.flattened_srt), "GPU snapshot differs from host values");
  }
  Check(state.captures == 2 && state.cpu_reads == 2 && memo.Size() == 0,
        "native snapshot was reread or reused across draws");
  state.ready = false;
  state.words[1] = 17;
  Check(memo.Materialize(eligible, runtime, native, native_spec) && !native.native_srt &&
        native.flattened_srt == std::vector<uint32_t>{0,17} && state.cpu_reads == 4,
        "refused snapshot did not restore the original read");
  ResourceMemo::SetEnabled(false);
}


void TestProducerSamplerMaterialization() {
  using namespace Libs::Graphics;
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t base = 0x20ed7fd70ull;
  auto program = SrtProgram(base);
  program.stage = ShaderType::Pixel;
  program.shader_hash = 0xd9a54cb7b549b1b9ull;
  program.descriptor_sources.clear();
  auto& block = *program.blocks[0];
  auto& first = *program.srt_reads.front().value.Instruction();
  auto& handle = *first.Arg(0).Instruction();
  DescriptorSource image_source{};
  image_source.dword_count=8;
  for(auto& word:image_source.dwords)word=Value(0u);
  program.descriptor_sources.push_back(image_source);
  DescriptorSource sampler_source{};
  sampler_source.dword_count=4;
  sampler_source.dwords[0]=Value(&first);
  for(uint32_t w=1;w<4;++w) {
    auto& read=block.AppendNewInst(ValueOpcode::LoadAddressU32,
        {Value(&handle),Value(w*4u),Value(0u),Value(true)});
    read.SetFlags(MemoryFlags{.index=0});
    program.srt_reads.push_back({Value(&read),w});
    sampler_source.dwords[w]=Value(&read);
  }
  program.descriptor_sources.push_back(sampler_source);
  program.info.images.push_back({.source=0,.resource_class=ImageResourceClass::Sampled,
      .numeric_class=Prospero::TextureNumericClass::Float,
      .dimension=Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  program.info.samplers.push_back({.source=1});
  program.info.sampled_pairs.push_back({.image=0,.sampler=0});
  auto& image=block.AppendNewInst(ValueOpcode::GetImageResource,
      {Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u)});
  auto& sampler=block.AppendNewInst(ValueOpcode::GetSamplerResource,
      {Value(0u),Value(0u),Value(0u),Value(0u)});
  auto& address=block.AppendNewInst(ValueOpcode::MakeImageAddress,
      {Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),
       Value(0u),Value(0u),Value(0u),Value(0u),Value(0u),Value(0u)});
  MemoryInfo sample_memory{};
  sample_memory.kind=ResourceKind::Image;
  sample_memory.resource=0;
  sample_memory.sampler=0;
  sample_memory.dmask=0xf;
  sample_memory.image_sample_flags=Libs::Graphics::ShaderRecompiler::Decoder::ImageSampleFlagLod;
  sample_memory.image_dimension=Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D;
  sample_memory.image_address_components=3;
  program.memory_info.push_back(sample_memory);
  auto& sample=block.AppendNewInst(ValueOpcode::ImageSampleRaw,
      {Value(&image),Value(&sampler),Value(&address),Value(true)});
  sample.SetFlags(MemoryFlags{.index=1,.pc=0x40});
  const auto plan=ExtractResourcePlan(program);
  Check(!plan.producer_sampler_slots.empty(),"GPU sampler plan omitted a direct complete S#");
  struct State {
    uint32_t reads=0,mirrors=0;
    bool authoritative=true;
    std::array<uint32_t,4> words{1,2,3,4};
    ProducerSamplerDomain::Samplers candidates{{1,2,3,4},{5,6,7,8}};
  } state;
  static State* current;
  current=&state;
  const auto read=+[](void* user,uint64_t addr,std::span<uint32_t> words) {
    auto& s=*static_cast<State*>(user);++s.reads;
    Check(addr>=base && addr-base+words.size_bytes()<=16,"wrong sampler address");
    std::memcpy(words.data(),reinterpret_cast<const uint8_t*>(s.words.data())+addr-base,words.size_bytes());return true;
  };
  SrtRuntime runtime{
      .read_memory=read,.userdata=&state,.read_specialization_memory=read,
      .mapped=+[](uint64_t addr,uint64_t bytes){return addr>=base&&addr-base+bytes<=16;},
      .read_clean_memory=read};
  runtime.get_producer_sampler_mirror=+[](uint64_t addr,ProducerSamplerDomain::Samplers& candidates) {
    ++current->mirrors;
    Check(addr==base,"wrong producer mirror address");
    if(!current->authoritative)return false;
    candidates=current->candidates;return true;
  };
  runtime.producer_sampler_limit=32;
  ResourceSnapshot snapshot;
  ResourceSpecialization spec;
  Check(MaterializeResources(plan,runtime,snapshot,spec),"native sampler materialization failed");
  Check(state.reads==0 && state.mirrors==1 && snapshot.samplers.size()==2 &&
      snapshot.buffers.size()==1 && spec.buffers[0].producer_sampler_words &&
      spec.samplers[0].producer_buffer==0 && spec.samplers[0].indirect_root==0 &&
      spec.samplers[1].indirect_root==0,"host read back GPU-owned sampler or omitted its native binding");
  Check(snapshot.flattened_srt.size()==12 &&
      std::ranges::equal(std::span(snapshot.flattened_srt).subspan(4,4),state.candidates[0]) &&
      std::ranges::equal(std::span(snapshot.flattened_srt).subspan(8,4),state.candidates[1]),
      "full 128-bit candidate mapping not retained");
  state.authoritative=false;
  state.reads=0;
  Check(MaterializeResources(plan,runtime,snapshot,spec) && state.reads>0 &&
      snapshot.samplers.size()==1 && snapshot.buffers.empty() &&
      spec.samplers[0].producer_buffer==UINT32_MAX &&
      std::ranges::equal(std::span(snapshot.samplers[0].dwords).first(4),state.words),
      "refused authority did not retain the authoritative scalar path");
  state.authoritative=true;
  state.reads=0;
  runtime.producer_sampler_limit=1;
  Check(MaterializeResources(plan,runtime,snapshot,spec) && state.reads>0 &&
      snapshot.samplers.size()==1 && snapshot.buffers.empty() &&
      std::ranges::equal(snapshot.flattened_srt,state.words),
      "descriptor limit did not restore actual scalar slots atomically");

  state.candidates = {state.words};
  runtime.read_clean_memory = +[](void*, uint64_t, std::span<uint32_t>) { return false; };
  runtime.read_completed_ordinary = read;
  auto ordinary_runtime = runtime;
  ordinary_runtime.get_producer_sampler_mirror = nullptr;
  ResourceSnapshot ordinary;
  ResourceSpecialization ordinary_spec;
  Check(MaterializeResources(plan, ordinary_runtime, ordinary, ordinary_spec),
        "ordinary reference did not materialize the sampler");

  constexpr uint32_t draws = 1024;
  const bool memo_enabled = ResourceMemo::Enabled();
  ResourceMemo::SetEnabled(true);
  ResourceMemo::TakeStats();
  state.mirrors = state.reads = 0;
  ResourceMemo memo;
  constexpr auto retain = ResourceMemo::Output::Retain;
  for (uint32_t draw = 0; draw < draws; ++draw) {
    Check(memo.Materialize(plan, runtime, snapshot, spec, retain),
          "singleton producer materialization failed");
    Check(snapshot.buffers == ordinary.buffers && snapshot.specialization_reads.empty() &&
          snapshot.samplers == ordinary.samplers &&
          snapshot.flattened_srt == ordinary.flattened_srt && spec == ordinary_spec,
          "singleton added a Vulkan binding or changed the ordinary shader layout");
    if (draw == 0) Check(state.reads == 0, "singleton downloaded producer words");
  }
  const auto hits = ResourceMemo::TakeStats();
  Check(hits.retained == draws - 1 && state.mirrors == 1 && state.reads == draws - 1,
        "stable singleton repeated materialization or used more than one exact probe per draw");
  state.words[0] ^= 0x80u;
  state.candidates = {state.words};
  Check(memo.Materialize(plan, runtime, snapshot, spec, retain) && state.mirrors == 2 &&
        std::ranges::equal(snapshot.flattened_srt, state.words) &&
        snapshot.samplers[0].dwords[0] == state.words[0],
        "memo retained the old sampler after a writer changed the descriptor");
  ResourceMemo::SetEnabled(memo_enabled);
}

void TestMemoReplaysCompletedOrdinaryWrites() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t address = 0x30000u;
  struct Reads { uint32_t word = 7, clean = 0, completed = 0; bool pending = false, mixed = false; } reads;
  const SrtRuntime runtime {
      .userdata = &reads,
      .mapped = +[](uint64_t, uint64_t) { return true; },
      .read_clean_memory = +[](void* userdata, uint64_t from, std::span<uint32_t> words) {
        auto& state = *static_cast<Reads*>(userdata);
        ++state.clean;
        if (!state.mixed || from != address + 4u || words.size() != 1) return false;
        words[0] = state.word;
        return true;
      },
      .read_clean_run = +[](void*, uint64_t, std::span<uint32_t>) { return false; },
      .read_completed_ordinary = +[](void* userdata, uint64_t from, std::span<uint32_t> words) {
        auto& state = *static_cast<Reads*>(userdata);
        ++state.completed;
        if (state.pending || words.size() != 1 || from < address || from > address + 12u) return false;
        words[0] = state.word;
        return true;
      }};

  SrtReadLog log;
  log.merge_adjacent = false;
  const auto append = [&](uint64_t where, SrtReadLog::Kind kind) {
    const auto offset = static_cast<uint32_t>(log.values.size());
    log.entries.push_back({where, 4, 0, SrtReadLog::Kind::Mapped, true});
    log.entries.push_back({where, 4, offset, kind, true});
    const auto* bytes = reinterpret_cast<const uint8_t*>(&reads.word);
    log.values.insert(log.values.end(), bytes, bytes + 4);
  };
  append(address, SrtReadLog::Kind::Ordinary);
  append(address + 12u, SrtReadLog::Kind::Ordinary);
  CleanSrtReplayPlan replay;
  replay.Compile(log);
  bool refused = false;
  Check(replay.valid && SrtReadLogMatches(log, runtime, &replay, &refused) && !refused &&
        reads.completed == 2,
        "completed narrow writers failed validation after a refused wide copy");
  reads.word = 0;
  Check(!SrtReadLogMatches(log, runtime, &replay, &refused) && !refused,
        "changed native value hit the memo or was mistaken for refusal");
  reads.word = 7;
  reads.pending = true;
  Check(!SrtReadLogMatches(log, runtime, &replay, &refused) && refused,
        "unfinished native write was accepted");
  reads.pending = false;
  for (const auto kind: {SrtReadLog::Kind::Spec, SrtReadLog::Kind::Branch}) {
    log.entries.clear();
    log.values.clear();
    append(address, kind);
    const auto completed = reads.completed;
    Check(!SrtReadLogMatches(log, runtime) && reads.completed == completed,
          "strict SRT validation called the ordinary native reader");
  }
  log.entries.clear();
  log.values.clear();
  append(address, SrtReadLog::Kind::Ordinary);
  append(address + 4u, SrtReadLog::Kind::Ordinary);
  reads.mixed = true;
  Check(SrtReadLogMatches(log, runtime, nullptr, &refused) && !refused,
        "mixed native and backing bytes failed exact replay");
  reads.word = 0;
  Check(!SrtReadLogMatches(log, runtime, nullptr, &refused) && !refused,
        "a refused union treated changed fragments as temporary ownership refusal");
}

void TestExactMemoDispatchDependencies() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  AddValueBlock(program);
  const auto independent = ExtractResourcePlan(program);

  const auto reader = +[](void*, uint64_t address, std::span<uint32_t> words) {
    std::memcpy(words.data(), reinterpret_cast<const void*>(address), words.size_bytes());
    return true;
  };
  std::array<uint32_t, 3> group1{1, 1, 1}, group2{2, 1, 1};
  SrtRuntime runtime{.read_specialization_memory = reader,
                     .mapped = +[](uint64_t, uint64_t) { return true; },
                     .read_clean_memory = reader};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  ResourceMemo memo;
  const auto keep = ResourceMemo::Output::Retain;
  ResourceMemo::SetEnabled(true);
  (void)ResourceMemo::TakeStats();
  Check(!independent.resource_uses_dispatch_counts, "constant plan must omit dispatch inputs");
  runtime.workgroup_counts = group1;
  Check(memo.Materialize(independent, runtime, snapshot, specialization, keep), "first dispatch failed");
  runtime.workgroup_counts = group2;
  Check(memo.Materialize(independent, runtime, snapshot, specialization, keep), "sized dispatch failed");
  runtime.indirect_args_address = reinterpret_cast<uint64_t>(group1.data());
  Check(memo.Materialize(independent, runtime, snapshot, specialization, keep), "indirect dispatch failed");
  auto counts = ResourceMemo::TakeStats();
  Check(counts.misses == 1 && counts.retained == 2 && snapshot.specialization_reads.empty(),
        "dispatch inputs unused by the plan changed its key or triggered a read");

  alignas(32) std::array<uint32_t, 16> images{};
  for (uint32_t i = 0; i < 2; ++i) {
    images[i * 8] = 0x1000u + i * 0x100u;
    images[i * 8 + 1] = static_cast<uint32_t>(Libs::Graphics::Prospero::BufferFormat::k32Float) << 20u;
    images[i * 8 + 3] = Libs::Graphics::DstSel(4, 5, 6, 7) |
        (static_cast<uint32_t>(Libs::Graphics::Prospero::ImageType::kColor2D) << 28u);
  }
  const auto pointer = reinterpret_cast<uint64_t>(images.data());
  program.descriptor_sources.push_back({.dwords = {Value(static_cast<uint32_t>(pointer)),
      Value(static_cast<uint32_t>(pointer >> 32u))}, .dword_count = 2});
  DescriptorSource root;
  root.dword_count = 8;
  root.dwords.fill(Value(0u));
  auto& table = root.indirect_descriptor.emplace(DescriptorSource::IndirectDescriptor{});
  table.workgroup_axis = 0u;
  table.table_stride = 32u;
  program.descriptor_sources.push_back(root);
  program.info.images.push_back({.source = 1u, .resource_class = ImageResourceClass::Sampled,
      .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
      .dimension = Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  const auto dependent = ExtractResourcePlan(program);
  Check(dependent.resource_uses_dispatch_counts, "descriptor plan lost dispatch input dependency");
  ResourceMemo counted_memo;
  const auto compare = [&](size_t image_count) {
    ResourceSnapshot expected;
    ResourceSpecialization expected_specialization;
    Check(MaterializeResources(dependent, runtime, expected, expected_specialization) &&
          counted_memo.Materialize(dependent, runtime, snapshot, specialization, keep) &&
          snapshot.images.size() == image_count && snapshot.images == expected.images &&
          snapshot.flattened_srt == expected.flattened_srt && specialization == expected_specialization &&
          snapshot.specialization_reads == expected.specialization_reads,
          "workgroup-dependent descriptors diverged from the uncached walk");
  };
  runtime.indirect_args_address = 0;
  runtime.workgroup_counts = group1;
  compare(1);
  runtime.workgroup_counts = group2;
  compare(2);
  runtime.workgroup_counts = {};
  runtime.indirect_args_address = reinterpret_cast<uint64_t>(group1.data());
  compare(1);
  runtime.indirect_args_address = reinterpret_cast<uint64_t>(group2.data());
  compare(2);
  group2[1] = 0;
  compare(1);
  counts = ResourceMemo::TakeStats();
  Check(counts.misses == 4 && counts.stale == 1 && counts.retained == 0,
        "changes to used dispatch inputs did not rebuild the descriptors");
  ResourceMemo::SetEnabled(false);
}

void TestExactMemoCapturesKeyBeforeReaders() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  uint32_t memory = 0x11223344u;
  const auto plan = ExtractResourcePlan(SrtProgram(reinterpret_cast<uint64_t>(&memory)));
  std::array<uint32_t, 2> user_data{1u, 9u};
  struct Reader {
    std::array<uint32_t, 2>& user;
    uint32_t changed = 2u;
    uint32_t calls = 0;
  } reader{user_data};
  const auto read = +[](void* opaque, uint64_t address, std::span<uint32_t> words) {
    auto& state = *static_cast<Reader*>(opaque);
    ++state.calls;
    std::memcpy(words.data(), reinterpret_cast<const void*>(address), words.size_bytes());
    state.user[0] = state.changed;
    return true;
  };
  const SrtRuntime runtime{.user_data = user_data, .read_memory = read, .userdata = &reader,
                           .mapped = +[](uint64_t, uint64_t) { return true; },
                           .read_clean_memory = read};
  ResourceMemo memo;
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  ResourceMemo::SetEnabled(true);
  (void)ResourceMemo::TakeStats();
  const auto materialize = [&] {
    user_data[0] = 1u;
    Check(memo.Materialize(plan, runtime, snapshot, specialization) &&
              snapshot.flattened_srt == std::vector<uint32_t>{memory},
          "exact memo reader mutation changed the materialized value");
    Check(user_data[0] == reader.changed, "exact memo did not run the current reader");
  };
  materialize(); // Entry key must contain 1, even though the reader changes it to 2.
  materialize();
  auto stats = ResourceMemo::TakeStats();
  Check(stats.misses == 1 && stats.hits == 1 && stats.stale == 0,
        "exact memo stored the input key after the materialization reader");
  memory ^= 0x55u;
  reader.changed = 3u;
  materialize(); // Validation mutates inputs before the stale entry is refreshed.
  materialize();
  stats = ResourceMemo::TakeStats();
  Check(stats.stale == 1 && stats.hits == 1 && stats.misses == 0,
        "exact memo rebuilt a stale entry key after the validation reader");
  Check(reader.calls == 5, "exact key optimization changed the reader call sequence");
  ResourceMemo::SetEnabled(false);
}

void TestAddressUserDataIsNotAValueWord() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  std::array<uint32_t, 2> memory{0x11111111u, 0x22222222u};
  auto program = SrtProgram(0u);
  auto &block = *program.blocks[0];
  const auto low = Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(0))}));
  const auto high = Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(1))}));
  program.srt_reads[0].value.Instruction()->Arg(0).Instruction()->SetArg(0, low);
  program.srt_reads[0].value.Instruction()->Arg(0).Instruction()->SetArg(1, high);
  const auto plan = ExtractResourcePlan(program);
  const auto classes = ClassifyUserData(plan);
  Check(!classes.IsValueWord(0) && !classes.IsValueWord(1) && classes.value_sources.empty(),
        "a user-data pointer that is read through was classified as a value word");
  (void)memory;
}

// Concurrent walks: one plan, several threads, each with its own scratch, outputs, tables and user
// data (ResourcePlan::Scratch); a thread reader (ScopedSrtThreadReader) that refuses an address
// makes the guard report the failure.
std::array<uint32_t, 2> PointerWords(const void *pointer) {
  const auto address = reinterpret_cast<uint64_t>(pointer);
  return std::array<uint32_t, 2>{static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u)};
}

// user data 4..5 -> root table {leaf pointer lo, hi}; the walk reads leaf[1] (resource) and leaf[2].
// flattened_srt = {leaf[1], root[0], root[1], leaf[2]}.
Libs::Graphics::ShaderRecompiler::IR::ResourcePlan TwoLevelSrtPlan() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto program = SrtProgram(0u);
  program.user_data_base = 4;
  program.user_data_count = 2;
  auto &block = *program.blocks[0];
  const auto emit = [&](ValueOpcode opcode, std::initializer_list<Value> args) {
    return Value(&block.AppendNewInst(opcode, args));
  };
  const auto low = emit(ValueOpcode::GetUserData, {Value(ScalarReg(4))});
  const auto high = emit(ValueOpcode::GetUserData, {Value(ScalarReg(5))});
  const auto root = emit(ValueOpcode::GetAddressResource, {low, high});
  const auto read = [&](Value address, uint32_t offset) {
    const auto value = emit(ValueOpcode::LoadAddressU32, {address, Value(offset), Value(0u), Value(true)});
    value.Instruction()->SetFlags(MemoryFlags{.index = 0});
    program.srt_reads.push_back({value, static_cast<uint32_t>(program.srt_reads.size())});
    return value;
  };
  const auto pointer_low = read(root, 0u);
  const auto pointer_high = read(root, 4u);
  auto *leaf = program.srt_reads[0].value.Instruction();
  leaf->Arg(0).Instruction()->SetArg(0, pointer_low);
  leaf->Arg(0).Instruction()->SetArg(1, pointer_high);
  leaf->SetArg(1, Value(4u));
  read(leaf->Arg(0), 8u);
  return ExtractResourcePlan(program);
}

void TestCoherentScalarRuns() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto program = SrtProgram(0);
  program.user_data_count = 2;
  auto& block = *program.blocks[0];
  auto& handle = *program.srt_reads[0].value.Instruction()->Arg(0).Instruction();
  for (unsigned i = 0; i < 2; ++i)
    handle.SetArg(i, Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(i))})));
  for (uint32_t i = 1; i < 16; ++i) {
    auto& inst = block.AppendNewInst(ValueOpcode::LoadAddressU32,
        {Value(&handle), Value(i * 4), Value(0u), Value(true)});
    inst.SetFlags(MemoryFlags{.index = 0});
    program.srt_reads.push_back({Value(&inst), i});
  }
  auto plan = ExtractResourcePlan(program);
  struct State { uint32_t scalar{}, bulk{}; bool dirty{}; } state;
  auto scalar = +[](void* ptr, uint64_t addr, std::span<uint32_t> out) {
    ++static_cast<State*>(ptr)->scalar;
    std::memcpy(out.data(), reinterpret_cast<const void*>(addr), out.size_bytes());
    return true;
  };
  auto bulk = +[](void* ptr, uint64_t addr, std::span<uint32_t> out) {
    auto& st = *static_cast<State*>(ptr);
    Check((addr & 4095) + out.size_bytes() <= 4096, "bulk crossed page");
    ++st.bulk;
    if (st.dirty) return false;
    std::memcpy(out.data(), reinterpret_cast<const void*>(addr), out.size_bytes());
    return true;
  };
  alignas(4096) std::array<uint32_t, 2048> memory{};
  for (uint32_t offset : {0u, 1016u, 1024u}) for (bool dirty : {true,false}) {
    for (unsigned i = 0; i < 16; ++i) memory[offset + i] = i ^ offset ^ dirty;
    auto user = PointerWords(memory.data() + offset);
    state = {.dirty=dirty};
    SrtRuntime rt{.user_data=user,.read_memory=scalar,.userdata=&state,
                  .mapped=+[](uint64_t, uint64_t) { return true; },
                  .read_clean_memory=scalar,.read_scalar_run=bulk};
    ResourceSnapshot snap;
    ResourceSpecialization spec;
    SrtReadLog log;
    {
      ScopedSrtReadLog scope(log, rt, true);
      Check(MaterializeResources(plan, scope.Runtime(), snap, spec), "scalar run materialization failed");
    }
    Check(state.bulk == (offset == 1016u ? 2u : 1u) && state.scalar == (dirty ? 16u : 0u),
          "unexpected number of ownership probes or scalar fallbacks");
    Check(snap.flattened_srt.size() == 16 &&
          std::equal(snap.flattened_srt.begin(), snap.flattened_srt.end(), memory.data()+offset),
          "scalar run returned stale words");
    Check(SrtReadLogMatches(log, rt), "scalar run log cannot validate live bytes");
    memory[offset + 5] ^= 1;
    Check(!SrtReadLogMatches(log, rt), "scalar run log accepted changed bytes");
  }
}

void TestSerialSrtReplayWithRotatingTables() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = TwoLevelSrtPlan();
  struct Reader {
    std::vector<uint64_t> addresses;
    uint64_t refused = 0;
  };
  auto read = +[](void* data, uint64_t address, std::span<uint32_t> out) {
    auto& reader = *static_cast<Reader*>(data);
    reader.addresses.push_back(address);
    if (address == reader.refused) return false;
    std::memcpy(out.data(), reinterpret_cast<const void*>(address), out.size_bytes());
    return true;
  };
  std::array<std::array<uint32_t, 3>, 2> leaves{};
  for (uint32_t i = 0; i < 64; ++i) {
    auto& leaf = leaves[i % 2];
    leaf = {0, i, ~i};
    auto root = PointerWords(leaf.data());
    auto user = PointerWords(root.data());
    Reader reference, replay;
    if ((i % 7) == 3) reference.refused = replay.refused = reinterpret_cast<uint64_t>(&leaf[1]);
    ResourceSnapshot a, b;
    ResourceSpecialization sa, sb;
    SrtRuntime rt{.user_data=user, .read_memory=read, .userdata=&reference};
    const bool ok = MaterializeResources(plan, rt, a, sa);
    rt.userdata = &replay;
    rt.read_clean_memory = read;
    Check(MaterializeResources(plan, rt, b, sb) == ok && ok == (reference.refused == 0) &&
              reference.addresses == replay.addresses &&
              (!ok || (a.flattened_srt == b.flattened_srt && sa == sb &&
                       b.flattened_srt[0] == i && b.flattened_srt[3] == ~i)),
          "serial walk changed a rotating pointer, read order, or refusal");
  }
}

void TestConcurrentWalksOfOnePlan() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  const auto pointer_words = [](const void *pointer) { return PointerWords(pointer); };
  const auto plan = TwoLevelSrtPlan();
  const auto slots = plan.evaluation_value_count;
  constexpr int kThreads = 4;
  constexpr int kIterations = 3000;
  std::atomic<int> mismatches{0};
  std::atomic<int> refused{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      std::array<uint32_t, 3> leaf_table{0u, 0u, 0u};
      std::array<uint32_t, 2> root_table = pointer_words(leaf_table.data());
      const auto user_data = pointer_words(root_table.data());
      ResourcePlan::Scratch scratch;
      ResourceSnapshot snapshot;
      ResourceSpecialization specialization;
      const SrtRuntime runtime{.user_data = user_data};
      for (int i = 0; i < kIterations; ++i) {
        leaf_table[1] = static_cast<uint32_t>(t * 100000 + i);
        leaf_table[2] = static_cast<uint32_t>(~leaf_table[1]);
        if (i % 7 == 3) {
          // A reader that refuses the leaf table: the walk must report it, not use stale data.
          struct Refuse { const void* table; } refuse{leaf_table.data()};
          const ScopedSrtThreadReader reader(
              +[](void *userdata, uint64_t address, void *data, size_t size) {
                const auto *table = static_cast<const uint8_t *>(static_cast<Refuse *>(userdata)->table);
                if (address >= reinterpret_cast<uint64_t>(table) && address < reinterpret_cast<uint64_t>(table) + 12u)
                  return false;
                std::memcpy(data, reinterpret_cast<const void *>(address), size);
                return true;
              },
              &refuse);
          (void)MaterializeResources(plan, scratch, runtime, snapshot, specialization);
          if (reader.Failed()) refused.fetch_add(1);
          continue;
        }
        const bool ok = MaterializeResources(plan, scratch, runtime, snapshot, specialization);
        const std::vector<uint32_t> expected{leaf_table[1], root_table[0], root_table[1], leaf_table[2]};
        if (!ok || snapshot.flattened_srt != expected) mismatches.fetch_add(1);
      }
    });
  }
  for (auto &thread : threads) thread.join();
  Check(mismatches.load() == 0, "a concurrent walk returned another thread's or a stale value");
  Check(refused.load() == kThreads * ((kIterations + 3) / 7), "a refused thread read was not reported");
  Check(plan.evaluation_value_count == slots, "a walk assigned a memo slot (not thread-safe)");
}

// Test memory for WalkReader: identity fold, backing = the host bytes (test tables live in host memory).
Libs::Graphics::WalkReader::Memory TestWalkMemory() {
  return {.fold = [](uint64_t address, uint64_t size, uint64_t *host) {
            *host = address;
            return size != 0;
          },
          .read_backing = [](uint64_t address, void *data, uint64_t size) {
            std::memcpy(data, reinterpret_cast<const void *>(address), size);
            return true;
          }};
}

void TestWalkReaderRanges() {
  using namespace Libs::Graphics::WalkReader;
  const std::vector<Range> ranges{{0x100, 0x200}, {0x300, 0x310}};
  Check(!SortedIntersects(ranges, 0x0, 0x100), "range ending at a modified begin is clean");
  Check(SortedIntersects(ranges, 0x0, 0x101), "first modified byte is seen");
  Check(SortedIntersects(ranges, 0x1ff, 0x200), "last modified byte is seen");
  Check(!SortedIntersects(ranges, 0x200, 0x300), "gap between modified ranges is clean");
  Check(SortedIntersects(ranges, 0x250, 0x400), "range covering a modified range is seen");
  Check(!SortedIntersects(ranges, 0x310, 0x1000), "past the last range is clean");
  Check(!SortedIntersects(ranges, 0x150, 0x150), "empty range is clean");
  View view{.generation = 3, .gpu_modified = ranges};
  Check(view.Clean(0x200, 0x100) && !view.Clean(0x30c, 8) && view.Clean(0x150, 0), "View::Clean");

  Reads reads;
  reads.Note(0x10, 0x18);
  reads.Note(0x18, 0x20);
  reads.Note(0x40, 0x44);
  Check(reads.ranges.size() == 2 && reads.ranges[0].end == 0x20 && reads.reads == 3, "contiguous reads merge");
  reads.Refuse(Reads::Refusal::NoBacking);
  reads.Refuse(Reads::Refusal::GpuModified);
  Check(reads.Refused() && reads.refused == 2 && reads.first_refusal == Reads::Refusal::NoBacking,
        "first refusal kept");

  WriteJournal journal;
  journal.Note(0x1000, 0x1010);                 // generation 1
  const auto view_generation = journal.Generation();
  journal.Note(0x2000, 0x2004);                 // generation 2
  journal.Note(0x5, 0x5);                       // empty: ignored
  Check(journal.Generation() == 2, "empty write does not move the generation");
  const std::vector<Range> before_write{{0x1000, 0x1010}};
  const std::vector<Range> after_write{{0x2002, 0x2003}};
  Check(!journal.WrittenSince(view_generation, before_write), "a write before the view does not invalidate");
  Check(journal.WrittenSince(view_generation, after_write), "a write after the view invalidates");
  Check(!journal.WrittenSince(journal.Generation(), after_write), "the current generation is valid");
  Reads clean;
  clean.ranges = after_write;
  Check(!StillValid(clean, view_generation, journal) && StillValid(clean, journal.Generation(), journal),
        "StillValid follows the journal");
  clean.Refuse(Reads::Refusal::GpuModified);
  Check(!StillValid(clean, journal.Generation(), journal), "a refused walk is never valid");
  journal.Trim(1);
  Check(journal.Size() == 1 && journal.WrittenSince(view_generation, after_write), "trim keeps later writes");
  WriteJournal full;
  for (size_t i = 0; i <= WriteJournal::MaxEntries; ++i) full.Note(0x10 * i + 0x100000, 0x10 * i + 0x100004);
  Check(full.Size() == WriteJournal::MaxEntries, "journal is bounded");
  Check(full.WrittenSince(0, std::vector<Range>{{0, 1}}), "dropped writes invalidate older views");
  Check(!full.WrittenSince(1, std::vector<Range>{{0, 1}}), "views after the dropped writes still check ranges");
}

void TestWorkerWalkReads() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using namespace Libs::Graphics::WalkReader;
  const auto plan = TwoLevelSrtPlan();
  std::array<uint32_t, 3> leaf_table{0u, 0x1234u, 0x5678u};
  const auto root_table = PointerWords(leaf_table.data());
  const auto user_data = PointerWords(root_table.data());
  const SrtRuntime base{.user_data = user_data};
  const auto leaf_begin = reinterpret_cast<uint64_t>(leaf_table.data());
  const auto root_begin = reinterpret_cast<uint64_t>(root_table.data());
  const std::vector<uint32_t> expected{0x1234u, root_table[0], root_table[1], 0x5678u};
  const auto walk = [&](std::shared_ptr<const View> view, ResourceSnapshot &snapshot) {
    WorkerWalk worker(std::move(view), TestWalkMemory());
    ResourcePlan::Scratch scratch;
    ResourceSpecialization specialization;
    const auto reader = worker.ThreadReader();
    const bool ok = MaterializeResources(plan, scratch, worker.Runtime(base), snapshot, specialization);
    Check(ok || worker.GetReads().Refused(), "a failed worker walk reports a refusal");
    return worker.TakeReads();
  };
  const auto covers = [](const Reads &reads, uint64_t begin, uint64_t end) {
    for (const auto &range : reads.ranges)
      if (range.begin <= begin && end <= range.end) return true;
    return false;
  };

  ResourceSnapshot snapshot;
  const auto reads = walk(std::make_shared<View>(), snapshot);
  Check(!reads.Refused() && snapshot.flattened_srt == expected, "a clean worker walk matches the GPU-thread walk");
  Check(covers(reads, root_begin, root_begin + 8) && covers(reads, leaf_begin + 4, leaf_begin + 12),
        "a worker walk records the root and leaf reads");

  WriteJournal journal;
  const auto generation = journal.Generation();
  journal.Note(leaf_begin + 8, leaf_begin + 12);
  Check(!StillValid(reads, generation, journal), "a GPU write after the view to a read leaf invalidates the walk");
  WriteJournal other;
  other.Note(leaf_begin, leaf_begin + 4); // leaf[0]: not read by the walk
  Check(StillValid(reads, generation, other), "a write next to the read bytes keeps the walk");

  auto dirty = std::make_shared<View>();
  dirty->gpu_modified = {{leaf_begin + 8, leaf_begin + 12}};
  ResourceSnapshot refused_snapshot;
  const auto refused = walk(dirty, refused_snapshot);
  Check(refused.Refused() && refused.first_refusal == Reads::Refusal::GpuModified,
        "a worker refuses GPU-modified bytes instead of reading stale ones");
  Check(!StillValid(refused, journal.Generation(), journal), "a refused walk falls back");

  WorkerWalk unbacked(std::make_shared<View>(),
                      Memory{.fold = TestWalkMemory().fold,
                             .read_backing = [](uint64_t, void *, uint64_t) { return false; }});
  uint32_t word = 0;
  Check(!unbacked.Read(leaf_begin, &word, 4) && unbacked.GetReads().first_refusal == Reads::Refusal::NoBacking,
        "bytes without a backing are refused");
  WorkerWalk no_memory(nullptr, Memory{});
  Check(!no_memory.Read(leaf_begin, &word, 4) && no_memory.GetReads().first_refusal == Reads::Refusal::Invalid,
        "a worker without guest memory refuses");
}

// Workers walk through published views while a recorder thread notes GPU writes and republishes
// (run under ThreadSanitizer: the views, the journal and the walks must not race).
void TestWorkerWalksWithRecorder() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using namespace Libs::Graphics::WalkReader;
  const auto plan = TwoLevelSrtPlan();
  constexpr int kWorkers = 4;
  constexpr int kIterations = 2000;
  WriteJournal journal;
  ViewPublisher publisher;
  publisher.Publish(journal.Generation(), [](auto &&) {});
  std::atomic<bool> stop{false};
  std::atomic<int> mismatches{0};
  std::atomic<int> walks{0};
  std::atomic<uint64_t> trimmed{0}; // the journal's dropped watermark (views at or below it are unprovable)
  // Per worker: tables the workers own, plus one shared GPU-written decoy range the recorder touches.
  std::array<std::array<uint32_t, 3>, kWorkers> leaves{};
  std::array<std::array<uint32_t, 2>, kWorkers> roots{};
  std::array<uint32_t, 64> decoy{};
  for (int t = 0; t < kWorkers; ++t) roots[t] = PointerWords(leaves[t].data());
  const auto decoy_begin = reinterpret_cast<uint64_t>(decoy.data());
  std::thread recorder([&] {
    for (uint32_t i = 0; !stop.load(std::memory_order_relaxed); ++i) {
      const auto begin = decoy_begin + 4 * (i % 60);
      journal.Note(begin, begin + 16);
      publisher.Publish(journal.Generation(), [&](auto &&visit) { visit(begin, begin + 16); });
      if (i % 64 == 0) {
        const auto upto = journal.Generation() > 32 ? journal.Generation() - 32 : 0;
        trimmed.store(upto);
        journal.Trim(upto);
      }
    }
  });
  std::vector<std::thread> workers;
  for (int t = 0; t < kWorkers; ++t) {
    workers.emplace_back([&, t] {
      const auto user_data = PointerWords(roots[t].data());
      const SrtRuntime base{.user_data = user_data};
      ResourcePlan::Scratch scratch;
      ResourceSnapshot snapshot;
      ResourceSpecialization specialization;
      for (int i = 0; i < kIterations; ++i) {
        leaves[t][1] = static_cast<uint32_t>(t * 100000 + i);
        leaves[t][2] = ~leaves[t][1];
        WorkerWalk worker(publisher.Current(), TestWalkMemory());
        {
          const auto reader = worker.ThreadReader();
          (void)MaterializeResources(plan, scratch, worker.Runtime(base), snapshot, specialization);
        }
        const std::vector<uint32_t> expected{leaves[t][1], roots[t][0], roots[t][1], leaves[t][2]};
        const auto reads = worker.TakeReads();
        // The recorder writes only the decoy, so every walk stays valid and exact, except one whose
        // view the journal no longer covers (trimmed past it): that one must be reported invalid.
        const bool valid = StillValid(reads, worker.Generation(), journal);
        const bool covered = worker.Generation() >= trimmed.load();
        if (reads.Refused() || snapshot.flattened_srt != expected || (covered && !valid))
          mismatches.fetch_add(1);
        walks.fetch_add(1);
      }
    });
  }
  for (auto &worker : workers) worker.join();
  stop.store(true);
  recorder.join();
  Check(walks.load() == kWorkers * kIterations, "every worker walk ran");
  Check(mismatches.load() == 0, "a worker walk was refused, wrong or invalidated by an unrelated write");
}

void TestMappedSrtUsesDirectReaderByDefault() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  const uint32_t dword = 0x12345678;
  auto plan = ExtractResourcePlan(SrtProgram(reinterpret_cast<uint64_t>(&dword)));
  uint32_t specialization_reads = 0;
  const SrtRuntime runtime{.userdata = &specialization_reads,
                           .read_specialization_memory =
                               RejectSpecializationRead};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, runtime, snapshot, specialization),
        "mapped SRT stage materialization failed");
  Check(specialization_reads == 0,
        "ordinary SRT read used the specialization reader");
  Check(snapshot.flattened_srt.size() == 1 &&
            snapshot.flattened_srt[0] == dword,
        "cache rematerialization did not use the direct reader by default");
}

void TestNullPageSrtReadsZero() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = ExtractResourcePlan(SrtProgram(0x18u));
  uint32_t specialization_reads = 0;
  const SrtRuntime runtime{.userdata = &specialization_reads,
                           .read_specialization_memory =
                               RejectSpecializationRead};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            snapshot.flattened_srt == std::vector<uint32_t>{0u},
        "direct SRT read from a null table pointer did not read zero");
  // Captured reads go through the ordinary reader instead of the direct one.
  plan.source_reads = {{0x1000u, 4u}};
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            snapshot.flattened_srt == std::vector<uint32_t>{0u} &&
            snapshot.specialization_reads == plan.source_reads,
        "captured SRT read from a null table pointer did not read zero untracked");
}


// Runtime-selected SRT scalar dword loads must sum dynamic and immediate
// byte offsets before aligning. The shader-side BDA and host specialization
// paths must agree even when the two low-bit fields carry into the next dword.
void TestSrtScalarOffsetCarry() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t base = 0x210000000ull;
  for (const auto [dynamic, immediate] :
       {std::pair{1u, 3u}, std::pair{3u, 1u}, std::pair{0u, 4u},
        std::pair{2u, 6u}}) {
    Program program;
    program.stage = Libs::Graphics::ShaderType::Compute;
    program.srt_plan_complete = true;
    program.resource_tracking_complete = true;
    auto &block = AddValueBlock(program);
    MemoryInfo mem;
    mem.kind = ResourceKind::ScalarBuffer;
    mem.offset = immediate;
    mem.data_bits = 32;
    mem.data_dwords = 1;
    mem.planning_only = true;
    program.memory_info.push_back(mem);
    auto &handle = block.AppendNewInst(ValueOpcode::GetBufferResource,
        {Value(static_cast<uint32_t>(base)), Value(static_cast<uint32_t>(base >> 32u)),
         Value(64u), Value(0u)});
    auto &read = block.AppendNewInst(ValueOpcode::ReadConstBuffer,
        {Value(&handle), Value(dynamic)});
    read.SetFlags(MemoryFlags{.index = 0, .pc = 0x101u});
    program.srt_reads.push_back({Value(&read), 0u});
    auto plan = ExtractResourcePlan(program);

    struct Capture {
      uint64_t expected;
      uint32_t calls = 0;
    } capture{base + ((dynamic + immediate) & ~3u)};
    const SrtRuntime runtime{
        .read_memory = +[](void *userdata, uint64_t addr,
                           std::span<uint32_t> words) {
          auto &probe = *static_cast<Capture *>(userdata);
          ++probe.calls;
          if (addr != probe.expected || words.size() != 1u) return false;
          words[0] = 0xbadc0ffeu;
          return true;
        },
        .userdata = &capture};
    uint32_t value = 0;
    Check(SrtWalker(plan, runtime).Evaluate(plan.srt_reads[0].value, value) &&
              value == 0xbadc0ffeu && capture.calls == 1,
          "SRT scalar address lost carry from byte offset plus immediate");
  }
}

void TestNativeNestedSrtRefresh() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  std::array<uint32_t, 3> first{0u, 0x12345678u, 0xabcdef01u};
  std::array<uint32_t, 3> second{0u, 0x87654321u, 0x10fedcbau};
  const auto pointer_words = [](const void *pointer) {
    const auto address = reinterpret_cast<uint64_t>(pointer);
    return std::array<uint32_t, 2>{static_cast<uint32_t>(address) | 3u,
                                  static_cast<uint32_t>(address >> 32u) | 0xabcd0000u};
  };
  auto table = pointer_words(first.data());
  const auto user_data = pointer_words(table.data());
  auto program = SrtProgram(0u);
  program.user_data_base = 4;
  program.user_data_count = 2;
  auto &block = *program.blocks[0];
  const auto emit = [&](ValueOpcode opcode, std::initializer_list<Value> args) {
    return Value(&block.AppendNewInst(opcode, args));
  };
  const auto low = emit(ValueOpcode::GetUserData, {Value(ScalarReg(4))});
  const auto high = emit(ValueOpcode::GetUserData, {Value(ScalarReg(5))});
  const auto root = emit(ValueOpcode::GetAddressResource, {low, high});
  const auto read = [&](Value address, uint32_t offset) {
    const auto value = emit(ValueOpcode::LoadAddressU32,
                            {address, Value(offset), Value(0u), Value(true)});
    value.Instruction()->SetFlags(MemoryFlags{.index = 0});
    program.srt_reads.push_back(
        {value, static_cast<uint32_t>(program.srt_reads.size())});
    return value;
  };
  const auto pointer_low = read(root, 0u);
  const auto pointer_high = read(root, 4u);
  auto *leaf = program.srt_reads[0].value.Instruction();
  leaf->Arg(0).Instruction()->SetArg(0, pointer_low);
  leaf->Arg(0).Instruction()->SetArg(1, pointer_high);
  leaf->SetArg(1, Value(7u));
  read(leaf->Arg(0), 11u);
  auto plan = ExtractResourcePlan(program);
  Check(plan.srt_code != nullptr, "nested user-data tree did not compile an x86 walker");
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  const SrtRuntime runtime{.user_data = user_data};
  {
    SrtWalker walker(plan, runtime);
    Check(walker.RefreshFlatBuffer(snapshot.flattened_srt),
          "native SRT refresh failed");
    const auto loaded = first[1];
    first[1] ^= 0xffffffffu;
    uint32_t value = 0;
    Check(walker.Evaluate(plan.srt_reads[0].value, value) && value == loaded,
          "descriptor evaluation reloaded a value already copied by the native walker");
    first[1] = loaded;
  }
  for (const auto *data : {&first, &second}) {
    table = pointer_words(data->data());
    Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
              snapshot.flattened_srt ==
                  std::vector<uint32_t>{(*data)[1], table[0], table[1], (*data)[2]},
          "native SRT refresh lost pointer masking, alignment, or current values");
  }
#if !KYTY_HOST_X86
  {
    // The ARM walk program logs its reads: a memo re-reads the nested table, not just the root.
    ResourceMemo::SetEnabled(true);
    (void)ResourceMemo::TakeStats();
    ResourceMemo memo;
    table = pointer_words(first.data());
    for (const uint32_t value : {first[1], first[1], first[1] ^ 0x5au}) {
      first[1] = value;
      Check(memo.Materialize(plan, runtime, snapshot, specialization) &&
                snapshot.flattened_srt ==
                    std::vector<uint32_t>{first[1], table[0], table[1], first[2]},
            "memoized native SRT walk returned a stale nested value");
    }
    const auto stats = ResourceMemo::TakeStats();
    Check(stats.misses == 1 && stats.hits == 1 && stats.stale == 1,
          "memoized native SRT walk did not log its nested reads");
    first[1] ^= 0x5au;
    ResourceMemo::SetEnabled(false);
  }
#endif
  table = pointer_words(nullptr);
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            snapshot.flattened_srt == std::vector<uint32_t>{0u, table[0], table[1], 0u},
        "native SRT did not read zero through a null nested table");
  Check(!MaterializeResources(plan, {.user_data = std::span(user_data).first(1)},
                              snapshot, specialization),
        "native SRT walk accepted truncated user data");
  const std::array<uint32_t, 2> fake_user_data{0x1003u, 0xabcd0000u};
  uint32_t reads = 0;
  const SrtRuntime callback_runtime{
      .user_data = fake_user_data,
      .read_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        ++*static_cast<uint32_t *>(data);
        switch (address) {
          case 0x1000u: words[0] = 0x2003u; break;
          case 0x1004u: words[0] = 0xabcd0000u; break;
          case 0x2004u: words[0] = 0x1234u; break;
          case 0x2008u: words[0] = 0x5678u; break;
          default: return false;
        }
        return true;
      },
      .userdata = &reads};
  Check(MaterializeResources(plan, callback_runtime, snapshot, specialization) && reads == 4 &&
            snapshot.flattened_srt ==
                std::vector<uint32_t>{0x1234u, 0x2003u, 0xabcd0000u, 0x5678u},
        "native-eligible SRT bypassed its callback or repeated nested pointer reads");
  leaf->SetArg(0, root);
  leaf->SetArg(1, Value(0u));
  program.srt_reads.resize(1);
  for (const int32_t offset : {-1, 7}) {
    program.memory_info[0].offset = static_cast<uint32_t>(offset);
    auto bounded = ExtractResourcePlan(program);
    auto base = pointer_words(second.data() + 1);
    Check(bounded.srt_code != nullptr &&
              MaterializeResources(bounded, {.user_data = base}, snapshot, specialization) &&
              snapshot.flattened_srt[0] == second[offset < 0 ? 0 : 2],
          "native SRT applied a signed immediate offset incorrectly");
    base = offset < 0 ? std::array<uint32_t, 2>{0u, 0u}
                      : std::array<uint32_t, 2>{0xfffffffcu, 0xffffu};
    Check(!MaterializeResources(bounded, {.user_data = base}, snapshot, specialization),
          "native SRT accepted address underflow or 48-bit overflow");
    if (offset > 0) {
      Check(MaterializeResources(bounded, {.user_data = std::array<uint32_t, 2>{0u, 0u}},
                                 snapshot, specialization) &&
                snapshot.flattened_srt[0] == 0u,
            "native SRT did not read zero through a null table pointer");
    }
  }
  high.Instruction()->SetArg(0, Value(ScalarReg(6)));
  Check(ExtractResourcePlan(program).srt_code == nullptr,
        "native SRT accepted nonadjacent user-data pointer words");
  high.Instruction()->SetArg(0, Value(ScalarReg(5)));
  program.memory_info[0].offset = 0;
  program.srt_reads.push_back({pointer_low, 1});
  program.srt_reads.push_back({pointer_high, 2});
  leaf->SetArg(0, emit(ValueOpcode::GetAddressResource, {pointer_low, pointer_high}));
  pointer_high.Instruction()->SetArg(1, Value(8u));
  Check(ExtractResourcePlan(program).srt_code == nullptr,
        "native SRT accepted nonadjacent nested pointer words");
}

void TestIntegerRuntimeValueFollowsSrtReads() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = SrtProgram(0x10000);
  const auto root = plan.descriptor_sources.front().dwords[0];
  Check(ValidateRuntimeValue(plan, root, RuntimeValueType::Integer),
        "integer SRT read was rejected");

  Block values;
  auto &comparison = values.AppendNewInst(ValueOpcode::FPOrdLessThanEqual32,
                                          {Value::F32(1.f), Value::F32(0.f)});
  auto &selection = values.AppendNewInst(
      ValueOpcode::SelectU32, {Value(&comparison), Value(1u), Value(0u)});
  plan.srt_reads[0].value = Value(&selection);
  Check(ValidateRuntimeValue(plan, root),
        "ordinary SRT validation rejected a floating-point dependency");
  Check(!ValidateRuntimeValue(plan, root, RuntimeValueType::Integer),
        "integer SRT validation missed a hidden floating-point dependency");

  auto &first =
      values.AppendNewInst(ValueOpcode::ReadFirstLane, {root, Value(true)});
  Check(!ValidateRuntimeValue(plan, Value(&first), RuntimeValueType::Integer),
        "read-first-lane lost integer-only SRT validation");

  auto &active = values.AppendNewInst(ValueOpcode::ReadFirstLane,
                                      {Value(&selection), Value(&comparison)});
  Check(!ValidateRuntimeValue(plan, Value(&active), RuntimeValueType::Integer),
        "floating-point execution mask was accepted as integer-only");

  auto &lane = values.AppendNewInst(
      ValueOpcode::GetBuiltin,
      {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)),
       Value(0u)});
  auto &mask =
      values.AppendNewInst(ValueOpcode::INotEqual32, {Value(&lane), Value(0u)});
  selection.SetArg(0, Value(&mask));
  active.SetArg(1, Value(&mask));
  Check(ValidateRuntimeValue(plan, Value(&active), RuntimeValueType::Integer),
        "nonuniform integer execution mask was rejected");
  auto &float_value =
      values.AppendNewInst(ValueOpcode::BitCastU32F32, {Value::F32(1.f)});
  selection.SetArg(2, Value(&float_value));
  Check(!ValidateRuntimeValue(plan, Value(&active), RuntimeValueType::Integer),
        "floating-point inactive arm was accepted as integer-only");

  plan.srt_reads[0].value = Value(&first);
  Check(!ValidateRuntimeValue(plan, root, RuntimeValueType::Integer),
        "cyclic SRT read-first-lane dependency was accepted");
}

void TestSrtAliasesRetainReadPolicy() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto program = SrtProgram(0x1000u);
  auto &block = *program.blocks[0];
  const auto append_read = [&](uint32_t address) {
    auto &handle = block.AppendNewInst(ValueOpcode::GetAddressResource,
                                       {Value(address), Value(0u)});
    auto &read = block.AppendNewInst(ValueOpcode::LoadAddressU32,
        {Value(&handle), Value(0u), Value(0u), Value(true)});
    // Different reads deliberately share MemoryInfo but have different guest PCs.
    read.SetFlags(MemoryFlags{.index = 0, .pc = address});
    const auto slot = static_cast<uint32_t>(program.srt_reads.size());
    program.srt_reads.push_back({Value(&read), slot});
    auto &srt = block.AppendNewInst(ValueOpcode::GetSrtResource);
    return Value(&block.AppendNewInst(ValueOpcode::ReadConst,
                                      {Value(&srt), Value(slot)}));
  };
  const auto ordinary = append_read(0x2000u);
  const auto pointer = append_read(0x3000u);
  program.srt_reads[0].value.Instruction()->Arg(0).Instruction()->SetArg(0, pointer);
  auto &mask = block.AppendNewInst(ValueOpcode::INotEqual32, {ordinary, Value(0u)});
  auto &first = block.AppendNewInst(ValueOpcode::ReadFirstLane,
                                    {Value(9u), Value(&mask)});
  program.descriptor_sources.push_back({.dwords = {Value(&first), Value(0u)},
                                       .dword_count = 2});
  DescriptorSource indirect;
  indirect.indirect_descriptor.emplace(DescriptorSource::IndirectDescriptor{}).sources = {0, 1};
  program.descriptor_sources.push_back(indirect);
  auto plan = ExtractResourcePlan(program);
  for (const auto &inst : plan.value_storage) {
    Check(inst.GetOpcode() != ValueOpcode::ReadConst &&
              inst.GetOpcode() != ValueOpcode::GetSrtResource,
          "retained plan still contains flattened-read aliases");
  }
  Check(plan.descriptor_sources[0].dwords[0] == plan.srt_reads[0].value &&
            plan.srt_reads[0].value.Instruction()->Flags<SrtReadFlags>().clean == 1u &&
            plan.srt_reads[1].value.Instruction()->Flags<SrtReadFlags>().clean == 0u &&
            plan.srt_reads[2].value.Instruction()->Flags<SrtReadFlags>().clean == 1u,
        "alias normalization lost read identity or retained discarded EXEC provenance");
  Check(plan.srt_code == nullptr,
        "captured strict reads compiled an unused x86 walker");
  struct Reads { uint32_t strict = 0; uint32_t ordinary = 0; bool dirty = false; } reads;
  const SrtRuntime runtime{
      .read_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        ++static_cast<Reads *>(data)->ordinary;
        if (address == 0x2000u) words[0] = 0x2222u;
        else if (address == 0x3000u) words[0] = 0x8000u;
        else if (address == 0x8000u) words[0] = 0xeeeeu;
        else return false;
        return true;
      },
      .userdata = &reads,
      .read_specialization_memory = +[](void *data, uint64_t address,
                                        std::span<uint32_t> words) {
        auto &reads = *static_cast<Reads *>(data);
        ++reads.strict;
        if (reads.dirty) return false;
        if (address == 0x3000u) words[0] = 0x1000u;
        else if (address == 0x1000u) words[0] = 0x1111u;
        else return false;
        return true;
      }};
  std::vector<uint32_t> flat;
  DescriptorValue descriptor;
  {
    SrtWalker clean(plan, CleanRuntime(runtime));
    SrtWalker walker(plan, runtime, &clean);
    Check(walker.RefreshFlatBuffer(flat) &&
              flat == std::vector<uint32_t>{0x1111u, 0x2222u, 0x1000u} &&
              walker.EvaluateDescriptor(0, descriptor) && descriptor.dwords[0] == 0x1111u &&
              reads.strict == 2 && reads.ordinary == 1,
          "normalized aliases changed nested strict reads or repeated a shared read");
  }
  Check(!SrtWalker(plan, runtime).RefreshFlatBuffer(flat),
        "strict flat read accepted a missing clean evaluator");
  auto no_reader = runtime;
  no_reader.read_specialization_memory = nullptr;
  {
    SrtWalker clean(plan, CleanRuntime(no_reader));
    Check(!SrtWalker(plan, no_reader, &clean).RefreshFlatBuffer(flat),
          "strict flat read accepted a missing strict reader");
  }
  Check(SrtWalker(plan, runtime).EvaluateDescriptor(0, descriptor) &&
            descriptor.dwords[0] == 0xeeeeu && reads.strict == 2 && reads.ordinary == 3,
        "direct descriptor evaluation without a clean evaluator changed read domains");
  reads.dirty = true;
  {
    SrtWalker clean(plan, CleanRuntime(runtime));
    Check(!SrtWalker(plan, runtime, &clean).RefreshFlatBuffer(flat) &&
              reads.strict == 3 && reads.ordinary == 3,
          "dirty strict pointer fell back to an ordinary read");
  }
}

void TestUniformVectorDescriptorRead() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  auto &block = AddValueBlock(program);
  auto &handle = block.AppendNewInst(ValueOpcode::GetBufferResource,
      {Value(0x1000u), Value(4u << 16u), Value(1u), Value(0x16204u)});
  program.memory_info.push_back({.kind = ResourceKind::Buffer});
  auto &count = block.AppendNewInst(ValueOpcode::LoadBufferU32,
      {Value(&handle), Value(0u), Value(0u), Value(0u), Value(true)});
  count.SetFlags(MemoryFlags{.index = 0});
  // The captured indirect kernel shares one read across sibling scalar lane reads,
  // enclosed by a different EXEC mask. Its resource plan must share that read too.
  auto &lane = block.AppendNewInst(ValueOpcode::GetBuiltin,
      {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)});
  auto &active = block.AppendNewInst(ValueOpcode::ULessThan32, {Value(&lane), Value(32u)});
  auto &first = block.AppendNewInst(ValueOpcode::ReadFirstLane, {Value(&count), Value(true)});
  auto &next = block.AppendNewInst(ValueOpcode::IAdd32, {Value(&count), Value(1u)});
  auto &second = block.AppendNewInst(ValueOpcode::ReadFirstLane, {Value(&next), Value(true)});
  auto &sum = block.AppendNewInst(ValueOpcode::IAdd32, {Value(&first), Value(&second)});
  auto &small = block.AppendNewInst(ValueOpcode::ULessThanEqual32, {Value(&count), Value(72u)});
  auto &selected = block.AppendNewInst(ValueOpcode::SelectU32, {Value(&small), Value(&sum), Value(&count)});
  auto &masked = block.AppendNewInst(ValueOpcode::SelectU32, {Value(&active), Value(&selected), Value(0u)});
  auto &records = block.AppendNewInst(ValueOpcode::ReadFirstLane, {Value(&masked), Value(&active)});
  DescriptorSource source;
  source.dword_count = 4;
  source.dwords = {Value(0x2000u), Value(4u << 16u), Value(&records), Value(0x16204u)};
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0, .written = true});
  Check(ValidateRuntimeValue(program, Value(&count)), "uniform DWORD count was rejected");
  struct Reads { uint32_t value = 72; uint32_t strict = 0; uint32_t ordinary = 0; bool clean = true; } reads;
  const SrtRuntime runtime{
      .read_memory = [](void *data, uint64_t, std::span<uint32_t> words) {
        ++static_cast<Reads *>(data)->ordinary;
        words[0] = 999;
        return true;
      },
      .userdata = &reads,
      .read_specialization_memory = [](void *data, uint64_t address, std::span<uint32_t> words) {
        auto &reads = *static_cast<Reads *>(data);
        ++reads.strict;
        if (!reads.clean || address != 0x1000u || words.size() != 1) return false;
        words[0] = reads.value;
        return true;
      }};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const bool written : {false, true}) {
    program.info.buffers[0].written = written;
    auto plan = ExtractResourcePlan(program);
    Check(plan.control_flow.empty() && plan.requires_specialization_memory &&
              plan.capture_specialization_reads,
          "vector descriptor read depended on incidental control-flow capture");
    reads = {};
    Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
              snapshot.buffers[0].dwords[2] == 145 && reads.strict == 1 && reads.ordinary == 0 &&
              snapshot.specialization_reads ==
                  std::vector<std::pair<uint64_t, uint64_t>>{{0x1000u, 4u}},
          "vector descriptor input was not read and captured exactly once");
    reads.clean = false;
    reads.strict = 0;
    Check(!MaterializeResources(plan, runtime, snapshot, specialization) &&
              reads.strict == 1 && reads.ordinary == 0,
          "dirty vector descriptor input fell back to an ordinary memory read");
  }
  count.SetArg(4, Value(false));
  auto &inactive = block.AppendNewInst(ValueOpcode::ReadFirstLane, {Value(&count), Value(false)});
  program.descriptor_sources.push_back({.dwords = {Value(&inactive)}, .dword_count = 1});
  reads.strict = 0;
  uint32_t result = 99;
  {
    const auto plan = ExtractResourcePlan(program);
    Check(SrtWalker(plan, runtime).Evaluate(plan.descriptor_sources.back().dwords[0], result) &&
              result == 0 && reads.strict == 0 && reads.ordinary == 0,
          "literal false EXEC read vector memory");
  }
  count.SetArg(4, Value(true));
  handle.SetArg(3, Value(0x204u));
  program.descriptor_sources.back().dwords[0] = Value(&count);
  {
    const auto plan = ExtractResourcePlan(program);
    Check(SrtWalker(plan, runtime).Evaluate(plan.descriptor_sources.back().dwords[0], result) &&
              result == 0 && reads.strict == 0 && reads.ordinary == 0,
          "invalid vector buffer format read memory");
  }
  handle.SetArg(3, Value(0x16204u));
  count.SetArg(1, Value(&lane));
  Check(!ValidateRuntimeValue(program, Value(&count)),
        "varying vector address was treated as a uniform descriptor read");
}

void TestExactReciprocalDescriptorArithmetic() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  auto &block = AddValueBlock(program);
  for (const float divisor : {64.f, 128.f, 256.f, 512.f,
                              std::numeric_limits<float>::min(),
                              std::bit_cast<float>(253u << 23u)}) {
    auto &reciprocal = block.AppendNewInst(ValueOpcode::FPRecipIFlag32, {Value::F32(divisor)});
    uint32_t result = 0;
    Check(SrtWalker(program, {}).Evaluate(Value(&reciprocal), result) &&
              result == std::bit_cast<uint32_t>(1.f / divisor),
          "power-of-two reciprocal was not exact");
  }
  for (const float divisor : {0.f, 3.f, -64.f, std::numeric_limits<float>::infinity(),
                              std::numeric_limits<float>::denorm_min(),
                              std::bit_cast<float>(254u << 23u)}) {
    auto &reciprocal = block.AppendNewInst(ValueOpcode::FPRecipIFlag32, {Value::F32(divisor)});
    uint32_t result = 0;
    Check(!SrtWalker(program, {}).Evaluate(Value(&reciprocal), result),
          "unsupported reciprocal rounding or exceptional input was accepted");
  }
}

void TestUnbasedFlatCacheHitMaterializes() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = UnbasedFlatPlan();
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, {}, snapshot, specialization),
        "unbased FLAT stage materialization failed");
  Check(snapshot.buffers.empty() && snapshot.images.empty(),
        "unbased FLAT plan produced unexpected descriptors");
}

void TestWrittenDescriptorPredicateReads(bool memory_condition) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.user_data_count = 1;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  auto &block = AddValueBlock(program);
  program.memory_info.push_back({.kind = ResourceKind::ScalarAddress});
  auto &handle = block.AppendNewInst(ValueOpcode::GetAddressResource,
                                     {Value(0x1000u), Value(0u)});
  auto &offset = block.AppendNewInst(ValueOpcode::GetUserData,
                                     {Value(static_cast<ScalarReg>(0))});
  auto &read = block.AppendNewInst(ValueOpcode::LoadAddressU32,
      {Value(&handle), Value(&offset), Value(0u), Value(false)});
  read.SetFlags(MemoryFlags{.index = 0});
  DescriptorSource source;
  source.dwords = {Value(&read), Value(0u), Value(4u), Value(0u)};
  source.dword_count = 4;
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0, .written = true});
  // Only memory-derived host decisions need clean, disjoint descriptor reads.
  auto &condition = block.AppendNewInst(ValueOpcode::IEqual32,
      {memory_condition ? Value(&read) : Value(&offset),
       Value(memory_condition ? 0x8000u : 4u)});
  auto &store_block = AddValueBlock(program);
  AddValueBlock(program);
  program.blocks[0]->condition = Value(&condition);
  program.blocks[0]->terminator.kind =
      Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind::ConditionalBranch;
  program.blocks[0]->terminator.true_block = program.blocks[1];
  program.blocks[0]->terminator.false_block = program.blocks[2];
  program.blocks[1]->id = 1;
  program.blocks[1]->terminator.kind =
      Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind::Return;
  program.blocks[2]->id = 2;
  program.blocks[2]->terminator.kind =
      Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind::Return;
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 0});
  auto &output = store_block.AppendNewInst(ValueOpcode::GetBufferResource,
      {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3]});
  store_block.AppendNewInst(ValueOpcode::StoreBufferU32,
      {Value(&output), Value(0u), Value(0u), Value(0u), Value(1u), Value(true)})
      .SetFlags(MemoryFlags{.index = 1});
  auto plan = ExtractResourcePlan(program);
  Check(plan.capture_specialization_reads == memory_condition && !plan.control_flow.empty(),
        "conditional writable descriptor used the wrong memory dependency policy");
  struct Reads { uint32_t ordinary = 0; uint32_t strict = 0; bool clean = false; } reads;
  const std::array<uint32_t, 1> user_data{4u};
  const SrtRuntime runtime{
      .user_data = user_data,
      .read_memory = +[](void *data, uint64_t, std::span<uint32_t> words) {
        ++static_cast<Reads *>(data)->ordinary;
        words[0] = 0x8000u;
        return true;
      },
      .userdata = &reads,
      .read_specialization_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        auto &reads = *static_cast<Reads *>(data);
        ++reads.strict;
        if (!reads.clean || address != 0x1004u) return false;
        words[0] = 0x8000u;
        return true;
      }};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const bool clean : {false, true}) {
    reads = {.clean = clean};
    // A failed predicate explores both edges; its dirty read also rejects the writable descriptor.
    const bool expected = !memory_condition || clean;
    Check(MaterializeResources(plan, runtime, snapshot, specialization) == expected &&
              reads.ordinary == (memory_condition ? 0u : 1u) &&
              reads.strict == (memory_condition ? 1u : 0u),
          "writable descriptor changed reader policy or bypassed a dirty memory predicate");
    auto serial = runtime;
    serial.read_clean_memory = runtime.read_specialization_memory;
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
      const auto baseline = reads;
      reads = {.clean = clean};
      ResourceSnapshot replay;
      ResourceSpecialization replay_specialization;
      Check(MaterializeResources(plan, serial, replay, replay_specialization) == expected &&
                reads.ordinary == baseline.ordinary && reads.strict == baseline.strict,
            "serial replay changed a dirty failure or the reader sequence");
      if (expected) Check(replay.flattened_srt == snapshot.flattened_srt &&
                              replay.buffers == snapshot.buffers &&
                              replay.specialization_reads == snapshot.specialization_reads &&
                              replay_specialization == specialization,
                          "serial replay changed descriptor data or specialization");
    }
    if (!expected) continue;
    Check(snapshot.buffers[0].dwords[0] == 0x8000u &&
              snapshot.specialization_reads == (memory_condition
                  ? std::vector<std::pair<uint64_t, uint64_t>>{{0x1004u, 4u}}
                  : std::vector<std::pair<uint64_t, uint64_t>>{}),
          "writable descriptor lost its address or captured an immutable predicate");
  }
}

void TestFailedMaterializationRejectsStage() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = UserDataBufferPlan();
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(!MaterializeResources(plan, {}, snapshot, specialization),
        "missing runtime user data did not reject the cached stage");
}

void TestSharedControlPredicates() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind;
  constexpr uint32_t depth = 8;
  for (const auto operation : {ValueOpcode::LogicalAnd, ValueOpcode::LogicalOr}) {
    Program program;
    program.user_data_count = 1;
    program.srt_plan_complete = program.resource_tracking_complete = true;
    auto &block = AddValueBlock(program);
    const auto emit = [&](ValueOpcode opcode, std::initializer_list<Value> args) {
      return Value(&block.AppendNewInst(opcode, args));
    };
    const auto user = emit(ValueOpcode::GetUserData, {Value(ScalarReg(0))});
    const auto uniform = emit(ValueOpcode::INotEqual32, {user, Value(0u)});
    const auto lane = emit(ValueOpcode::GetBuiltin,
        {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)});
    auto varying = emit(ValueOpcode::INotEqual32, {lane, Value(0u)});
    // Both failed and partially uniform subgraphs share their operands exponentially.
    for (uint32_t i = 0; i < depth; ++i)
      varying = emit(ValueOpcode::LogicalOr, {varying, varying});
    auto condition = emit(operation, {varying, uniform});
    for (uint32_t i = 0; i < depth; ++i)
      condition = emit(ValueOpcode::LogicalOr, {condition, condition});
    condition = emit(ValueOpcode::LogicalNot, {condition});
    condition = emit(ValueOpcode::ConditionRef, {condition});
    for (uint32_t i = 0; i < 3; ++i) AddValueBlock(program);
    for (uint32_t i = 0; i < 2; ++i) {
      program.blocks[i]->condition = condition;
      program.blocks[i]->terminator.kind = TerminatorKind::ConditionalBranch;
      program.blocks[i]->terminator.true_block = program.blocks[i == 0 ? 1 : 3];
      program.blocks[i]->terminator.false_block = program.blocks[2];
    }
    auto plan = ExtractResourcePlan(program);
    Check(plan.value_storage.size() <= 2u * depth + 12u &&
              plan.control_flow.size() == 4 &&
              plan.control_flow[0].condition == plan.control_flow[1].condition &&
              !plan.capture_specialization_reads,
          "shared predicates expanded into trees or retained varying dependencies");
    for (const uint32_t flag : {0u, 1u}) {
      const std::array<uint32_t, 1> user_data{flag};
      SrtWalker walker(plan, {.user_data = user_data});
      uint32_t result = 99;
      const bool conjunction = operation == ValueOpcode::LogicalAnd;
      const bool known = conjunction ? flag == 0 : flag != 0;
      Check(walker.Evaluate(plan.control_flow[0].condition, result) == known &&
                (!known || result == uint32_t{conjunction}),
            "shared predicate changed its uniform factor or cached runtime values");
      std::vector<uint32_t> flat;
      Check(walker.RefreshFlatBuffer(flat) &&
                plan.scratch.visited_blocks == (known
                    ? (conjunction ? std::vector<uint8_t>{1, 1, 0, 1}
                                   : std::vector<uint8_t>{1, 0, 1, 0})
                    : std::vector<uint8_t>{1, 1, 1, 1}),
            "shared predicate skipped an unknown branch or followed a rejected branch");
    }
  }
}

void TestNestedExecPredicatesReuseReads() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind;
  constexpr uint32_t depth = 12;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  for (uint32_t i = 0; i < 3; ++i) AddValueBlock(program);
  auto &entry = *program.blocks[0];
  auto &use = *program.blocks[1];
  auto &exit = *program.blocks[2];
  const auto emit = [&](ValueOpcode opcode, std::initializer_list<Value> args) {
    return Value(&entry.AppendNewInst(opcode, args));
  };
  const auto lane = emit(ValueOpcode::GetBuiltin,
      {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)});
  program.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
  const auto address = emit(ValueOpcode::GetAddressResource, {Value(0x1000u), Value(0u)});
  const auto count = emit(ValueOpcode::LoadAddressU32,
      {address, Value(0u), Value(0u), Value(true)});
  count.Instruction()->SetFlags(MemoryFlags{.index = 0});
  auto condition = emit(ValueOpcode::LogicalNot,
      {emit(ValueOpcode::ULessThanEqual32, {count, lane})});
  // A compact shared DAG must not become a tree of fresh EXEC evaluations.
  for (uint32_t i = 0; i < depth; ++i) {
    const auto mask = emit(ValueOpcode::INotEqual32, {lane, Value(i)});
    condition = emit(ValueOpcode::LogicalAnd,
        {mask, emit(ValueOpcode::LogicalOr, {condition, condition})});
  }
  entry.condition = condition;
  entry.terminator.kind = TerminatorKind::ConditionalBranch;
  entry.terminator.true_block = &use;
  entry.terminator.false_block = &exit;
  entry.AddBranch(&use);
  entry.AddBranch(&exit);
  use.terminator.kind = TerminatorKind::Branch;
  use.terminator.true_block = &exit;
  use.AddBranch(&exit);
  DescriptorSource source;
  source.dwords = {Value(0x8000u), Value(1u << 16u), Value(16u), Value(3u << 28u)};
  source.dword_count = 4;
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0, .read = true});
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 0});
  const auto buffer = Value(&use.AppendNewInst(ValueOpcode::GetBufferResource,
      {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3]}));
  use.AppendNewInst(ValueOpcode::LoadBufferU32,
      {buffer, Value(0u), Value(0u), Value(0u), Value(true)})
      .SetFlags(MemoryFlags{.index = 1});
  auto plan = ExtractResourcePlan(program);
  struct Reads { uint32_t value = 0; bool clean = true; uint32_t strict = 0, ordinary = 0; } reads;
  const SrtRuntime runtime{
      .read_memory = +[](void *data, uint64_t, std::span<uint32_t>) {
        ++static_cast<Reads *>(data)->ordinary;
        return false;
      },
      .userdata = &reads,
      .read_specialization_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        auto &reads = *static_cast<Reads *>(data);
        ++reads.strict;
        Check(reads.strict <= depth + 1,
              "shared EXEC predicates repeated scalar reads beyond their distinct masks");
        if (!reads.clean || address != 0x1000u || words.size() != 1) return false;
        words[0] = reads.value;
        return true;
      }};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const auto state : {Reads{64u, true}, Reads{0u, true}, Reads{0u, false}, Reads{64u, true}}) {
    reads = state;
    Check(MaterializeResources(plan, runtime, snapshot, specialization),
          "nested EXEC predicates rejected a valid resource snapshot");
    const bool inactive = reads.clean && reads.value == 0;
    Check(snapshot.buffers[0].dwords[0] == (inactive ? 0u : 0x8000u),
          "nested EXEC predicates lost an unknown branch or retained stale runtime facts");
    Check(reads.strict > 0 && reads.ordinary == 0 &&
              snapshot.specialization_reads.size() <= depth + 1,
          "shared EXEC predicates repeated scalar reads beyond their distinct masks");
  }
}

void TestFiniteImageRefreshReusesScalarReads() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  auto &block = AddValueBlock(program);
  program.memory_info.push_back({.kind = ResourceKind::ScalarAddress});
  auto &handle = block.AppendNewInst(ValueOpcode::GetAddressResource,
                                     {Value(0x1000u), Value(0u)});
  auto &srt = block.AppendNewInst(ValueOpcode::GetSrtResource);
  for (uint32_t index = 0; index < 3; ++index) {
    auto &read = block.AppendNewInst(ValueOpcode::LoadAddressU32,
        {Value(&handle), Value(index * 4u), Value(0u), Value(true)});
    read.SetFlags(MemoryFlags{.index = 0});
    program.srt_reads.push_back({Value(&read), index});
    auto &flat = block.AppendNewInst(ValueOpcode::ReadConst,
                                     {Value(&srt), Value(index)});
    DescriptorSource source;
    source.dword_count = 8;
    source.dwords.fill(Value(0u));
    source.dwords[0] = Value(&flat);
    source.dwords[1] = Value(static_cast<uint32_t>(
        Libs::Graphics::Prospero::BufferFormat::k32_32_32_32Float) << 20u);
    source.dwords[3] = Value(Libs::Graphics::DstSel(4, 5, 6, 7) |
        (static_cast<uint32_t>(Libs::Graphics::Prospero::ImageType::kColor2D) << 28u));
    program.descriptor_sources.push_back(source);
  }
  DescriptorSource root;
  root.dword_count = 8;
  root.dwords.fill(Value(0u));
  root.indirect_descriptor.emplace(DescriptorSource::IndirectDescriptor{}).sources = {0, 1, 2, 1};
  program.descriptor_sources.push_back(root);
  program.info.images.push_back({
      .source = 3,
      .resource_class = ImageResourceClass::Sampled,
      .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
      .dimension = Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  auto plan = ExtractResourcePlan(program);
  struct Reads {
    std::array<uint32_t, 3> words{0x100u, 0x200u, 0x200u};
    std::array<uint32_t, 3> counts{};
    uint32_t ordinary = 0;
  } reads;
  const SrtRuntime runtime{
      .read_memory = +[](void *data, uint64_t, std::span<uint32_t>) {
        ++static_cast<Reads *>(data)->ordinary;
        return false;
      },
      .userdata = &reads,
      .read_specialization_memory = +[](void *data, uint64_t address,
                                        std::span<uint32_t> words) {
        if (words.size() != 1 || address < 0x1000u || address >= 0x100cu ||
            (address & 3u) != 0) return false;
        auto &reads = *static_cast<Reads *>(data);
        const auto index = (address - 0x1000u) / 4u;
        ++reads.counts[index];
        words[0] = reads.words[index];
        return true;
      }};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  const auto capacities = [&] {
    return std::array{snapshot.images.capacity(), snapshot.flattened_srt.capacity(),
                      snapshot.specialization_reads.capacity(), specialization.images.capacity()};
  };
  const auto check_mapping = [&](std::array<uint32_t, 4> ordinals) {
    const auto offset = specialization.images[0].indirect_mapping_offset;
    Check(snapshot.images.size() == 2 && snapshot.flattened_srt[offset] == 4,
          "finite image candidates were not deduplicated");
    for (uint32_t key = 0; key < ordinals.size(); ++key) {
      Check(snapshot.flattened_srt[offset + 1u + key * 2u] == key &&
                snapshot.flattened_srt[offset + 2u + key * 2u] == ordinals[key],
            "finite image selector mapping is stale or incorrect");
    }
  };
  Check(MaterializeResources(plan, runtime, snapshot, specialization),
        "finite image materialization failed");
  Check(reads.ordinary == 0 && reads.counts == std::array<uint32_t, 3>{1, 1, 1} &&
            snapshot.specialization_reads.size() == 3,
        "finite image candidates repeated scalar reads or bypassed clean provenance");
  check_mapping({0, 1, 1, 1});
  const auto warm_capacities = capacities();
  reads.words = {0x300u, 0x300u, 0x400u};
  Check(MaterializeResources(plan, runtime, snapshot, specialization),
        "finite image refresh failed after descriptor changes");
  Check(reads.ordinary == 0 && reads.counts == std::array<uint32_t, 3>{2, 2, 2} &&
            snapshot.specialization_reads.size() == 3 &&
            snapshot.images[0].dwords[0] == 0x300u && snapshot.images[1].dwords[0] == 0x400u,
        "finite image refresh retained old scalar values or repeated reads");
  check_mapping({0, 0, 1, 0});
  Check(capacities() == warm_capacities,
        "finite image refresh grew reusable resource storage after warmup");
}

void TestEmptyTraversalSkipsUnmappedDescriptor(bool independent_mask, bool counted_loop = false) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  for (uint32_t i = 0; i < 6; ++i) AddValueBlock(program);
  auto &entry = *program.blocks[0];
  auto &loop = *program.blocks[1];
  auto &body = *program.blocks[2];
  auto &merge = *program.blocks[3];
  auto &use = *program.blocks[4];
  auto &exit = *program.blocks[5];
  const auto emit = [](Block &block, ValueOpcode opcode, std::initializer_list<Value> args) {
    return Value(&block.AppendNewInst(opcode, args));
  };
  const auto branch = [](Block &block, Block &target, Value condition = {}, Block *other = nullptr) {
    block.terminator.kind = other ? TerminatorKind::ConditionalBranch : TerminatorKind::Branch;
    block.terminator.true_block = &target;
    block.terminator.false_block = other;
    block.condition = condition;
    block.AddBranch(&target);
    if (other) block.AddBranch(other);
  };
  Value lane, active, initial;
  if (!counted_loop) {
    lane = emit(entry, ValueOpcode::GetBuiltin,
        {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)});
    active = emit(entry, ValueOpcode::INotEqual32, {lane, Value(0u)});
    const auto initial_mask = independent_mask
        ? emit(entry, ValueOpcode::IEqual32, {lane, Value(0u)}) : active;
    initial = emit(entry, ValueOpcode::SelectU32,
        {initial_mask, Value(UINT32_MAX), Value(0u)});
  }
  program.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
  const auto address = emit(entry, ValueOpcode::GetAddressResource, {Value(0x1000u), Value(0u)});
  const auto count = emit(entry, ValueOpcode::LoadAddressU32,
      {address, Value(0u), Value(0u), Value(true)});
  count.Instruction()->SetFlags(MemoryFlags{.index = 0});
  if (counted_loop) {
    branch(entry, loop);
  } else {
    const auto rejected = emit(entry, ValueOpcode::ULessThanEqual32, {count, lane});
    const auto accepted = emit(entry, ValueOpcode::LogicalNot, {rejected});
    branch(entry, loop, emit(entry, ValueOpcode::LogicalAnd, {active, accepted}), &merge);
  }

  // A nonempty traversal contains a varying loop-carried value. Its cycle must
  // remain unknown; only the proven empty traversal can select the bypass arm.
  auto &carried = loop.AppendNewInst(ValueOpcode::Phi);
  carried.SetFlags(Type::U32);
  const auto next = emit(body, ValueOpcode::IAdd32, {Value(&carried), Value(1u)});
  carried.AddPhiOperand(&entry, counted_loop ? Value(0u) : lane);
  carried.AddPhiOperand(&body, next);
  const auto condition = counted_loop
      ? emit(loop, ValueOpcode::ULessThan32, {Value(&carried), count})
      : emit(loop, ValueOpcode::INotEqual32, {Value(&carried), Value(UINT32_MAX)});
  branch(loop, counted_loop ? use : body, condition, &merge);
  loop.terminator.loop_header = true;
  loop.terminator.continue_block = &body;
  loop.terminator.merge_block = &merge;
  branch(body, loop);
  if (counted_loop) {
    branch(merge, exit);
    branch(use, body);
  } else {
    auto &selected = merge.AppendNewInst(ValueOpcode::Phi);
    selected.SetFlags(Type::U32);
    selected.AddPhiOperand(&entry, initial);
    selected.AddPhiOperand(&loop, Value(&carried));
    const auto valid = emit(merge, ValueOpcode::INotEqual32, {Value(&selected), Value(UINT32_MAX)});
    branch(merge, use, emit(merge, ValueOpcode::LogicalAnd, {active, valid}), &exit);
    branch(use, exit);
  }
  DescriptorSource source;
  const auto descriptor_address = emit(use, ValueOpcode::GetAddressResource,
      {Value(0x2000u), Value(0u)});
  for (uint32_t i = 0; i < 4; ++i) {
    const auto index = static_cast<uint32_t>(program.memory_info.size());
    program.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    source.dwords[i] = emit(use, ValueOpcode::LoadAddressU32,
        {descriptor_address, Value(i * 4u), Value(0u), Value(true)});
    source.dwords[i].Instruction()->SetFlags(MemoryFlags{.index = index});
  }
  source.dword_count = 4;
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0, .read = true});
  const auto buffer_index = static_cast<uint32_t>(program.memory_info.size());
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 0});
  const auto buffer = emit(use, ValueOpcode::GetBufferResource,
      {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3]});
  emit(use, ValueOpcode::LoadBufferU32, {buffer, Value(0u), Value(0u), Value(0u), Value(true)})
      .Instruction()->SetFlags(MemoryFlags{.index = buffer_index});
  auto plan = ExtractResourcePlan(program);
  struct Reads { uint32_t count = 0; bool clean = true; uint32_t descriptors = 0; } reads;
  const SrtRuntime runtime{
      .read_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        constexpr std::array<uint32_t, 4> descriptor{0x8000u, 1u << 16u, 16u,
                                                   (3u << 28u) | 0x4dfacu};
        if (address < 0x2000u || address >= 0x2010u || address % 4u || words.size() != 1)
          return false;
        ++static_cast<Reads *>(data)->descriptors;
        words[0] = descriptor[(address - 0x2000u) / 4u];
        return true;
      },
      .userdata = &reads,
      .read_specialization_memory = +[](void *data, uint64_t address, std::span<uint32_t> words) {
        const auto &reads = *static_cast<Reads *>(data);
        if (!reads.clean || address != 0x1000u || words.size() != 1) return false;
        words[0] = reads.count;
        return true;
      }};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const auto state : {Reads{0u, true}, Reads{4u, true}, Reads{0u, false}, Reads{0u, true}}) {
    reads = state;
    if (!counted_loop) {
      uint32_t condition = 99;
      Check(!SrtWalker(plan, runtime).Evaluate(plan.control_flow[3].condition, condition),
            "direct merge evaluation used missing or previous runtime reachability");
    }
    Check(MaterializeResources(plan, runtime, snapshot, specialization),
          "partial traversal proof rejected a valid resource snapshot");
    const bool inactive = !independent_mask && reads.clean && reads.count == 0u;
    Check(snapshot.buffers[0].dwords[0] == (inactive ? 0u : 0x8000u),
          "empty traversal kept its descriptor or an uncertain traversal lost it");
    Check(specialization.buffers[0].zero_stride_oob == inactive,
          "inactive traversal did not expose dead vector reads to specialization");
    Check(reads.descriptors == (inactive ? 0u : 4u),
          "inactive traversal read its descriptor or an uncertain traversal skipped it");
    if (inactive) {
      Check(!snapshot.specialization_reads.empty(), "empty traversal lost its clean scalar read");
      for (const auto &read : snapshot.specialization_reads)
        Check(read == std::pair<uint64_t, uint64_t>{0x1000u, 4u},
              "empty traversal proof captured an unrelated memory range");
    }
  }
}

void TestBranchOnWrittenBufferNotCaptured(bool unsigned_bound, bool written) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  for (uint32_t i = 0; i < 3; ++i) AddValueBlock(program);
  auto &entry = *program.blocks[0];
  auto &use = *program.blocks[1];
  const auto emit = [](Block &block, ValueOpcode opcode, std::initializer_list<Value> args) {
    return Value(&block.AppendNewInst(opcode, args));
  };
  DescriptorSource source;
  const auto descriptor_address = emit(entry, ValueOpcode::GetAddressResource,
      {Value(0x2000u), Value(0u)});
  for (uint32_t i = 0; i < 4; ++i) {
    const auto index = static_cast<uint32_t>(program.memory_info.size());
    program.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
    source.dwords[i] = emit(entry, ValueOpcode::LoadAddressU32,
        {descriptor_address, Value(i * 4u), Value(0u), Value(true)});
    source.dwords[i].Instruction()->SetFlags(MemoryFlags{.index = index});
  }
  source.dword_count = 4;
  program.descriptor_sources.push_back(source);
  program.info.buffers.push_back({.source = 0, .read = true, .written = written});
  const auto buffer_index = static_cast<uint32_t>(program.memory_info.size());
  program.memory_info.push_back({.kind = ResourceKind::Buffer, .resource = 0});
  const auto buffer = emit(entry, ValueOpcode::GetBufferResource,
      {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3]});
  const auto count = emit(entry, ValueOpcode::LoadBufferU32,
      {buffer, Value(0u), Value(0u), Value(0u), Value(true)});
  count.Instruction()->SetFlags(MemoryFlags{.index = buffer_index});
  const auto lane = emit(entry, ValueOpcode::GetBuiltin,
      {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)});
  entry.condition = unsigned_bound ? emit(entry, ValueOpcode::ULessThan32, {lane, count})
                                   : emit(entry, ValueOpcode::INotEqual32, {count, Value(0u)});
  entry.terminator.kind = TerminatorKind::ConditionalBranch;
  entry.terminator.true_block = &use;
  entry.terminator.false_block = program.blocks[2];
  entry.AddBranch(&use);
  entry.AddBranch(program.blocks[2]);
  use.terminator.kind = TerminatorKind::Return;
  program.blocks[2]->terminator.kind = TerminatorKind::Return;
  if (written)
    emit(use, ValueOpcode::StoreBufferU32, {buffer, Value(1u), Value(0u), Value(0u), Value(1u), Value(true)})
        .Instruction()->SetFlags(MemoryFlags{.index = buffer_index});
  auto plan = ExtractResourcePlan(program);
  uint32_t count_value = 0;
  const auto read = +[](void *data, uint64_t address, std::span<uint32_t> words) {
    constexpr std::array<uint32_t, 4> descriptor{0x8000u, 1u << 16u, 16u, (3u << 28u) | 0x4dfacu};
    if (address % 4u || words.size() != 1) return false;
    if (address >= 0x2000u && address < 0x2010u) {
      words[0] = descriptor[(address - 0x2000u) / 4u];
      return true;
    }
    if (address != 0x8000u) return false;
    words[0] = *static_cast<uint32_t *>(data);
    return true;
  };
  // The runtime read callback below supplies the synthetic guest buffer.
  // Ordinary descriptor reads and strict control-predicate reads use distinct runtime APIs.
  const SrtRuntime runtime{.read_memory = read, .userdata = &count_value, .read_specialization_memory = read};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  for (const uint32_t value : {0u, 3u}) {
    count_value = value;
    Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
              snapshot.buffers[0].dwords[0] == 0x8000u,
          "materialization lost the count buffer's descriptor");
    const auto captured = std::ranges::any_of(snapshot.specialization_reads, [](const auto &read) {
      return read.first < 0x8000u + 16u * 4u && read.first + read.second > 0x8000u;
    });
    // A read-only buffer may remain unspecialized in this fork's conservative
    // SRT planner; that choice is correct but slower. A writable buffer, however,
    // must NEVER be captured as an immutable specialization read.
    if (written) {
      Check(!captured, "branch on a buffer the shader writes became a specialization read");
    }
  }
}


void TestCyclicControlPredicatesRemainUnknown() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::ShaderRecompiler::CFG::TerminatorKind;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  for (uint32_t i = 0; i < 4; ++i) AddValueBlock(program);
  auto &entry = *program.blocks[0];
  auto &left = *program.blocks[1];
  auto &right = *program.blocks[2];
  auto &exit = *program.blocks[3];
  const auto lane = Value(&entry.AppendNewInst(ValueOpcode::GetBuiltin,
      {Value(static_cast<uint32_t>(StageInputKind::LocalInvocationId)), Value(0u)}));
  const auto u = Value(&entry.AppendNewInst(ValueOpcode::INotEqual32, {lane, Value(0u)}));
  const auto v = Value(&entry.AppendNewInst(ValueOpcode::INotEqual32, {lane, Value(1u)}));
  auto &p = left.AppendNewInst(ValueOpcode::Phi);
  auto &q = right.AppendNewInst(ValueOpcode::Phi);
  p.SetFlags(Type::U1);
  q.SetFlags(Type::U1);
  const auto a = Value(&left.AppendNewInst(ValueOpcode::LogicalAnd, {u, Value(&p)}));
  const auto b = Value(&right.AppendNewInst(ValueOpcode::LogicalAnd, {v, Value(&q)}));
  p.AddPhiOperand(&entry, Value(true));
  p.AddPhiOperand(&right, b);
  q.AddPhiOperand(&entry, Value(true));
  q.AddPhiOperand(&left, a);
  const auto branch = [](Block &block, Value condition, Block &yes, Block &no) {
    block.condition = condition;
    block.terminator.kind = TerminatorKind::ConditionalBranch;
    block.terminator.true_block = &yes;
    block.terminator.false_block = &no;
    block.AddBranch(&yes);
    block.AddBranch(&no);
  };
  // Two loop entries have no single header whose Phi can be discarded up front.
  branch(entry, u, left, right);
  branch(left, a, right, exit);
  branch(right, b, left, exit);
  auto plan = ExtractResourcePlan(program);
  SrtWalker walker(plan, {});
  uint32_t value = 99;
  Check(!walker.Evaluate(plan.control_flow[1].condition, value) &&
            !walker.Evaluate(plan.control_flow[2].condition, value),
        "cyclic varying control acquired an unsupported uniform value");
  std::vector<uint32_t> flat;
  Check(walker.RefreshFlatBuffer(flat) && plan.scratch.visited_blocks == std::vector<uint8_t>({1, 1, 1, 1}),
        "cyclic control lost a possible branch during reachability");
}

void TestEmptyScalarBufferSpecialization() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  struct Fixture {
    Program program;
    std::vector<std::pair<Inst *, Type>> uses;
    Inst *nonnull = nullptr;
  };
  const auto make_fixture = [] {
    Fixture fixture;
    auto &program = fixture.program;
    program.stage = Libs::Graphics::ShaderType::Compute;
    program.srt_plan_complete = program.resource_tracking_complete = true;
    program.user_data_count = 4u;
    auto &block = AddValueBlock(program);
    DescriptorSource source;
    source.dword_count = 4u;
    for (uint32_t word = 0; word < 4u; ++word)
      source.dwords[word] = Value(&block.AppendNewInst(ValueOpcode::GetUserData,
          {Value(static_cast<ScalarReg>(word))}));
    program.descriptor_sources.push_back(source);
    program.info.buffers.push_back({.source = 0u, .read = true, .scalar = true});
    const auto table = Value(&block.AppendNewInst(ValueOpcode::GetBufferResource,
        {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3]}));
    std::array<Value, 4> words;
    for (uint32_t word = 0; word < 4u; ++word) {
      program.memory_info.push_back({.kind = ResourceKind::ScalarBuffer, .resource = 0u,
                                     .offset = word * 4u});
      auto &read = block.AppendNewInst(ValueOpcode::ReadConstBuffer, {table, Value(0u)});
      read.SetFlags(MemoryFlags{.index = word});
      words[word] = Value(&read);
    }
    const auto handle = Value(&block.AppendNewInst(ValueOpcode::GetBufferResource,
        {words[0], words[1], words[2], words[3]}));
    for (const auto opcode : {ValueOpcode::ReadConstBuffer, ValueOpcode::LoadBufferU8,
                              ValueOpcode::LoadBufferU16, ValueOpcode::LoadBufferU32,
                              ValueOpcode::LoadBufferU32x2, ValueOpcode::LoadBufferU32x3,
                              ValueOpcode::LoadBufferU32x4}) {
      const auto index = static_cast<uint32_t>(program.memory_info.size());
      program.memory_info.push_back({.kind = ResourceKind::IndirectBuffer, .resource = UINT32_MAX,
          .data_dwords = BufferComponentCount(opcode),
          .data_bits = opcode == ValueOpcode::LoadBufferU8 ? 8u : opcode == ValueOpcode::LoadBufferU16 ? 16u : 32u,
          .formatted = opcode == ValueOpcode::LoadBufferU32});
      auto &read = opcode == ValueOpcode::ReadConstBuffer
          ? block.AppendNewInst(opcode, {handle, Value(0u)})
          : block.AppendNewInst(opcode, {handle, Value(0u), Value(0u), Value(0u), Value(true)});
      read.SetFlags(MemoryFlags{.index = index});
      fixture.uses.emplace_back(&block.AppendNewInst(ValueOpcode::Identity, {Value(&read)}), read.GetType());
    }
    const auto nonnull = Value(&block.AppendNewInst(ValueOpcode::GetBufferResource,
        {words[0], words[1], words[2], Value(1u)}));
    auto &read = block.AppendNewInst(ValueOpcode::ReadConstBuffer, {nonnull, Value(0u)});
    read.SetFlags(MemoryFlags{.index = 4u});
    fixture.nonnull = &block.AppendNewInst(ValueOpcode::Identity, {Value(&read)});
    return fixture;
  };
  auto fixture = make_fixture();
  auto plan = ExtractResourcePlan(fixture.program);
  std::array<uint32_t, 4> descriptor{0x1000u, 8u << 16u, 0u, 3u << 28u};
  uint32_t reads = 0u;
  const SrtRuntime runtime{.user_data = descriptor, .read_memory = RejectSpecializationRead,
                           .userdata = &reads, .read_specialization_memory = RejectSpecializationRead};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization, empty, populated;
  for (const uint32_t records : {0u, 1u, 0x20000000u, 0u}) {
    descriptor[2] = records;
    Check(MaterializeResources(plan, runtime, snapshot, specialization) && reads == 0u &&
              specialization.buffers[0].scalar_empty == (records == 0u),
          "scalar emptiness read table contents or truncated its 64-bit byte size");
    if (records == 0u) {
      if (empty.buffers.empty()) empty = specialization;
      else Check(specialization == empty, "returning to an empty scalar table changed its specialization");
    }
    else if (records == 1u) populated = specialization;
    else Check(specialization == populated, "nonempty scalar size created a shader permutation");
    auto current = make_fixture();
    ApplyResourceSpecialization(current.program, specialization);
    for (const auto &[use, type] : current.uses) {
      const auto value = use->Arg(0).Resolve();
      Check(value.GetType() == type, "empty scalar-table folding changed the load result type");
      if (records != 0u) {
        Check(value.TryInstruction() != nullptr && BufferAccessOf(value.Instruction()->GetOpcode()) == BufferAccess::Read,
              "nonempty scalar table lost a runtime buffer load");
      } else if (value.IsImmediate()) {
        Check(value == Value(uint8_t{0}) || value == Value(uint16_t{0}) || value == Value(0u),
              "empty scalar table did not produce a typed zero");
      } else {
        for (size_t component = 0; component < value.Instruction()->NumArgs(); ++component)
          Check(value.Instruction()->Arg(component) == Value(0u),
                "empty scalar table retained a nonzero vector component");
      }
    }
    Check(current.nonnull->Arg(0).Resolve().TryInstruction() != nullptr,
          "a partly nonzero indirect descriptor was treated as unbound");
  }
  Check(empty != populated, "empty-to-populated scalar transition reused the folded specialization");
  plan.info.buffers[0].scalar = false;
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            !specialization.buffers[0].scalar_empty,
        "vector-only resource acquired scalar-empty specialization");
  empty.buffers[0].indirect_root = 0u;
  empty.buffers.push_back(empty.buffers[0]);
  empty.buffers[1].scalar_empty = false;
  ApplyResourceSpecialization(fixture.program, empty);
  for (const auto &[use, type] : fixture.uses)
    Check(use->Arg(0).GetType() == type && use->Arg(0).Resolve().TryInstruction() != nullptr &&
              BufferAccessOf(use->Arg(0).ResolveInstruction()->GetOpcode()) == BufferAccess::Read,
          "empty root folded a scalar read with nonempty candidates");
}

void TestMixedSamplerVariantsShareRuntimeDescriptor() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto program = MixedSamplerProgram();
  auto plan = ExtractResourcePlan(program);
  std::array<uint32_t, 2> user_data{0x11111111u, 0x22222222u};
  const SrtRuntime runtime{.user_data = user_data};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, runtime, snapshot, specialization),
        "mixed sampler materialization failed");
  ApplyResourceSpecialization(program, specialization);
  const auto &samplers = program.info.samplers;
  Check(snapshot.samplers.size() == 2 && samplers.size() == 3 &&
            samplers[0].snapshot_index == 0 && samplers[1].snapshot_index == 1 &&
            samplers[2].snapshot_index == 1 &&
            samplers[0].source == plan.info.samplers[0].source &&
            samplers[1].source == plan.info.samplers[1].source &&
            samplers[2].source == samplers[1].source &&
            !samplers[1].force_point_filtering && samplers[2].force_point_filtering &&
            program.info.sampled_pairs[2].sampler == 2,
        "native sampler variants lost their source identity or binding order");
  const auto capacity = snapshot.samplers.capacity();
  user_data[1] = 0x33333333u;
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            snapshot.samplers.size() == 2 && snapshot.samplers.capacity() == capacity &&
            snapshot.samplers[samplers[0].snapshot_index].dwords[0] == user_data[0] &&
            snapshot.samplers[samplers[1].snapshot_index].dwords[0] == user_data[1] &&
            snapshot.samplers[samplers[2].snapshot_index].dwords[0] == user_data[1],
        "sampler variants retained stale or duplicated descriptors after refresh");
}

void TestSignedStorageSpecialization() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using F = Libs::Graphics::Prospero::BufferFormat;
  using N = Libs::Graphics::Prospero::TextureNumericClass;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = program.resource_tracking_complete = true;
  program.user_data_count = 1u;
  auto &block = AddValueBlock(program);
  DescriptorSource source;
  source.dword_count = 8u;
  source.dwords.fill(Value(0u));
  source.dwords[0] = Value(0x100u);
  source.dwords[1] = Value(&block.AppendNewInst(ValueOpcode::GetUserData, {Value(ScalarReg(0))}));
  constexpr auto swizzle = Libs::Graphics::DstSel(5, 4, 1, 0);
  source.dwords[3] = Value(swizzle |
      (uint32_t(Libs::Graphics::Prospero::ImageType::kColor2D) << 28u));
  program.descriptor_sources.push_back(source);
  program.info.images.push_back({.source = 0u, .resource_class = ImageResourceClass::Storage,
      .dimension = Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D, .written = true});
  auto plan = ExtractResourcePlan(program);
  std::array<uint32_t, 1> data{};
  const SrtRuntime runtime{.user_data = data};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization, signed16;
  for (const auto format : {F::k16SInt, F::k32SInt, F::k16SInt}) {
    data[0] = uint32_t(format) << 20u;
    Check(MaterializeResources(plan, runtime, snapshot, specialization),
          "write-only signed storage image failed materialization");
    const auto conversion = format == F::k16SInt ? format : F::kInvalid;
    const auto view = format == F::k16SInt ? F::k16UInt : F::k32UInt;
    Check(specialization.images[0].numeric_class == N::Uint &&
              specialization.images[0].conversion_format == conversion &&
              specialization.images[0].shader_swizzle == swizzle &&
              snapshot.images[0].dwords[1] == data[0] &&
              RawSignedStorageFormat(plan.info.images[0], format) == view,
          "signed storage specialization lost guest format, conversion, swizzle or raw view width");
    if (format == F::k16SInt) {
      if (signed16.images.empty()) signed16 = specialization;
      else Check(specialization == signed16, "signed storage format refresh retained a stale specialization");
    } else {
      Check(specialization != signed16, "signed 16/32-bit stores shared incompatible conversion state");
    }
    ApplyResourceSpecialization(program, specialization);
    const auto binding = DescriptorBindingForImage(program.info.images[0]);
    Check(binding && ImageBindingResourceClass(*binding) == ImageResourceClass::Storage,
          "signed storage conversion did not reuse the unsigned storage binding");
  }
  for (const auto format : {F::k8SInt, F::k16SInt, F::k32SInt}) {
    data[0] = uint32_t(format) << 20u;
    auto &image = plan.info.images[0];
    image.read = true;
    Check(RawSignedStorageFormat(image, format) == F::kInvalid &&
              !MaterializeResources(plan, runtime, snapshot, specialization),
          "signed raw storage view accepted a non-atomic read/write image");
    image.atomic = true;
    Check((RawSignedStorageFormat(image, format) != F::kInvalid) == (format == F::k32SInt) &&
              MaterializeResources(plan, runtime, snapshot, specialization) == (format == F::k32SInt),
          "signed storage conversion changed atomic format eligibility");
    image.atomic64 = true;
    Check(RawSignedStorageFormat(image, format) == F::kInvalid &&
              !MaterializeResources(plan, runtime, snapshot, specialization),
          "signed 16/32-bit image acquired a 64-bit atomic raw view");
    image.resource_class = ImageResourceClass::Sampled;
    image.written = image.atomic = image.atomic64 = false;
    Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
              specialization.images[0].numeric_class == N::Sint &&
              specialization.images[0].conversion_format == F::kInvalid &&
              Libs::Graphics::Prospero::NumBytesPerElement(format) ==
                  (format == F::k8SInt ? 1u : format == F::k16SInt ? 2u : 4u) &&
              RawSignedStorageFormat(image, format) == F::kInvalid,
          "storage conversion changed ordinary signed image reads");
    image.resource_class = ImageResourceClass::Storage;
    image.written = true;
    image.read = false;
  }
}

void TestIndirectImageSamplerClasses(bool mixed) {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  using Libs::Graphics::Prospero::BufferFormat;
  using Libs::Graphics::Prospero::TextureNumericClass;
  auto program = MixedSamplerProgram();
  auto &first = program.descriptor_sources[0];
  first.dwords[0] = Value(0x100u);
  first.dwords[1] = Value(static_cast<uint32_t>(BufferFormat::k8UNorm) << 20u);
  first.dwords[3] = program.descriptor_sources[1].dwords[3];
  program.descriptor_sources[1].dwords[1] = Value(static_cast<uint32_t>(
      mixed ? BufferFormat::k8UInt : BufferFormat::k8UNorm) << 20u);
  DescriptorSource root;
  root.dword_count = 8;
  root.dwords.fill(Value(0u));
  root.indirect_descriptor.emplace(DescriptorSource::IndirectDescriptor{}).sources = {0, 1, 0};
  program.info.images.resize(1);
  program.info.images[0].source = static_cast<uint32_t>(program.descriptor_sources.size());
  program.descriptor_sources.push_back(root);
  program.info.samplers.resize(1);
  program.info.sampled_pairs.resize(1);
  auto plan = ExtractResourcePlan(program);
  std::array<uint32_t, 1> user_data{0x11111111u};
  uint32_t reads = 0;
  const SrtRuntime runtime{.user_data = user_data, .userdata = &reads,
                           .read_specialization_memory = RejectSpecializationRead};
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, runtime, snapshot, specialization) && reads == 0 &&
            snapshot.images.size() == 2 && snapshot.images[0].dwords[0] == 0x100u &&
            snapshot.images[1].dwords[0] == 1u &&
            specialization.images[0].numeric_class == TextureNumericClass::Float &&
            specialization.images[1].numeric_class ==
                (mixed ? TextureNumericClass::Uint : TextureNumericClass::Float),
        "indirect image materialization rejected or changed a typed candidate");
  const auto offset = specialization.images[0].indirect_mapping_offset;
  Check(snapshot.flattened_srt[offset] == 3u &&
            snapshot.flattened_srt[offset + 2u] == 0u &&
            snapshot.flattened_srt[offset + 4u] == 1u &&
            snapshot.flattened_srt[offset + 6u] == 0u,
        "mixed image classes changed selector ordinals or duplicated candidates");
  ApplyResourceSpecialization(program, specialization);
  Check(program.info.images[0].indirect_resources == std::vector<uint32_t>({0, 1}) &&
            snapshot.samplers.size() == 1 && program.info.samplers.size() == (mixed ? 2u : 1u),
        "indirect images lost candidates or created unnecessary sampler variants");
  user_data[0] = 0x33333333u;
  Check(MaterializeResources(plan, runtime, snapshot, specialization),
        "mixed image sampler refresh failed");
  for (uint32_t index = 0; index < program.info.samplers.size(); ++index) {
    const auto &sampler = program.info.samplers[index];
    Check(sampler.snapshot_index == 0u && sampler.source == plan.info.samplers[0].source &&
              sampler.force_point_filtering == (index != 0u) &&
              sampler.integer_border == (index != 0u) &&
              snapshot.samplers[sampler.snapshot_index].dwords[0] == user_data[0],
          "typed sampler variants lost filtering, border class, or shared live descriptor");
  }
}

// A descriptor whose format value falls in a gap of the encoding (139 sits between
// k4_4_4_4UNorm = 136 and the FMASK range = 156) names no format at all: the guest left
// garbage in a texture-table slot it never samples. It must bind a null image and keep
// materializing instead of failing specialization (KytyPS5 #1019, Demon's Souls).
// Synthetic Wolverine-sized sampled texture table: the host must defer
// 2,497 image descriptors to one GPU-indexed heap instead of materializing
// them all into a shader-local Vulkan descriptor layout.
void TestBindlessImageTableDoesNotEnumerate2497Descriptors() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Program program;
  program.stage = Libs::Graphics::ShaderType::Compute;
  program.srt_plan_complete = true;
  program.resource_tracking_complete = true;
  program.bindless_images = true;
  AddValueBlock(program);
  DescriptorSource table;
  table.dword_count = 4u;
  table.dwords.fill(Value(0u));
  constexpr uint64_t base = 0x300000u;
  constexpr uint32_t image_count = 2497u;
  table.dwords[0] = Value(static_cast<uint32_t>(base));
  table.dwords[1] = Value(32u << 16u); // buffer stride 32 bytes, type=0
  table.dwords[2] = Value(image_count); // one 32-byte T# entry per texture
  program.descriptor_sources.push_back(table);
  DescriptorSource root;
  root.dword_count = 8u;
  root.dwords.fill(Value(0u));
  root.indirect_descriptor.emplace(DescriptorSource::IndirectDescriptor{});
  root.indirect_descriptor->bindless = true;
  root.indirect_descriptor->table_source = 0u;
  root.indirect_descriptor->table_offset = 64u; // begin at second texture
  program.descriptor_sources.push_back(root);
  program.info.images.push_back({
      .source = 1u,
      .resource_class = ImageResourceClass::Sampled,
      .numeric_class = Libs::Graphics::Prospero::TextureNumericClass::Float,
      .dimension = Libs::Graphics::ShaderRecompiler::Decoder::ImageDimension::Dim2D});
  const auto plan = ExtractResourcePlan(program);
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  // ExtractResourcePlan marks all indirect descriptors as requiring a
  // specialization-memory callback even when their V# table source is
  // constant. Production always supplies one; this synthetic test must too.
  // The callback rejects reads so we also prove no guest memory was fetched.
  uint32_t memory_reads = 0;
  const SrtRuntime runtime{.userdata = &memory_reads,
                           .read_specialization_memory = RejectSpecializationRead};
  Check(MaterializeResources(plan, runtime, snapshot, specialization) &&
            memory_reads == 0,
        "GPU bindless sampled-image table failed resource materialization");
  Check(snapshot.bindless_heaps.size() == 1u &&
            snapshot.images.size() == 1u &&
            specialization.images.size() == 1u &&
            snapshot.flattened_srt.size() == 2u,
        "2,497 sampled textures were expanded instead of one bindless heap");
  const auto& use = snapshot.bindless_heaps.front();
  Check(use.base == base && use.size == uint64_t {image_count} * 32u &&
            use.table_offset == 64u && use.image == 0u &&
            use.mapping_offset + 1u < snapshot.flattened_srt.size() &&
            specialization.images[0].bindless &&
            specialization.images[0].indirect_mapping_offset == use.mapping_offset,
        "bindless heap address, count or GPU SRT mapping is wrong");
  Check(snapshot.images.front().dword_count == 8u,
        "bindless images must carry a placeholder descriptor, not 2,497 descriptors");
}

void TestUndefinedImageFormatBindsNullImage() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  Check(!Libs::Graphics::Prospero::IsDefinedBufferFormat(
            static_cast<Libs::Graphics::Prospero::BufferFormat>(139)),
        "format 139 is in the encoding's gap and must not be defined");
  Check(Libs::Graphics::Prospero::IsDefinedBufferFormat(
            Libs::Graphics::Prospero::BufferFormat::k4_4_4_4UNorm),
        "k4_4_4_4UNorm is a real format and must stay defined");
  Check(Libs::Graphics::Prospero::IsDefinedBufferFormat(
            Libs::Graphics::Prospero::BufferFormat::kBc7Srgb),
        "kBc7Srgb is a real format and must stay defined");
  for (const uint32_t format : {137u, 139u, 155u}) {
    auto program = UndefinedFormatImageProgram(format);
    auto plan = ExtractResourcePlan(program);
    ResourceSnapshot snapshot;
    ResourceSpecialization specialization;
    Check(MaterializeResources(plan, {}, snapshot, specialization),
          "an undefined image format aborted materialization instead of binding null");
    Check(snapshot.images.size() == 1 &&
              std::all_of(snapshot.images[0].dwords.begin(),
                          snapshot.images[0].dwords.end(),
                          [](uint32_t dword) { return dword == 0u; }),
          "an undefined image format did not bind a null image");
    Check(specialization.images.size() == 1 &&
              specialization.images[0].numeric_class ==
                  Libs::Graphics::Prospero::TextureNumericClass::Float,
          "a null-bound image lost its default float class");
  }
  // A defined format still binds its descriptor untouched.
  auto program = UndefinedFormatImageProgram(static_cast<uint32_t>(
      Libs::Graphics::Prospero::BufferFormat::k32Float));
  auto plan = ExtractResourcePlan(program);
  ResourceSnapshot snapshot;
  ResourceSpecialization specialization;
  Check(MaterializeResources(plan, {}, snapshot, specialization) &&
            snapshot.images.size() == 1 && snapshot.images[0].dwords[0] == 0x1234000u,
        "a defined sampled format was rejected or altered");
}

} // namespace

namespace Common {

int DbgExitHandler(const char *, int, std::string_view) { std::abort(); }

int DbgExitHandler(const char *, int, fmt::text_style, std::string_view) {
  std::abort();
}

int DbgExitIfHandler(const char *, const char *, int) { return 1; }

void DbgExit(int) { std::abort(); }

} // namespace Common

static void TestUnusedIndirectFillAndMemoPolicy() {
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  auto plan = UnbasedFlatPlan();
  plan.uniform_fill.fill.kind = UniformFillKind::Buffer;
  plan.uniform_fill.fill.words = 1;
  plan.uniform_fill.values[0] = Value(0xabcdu);
  ResourceSnapshot direct, indirect;
  ResourceSpecialization direct_spec, indirect_spec;
  SrtRuntime runtime{};
  Check(MaterializeResources(plan, runtime, direct, direct_spec), "direct fill materialization failed");
  Check(direct.uniform_fill.kind == UniformFillKind::Buffer && direct.uniform_fill.value == 0xabcdu,
        "direct optional fill lost");
  runtime.skip_uniform_fill = true;
  Check(MaterializeResources(plan, runtime, indirect, indirect_spec), "indirect fill materialization failed");
  Check(indirect.uniform_fill.kind == UniformFillKind::None && direct_spec == indirect_spec &&
        direct.flattened_srt == indirect.flattened_srt, "unused fill changed shader resources or specialization");
}

static void TestWholeLiveProducerTable() {
  using namespace Libs::Graphics;
  using namespace Libs::Graphics::ShaderRecompiler;
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t table = 0x208880010;
  constexpr uint32_t table_words = 796;
  auto program = SrtProgram(table);
  program.descriptor_sources.clear();
  auto& entry = *program.blocks[0];
  auto& first = *program.srt_reads[0].value.Instruction();
  auto& handle = *first.Arg(0).Instruction();
  first.SetArg(1, Value(196u * 4u));
  auto& flat = entry.AppendNewInst(ValueOpcode::GetSrtResource);
  const auto append_word = [&](Block& block, uint32_t word) {
    auto& load = block.AppendNewInst(ValueOpcode::LoadAddressU32,
        {Value(&handle), Value(word * 4u), Value(0u), Value(true)});
    load.SetFlags(MemoryFlags{.index = 0});
    const auto slot = static_cast<uint32_t>(program.srt_reads.size());
    program.srt_reads.push_back({Value(&load), slot});
    // The CFG associates live slots with ReadConst instructions in the
    // shader. The raw LoadAddress is only the planning expression.
    return Value(&block.AppendNewInst(ValueOpcode::ReadConst, {Value(&flat), Value(slot)}));
  };
  auto& condition = entry.AppendNewInst(ValueOpcode::INotEqual32, {Value(&first), Value(0u)});
  DescriptorSource sampler_descriptor;
  sampler_descriptor.dword_count = 4;
  for (uint32_t word = 0; word < 4; ++word)
    sampler_descriptor.dwords[word] = append_word(entry, 160 + word);
  program.descriptor_sources.push_back(sampler_descriptor);
  program.info.samplers.push_back({.source = 0});
  entry.condition = Value(&condition);
  entry.terminator.kind = CFG::TerminatorKind::ConditionalBranch;
  entry.terminator.true_block = &AddValueBlock(program);
  entry.terminator.false_block = &AddValueBlock(program);
  for (uint32_t image = 0; image < 2; ++image) {
    auto& block = *program.blocks[image + 1];
    block.terminator.kind = CFG::TerminatorKind::Return;
    DescriptorSource source;
    source.dword_count = 8;
    for (uint32_t word = 0; word < 8; ++word)
      source.dwords[word] = append_word(block, 760 + 8 * image + word);
    program.descriptor_sources.push_back(source);
    program.info.images.push_back({.source = image + 1, .resource_class = ImageResourceClass::Sampled,
        .numeric_class = Prospero::TextureNumericClass::Float, .dimension = Decoder::ImageDimension::Dim3D});
    auto& load = block.AppendNewInst(ValueOpcode::GetImageResource,
        {source.dwords[0], source.dwords[1], source.dwords[2], source.dwords[3],
         source.dwords[4], source.dwords[5], source.dwords[6], source.dwords[7]});
    auto& sampler = block.AppendNewInst(ValueOpcode::GetSamplerResource,
        {Value(0u), Value(0u), Value(0u), Value(0u)});
    auto& address = block.AppendNewInst(ValueOpcode::MakeImageAddress,
        {Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u),
         Value(0u), Value(0u), Value(0u), Value(0u), Value(0u), Value(0u)});
    MemoryInfo info{};
    info.kind = ResourceKind::Image;
    info.resource = image;
    info.dmask = 0xf;
    info.image_sample_flags = Decoder::ImageSampleFlagLod;
    info.image_dimension = Decoder::ImageDimension::Dim3D;
    info.image_address_components = 4;
    block.AppendNewInst(ValueOpcode::ImageSampleRaw,
        {Value(&load), Value(&sampler), Value(&address), Value(true)})
        .SetFlags(MemoryFlags{.index = uint32_t(program.memory_info.size())});
    program.memory_info.push_back(info);
  }
  // A V# must follow the same joint GPU selection as T#/S#.
  DescriptorSource buffer_descriptor;
  buffer_descriptor.dword_count = 4;
  for (uint32_t word = 0; word < 4; ++word)
    buffer_descriptor.dwords[word] = append_word(entry, 48 + word);
  program.descriptor_sources.push_back(buffer_descriptor);
  program.info.buffers.push_back({.source = 3, .read = true, .vector_access = true});
  auto& v_handle = entry.AppendNewInst(ValueOpcode::GetBufferResource,
      {buffer_descriptor.dwords[0], buffer_descriptor.dwords[1],
       buffer_descriptor.dwords[2], buffer_descriptor.dwords[3]});
  MemoryInfo v_memory{};
  v_memory.kind = ResourceKind::Buffer;
  v_memory.resource = 0;
  entry.AppendNewInst(ValueOpcode::LoadBufferU32,
      {Value(&v_handle), Value(0u), Value(0u), Value(0u), Value(true)})
      .SetFlags(MemoryFlags{.index = uint32_t(program.memory_info.size())});
  program.memory_info.push_back(v_memory);
  // Exercise every DWORD, not only a hand-picked matrix or descriptor.
  for (uint32_t word = 0; word < table_words; ++word) {
    if (word == 196 || (word >= 160 && word < 164) ||
        (word >= 48 && word < 52) || (word >= 760 && word < 776)) continue;
    append_word(entry, word);
  }
  auto plan = ExtractResourcePlan(program);
  Check(!plan.control_flow.empty(), "fixture must have a significant resource branch");

  struct State {
    uint32_t host_reads = 0;
    uint32_t mirror_reads = 0;
    uint32_t proofs = 0;
    bool stale = false;
    bool refuse = false;
    bool expanded_write = false;
  } state;
  static State* test;
  test = &state;
  const auto read = +[](void* data, uint64_t, std::span<uint32_t>) {
    ++static_cast<State*>(data)->host_reads;
    return false;
  };
  SrtRuntime runtime {.read_memory = read, .userdata = &state, .read_specialization_memory = read,
                      .read_clean_memory = read};
  runtime.mapped = +[](uint64_t address, uint64_t bytes) {
    return ProducerSamplerDomain::LiveTable{table, 1, table_words}.Contains(address, bytes);
  };
  runtime.get_live_producer_table = +[](uint64_t address, uint64_t bytes, ProducerSamplerDomain::LiveTable& t) {
    ++test->proofs;
    t = {table, test->stale && test->proofs > 1 ? 2u : 1u, table_words};
    return !test->refuse && t.Contains(address, bytes);
  };
  runtime.get_live_producer_images = +[](uint64_t address, const ProducerSamplerDomain::LiveTable& t,
             ProducerSamplerDomain::RecordDomain<8>& values) {
    Check(t.writer == 1 && t.Contains(address, 32), "wrong texture version or bounds");
    ++test->mirror_reads;
    const auto format = uint32_t(Prospero::BufferFormat::k32Float) << 20;
    const auto type = uint32_t(Prospero::ImageType::kColor3D) << 28;
    const auto first = uint32_t(0x20 + (address - table) / 4);
    values = {{first, format, 0, type, 0, 0, 0, 0},
              {first + 1, format, 0, type, 0, 0, 0, 0}};
    return true;
  };
  runtime.live_image_limit = 8;
  runtime.producer_sampler_limit = 8;
  runtime.get_producer_sampler_mirror = +[](uint64_t address, ProducerSamplerDomain::Samplers& values) {
    if (address == table + 48 * 4) {
      values = {{0x400000, 0x00040002, 32, 0x00014004},
                {0x500000, 0x00040002, 64, 0x00014004}};
      if (test->expanded_write) {
        constexpr uint64_t start = table - 16u;
        values.front() = {uint32_t(start), uint32_t(start >> 32u), 4u, 0x20014004u};
      }
      return true;
    }
    Check(address == table + 160 * 4, "wrong sampler address");
    values = {{1, 2, 3, 4}, {5, 6, 7, 8}};
    return true;
  };

  ResourceSnapshot snapshot;
  ResourceSpecialization spec;
  Check(MaterializeLiveProducerTable(plan, runtime, snapshot, spec),
        "whole live table did not materialize");
  Check(state.host_reads == 0 && state.mirror_reads == 2 && spec.live_srt_buffer == 2 &&
            spec.live_srt_words.size() == table_words && spec.live_srt_words.front() == 196,
        "table passed to a CPU reader or branch failed to retain both resources");
  auto covered = spec.live_srt_words;
  std::ranges::sort(covered);
  for (uint32_t word = 0; word < table_words; ++word)
    Check(covered[word] == word, "table DWORD omitted from the GPU route");
  Check(snapshot.buffers.size() == 3 && snapshot.buffers[2].dwords[2] == table_words &&
            spec.buffers[0].live_srt_word == 48 && spec.buffers[0].indirect_root == 0 &&
            spec.buffers[1].indirect_root == 0 &&
            snapshot.images.size() == 4 && spec.images[0].live_srt_word == 760 &&
            spec.images[1].live_srt_word == 768 && spec.samplers[0].producer_word == 160 &&
            spec.samplers[0].producer_buffer == 2 && snapshot.samplers.size() == 2,
        "live table, texture or sampler candidates lost");
  state = {.stale = true};
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) && state.host_reads == 0,
        "changed writer version accepted");
  state = {};
  runtime.live_image_limit = 3;
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) && state.host_reads == 0,
        "partial texture domain accepted");
  // Untracked GPU writes and writable images cannot certify a read-only
  // table binding. Reject before querying the producer or reading memory.
  state = {};
  runtime.live_image_limit = 8;
  plan.info.bda_writes = true;
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) &&
        state.proofs == 0 && state.host_reads == 0,
        "untracked writes reached the speculative producer proof");
  plan.info.bda_writes = false;
  plan.info.images.front().written = true;
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) &&
        state.proofs == 0 && state.host_reads == 0,
        "writable image reached the speculative producer proof");
  plan.info.images.front().written = false;
  plan.control_flow.clear();
  runtime.live_leaves_single_pass = true;
  runtime.get_live_producer_ranges = +[] {
    ProducerSamplerDomain::LiveTableRanges ranges{};
    ranges[0] = {table, 1, table_words};
    return ranges;
  };
  state = {.refuse = true};
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) &&
        state.proofs == 1 && state.host_reads == 0 && state.mirror_reads == 0,
        "straight-line descriptor rejection re-walked the table or rebuilt resources");
  state = {};
  Check(MaterializeLiveProducerTable(plan, runtime, snapshot, spec) &&
        state.host_reads == 0 && spec.buffers.front().live_srt_word == 48,
        "straight-line V# preparation was excluded with native scalar leaves enabled");
  plan.info.buffers.front().written = true;
  plan.info.buffers.front().max_byte_extent = 16;
  state = {.expanded_write = true};
  Check(MaterializeLiveProducerTable(plan, runtime, snapshot, spec) && state.host_reads == 0,
        "adjacent writable V# rejected a disjoint table");
  plan.info.buffers.front().max_byte_extent = 32;
  state = {.expanded_write = true};
  Check(!MaterializeLiveProducerTable(plan, runtime, snapshot, spec) && state.host_reads == 0,
        "zero-stride writable V# overlapped the table after payload expansion");
}

static void TestAuthoritativeLiveScalarTable() {
  using namespace Libs::Graphics;
  using namespace Libs::Graphics::ShaderRecompiler::IR;
  constexpr uint64_t table = 0x208880010ull;
  constexpr uint64_t outside = 0x220000000ull;
  constexpr uint32_t words = 796;
  auto program = SrtProgram(table);
  program.descriptor_sources.clear();
  auto& block = *program.blocks.front();
  auto& first = *program.srt_reads.front().value.Instruction();
  first.SetArg(1, Value(48u * 4u));
  auto& external_handle = block.AppendNewInst(ValueOpcode::GetAddressResource,
      {Value(uint32_t(outside)), Value(uint32_t(outside >> 32u))});
  auto& external = block.AppendNewInst(ValueOpcode::LoadAddressU32,
      {Value(&external_handle), Value(0u), Value(0u), Value(true)});
  external.SetFlags(MemoryFlags{.index = 0});
  program.srt_reads.push_back({Value(&external), 1u});
  auto plan = ExtractResourcePlan(program);
  // This fixture has no descriptor, predicate, pointer, or other CPU
  // consumer of either flattened word. Use the same structural proof
  // as the production plan, regardless of the DS environment flag.
  Check(plan.srt_reads.size() == 2 && plan.srt_direct_reads.size() == 2 &&
        plan.srt_direct_reads[0].inst && !plan.srt_direct_reads[0].inst->HasUses() &&
        plan.descriptor_sources.empty() && plan.control_flow.empty(),
        "scalar leaf fixture has a host consumer");
  plan.srt_native_leaf_slots = {1, 1};

  struct State {
    unsigned table_reads = 0, external_reads = 0, proofs = 0;
    unsigned image_checks = 0;
    unsigned strict_queries = 0;
    uint32_t table_value = 0x12345678u;
    bool reject = false, stale = false, image_overlap = false, hide_table = false;
    bool table_dirty = false;
  } state;
  static State* test;
  test = &state;
  const auto read = +[](void* ptr, uint64_t address, std::span<uint32_t> output) {
    auto& state = *static_cast<State*>(ptr);
    if (output.size() != 1) return false;
    if (address == outside) {
      ++state.external_reads;
      output[0] = 0xaabbccddu;
      return true;
    }
    if (address == table + 48 * 4u) {
      ++state.table_reads;
      output[0] = state.table_value;
      return true;
    }
    return false;
  };
  SrtRuntime runtime {.read_memory = read, .userdata = &state, .read_specialization_memory = read};
  runtime.read_clean_memory = +[](void*, uint64_t, std::span<uint32_t>) { return false; };
  runtime.mapped = +[](uint64_t address, uint64_t bytes) {
    return (address == outside && bytes == 4) ||
        ProducerSamplerDomain::LiveTable{table, 10, words}.Contains(address, bytes);
  };
  runtime.get_live_producer_ranges = +[] {
    ProducerSamplerDomain::LiveTableRanges ranges{};
    if (!test->hide_table) ranges[0] = {table, 10, words};
    return ranges;
  };
  runtime.get_live_producer_table = +[](uint64_t address, uint64_t bytes, ProducerSamplerDomain::LiveTable& out) {
    ++test->proofs;
    out = {table, test->stale && test->proofs > 1 ? 11u : 10u, words};
    return !test->reject && out.Contains(address, bytes);
  };
  // Raw GPU-only input does not require a host descriptor mirror or
  // sampled-image descriptor indexing.
  runtime.get_live_scalar_table = runtime.get_live_producer_table;
  runtime.get_live_scalar_ranges = runtime.get_live_producer_ranges;
  runtime.get_live_producer_table = nullptr;
  runtime.get_live_producer_ranges = nullptr;
  runtime.live_image_limit = 0;
  runtime.live_leaves_single_pass = true;

  ResourceSnapshot snapshot;
  ResourceSpecialization spec;
  auto strict = runtime;
  strict.get_live_producer_table = runtime.get_live_scalar_table;
  strict.get_live_producer_ranges = runtime.get_live_scalar_ranges;
  Check(!MaterializeLiveProducerTable(plan, strict, snapshot, spec) &&
        state.proofs == 0 && state.table_reads == 0 && state.external_reads == 0,
        "raw leaves started an unnecessary descriptor trial before the normal walk");
  Check(MaterializeResources(plan, runtime, snapshot, spec) &&
        state.table_reads == 0 && state.external_reads == 1 && state.proofs == 2 &&
        spec.live_srt_buffer == 0 && spec.live_srt_words == std::vector<uint32_t>{48, UINT32_MAX} &&
        snapshot.flattened_srt == std::vector<uint32_t>{0, 0xaabbccddu} &&
        snapshot.buffers.size() == 1 && snapshot.buffers[0].dwords[2] == words,
        "single authoritative walk failed to bind the table with a dirty external input");
  state = {.reject = true};
  Check(MaterializeResources(plan, runtime, snapshot, spec) &&
        state.table_reads == 1 && state.external_reads == 1 && state.proofs == 1 &&
        spec.live_srt_buffer == UINT32_MAX &&
        snapshot.flattened_srt == std::vector<uint32_t>{0x12345678u, 0xaabbccddu},
        "refused owner retried the resource walk or exposed a placeholder");
  state = {.stale = true};
  Check(MaterializeResources(plan, runtime, snapshot, spec) &&
        state.table_reads == 1 && state.external_reads == 1 && state.proofs == 2 &&
        spec.live_srt_buffer == UINT32_MAX && snapshot.buffers.empty() &&
        snapshot.flattened_srt == std::vector<uint32_t>{0x12345678u, 0xaabbccddu},
        "changed owner did not restore only the deferred leaf");

  DescriptorSource image;
  image.dword_count = 8;
  image.dwords.fill(Value(0u));
  image.dwords[0] = Value(0x200000u);
  image.dwords[1] = Value(uint32_t(Prospero::BufferFormat::k32UInt) << 20u);
  image.dwords[3] = Value(uint32_t(Prospero::ImageType::kColor2D) << 28u);
  plan.descriptor_sources.push_back(image);
  plan.info.images.push_back({.source = 0, .resource_class = ImageResourceClass::Storage,
      .dimension = ShaderRecompiler::Decoder::ImageDimension::Dim2D, .written = true});
  runtime.live_image_write_disjoint = +[](const ImageResource& resource, const DescriptorValue& value,
                                         const ProducerSamplerDomain::LiveTable& live) {
    ++test->image_checks;
    Check(resource.written && resource.numeric_class == Prospero::TextureNumericClass::Uint &&
          value.dword_count == 8 && value.dwords[0] == 0x200000u && live.address == table,
          "storage alias check did not use the specialized image and actual table");
    return !test->image_overlap;
  };
  state = {};
  Check(MaterializeResources(plan, runtime, snapshot, spec) &&
        state.table_reads == 0 && state.external_reads == 1 && state.image_checks == 1 &&
        spec.live_srt_buffer == 0,
        "disjoint storage image unnecessarily forced table data to the CPU");
  state = {.image_overlap = true};
  Check(MaterializeResources(plan, runtime, snapshot, spec) &&
        state.table_reads == 1 && state.external_reads == 1 && state.image_checks == 1 &&
        spec.live_srt_buffer == UINT32_MAX,
        "overlapping storage image did not restore only the deferred table word");

  ResourceMemo memo;
  ResourceMemo::SetEnabled(true);
  auto memo_runtime = runtime;
  memo_runtime.read_clean_memory = +[](void* ptr, uint64_t address, std::span<uint32_t> value) {
    const auto& s = *static_cast<const State*>(ptr);
    if (value.size() != 1) return false;
    if (address == outside) value[0] = 0xaabbccddu;
    else if (address == table + 48 * 4u && !s.table_dirty) value[0] = s.table_value;
    else return false;
    return true;
  };
  memo_runtime.get_live_producer_table = runtime.get_live_scalar_table;
  memo_runtime.get_live_producer_ranges = runtime.get_live_scalar_ranges;
  const auto strict_trial = +[](void* ptr, const SrtRuntime&) {
    ++static_cast<State*>(ptr)->strict_queries;
    return false;
  };
  state = {.hide_table = true};
  Check(memo.Materialize(plan, memo_runtime, snapshot, spec) && memo.Size() == 1,
        "CPU table control did not create its exact memo entry");
  (void)ResourceMemo::TakeStats();
  state = {.reject = true};
  for (uint32_t call = 0; call < 10000; ++call) {
    Check(memo.Materialize(plan, memo_runtime, snapshot, spec, ResourceMemo::Output::Retain,
                           &state, strict_trial) && spec.live_srt_buffer == UINT32_MAX,
          "published table cache hit depended on a pending native owner");
  }
  Check(state.proofs == 0 && state.strict_queries == 0 && state.table_reads == 0 &&
        state.external_reads == 0 && ResourceMemo::TakeStats().hits == 10000,
        "stale producer record forced a second walk of a coherent cached table");

  state = {.table_dirty = true};
  constexpr uint32_t calls = 32;
  for (uint32_t call = 0; call < calls; ++call) {
    state.reject = (call & 1) != 0;
    Check(memo.Materialize(plan, memo_runtime, snapshot, spec) &&
          (spec.live_srt_buffer == UINT32_MAX) == state.reject,
          "memo reused a CPU snapshot for the live table");
  }
  Check(state.external_reads == calls && state.table_reads == calls / 2 && memo.Size() == 1,
        "repeated live table admission or refusal retried input reads or evicted the CPU entry");
  state = {.hide_table = true};
  Check(memo.Materialize(plan, memo_runtime, snapshot, spec) &&
        spec.live_srt_buffer == UINT32_MAX && ResourceMemo::TakeStats().hits == 1,
        "returning to coherent memory did not revalidate and reuse the CPU memo");
  state.table_value = 0x87654321u;
  Check(memo.Materialize(plan, memo_runtime, snapshot, spec) &&
        snapshot.flattened_srt.front() == state.table_value && state.table_reads == 1,
        "changed backing memory reused a stale snapshot after the producer retired");
  ResourceMemo::SetEnabled(false);
}

int main() {
  TestAuthoritativeLiveScalarTable();
  TestWholeLiveProducerTable();
  TestUnusedIndirectFillAndMemoPolicy();
  TestMappedSrtUsesDirectReaderByDefault();
  TestNullPageSrtReadsZero();
  TestSrtScalarOffsetCarry();
  TestNativeNestedSrtRefresh();
  TestIntegerRuntimeValueFollowsSrtReads();
  TestSrtAliasesRetainReadPolicy();
  TestUniformVectorDescriptorRead();
  TestExactReciprocalDescriptorArithmetic();
  TestUnbasedFlatCacheHitMaterializes();
  for (const bool memory_condition : {false, true})
    TestWrittenDescriptorPredicateReads(memory_condition);
  TestFailedMaterializationRejectsStage();
  TestSharedControlPredicates();
  TestNestedExecPredicatesReuseReads();
  TestFiniteImageRefreshReusesScalarReads();
  for (const bool independent_mask : {false, true})
    TestEmptyTraversalSkipsUnmappedDescriptor(independent_mask);
  TestEmptyTraversalSkipsUnmappedDescriptor(false, true);
  // Regression: Demon's Souls compute shader must not capture a load from a buffer it writes.
  for (const bool unsigned_bound : {true, false})
    for (const bool written : {true, false})
      TestBranchOnWrittenBufferNotCaptured(unsigned_bound, written);
  TestCyclicControlPredicatesRemainUnknown();
  TestEmptyScalarBufferSpecialization();
  TestMixedSamplerVariantsShareRuntimeDescriptor();
  TestSignedStorageSpecialization();
  for (const bool mixed : {false, true}) TestIndirectImageSamplerClasses(mixed);
  TestUndefinedImageFormatBindsNullImage();
  TestBindlessImageTableDoesNotEnumerate2497Descriptors();
  TestResourceMemoRereadsMemory();
  TestResourceMemoKeysOnReadUserData();
  TestResourceMemoRebasesValueWords();
  TestExactMemoAdmissionAndCooldown();
  TestExactMemoProjectsResourceUserData(false);
  TestExactMemoProjectsResourceUserData(true);
  TestNativeSrtSnapshot();
  TestProducerSamplerMaterialization();
  TestMemoReplaysCompletedOrdinaryWrites();
  TestExactMemoDispatchDependencies();
  TestExactMemoCapturesKeyBeforeReaders();
  TestAddressUserDataIsNotAValueWord();
  TestCoherentScalarRuns();
  TestSerialSrtReplayWithRotatingTables();
  TestConcurrentWalksOfOnePlan();
  TestWalkReaderRanges();
  TestWorkerWalkReads();
  TestWorkerWalksWithRecorder();
  std::puts("ResourceMaterializationTests: all cases passed");
  return 0;
}

// Keep this focused standalone target self-contained by amalgamating its small
// typed-IR implementation set.
#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
