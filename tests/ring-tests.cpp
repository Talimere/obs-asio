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

/* SampleRing, make_channel_index and route_block, single-threaded. */

#include "test-framework.hpp"
#include "ring.hpp"

#include <cstdint>
#include <vector>

using namespace obs_asio;

namespace {

constexpr uint32_t kRate = 48000;

// A block as delivered to a reader: its metadata and a copy of every channel
struct Delivered {
	uint32_t frames = 0;
	uint32_t sample_rate = 0;
	uint64_t timestamp = 0;
	std::vector<std::vector<float>> channels;
};

// Reads everything new for the cursor.
std::vector<Delivered> readAll(const SampleRing &ring, RingCursor &cursor)
{
	std::vector<Delivered> result;
	std::vector<std::vector<float>> copied;
	ring.read(
		cursor,
		[&](const RingBlock &block) {
			copied.assign((size_t)block.channels, {});
			for (int ch = 0; ch < block.channels; ch++)
				copied[(size_t)ch].assign(block.channel(ch), block.channel(ch) + block.frames);
		},
		[&](const RingBlock &block) {
			Delivered d;
			d.frames = block.frames;
			d.sample_rate = block.sample_rate;
			d.timestamp = block.timestamp;
			d.channels = copied;
			result.push_back(d);
		});
	return result;
}

// Writes one callback: channel ch, sample k = first + 100 * ch + k
void writeRamp(SampleRing &ring, int channels, int frames, float first, uint64_t timestamp = 0)
{
	std::vector<std::vector<float>> data((size_t)channels, std::vector<float>((size_t)frames));
	std::vector<const float *> pointers;
	for (int ch = 0; ch < channels; ch++) {
		for (int k = 0; k < frames; k++)
			data[(size_t)ch][(size_t)k] = first + 100.0f * (float)ch + (float)k;
		pointers.push_back(data[(size_t)ch].data());
	}
	ring.write(pointers.data(), channels, frames, timestamp);
}

// Syncs a new cursor (the first read only positions it).
RingCursor syncedCursor(const SampleRing &ring)
{
	RingCursor cursor;
	CHECK(readAll(ring, cursor).empty());
	CHECK(cursor.synced);
	return cursor;
}

} // namespace

TEST_CASE(channel_index_numbers_open_inputs_in_order)
{
	const std::vector<int> index = make_channel_index({true, false, true, true});
	REQUIRE(index.size() == 4);
	CHECK(index[0] == 0);
	CHECK(index[1] == -1);
	CHECK(index[2] == 1);
	CHECK(index[3] == 2);
	CHECK(make_channel_index({}).empty());
	CHECK(make_channel_index({false, false}) == std::vector<int>({-1, -1}));
}

TEST_CASE(unconfigured_ring_ignores_writes_and_reads)
{
	SampleRing ring;
	writeRamp(ring, 2, 4, 0.0f);
	RingCursor cursor;
	CHECK(readAll(ring, cursor).empty());
	CHECK(cursor.dropped == 0);
}

TEST_CASE(configure_sets_layout_with_at_least_two_slots)
{
	SampleRing ring;
	ring.configure(3, 64, 8, kRate);
	CHECK(ring.channels() == 3);
	CHECK(ring.capacity() == 64);
	CHECK(ring.slot_count() == 8);
	CHECK(ring.sample_rate() == kRate);

	ring.configure(-1, 0, 0, kRate);
	CHECK(ring.channels() == 0);
	CHECK(ring.capacity() == 1);
	CHECK(ring.slot_count() == 2);
}

TEST_CASE(new_reader_starts_with_the_next_block_written)
{
	SampleRing ring;
	ring.configure(1, 4, 8, kRate);
	writeRamp(ring, 1, 4, 0.0f);
	writeRamp(ring, 1, 4, 10.0f);

	RingCursor cursor = syncedCursor(ring);
	writeRamp(ring, 1, 4, 20.0f);
	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 1);
	CHECK(blocks[0].channels[0][0] == 20.0f);
	CHECK(cursor.dropped == 0);
}

