#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

class Inst;
struct ResourcePlan;

// Immutable operand decoding only. Values, failures and in-progress nodes still
// belong to the walker's ordinary EvaluationContext; no guest bytes are retained.
struct SrtArithmeticProgram {
	static constexpr uint16_t NoNode = UINT16_MAX;
	static constexpr uint16_t Boundary = NoNode - 1;
	static constexpr uint16_t Immediate = NoNode - 2;
	static constexpr uint32_t MaxSlots = 4096;
	static constexpr uint32_t MaxNodes = 1024;
	static constexpr uint32_t MaxDepth = 64;
	static constexpr uint8_t MaxReentry = 4;
	static_assert(MaxNodes < Immediate && MaxDepth < UINT8_MAX);

	struct Operand {
		union {
			uint64_t immediate = 0;
			const Inst* instruction;
		};
		uint16_t node = Immediate;
	};
	struct Node {
		enum class Kind : uint8_t { Arithmetic, UserData, ShaderBase, AddressRead,
		                            PackedExtract, CarryExtract, Alias, Invalid };
		const Inst* instruction = nullptr;
		std::array<Operand, 4> operands {};
		uint32_t memo = 0;
		uint8_t arity = 0;
		uint8_t depth = 0;
		Kind kind = Kind::Arithmetic;
		uint8_t benefit = 0;
	};
	// Reads keep the original coherent callback and memo. Only their immutable
	// address decoding is compiled. Conditional/EXEC/Phi nodes remain ordinary
	// evaluator boundaries, so no speculative reader can run ahead of its guard.
	// Only roots eliminating at least two decoding steps are installed here.
	std::vector<uint16_t> roots;
	std::vector<Node> nodes;

	[[nodiscard]] uint16_t Root(uint32_t slot) const {
		return slot < roots.size() ? roots[slot] : NoNode;
	}
	[[nodiscard]] size_t AllocatedBytes() const {
		return roots.capacity() * sizeof(uint16_t) + nodes.capacity() * sizeof(Node);
	}
};

// Oversized, cyclic or unsupported regions keep the original evaluator. All
// limits are checked while preparing the immutable plan, never after a read.
void CompileSrtArithmeticProgram(ResourcePlan& program);

} // namespace Libs::Graphics::ShaderRecompiler::IR
