/*
obs-asio
Copyright (C) 2026 Talimere and contributors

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

/* SampleRing with a writer thread and reader threads running at the same time, as in
 * the plugin (ASIO callback thread vs reader thread). Every sample encodes its block
 * number, position and channel, so a reader can tell a torn or misplaced block from a
 * good one. The checks don't depend on timing: drops are allowed (and expected when
 * readers fall behind), but every block must be either delivered intact or counted as
 * dropped, in order. */

#include "test-framework.hpp"
#include "ring.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace obs_asio;

namespace {

constexpr int kChannels = 4;
constexpr int kCapacity = 32;
constexpr uint64_t kBlocks = 100000; // values stay below 2^24, exact in a float
// Paced writes sleep, and on Windows a short sleep can last a timer tick (~15 ms).
constexpr uint64_t kPacedBlocks = 1600;

float sampleValue(uint64_t block, int k, int ch)
{
	return (float)(((block * kCapacity + (uint64_t)k) * kChannels) + (uint64_t)ch);
}

struct ReaderResult {
	uint64_t delivered = 0;
	uint64_t dropped = 0;
	uint64_t first = 0; // first block number delivered
	uint64_t last = 0;  // last block number delivered
	uint64_t bad = 0;   // torn, misplaced or out of order
};

// Reads until the writer is done and the ring is drained. pace: sleep between reads
// (a slow reader drops blocks; a fast one shouldn't need to).
ReaderResult runReader(const SampleRing &ring, const std::atomic<bool> &writer_done, std::chrono::microseconds pace)
{
	ReaderResult result;
	RingCursor cursor;
	std::vector<float> copy((size_t)kChannels * kCapacity);
	bool have_last = false;
	uint64_t accounted_dropped = 0;

	auto read_once = [&] {
		ring.read(
			cursor,
			[&](const RingBlock &block) {
				for (int ch = 0; ch < block.channels; ch++)
					for (uint32_t k = 0; k < block.frames; k++)
						copy[(size_t)ch * kCapacity + k] = block.channel(ch)[k];
			},
			[&](const RingBlock &block) {
				const auto number = (uint64_t)copy[0] / (kCapacity * kChannels);
				bool intact = block.frames == (uint32_t)kCapacity && block.channels == kChannels;
				for (int ch = 0; intact && ch < kChannels; ch++)
					for (int k = 0; intact && k < kCapacity; k++)
						intact = copy[(size_t)ch * kCapacity + (size_t)k] ==
							 sampleValue(number, k, ch);
				if (!intact)
					result.bad++;

				// In order, and every block between the last one and this one was dropped
				if (have_last) {
					const uint64_t skipped = cursor.dropped - accounted_dropped;
					if (number != result.last + 1 + skipped)
						result.bad++;
				} else {
					result.first = number;
				}
				accounted_dropped = cursor.dropped;
				result.last = number;
				have_last = true;
				result.delivered++;
			});
	};

	while (!writer_done.load()) {
		read_once();
		if (pace.count() > 0)
			std::this_thread::sleep_for(pace);
		else
			std::this_thread::yield();
	}
	read_once();
	result.dropped = cursor.dropped;
	return result;
}

void runWriter(SampleRing &ring, uint64_t blocks, std::chrono::microseconds pace_every_16)
{
	std::vector<std::vector<float>> data(kChannels, std::vector<float>(kCapacity));
	std::vector<const float *> pointers;
	for (auto &channel : data)
		pointers.push_back(channel.data());

	for (uint64_t block = 0; block < blocks; block++) {
		for (int ch = 0; ch < kChannels; ch++)
			for (int k = 0; k < kCapacity; k++)
				data[(size_t)ch][(size_t)k] = sampleValue(block, k, ch);
		ring.write(pointers.data(), kChannels, kCapacity, block);
		if (pace_every_16.count() > 0 && block % 16 == 0)
			std::this_thread::sleep_for(pace_every_16);
	}
}

void checkReader(const ReaderResult &r, uint64_t blocks)
{
	CHECK(r.bad == 0);
	CHECK(r.delivered > 0);
	// Everything from the first block delivered to the last one written is accounted for:
	// delivered, or dropped (some drops can come before the first delivery).
	CHECK(r.last == blocks - 1);
	CHECK(r.delivered + r.dropped >= blocks - r.first);
}

} // namespace

TEST_CASE(stress_concurrent_readers_get_intact_blocks_in_order)
{
	SampleRing ring;
	ring.configure(kChannels, kCapacity, 8, 48000);

	std::atomic<bool> done{false};
	ReaderResult fast, slow, mid;
	std::thread fast_reader([&] { fast = runReader(ring, done, std::chrono::microseconds(0)); });
	std::thread slow_reader([&] { slow = runReader(ring, done, std::chrono::microseconds(500)); });
	std::thread mid_reader([&] { mid = runReader(ring, done, std::chrono::microseconds(50)); });

	// Let the readers sync before the first block, then write as fast as possible.
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	runWriter(ring, kBlocks, std::chrono::microseconds(0));
	done = true;
	fast_reader.join();
	slow_reader.join();
	mid_reader.join();

	checkReader(fast, kBlocks);
	checkReader(slow, kBlocks);
	checkReader(mid, kBlocks);
	CHECK(slow.dropped > 0); // it can't keep up with an unpaced writer
}

TEST_CASE(stress_paced_writer_with_reader)
{
	SampleRing ring;
	ring.configure(kChannels, kCapacity, 16, 48000);

	std::atomic<bool> done{false};
	ReaderResult reader;
	std::thread reader_thread([&] { reader = runReader(ring, done, std::chrono::microseconds(0)); });

	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	runWriter(ring, kPacedBlocks, std::chrono::microseconds(100));
	done = true;
	reader_thread.join();

	checkReader(reader, kPacedBlocks);
}
