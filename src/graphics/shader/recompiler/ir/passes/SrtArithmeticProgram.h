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
		const Inst* instruction = nullptr;
		std::array<Operand, 4> operands {};
		uint32_t memo = 0;
		uint8_t arity = 0;
		uint8_t depth = 0;
	};
	// Only roots with at least two pure operations are installed here. Shared
	// children remain separate nodes and retain their normal memo semantics.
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