TEST_CASE(blocks_arrive_in_order_with_samples_and_metadata)
{
	SampleRing ring;
	ring.configure(2, 4, 8, kRate);
	RingCursor cursor = syncedCursor(ring);

	writeRamp(ring, 2, 4, 0.0f, 1000);
	writeRamp(ring, 2, 4, 4.0f, 2000);
	writeRamp(ring, 2, 3, 8.0f, 3000); // a short callback

	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 3);
	CHECK(blocks[0].timestamp == 1000);
	CHECK(blocks[1].timestamp == 2000);
	CHECK(blocks[2].timestamp == 3000);
	CHECK(blocks[2].frames == 3);
	for (const auto &block : blocks)
		CHECK(block.sample_rate == kRate);
	CHECK(blocks[1].channels[0] == std::vector<float>({4, 5, 6, 7}));
	CHECK(blocks[1].channels[1] == std::vector<float>({104, 105, 106, 107}));
	CHECK(blocks[2].channels[1] == std::vector<float>({108, 109, 110}));

	CHECK(readAll(ring, cursor).empty()); // nothing new
}

TEST_CASE(extra_inputs_are_ignored_and_missing_ones_are_silent)
{
	SampleRing ring;
	ring.configure(3, 4, 8, kRate);
	RingCursor cursor = syncedCursor(ring);

	writeRamp(ring, 5, 4, 1.0f); // more inputs than channels
	const std::vector<float> one = {1, 2, 3, 4};
	const float *partial[] = {one.data(), nullptr};
	ring.write(partial, 2, 4, 0); // channel 1 null, channel 2 missing

	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 2);
	REQUIRE(blocks[0].channels.size() == 3);
	CHECK(blocks[0].channels[2] == std::vector<float>({201, 202, 203, 204}));
	CHECK(blocks[1].channels[0] == one);
	CHECK(blocks[1].channels[1] == std::vector<float>({0, 0, 0, 0}));
	CHECK(blocks[1].channels[2] == std::vector<float>({0, 0, 0, 0}));
}

TEST_CASE(callback_larger_than_a_block_is_split_with_timestamps)
{
	SampleRing ring;
	ring.configure(1, 4, 8, kRate);
	RingCursor cursor = syncedCursor(ring);

	writeRamp(ring, 1, 10, 0.0f, 1000000);
	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 3);
	CHECK(blocks[0].frames == 4);
	CHECK(blocks[1].frames == 4);
	CHECK(blocks[2].frames == 2);
	CHECK(blocks[1].channels[0] == std::vector<float>({4, 5, 6, 7}));
	CHECK(blocks[2].channels[0] == std::vector<float>({8, 9}));
	// 4 samples at 48 kHz = 83333 ns
	CHECK(blocks[0].timestamp == 1000000);
	CHECK(blocks[1].timestamp == 1000000 + 4ULL * 1000000000ULL / kRate);
	CHECK(blocks[2].timestamp == 1000000 + 8ULL * 1000000000ULL / kRate);
}

TEST_CASE(late_reader_skips_to_the_oldest_block_still_held)
{
	SampleRing ring;
	ring.configure(1, 2, 4, kRate);
	RingCursor cursor = syncedCursor(ring);

	for (int i = 0; i < 10; i++)
		writeRamp(ring, 1, 2, (float)(10 * i));

	// 4 slots: the newest 3 are safe to read (the 4th could be being overwritten)
	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 3);
	CHECK(blocks[0].channels[0][0] == 70.0f);
	CHECK(blocks[2].channels[0][0] == 90.0f);
	CHECK(cursor.dropped == 7);
}

TEST_CASE(reader_exactly_a_ring_behind_drops_the_oldest_block)
{
	// The slot of the oldest block is the one the writer fills next, so only the newest
	// slot_count() - 1 blocks are ever read.
	SampleRing ring;
	ring.configure(1, 2, 4, kRate);
	RingCursor cursor = syncedCursor(ring);
	for (int i = 0; i < 4; i++)
		writeRamp(ring, 1, 2, (float)(10 * i));

	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 3);
	CHECK(blocks[0].channels[0][0] == 10.0f);
	CHECK(cursor.dropped == 1);
}

TEST_CASE(block_overwritten_while_copied_is_dropped)
{
	SampleRing ring;
	ring.configure(1, 2, 4, kRate);
	RingCursor cursor = syncedCursor(ring);
	writeRamp(ring, 1, 2, 0.0f);
	writeRamp(ring, 1, 2, 10.0f);

	// While the first block is copied, the writer goes round the ring and starts reusing
	// its slot (simulating a reader that stalls mid-copy).
	int copies = 0;
	int emitted = 0;
	ring.read(
		cursor,
		[&](const RingBlock &) {
			if (copies++ == 0)
				for (int i = 0; i < 4; i++)
					writeRamp(ring, 1, 2, 100.0f + (float)i);
		},
		[&](const RingBlock &) { emitted++; });

	// Block 0 torn: dropped. Block 1 is read in the same pass; its slot was also
	// reused by then, so it's dropped too.
	CHECK(copies == 2);
	CHECK(emitted == 0);
	CHECK(cursor.dropped == 2);

	// The reader recovers with what the ring still holds.
	const auto blocks = readAll(ring, cursor);
	CHECK(!blocks.empty());
	for (const auto &block : blocks)
		CHECK(block.channels[0][0] >= 100.0f);
}

