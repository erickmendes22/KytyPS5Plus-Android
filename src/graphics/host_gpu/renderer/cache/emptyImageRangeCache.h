#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace Libs::Graphics {

// Exact negative geometry proofs, never image-content/dirty-state results.
// The caller owns synchronization: admit only after inspecting every registered
// overlapping image under the topology lock, using the epoch captured BEFORE
// that inspection. TextureCache supplies a globally unique registration epoch,
// so destruction/reconstruction at the same owner address cannot revive a hint.
// Keep this cache thread-local; no shared writes or per-query counters are needed.
class EmptyImageRangeCache {
public:
	static constexpr uint64_t MaxSize = 64;
	enum class Observation { First, Repeated, Empty };
	[[nodiscard]] static constexpr bool Cacheable(uint64_t address, uint64_t size) noexcept {
		return address != 0 && size != 0 && size <= MaxSize &&
		       size <= std::numeric_limits<uint64_t>::max() - address;
	}

	[[nodiscard]] bool Contains(const void* owner, uint64_t epoch,
	                            uint64_t address, uint64_t size) const noexcept {
		if (owner == nullptr || epoch == 0 || !Cacheable(address, size)) return false;
		const auto& entry = m_entries[Slot(address, size)];
		return entry.state == State::Empty && entry.owner == owner && entry.epoch == epoch &&
		       entry.address == address && entry.size == size;
	}

	// Publication normally skips clean images. Require repetition before paying
	// for a geometric proof there; cold/colliding requests keep the old scan.
	// An observation is NOT a proof and can never satisfy Contains().
	[[nodiscard]] Observation Observe(const void* owner, uint64_t epoch,
	                                  uint64_t address, uint64_t size) noexcept {
		if (owner == nullptr || epoch == 0 || !Cacheable(address, size)) return Observation::First;
		auto& entry = m_entries[Slot(address, size)];
		if (entry.owner == owner && entry.epoch == epoch &&
		    entry.address == address && entry.size == size) {
			return entry.state == State::Empty ? Observation::Empty :
			       entry.state == State::Observed ? Observation::Repeated : Observation::First;
		}
		entry = {owner, epoch, address, static_cast<uint8_t>(size), State::Observed};
		return Observation::First;
	}

	void Remember(const void* owner, uint64_t epoch, uint64_t address, uint64_t size) noexcept {
		if (owner == nullptr || epoch == 0 || !Cacheable(address, size)) return;
		m_entries[Slot(address, size)] = {owner, epoch, address, static_cast<uint8_t>(size), State::Empty};
	}

	// A failed geometric proof need not be retried while topology is unchanged.
	// This suppresses admission work only; callers still perform their normal
	// overlap/publication query, and an unrelated colliding key can replace it.
	void Decline(const void* owner, uint64_t epoch, uint64_t address, uint64_t size) noexcept {
		if (!Cacheable(address, size)) return;
		auto& entry = m_entries[Slot(address, size)];
		if (entry.owner == owner && entry.epoch == epoch &&
		    entry.address == address && entry.size == size) entry.state = State::Occupied;
	}

private:
	enum class State : uint8_t { Observed, Empty, Occupied };
	struct Entry {
		const void* owner = nullptr;
		uint64_t epoch = 0, address = 0;
		uint8_t size = 0;
		State state = State::Observed;
	};
	static constexpr std::size_t Slot(uint64_t address, uint64_t size) noexcept {
		const uint64_t word = address >> 2u;
		return (word ^ (word >> 6u) ^ (word >> 18u) ^ size) & 63u;
	}
	std::array<Entry, 64> m_entries {};
};

} // namespace Libs::Graphics
