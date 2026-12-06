#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace Libs::Graphics::ShaderRecompiler::IR;

namespace {

void Check(bool ok, const char* message) {
	if (!ok) { std::fprintf(stderr, "SrtArithmeticProgramTests: %s\n", message); std::abort(); }
}

struct Fixture {
	ResourcePlan plan;
	std::vector<Value> results;
	Fixture() {
		plan.stage = Libs::Graphics::ShaderType::Compute;
		plan.srt_plan_complete = plan.resource_tracking_complete = true;
		plan.user_data_count = 4;
		plan.memory_info.push_back({.kind = ResourceKind::ScalarAddress, .planning_only = true});
	}
	Value Emit(ValueOpcode op, std::initializer_list<Value> args = {}) {
		auto& inst = plan.value_storage.emplace_back(op);
		size_t i = 0;
		for (const auto arg: args) inst.SetArg(i++, arg);
		return Value(&inst);
	}
	Value User(uint32_t i) { return Emit(ValueOpcode::GetUserData, {Value(ScalarReg(i))}); }
	Value Add(Value a, Value b) { return Emit(ValueOpcode::IAdd32, {a, b}); }
	Value Read(Value address, bool clean = false) {
		const auto handle = Emit(ValueOpcode::GetAddressResource, {address, Value(0u)});
		const auto value = Emit(ValueOpcode::LoadAddressU32,
		    {handle, Value(0u), Value(0u), Value(true)});
		value.Instruction()->SetFlags(SrtReadFlags{.index = 0, .clean = clean});
		return value;
	}
	void Seal(bool arithmetic = true) {
		CompileSrtWalker(plan);
		for (const auto& inst: plan.value_storage) (void)inst.EvaluationIndex(plan.evaluation_value_count);
		if (arithmetic) { CompileSrtArithmeticProgram(plan); CompileSrtOperandReplay(plan); }
	}
};

struct Event {
	uint64_t address;
	uint32_t bytes;
	uint8_t kind;
	bool ok;
	std::vector<uint32_t> values;
	bool operator==(const Event&) const = default;
};

struct Reader {
	std::array<uint32_t, 4> user {0x100000u, 0, 3, 1};
	std::vector<Event> events;
	uint32_t calls = 0, fail_at = 0, mapped_calls = 0, unmapped_every = 0;
	bool mutate = false, log = true, zero_words = false;
	uint64_t change_address = UINT64_MAX;
	uint32_t change_delta = 0;
	static thread_local Reader* current;
	template<uint8_t Kind>
	static bool Read(void* data, uint64_t address, std::span<uint32_t> words) {
		auto& reader = *static_cast<Reader*>(data);
		const bool ok = ++reader.calls != reader.fail_at;
		if (ok) {
			for (uint32_t i = 0; i < words.size(); ++i) {
				words[i] = reader.zero_words ? 0u : 0x200000u + static_cast<uint32_t>((address + 4u * i) & 0xfffu) +
				           (reader.mutate ? reader.calls * 4u : 0u);
				if (address + 4u * i == reader.change_address) words[i] += reader.change_delta;
			}
		}
		if (reader.log) reader.events.push_back({address, static_cast<uint32_t>(words.size_bytes()), Kind,
		    ok, ok ? std::vector<uint32_t>(words.begin(), words.end()) : std::vector<uint32_t>{}});
		if (reader.mutate) reader.user[2] += 5u;
		return ok;
	}
	static bool Mapped(uint64_t address, uint64_t bytes) {
		++current->mapped_calls;
		const bool ok = current->unmapped_every == 0 || current->mapped_calls % current->unmapped_every != 0;
		if (current->log) current->events.push_back({address, static_cast<uint32_t>(bytes), 0, ok, {}});
		return ok;
	}
	SrtRuntime Runtime(bool clean = true) {
		current = this;
		return {.user_data = user, .read_memory = Read<1>, .userdata = this,
		        .read_specialization_memory = Read<2>, .mapped = Mapped,
		        .read_branch_memory = Read<3>, .read_clean_memory = clean ? Read<4> : nullptr,
		        .serial_arithmetic = !clean, .fast_srt_operands = true};
	}
};
thread_local Reader* Reader::current = nullptr;

bool SameSnapshot(const ResourceSnapshot& a, const ResourceSnapshot& b) {
	return a.buffers == b.buffers && a.images == b.images && a.samplers == b.samplers &&
	       a.bindless_heaps == b.bindless_heaps && a.flattened_srt == b.flattened_srt &&
	       a.user_data == b.user_data && a.specialization_reads == b.specialization_reads &&
	       a.uniform_fill == b.uniform_fill && a.diagnostic_scalar_reads.empty() &&
	       b.diagnostic_scalar_reads.empty() && a.diagnostic_scalar_complete == b.diagnostic_scalar_complete &&
	       a.diagnostic_user_data_base == b.diagnostic_user_data_base &&
	       a.ds_transition_descriptor.captured == b.ds_transition_descriptor.captured &&
	       a.ds_transition_descriptor.active == b.ds_transition_descriptor.active &&
	       a.ds_transition_descriptor.normalized == b.ds_transition_descriptor.normalized &&
	       a.ds_transition_descriptor.source == b.ds_transition_descriptor.source &&
	       a.ds_transition_descriptor.raw == b.ds_transition_descriptor.raw;
}

Fixture AddressFixture(bool arithmetic, bool shared = false) {
	Fixture f;
	const auto offset = f.Emit(ValueOpcode::ShiftLeftLogical32,
	    {f.Emit(ValueOpcode::BitwiseAnd32, {f.User(2), Value(31u)}), Value(2u)});
	const auto first = f.Read(f.Add(f.User(0), offset));
	const auto second = f.Read(f.Add(first, f.Add(offset, Value(16u))));
	f.plan.srt_reads = {{first, 0}, {second, 1}};
	auto value = f.Emit(ValueOpcode::BitwiseAnd32,
	    {f.Add(second, Value(32u)), Value(0xfffffffcu)});
	if (shared) {
		for (uint32_t i = 0; i < 10; ++i) {
			const auto a = f.Add(value, Value(i + 1));
			const auto b = f.Emit(ValueOpcode::BitwiseXor32, {value, Value(0x100u + i)});
			value = f.Add(a, b);
		}
	}
	DescriptorSource source;
	source.dwords = {value, Value(0u), Value(16u), Value(0u)};
	source.dword_count = 4;
	f.plan.descriptor_sources.push_back(source);
	f.plan.info.buffers.push_back({.source = 0});
	f.results = {value};
	f.Seal(arithmetic);
	return f;
}

void TestMaterialization() {
	for (const bool shared: {false, true}) {
		auto original = AddressFixture(false, shared), compiled = AddressFixture(true, shared);
		Check(!compiled.plan.srt_arithmetic.nodes.empty(), "address fixture did not compile");
		for (const bool clean: {false, true}) {
			for (uint32_t draw = 0; draw < 64; ++draw) {
				Reader a, b;
				a.user[0] = b.user[0] = 0x100000u + (draw % 7) * 4096u;
				a.user[2] = b.user[2] = draw;
				a.mutate = b.mutate = true;
				ResourceSnapshot sa, sb;
				ResourceSpecialization va, vb;
				const bool oka = MaterializeResources(original.plan, a.Runtime(clean), sa, va);
				const bool okb = MaterializeResources(compiled.plan, b.Runtime(clean), sb, vb);
				Check(oka && okb && SameSnapshot(sa, sb) && va == vb && a.events == b.events &&
				          a.calls == b.calls && a.user == b.user,
				      "rotating/stateful materialization changed snapshot, specialization or callbacks");
			}
		}
	}
}

Fixture ReentrantFixture(bool arithmetic) {
	Fixture f;
	const auto a = f.Read(Value(0x100000u));
	const auto b = f.Read(f.Add(f.Add(a, Value(16u)), Value(4u)));
	const auto c = f.Read(Value(0x300000u), true);
	const auto common = f.Add(f.Add(a, Value(1u)), Value(2u));
	const auto selected = f.Emit(ValueOpcode::SelectU32,
	    {f.User(3), f.Add(f.Add(b, Value(3u)), common), f.Add(f.Add(c, Value(4u)), common)});
	const auto root = f.Add(common, f.Add(selected, Value(7u)));
	f.results = {common, root};
	f.Seal(arithmetic);
	return f;
}

struct Evaluation {
	std::vector<std::pair<bool, uint32_t>> values;
	std::vector<std::pair<uint64_t, uint64_t>> memo;
	uint32_t before_retry = 0, after_retry = 0;
	bool operator==(const Evaluation&) const = default;
};

Evaluation EvaluateSequence(Fixture& f, Reader& reader, bool clean, bool retry) {
	const auto runtime = reader.Runtime(clean);
	SrtWalker strict(f.plan, CleanRuntime(runtime));
	SrtWalker walker(f.plan, runtime, &strict);
	Evaluation result;
	for (const auto value: f.results) {
		uint32_t out = 0;
		const bool ok = walker.Evaluate(value, out);
		result.values.emplace_back(ok, ok ? out : 0u);
	}
	if (retry) {
		result.before_retry = reader.calls;
		uint32_t ignored = 0;
		Check(!walker.Evaluate(f.results.back(), ignored), "failure became known without a new epoch");
		result.after_retry = reader.calls;
		// The same retry epoch change ResetUnknowns applies after tighter CFG
		// reachability: completed prefix values must survive, failed nodes retry.
		for (auto& context: f.plan.scratch.evaluation_contexts) ++context.unknown_epoch;
		reader.fail_at = 0;
		const bool ok = walker.Evaluate(f.results.back(), ignored);
		result.values.emplace_back(ok, ok ? ignored : 0u);
	}
	for (const auto& context: f.plan.scratch.evaluation_contexts)
		for (const auto& entry: context.values)
			result.memo.emplace_back(entry.value,
			    entry.generation == context.generation ? 0u :
			    entry.generation == (context.generation | 2u) ? 2u : 3u);
	return result;
}

void TestPrefixAndReentry() {
	for (const bool clean: {false, true}) for (const uint32_t branch: {0u, 1u})
		for (const bool fail: {false, true}) {
			auto original = ReentrantFixture(false), compiled = ReentrantFixture(true);
			Reader a, b;
			a.user[3] = b.user[3] = branch;
			a.mutate = b.mutate = true;
			a.fail_at = b.fail_at = fail ? 2u : 0u;
			const auto va = EvaluateSequence(original, a, clean, fail);
			const auto vb = EvaluateSequence(compiled, b, clean, fail);
			Check(va == vb && a.events == b.events && a.calls == b.calls && a.user == b.user,
			      "shared memo, reentrant boundary, failure prefix or unknown epoch changed");
			if (fail) Check(vb.before_retry == 2 && vb.after_retry == 2 && b.calls == 3,
			                "a failed second read repeated the prefix or ignored the new epoch");
		}
}

void TestControlAndActiveMask() {
	const auto make = [](bool arithmetic) {
		Fixture f;
		const auto mask = f.User(3);
		const auto read = f.Read(Value(0x100000u));
		const auto pure = f.Add(f.Add(read, Value(2u)), Value(3u));
		const auto unknown = f.Emit(ValueOpcode::UndefU32);
		f.results = {
		    f.Emit(ValueOpcode::LogicalAnd, {Value(false), pure}),
		    f.Emit(ValueOpcode::LogicalOr, {Value(true), pure}),
		    f.Emit(ValueOpcode::ULessThan32, {pure, Value(0u)}),
		    f.Emit(ValueOpcode::ULessThanEqual32, {Value(0u), pure}),
		    f.Emit(ValueOpcode::LogicalAnd, {unknown, Value(false)}),
		    f.Emit(ValueOpcode::LogicalOr, {unknown, Value(true)}),
		    f.Emit(ValueOpcode::ReadFirstLane,
		        {f.Emit(ValueOpcode::SelectU32,
		            {mask, f.Add(f.Add(mask, Value(1u)), Value(2u)), pure}), mask})};
		f.Seal(arithmetic);
		return f;
	};
	for (const bool clean: {false, true}) {
		auto original = make(false), compiled = make(true);
		Reader a, b;
		a.user[3] = b.user[3] = 0;
		const auto va = EvaluateSequence(original, a, clean, false);
		const auto vb = EvaluateSequence(compiled, b, clean, false);
		Check(va == vb && a.events == b.events && b.calls == 0 && vb.values.back() == std::pair(true, 4u),
		      "short circuit or EXEC mask evaluated a skipped reader or lost its assumption");
	}
}

void TestReentryBudget() {
	const auto make = [](bool arithmetic) {
		Fixture f;
		auto value = f.Read(Value(0x100000u));
		for (uint32_t i = 0; i < 12; ++i) {
			const auto selected = f.Emit(ValueOpcode::SelectU32, {f.User(3), value, Value(0u)});
			value = f.Add(f.Read(Value(0x100004u + 4u * i)), f.Add(selected, Value(i)));
		}
		// The second root also runs after a failed deep evaluation: the session
		// stack budget must be restored on every return path.
		f.results = {value, f.Add(f.Add(f.Read(Value(0x200000u)), Value(1u)), Value(2u))};
		f.Seal(arithmetic);
		return f;
	};
	for (const uint32_t fail_at: {0u, 6u}) {
		auto original = make(false), compiled = make(true);
		Reader a, b;
		a.fail_at = b.fail_at = fail_at;
		a.mutate = b.mutate = true;
		Check(EvaluateSequence(original, a, true, false) == EvaluateSequence(compiled, b, true, false) &&
		          a.calls == b.calls && a.events == b.events && a.user == b.user,
		      "stack-budget fallback reordered/repeated reads or lost a result");
		Check(b.calls == (fail_at ? 7u : 14u), "deep boundary fixture missed the fallback path");
	}
}

void TestArithmeticAndLimits() {
	for (const auto opcode: {ValueOpcode::IAdd32, ValueOpcode::IAdd64, ValueOpcode::ISub32,
	     ValueOpcode::ISub64, ValueOpcode::IMul32, ValueOpcode::IMul64, ValueOpcode::UMulHi,
	     ValueOpcode::UMin32, ValueOpcode::UMax32, ValueOpcode::BitwiseAnd32, ValueOpcode::BitwiseAnd64,
	     ValueOpcode::BitwiseOr32, ValueOpcode::BitwiseXor32, ValueOpcode::ShiftLeftLogical32,
	     ValueOpcode::ShiftLeftLogical64, ValueOpcode::ShiftRightLogical32, ValueOpcode::ShiftRightLogical64,
	     ValueOpcode::ShiftRightArithmetic32, ValueOpcode::ShiftRightArithmetic64, ValueOpcode::IEqual32,
	     ValueOpcode::IEqual64, ValueOpcode::INotEqual32, ValueOpcode::INotEqual64,
	     ValueOpcode::UGreaterThan32, ValueOpcode::SGreaterThanEqual32, ValueOpcode::LogicalXor}) {
		for (const uint32_t value: {0u, 1u, 31u, 32u, 63u, 0x80000000u, UINT32_MAX}) {
			const auto make = [&](bool arithmetic) {
				Fixture f;
				const auto a = f.Emit(ValueOpcode::CompositeConstructU64, {f.User(2), Value(0x80000000u)});
				const auto b = f.Add(f.User(2), Value(1u));
				const auto result = f.Emit(opcode, {a, b});
				f.results = {result, f.Emit(ValueOpcode::CompositeExtractU64, {result, Value(1u)})};
				f.Seal(arithmetic);
				return f;
			};
			auto original = make(false), compiled = make(true);
			Reader a, b;
			a.user[2] = b.user[2] = value;
			Check(EvaluateSequence(original, a, true, false) == EvaluateSequence(compiled, b, true, false),
			      "integer operation changed bits or memo");
		}
	}
	for (const auto opcode: {ValueOpcode::BitFieldUExtract, ValueOpcode::BitFieldSExtract,
	     ValueOpcode::BitFieldInsert}) for (const uint32_t offset: {0u, 1u, 31u, 32u, 33u})
		for (const uint32_t width: {0u, 1u, 31u, 32u, 33u}) {
			const auto make = [&](bool arithmetic) {
				Fixture f;
				const auto input = f.Add(f.User(2), Value(0x80000000u));
				const auto bits = opcode == ValueOpcode::BitFieldInsert
				    ? f.Emit(opcode, {input, Value(UINT32_MAX), Value(offset), Value(width)})
				    : f.Emit(opcode, {input, Value(offset), Value(width)});
				f.results = {f.Add(bits, Value(1u))};
				f.Seal(arithmetic);
				return f;
			};
			auto original = make(false), compiled = make(true);
			Reader a, b;
			Check(EvaluateSequence(original, a, true, false) == EvaluateSequence(compiled, b, true, false),
			      "bitfield boundary or arithmetic failure changed the result/memo");
		}
	for (const uint32_t count: {1u, 2u, 64u, 65u, 1025u}) {
		const auto make = [&](bool arithmetic) {
			Fixture f;
			auto value = f.User(2);
			for (uint32_t i = 0; i < count; ++i) value = f.Add(value, Value(i));
			f.results = {value};
			f.Seal(arithmetic);
			return f;
		};
		auto original = make(false), compiled = make(true);
		Reader a, b;
		Check(EvaluateSequence(original, a, true, false) == EvaluateSequence(compiled, b, true, false),
		      "preparation limit changed an evaluable expression");
		if (count == 1 || count > SrtArithmeticProgram::MaxNodes)
			Check(compiled.plan.srt_arithmetic.nodes.empty(), "trivial or oversized plan was retained");
	}
	for (const bool boundary: {false, true}) for (const uint32_t branch: {0u, 1u}) {
		const auto make = [&](bool arithmetic) {
			Fixture f;
			const auto a = f.Add(f.User(2), Value(1u));
			const auto b = f.Add(a, Value(2u));
			a.Instruction()->SetArg(0, boundary
			    ? f.Emit(ValueOpcode::SelectU32, {f.User(3), b, Value(0u)}) : b);
			// Keep another valid region installed while the cyclic component is
			// rejected or reenters through an opaque select.
			f.results = {f.Add(f.Add(f.User(2), Value(3u)), Value(4u)), b};
			f.Seal(arithmetic);
			return f;
		};
		auto original = make(false), compiled = make(true);
		Reader a, b;
		a.user[3] = b.user[3] = branch;
		Check(EvaluateSequence(original, a, true, false) == EvaluateSequence(compiled, b, true, false),
		      "cycle rejection or visiting-node reentry changed unknown propagation");
	}
	Fixture oversized;
	oversized.results = {oversized.Add(oversized.Add(oversized.User(2), Value(1u)), Value(2u))};
	while (oversized.plan.value_storage.size() <= SrtArithmeticProgram::MaxSlots)
		(void)oversized.User(0);
	oversized.Seal();
	Check(oversized.plan.srt_arithmetic.nodes.empty(), "slot budget did not preserve fallback");
	// New UD/read recipes cannot consume the budget of a valid 802 arithmetic
	// program. Only the extension is rejected when these nodes exceed MaxNodes.
	Fixture crowded;
	auto root = crowded.User(2);
	for (uint32_t i = 0; i < 32; ++i) root = crowded.Add(root, Value(i));
	for (uint32_t i = 0; i < 1000; ++i) (void)crowded.User(0);
	crowded.results = {root};
	crowded.Seal();
	Check(crowded.plan.srt_arithmetic.nodes.size() == 32 &&
	          crowded.plan.srt_arithmetic.Root(root.Instruction()->EvaluationIndex(
	              crowded.plan.evaluation_value_count)) != SrtArithmeticProgram::NoNode,
	      "scalar extension evicted an existing pure program at its node budget");
	Reader crowded_reader;
	const auto crowded_result = EvaluateSequence(crowded, crowded_reader, true, false);
	Check(crowded_result.values == std::vector<std::pair<bool, uint32_t>>{{true, 499u}},
	      "pure budget fallback changed an arithmetic value");
}

// Loads, address arithmetic and descriptor assembly are exercised together.
// Every draw changes current inputs; nothing in the test reuses stale bytes.
Fixture ScalarFixture(bool compiled, uint32_t leaves, uint32_t levels, bool select, bool clean) {
	Fixture f;
	const auto user = f.User(0);
	const auto dynamic = f.Emit(ValueOpcode::ShiftLeftLogical32,
	    {f.Emit(ValueOpcode::BitwiseAnd32, {f.User(2), Value(31u)}), Value(2u)});
	const auto carry = f.Emit(ValueOpcode::IAddCarry32, {user, dynamic});
	const auto low = f.Emit(ValueOpcode::CompositeExtractU32x2, {carry, Value(0u)});
	const auto high = f.Emit(ValueOpcode::CompositeExtractU32x2, {carry, Value(1u)});
	const auto packed = f.Emit(ValueOpcode::CompositeConstructU64, {low, high});
	const auto base = f.Emit(ValueOpcode::CompositeExtractU64, {packed, Value(0u)});
	const auto shared = f.Read(base);
	for (uint32_t i = 0; i < leaves; ++i) {
		auto value = shared;
		for (uint32_t j = 0; j < levels; ++j) {
			auto offset = f.Add(dynamic, Value(i * 64u + j * 4u));
			if (select && j == 0) offset = f.Emit(ValueOpcode::SelectU32,
			    {f.User(3), offset, f.Add(offset, Value(8u))});
			value = f.Read(f.Add(value, offset), clean && ((i + j) % 3u == 0));
		}
		f.plan.srt_reads.push_back({value, i});
		if (i % 16u == 0) {
			DescriptorSource source;
			source.dwords = {f.Emit(ValueOpcode::BitwiseAnd32, {value, Value(0xfffffffcu)}),
			                 Value(0u), Value(64u), Value(0u)};
			source.dword_count = 4;
			const auto source_index = static_cast<uint32_t>(f.plan.descriptor_sources.size());
			f.plan.descriptor_sources.push_back(source);
			f.plan.info.buffers.push_back({.source = source_index});
		}
	}
	f.plan.requires_specialization_memory = clean || select;
	f.plan.capture_specialization_reads = clean;
	f.Seal(compiled);
	return f;
}

void TestScalarRecipes() {
	uint64_t calls = 0, comparisons = 0;
	for (const bool select: {false, true}) for (const bool clean: {false, true})
		for (const uint32_t leaves: {1u, 8u, 32u}) {
			auto original = ScalarFixture(false, leaves, 3, select, clean);
			auto compiled = ScalarFixture(true, leaves, 3, select, clean);
			for (uint32_t draw = 0; draw < 40; ++draw) {
				Reader a, b;
				a.user[0] = b.user[0] = 0x100000u + draw * 4096u;
				a.user[2] = b.user[2] = draw;
				a.user[3] = b.user[3] = draw & 1u;
				a.mutate = b.mutate = true;
				a.fail_at = b.fail_at = draw % 5 == 1 ? 1u : draw % 5 == 2 ? leaves * 3u : 0u;
				a.unmapped_every = b.unmapped_every = draw % 5 == 3 ? 3u : 0u;
				a.zero_words = b.zero_words = draw % 5 == 4;
				ResourceSnapshot sa, sb;
				ResourceSpecialization va, vb;
				const bool oka = MaterializeResources(original.plan, a.Runtime(), sa, va);
				const bool okb = MaterializeResources(compiled.plan, b.Runtime(), sb, vb);
				Check(oka == okb && SameSnapshot(sa, sb) && va == vb && a.events == b.events &&
				          a.calls == b.calls && a.user == b.user && a.mapped_calls == b.mapped_calls,
				      "scalar recipe changed whole materialization, current bytes, failure or callback order");
				calls += b.calls;
				++comparisons;
			}
		}
	std::printf("Scalar recipes: comparisons=%llu callbacks=%llu (cold/warm, branches, strict, late failure, valid zero, unmapped)\n",
	    static_cast<unsigned long long>(comparisons), static_cast<unsigned long long>(calls));
}

void TestScalarPhiAndMissing() {
	const auto make = [](bool compiled, bool cycle) {
		Fixture f;
		const auto left = f.Read(f.Add(f.User(0), Value(16u)));
		const auto right = f.Read(f.Add(f.User(0), Value(32u)));
		const auto phi = f.Emit(ValueOpcode::Phi);
		phi.Instruction()->SetFlags(Type::U32);
		phi.Instruction()->AddPhiOperand(nullptr, left);
		phi.Instruction()->AddPhiOperand(nullptr, cycle ? f.Add(phi, Value(1u)) : right);
		f.plan.control_phi_predecessors[phi.Instruction()] = {1, 2};
		const auto final = f.Read(f.Add(phi, f.Add(f.User(2), Value(4u))));
		f.plan.srt_reads = {{final, 0}};
		f.plan.control_flow.resize(4);
		f.plan.control_flow[0] = {.condition = f.User(3), .successors = {1, 2}};
		f.plan.control_flow[1].successors = {3};
		f.plan.control_flow[2].successors = {3};
		f.plan.control_flow[3].srt_reads = {0};
		f.results = {final};
		f.Seal(compiled);
		return f;
	};
	for (const bool cycle: {false, true}) for (const uint32_t branch: {0u, 1u})
		for (const uint32_t count: {0u, 1u, 3u, 4u}) {
			auto original = make(false, cycle), compiled = make(true, cycle);
			Reader a, b;
			a.user[3] = b.user[3] = branch;
			a.mutate = b.mutate = true;
			auto ra = a.Runtime(), rb = b.Runtime();
			ra.user_data = ra.user_data.first(count);
			rb.user_data = rb.user_data.first(count);
			ResourceSnapshot sa, sb;
			ResourceSpecialization va, vb;
			Reader::current = &a;
			const bool oka = MaterializeResources(original.plan, ra, sa, va);
			Reader::current = &b;
			const bool okb = MaterializeResources(compiled.plan, rb, sb, vb);
			Check(oka == okb && SameSnapshot(sa, sb) && va == vb && a.events == b.events &&
			          a.calls == b.calls && a.user == b.user,
			      "Phi reachability, cycles or missing userdata changed");
		}
}

void Benchmark() {
	using Clock = std::chrono::steady_clock;
	constexpr uint32_t Draws = 120000;
	for (const bool shared: {false, true}) {
		auto original = AddressFixture(false, shared), compiled = AddressFixture(true, shared);
		const auto prepare_begin = Clock::now();
		for (uint32_t i = 0; i < 100; ++i) CompileSrtArithmeticProgram(compiled.plan);
		const auto prepare_us = std::chrono::duration<double, std::micro>(Clock::now() - prepare_begin).count() / 100;
		const auto run = [&](Fixture& f) {
			Reader reader;
			reader.log = false;
			auto runtime = reader.Runtime();
			ResourceSnapshot snapshot;
			ResourceSpecialization specialization;
			uint64_t checksum = 0;
			const auto begin = Clock::now();
			for (uint32_t i = 0; i < Draws; ++i) {
				// Every refresh is a materialization miss with a rotating table and
				// different descriptor inputs, not repeated cache-hit arithmetic.
				reader.user[0] = 0x100000u + (i % 7u) * 4096u;
				reader.user[2] = i;
				Check(MaterializeResources(f.plan, runtime, snapshot, specialization), "benchmark materialization failed");
				checksum += snapshot.buffers[0].dwords[0];
			}
			return std::pair(std::chrono::duration<double, std::milli>(Clock::now() - begin).count(), checksum);
		};
		(void)run(original); (void)run(compiled);
		std::array<double, 7> baseline {}, candidate {};
		for (size_t i = 0; i < baseline.size(); ++i) {
			const auto a = run(i % 2 ? compiled : original);
			const auto b = run(i % 2 ? original : compiled);
			Check(a.second == b.second, "benchmark checksum differs");
			baseline[i] = i % 2 ? b.first : a.first;
			candidate[i] = i % 2 ? a.first : b.first;
		}
		std::sort(baseline.begin(), baseline.end());
		std::sort(candidate.begin(), candidate.end());
		std::printf("SRT benchmark %s: draws=%u original_ms=%.3f compiled_ms=%.3f ratio=%.4f allocated_bytes=%zu inline_bytes=%zu nodes=%zu prepare_us=%.2f\n",
		    shared ? "shared" : "addresses", Draws, baseline[3], candidate[3], candidate[3] / baseline[3],
		    compiled.plan.srt_arithmetic.AllocatedBytes(), sizeof(SrtArithmeticProgram),
		    compiled.plan.srt_arithmetic.nodes.size(), prepare_us);
	}
}

} // namespace

namespace Common {
int DbgExitHandler(const char*, int, std::string_view) { std::abort(); }
int DbgExitHandler(const char*, int, fmt::text_style, std::string_view) { std::abort(); }
int DbgExitIfHandler(const char*, const char*, int) { return 1; }
void DbgExit(int) { std::abort(); }
} // namespace Common

int main(int argc, char** argv) {
	TestMaterialization();
	TestPrefixAndReentry();
	TestControlAndActiveMask();
	TestReentryBudget();
	TestArithmeticAndLimits();
	TestScalarRecipes();
	TestScalarPhiAndMissing();
	std::puts("SrtArithmeticProgramTests: all cases passed");
	if (argc > 1 && std::string_view(argv[1]) == "--benchmark") Benchmark();
	return 0;
}

// The same focused typed-IR linkage as ResourceMaterializationTests, without
// importing its test main or the multi-megabyte shader compilation test file.
#include "graphics/shader/recompiler/ir/Block.cpp"
#include "graphics/shader/recompiler/ir/Program.cpp"
#include "graphics/shader/recompiler/ir/Type.cpp"
#include "graphics/shader/recompiler/ir/Value.cpp"
#include "graphics/shader/recompiler/ir/opcodes/ValueOpcodes.cpp"