TEST_CASE(readers_are_independent)
{
	SampleRing ring;
	ring.configure(1, 2, 8, kRate);
	RingCursor a = syncedCursor(ring);
	RingCursor b = syncedCursor(ring);

	writeRamp(ring, 1, 2, 0.0f);
	CHECK(readAll(ring, a).size() == 1);
	writeRamp(ring, 1, 2, 10.0f);
	CHECK(readAll(ring, a).size() == 1);
	CHECK(readAll(ring, b).size() == 2);
	CHECK(a.dropped == 0);
	CHECK(b.dropped == 0);
}

TEST_CASE(reconfigure_skips_old_blocks_and_uses_the_new_layout)
{
	SampleRing ring;
	ring.configure(4, 8, 8, kRate);
	RingCursor cursor = syncedCursor(ring);
	writeRamp(ring, 4, 8, 0.0f);
	writeRamp(ring, 4, 8, 8.0f);

	// A driver reset: different buffer size and fewer inputs, unread blocks pending
	ring.configure(2, 4, 8, 44100);
	CHECK(readAll(ring, cursor).empty());
	writeRamp(ring, 2, 4, 50.0f);

	const auto blocks = readAll(ring, cursor);
	REQUIRE(blocks.size() == 1);
	CHECK(blocks[0].frames == 4);
	CHECK(blocks[0].sample_rate == 44100);
	REQUIRE(blocks[0].channels.size() == 2);
	CHECK(blocks[0].channels[1] == std::vector<float>({150, 151, 152, 153}));
	CHECK(cursor.dropped == 0);
}

TEST_CASE(zero_length_callbacks_write_nothing)
{
	SampleRing ring;
	ring.configure(1, 4, 8, kRate);
	RingCursor cursor = syncedCursor(ring);
	writeRamp(ring, 1, 0, 0.0f);
	CHECK(readAll(ring, cursor).empty());
}

TEST_CASE(route_block_maps_planes_to_open_inputs)
{
	// Device inputs 0..3, of which 0, 2 and 3 are open (callback channels 0, 1, 2)
	const std::vector<int> index = make_channel_index({true, false, true, true});
	const std::vector<float> c0 = {1, 2}, c1 = {3, 4}, c2 = {5, 6};
	std::vector<float> samples;
	samples.insert(samples.end(), c0.begin(), c0.end());
	samples.insert(samples.end(), c1.begin(), c1.end());
	samples.insert(samples.end(), c2.begin(), c2.end());

	RingBlock block;
	block.samples = samples.data();
	block.channels = 3;
	block.capacity = 2;
	block.frames = 2;

	// planes: input 2, muted, input 0, closed input 1, input out of range, input 3
	const int route[] = {2, -1, 0, 1, 9, 3};
	std::vector<float> out(6 * 4, -1.0f);
	route_block(block, route, 6, index, out.data(), 4);

	auto plane = [&](int i) {
		return std::vector<float>(out.begin() + i * 4, out.begin() + i * 4 + 2);
	};
	CHECK(plane(0) == c1);
	CHECK(plane(1) == std::vector<float>({0, 0}));
	CHECK(plane(2) == c0);
	CHECK(plane(3) == std::vector<float>({0, 0}));
	CHECK(plane(4) == std::vector<float>({0, 0}));
	CHECK(plane(5) == c2);
	CHECK(out[2] == -1.0f); // only block.frames samples are written
}

TEST_CASE(route_block_never_writes_past_a_plane)
{
	const std::vector<int> index = make_channel_index({true});
	std::vector<float> samples(8, 7.0f);
	RingBlock block;
	block.samples = samples.data();
	block.channels = 1;
	block.capacity = 8;
	block.frames = 8;

	const int route[] = {0, 0};
	std::vector<float> out(2 * 4 + 1, -1.0f); // planes of 4, plus a guard sample
	route_block(block, route, 2, index, out.data(), 4);
	CHECK(out[3] == 7.0f);
	CHECK(out[7] == 7.0f);
	CHECK(out[8] == -1.0f);
}
