#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// One plan-owned serial path. Only structure is retained. A guard result of -1
// means unknown and follows every successor in the walker's original LIFO order.
struct SrtPathReplay {
	struct Descriptor {
		std::array<uint32_t, 8> operands{};
		uint8_t constants = 0;
		bool recorded = false;
	};
	std::vector<Descriptor> descriptors;

	struct Guard { uint32_t block; int choice; };
	std::vector<Guard> guards;
	std::vector<uint8_t> reached;
	std::vector<uint8_t> active;
	std::vector<uint32_t> slots;
	bool ready = false;
	bool invariant_guards_compiled = false;
	std::vector<uint8_t> invariant_guards;

	template<class Blocks, class Decide>
	bool Update(const Blocks& blocks, Decide decide, std::vector<uint32_t>& pending) {
		std::size_t checked = 0;
		int changed_choice = -1;
		if (ready) {
			for (; checked < guards.size(); ++checked) {
				changed_choice = decide(guards[checked].block);
				if (changed_choice != guards[checked].choice) break;
			}
			if (checked == guards.size()) return true;
		}
		// Rebuild through the first changed guard using decisions already made
		// this walk. No reader is called twice when a branch changes.
		const std::size_t prefix = ready ? checked + 1 : 0;
		if (ready) guards[checked].choice = changed_choice;
		guards.resize(prefix);
		std::size_t position = 0;
		reached.assign(blocks.size(), 0);
		pending.clear();
		pending.push_back(0);
		while (!pending.empty()) {
			const auto index = pending.back();
			pending.pop_back();
			if (reached.at(index)) continue;
			reached[index] = 1;
			const auto& block = blocks[index];
			int choice = -1;
			if (!block.condition.IsEmpty()) {
				if (position < prefix) {
					choice = guards[position].choice;
				} else {
					choice = decide(index);
					guards.push_back({index, choice});
				}
				++position;
			}
			if (choice >= 0) pending.push_back(block.successors[choice]);
			else pending.insert(pending.end(), block.successors.begin(), block.successors.end());
		}
		ready = true;
		return false;
	}
};
}
