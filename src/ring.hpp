/*
obs-asio
Copyright (C) 2019-2026 Andersama <anderson.john.alexander@gmail.com>,
pkv <pkv.stream@gmail.com> and contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#pragma once

/* The audio path between an ASIO callback and the OBS sources that read it, with no OBS
 * or JUCE dependency so it can be tested on its own (tests/).
 *
 * SampleRing: one writer (the ASIO callback) and any number of readers, each with its
 * own RingCursor.
 *
 * write_count counts the blocks written since the ring was created; block c lives in
 * slot c % slot_count(). The writer fills slot c while writing_count == c, then publishes
 * write_count = c + 1. It never locks or allocates. A reader copies a block out and then
 * checks writing_count: if the writer has meanwhile started on that slot's next use, the
 * copy may be torn and is dropped. A reader that falls more than slot_count() - 1 blocks
 * behind skips to the oldest block the ring still holds. Dropped blocks are counted in
 * the cursor.
 *
 * configure() reallocates the slots. The caller must make sure it never runs at the same
 * time as write() or read() (in the plugin: the callback isn't running while JUCE calls
 * audioDeviceAboutToStart, and readers hold the device's mutex).
 */

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace obs_asio {

// For each device input channel, its index among the channels the callback receives
// (only the open ones, in order), or -1 if that input isn't open.
inline std::vector<int> make_channel_index(const std::vector<bool> &open_inputs)
{
	std::vector<int> index(open_inputs.size(), -1);
	int next = 0;
	for (size_t i = 0; i < open_inputs.size(); i++)
		if (open_inputs[i])
			index[i] = next++;
	return index;
}

// One block as a reader sees it. samples is only valid inside the read() copy callback.
struct RingBlock {
	const float *samples = nullptr; // channels planes of capacity samples
	int channels = 0;
	int capacity = 0;
	uint32_t frames = 0;
	uint32_t sample_rate = 0;
	uint64_t timestamp = 0; // of the block's first sample, in ns

	const float *channel(int i) const { return samples + (size_t)i * (size_t)capacity; }
};

// A reader's position in a SampleRing
struct RingCursor {
	uint64_t next = 0;    // next block to read
	bool synced = false;  // false: start at the next block written
	uint64_t dropped = 0; // blocks skipped (late) or torn
};

class SampleRing {
public:
	// Sets the layout and clears the ring. Readers continue with the next block written.
	// Not concurrent with write() or read().
	void configure(int channels, int capacity, size_t slot_count, uint32_t sample_rate)
	{
		channels_ = std::max(0, channels);
		capacity_ = std::max(1, capacity);
		sample_rate_ = sample_rate;
		slots_.assign(std::max<size_t>(2, slot_count), Slot{});
		for (auto &slot : slots_)
			slot.samples.assign((size_t)channels_ * (size_t)capacity_, 0.0f);
		start_count_ = write_count_.load(std::memory_order_relaxed);
	}

	int channels() const { return channels_; }
	int capacity() const { return capacity_; }
	size_t slot_count() const { return slots_.size(); }
	uint32_t sample_rate() const { return sample_rate_; }

	// Writer. input has num_inputs channels of num_samples samples (null: silence); channels
	// beyond channels() are ignored, missing ones are silent. A call larger than capacity()
	// fills several blocks. timestamp_ns is the time of the first sample.
	void write(const float *const *input, int num_inputs, int num_samples, uint64_t timestamp_ns)
	{
		if (slots_.empty() || num_samples <= 0 || sample_rate_ == 0)
			return;

		const int copied = std::min(std::max(num_inputs, 0), channels_);

		for (int offset = 0; offset < num_samples;) {
			const int frames = std::min(num_samples - offset, capacity_);
			const uint64_t count = write_count_.load(std::memory_order_relaxed);

			writing_count_.store(count, std::memory_order_relaxed);
			std::atomic_thread_fence(std::memory_order_release);

			Slot &slot = slots_[count % slots_.size()];
			for (int ch = 0; ch < channels_; ch++) {
				float *dest = slot.samples.data() + (size_t)ch * (size_t)capacity_;
				if (ch < copied && input[ch])
					std::memcpy(dest, input[ch] + offset, (size_t)frames * sizeof(float));
				else
					std::fill(dest, dest + frames, 0.0f);
			}
			slot.frames = (uint32_t)frames;
			slot.sample_rate = sample_rate_;
			slot.timestamp = timestamp_ns + (uint64_t)offset * 1000000000ULL / sample_rate_;

			write_count_.store(count + 1, std::memory_order_release);
			offset += frames;
		}
	}

	// Reader. For each block the cursor hasn't read, copy(const RingBlock &) copies what it
	// needs out of block.samples; then, unless the block was overwritten meanwhile,
	// emit(const RingBlock &) is called (without samples: use the copy).
	template<typename Copy, typename Emit> void read(RingCursor &cursor, Copy &&copy, Emit &&emit) const
	{
		const uint64_t n = slots_.size();
		if (n == 0)
			return;

		const uint64_t written = write_count_.load(std::memory_order_acquire);

		if (!cursor.synced || cursor.next < start_count_) {
			cursor.next = std::max(start_count_, written);
			cursor.synced = true;
		}
		// Block written - n may be being overwritten; skip what the ring no longer holds.
		if (written - cursor.next > n - 1) {
			const uint64_t oldest = written - (n - 1);
			cursor.dropped += oldest - cursor.next;
			cursor.next = oldest;
		}

		for (; cursor.next < written; cursor.next++) {
			const Slot &slot = slots_[cursor.next % n];
			RingBlock block;
			block.samples = slot.samples.data();
			block.channels = channels_;
			block.capacity = capacity_;
			block.frames = std::min(slot.frames, (uint32_t)capacity_);
			block.sample_rate = slot.sample_rate;
			block.timestamp = slot.timestamp;

			copy(static_cast<const RingBlock &>(block));

			// If the writer started reusing this slot while it was copied, drop the block.
			std::atomic_thread_fence(std::memory_order_acquire);
			if (writing_count_.load(std::memory_order_relaxed) >= cursor.next + n) {
				cursor.dropped++;
				continue;
			}
			if (block.frames == 0 || block.sample_rate == 0)
				continue;

			block.samples = nullptr;
			emit(static_cast<const RingBlock &>(block));
		}
	}

private:
	struct Slot {
		std::vector<float> samples;
		uint32_t frames = 0;
		uint32_t sample_rate = 0;
		uint64_t timestamp = 0;
	};

	std::vector<Slot> slots_;
	int channels_ = 0;
	int capacity_ = 1;
	uint32_t sample_rate_ = 0;
	uint64_t start_count_ = 0;

	std::atomic<uint64_t> write_count_{0};
	std::atomic<uint64_t> writing_count_{0};
};

// Copies a block into an OBS source's planes: plane i (of planes, each plane_capacity
// samples long) gets device input route[i], or silence if route[i] is -1 or that input
// isn't open. channel_index comes from make_channel_index().
inline void route_block(const RingBlock &block, const int *route, int planes, const std::vector<int> &channel_index,
			float *out, size_t plane_capacity)
{
	const size_t frames = std::min((size_t)block.frames, plane_capacity);
	for (int i = 0; i < planes; i++) {
		float *dest = out + (size_t)i * plane_capacity;
		const int input = route[i];
		int index = -1;
		if (input >= 0 && (size_t)input < channel_index.size())
			index = channel_index[(size_t)input];
		if (index >= 0 && index < block.channels)
			std::memcpy(dest, block.channel(index), frames * sizeof(float));
		else
			std::fill(dest, dest + frames, 0.0f);
	}
}

} // namespace obs_asio
