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

/* ASIO support comes from JUCE (AGPLv3), which bundles Steinberg's ASIO SDK
 * headers under the GPLv3. See cmake/juce.cmake.
 *
 * Structure
 *
 * - AsioDevice: one per ASIO driver (by name), kept in a registry for the
 *   module's lifetime. It owns the JUCE device only while at least one source
 *   uses it: the first source opens the driver and the last one closes and
 *   deletes it, so other programs (a DAW) can use the interface again.
 * - Client: one per OBS source. Attached to at most one AsioDevice.
 * - AsioSource: the OBS source's data. Moves its Client between devices.
 *
 * Threads
 *
 * - Message thread: JUCE's message thread is OBS's UI thread (it loads the
 *   module). ASIO drivers are COM objects, so every JUCE device is created,
 *   opened, closed and deleted there. Other threads ask for that with
 *   run_on_message_thread(). JUCE also restarts a device there when the driver
 *   asks for a reset (buffer size or sample rate changed in its control panel).
 * - ASIO callback thread: copies the input into the device's SampleRing
 *   (audioDeviceIOCallbackWithContext). It never locks and never allocates.
 * - Reader thread (one per open device): waits for new blocks and hands them to
 *   each attached source with obs_source_output_audio (drain()).
 * - OBS calls a source's update from any thread and destroy from its
 *   destruction thread; attach/detach/configure only change the client list
 *   under AsioDevice::mutex.
 *
 * The ring buffer, channel map and routing are in ring.hpp, which has no OBS or
 * JUCE dependency and is unit-tested (tests/). The ring is only reconfigured in
 * audioDeviceAboutToStart, when JUCE guarantees the callback isn't running, and
 * under the mutex the readers hold.
 */

#include <obs-module.h>
#include <util/platform.h>
#include <plugin-support.h>

#include "ring.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <juce_audio_devices/juce_audio_devices.h>
using namespace juce;
using namespace obs_asio;

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

namespace {

// The most channels an OBS source can have (7.1)
constexpr int max_channels = MAX_AUDIO_CHANNELS;

using Route = std::array<int, max_channels>;

AudioIODeviceType *device_type = nullptr;
std::atomic<bool> shutting_down{false};

template<typename Function> void run_on_message_thread(Function &&fn)
{
	if (MessageManager::existsAndIsCurrentThread())
		fn();
	else
		MessageManager::callAsync(std::forward<Function>(fn));
}

std::vector<std::string> to_std(const StringArray &names)
{
	std::vector<std::string> result;
	result.reserve((size_t)names.size());
	for (const auto &name : names)
		result.push_back(name.toStdString());
	return result;
}

struct Client {
	explicit Client(obs_source_t *src) : source(src) { route.fill(-1); }

	obs_source_t *const source;

	// While attached, guarded by the device's mutex.
	speaker_layout speakers = SPEAKERS_UNKNOWN;
	Route route; // device input channel per OBS channel, -1 = silent
	RingCursor cursor;

	// Reader thread only
	std::vector<float> scratch;
};

class AsioDevice final : public AudioIODeviceCallback, private Thread, public std::enable_shared_from_this<AsioDevice> {
public:
	explicit AsioDevice(std::string device_name) : Thread("obs-asio reader"), name(std::move(device_name)) {}

	~AsioDevice() override { stopThread(2000); }

	// Any thread. The device opens on the message thread once a client is attached.
	void attach(const std::shared_ptr<Client> &client)
	{
		{
			std::lock_guard lock(mutex);
			client->cursor = RingCursor{};
			clients.push_back(client);
		}
		refresh();
	}

	// Any thread. When this returns, the reader no longer uses the client. The device closes
	// on the message thread when its last client is gone.
	void detach(const std::shared_ptr<Client> &client)
	{
		uint64_t dropped = 0;
		{
			std::lock_guard lock(mutex);
			clients.erase(std::remove(clients.begin(), clients.end(), client), clients.end());
			dropped = client->cursor.dropped;
		}
		if (dropped > 0)
			obs_log(LOG_INFO, "%s: a source dropped %llu late buffer(s)", name.c_str(),
				(unsigned long long)dropped);
		refresh();
	}

	// Any thread
	void configure(const std::shared_ptr<Client> &client, speaker_layout speakers, const Route &route)
	{
		std::lock_guard lock(mutex);
		client->speakers = speakers;
		client->route = route;
	}

	// Any thread: open or close the device to match the clients (retries a failed open).
	void refresh()
	{
		run_on_message_thread([self = shared_from_this()] { self->update_open_state(); });
	}

	// Any thread. Off the message thread, only names already known are returned.
	std::vector<std::string> input_channel_names()
	{
		{
			std::lock_guard lock(mutex);
			if (!channel_names.empty())
				return channel_names;
		}
		if (!MessageManager::existsAndIsCurrentThread() || shutting_down)
			return {};

		std::vector<std::string> names;
		if (device) {
			names = to_std(device->getInputChannelNames());
		} else {
			// Load the driver just long enough to read its channel names.
			std::unique_ptr<AudioIODevice> probe(device_type->createDevice(name, name));
			if (probe)
				names = to_std(probe->getInputChannelNames());
		}

		std::lock_guard lock(mutex);
		channel_names = names;
		return names;
	}

	// Message thread
	void show_control_panel()
	{
		if (device) {
			// A change makes the driver request a reset; JUCE then restarts the device.
			device->showControlPanel();
			return;
		}
		std::unique_ptr<AudioIODevice> probe(device_type->createDevice(name, name));
		if (probe && probe->hasControlPanel())
			probe->showControlPanel();
		probe.reset();

		std::lock_guard lock(mutex);
		channel_names.clear();
	}

	// Message thread: stop, close and unload the driver.
	void close()
	{
		if (!device)
			return;

		device->stop();
		device->close();
		signalThreadShouldExit();
		data_ready.signal();
		if (!stopThread(2000))
			obs_log(LOG_ERROR, "%s: reader thread had to be force-stopped", name.c_str());
		device.reset();
		obs_log(LOG_INFO, "%s: closed", name.c_str());
	}

private:
	// Message thread
	void update_open_state()
	{
		if (shutting_down)
			return;

		bool wanted;
		{
			std::lock_guard lock(mutex);
			wanted = !clients.empty();
		}

		if (wanted && (!device || !device->isOpen()))
			open();
		else if (!wanted && device)
			close();
	}

	// Message thread
	bool open()
	{
		if (!device) {
			device.reset(device_type->createDevice(name, name));
			if (!device) {
				obs_log(LOG_WARNING, "%s: device not found", name.c_str());
				return false;
			}
		}

		// Open every input (sources pick theirs from the callback's channels) and, if the
		// driver allows, no outputs.
		BigInteger inputs;
		inputs.setRange(0, device->getInputChannelNames().size(), true);
		const double rate = device->getCurrentSampleRate();
		const int buffer_size = device->getCurrentBufferSizeSamples();

		String error = device->open(inputs, {}, rate, buffer_size);
		if (error.isNotEmpty()) {
			obs_log(LOG_INFO, "%s: opening inputs only failed (%s), retrying with outputs", name.c_str(),
				error.toStdString().c_str());
			BigInteger outputs;
			outputs.setRange(0, device->getOutputChannelNames().size(), true);
			error = device->open(inputs, outputs, rate, buffer_size);
		}
		if (error.isNotEmpty()) {
			obs_log(LOG_WARNING, "%s: can't open: %s", name.c_str(), error.toStdString().c_str());
			device.reset();
			return false;
		}

		startThread(Thread::Priority::highest);
		device->start(this);
		obs_log(LOG_INFO, "%s: opened", name.c_str());
		return true;
	}

	// ASIO callback thread
	void audioDeviceIOCallbackWithContext(const float *const *input, int num_inputs, float *const *outputs,
					      int num_outputs, int num_samples,
					      const AudioIODeviceCallbackContext &context) override
	{
		UNUSED_PARAMETER(context);

		for (int i = 0; i < num_outputs; i++)
			if (outputs[i])
				std::fill(outputs[i], outputs[i] + num_samples, 0.0f);

		// The callback's time, like obs-asio 3.x (not adjusted for the buffer's length).
		ring.write(input, num_inputs, num_samples, os_gettime_ns());
		data_ready.signal();
	}

	// Message thread, while the callback isn't running (also after a driver reset)
	void audioDeviceAboutToStart(AudioIODevice *started) override
	{
		if (!started)
			return;

		std::lock_guard lock(mutex);

		const StringArray names = started->getInputChannelNames();
		const BigInteger active = started->getActiveInputChannels();
		std::vector<bool> open_inputs((size_t)names.size());
		for (int i = 0; i < names.size(); i++)
			open_inputs[(size_t)i] = active[i];
		channel_names = to_std(names);
		channel_index = make_channel_index(open_inputs);

		const int channels = active.countNumberOfSetBits();
		const int capacity = std::max(1, started->getCurrentBufferSizeSamples());
		const auto rate = (uint32_t)started->getCurrentSampleRate();
		// At least two OBS audio frames' worth of blocks, and never fewer than 8
		ring.configure(channels, capacity, (size_t)std::max(8, 2 * AUDIO_OUTPUT_FRAMES / capacity), rate);

		obs_log(LOG_INFO, "%s: starting, %u Hz, %d-sample buffer, %d input(s)", name.c_str(), rate, capacity,
			channels);
	}

	void audioDeviceStopped() override { obs_log(LOG_INFO, "%s: stopped", name.c_str()); }

	// Any thread
	void audioDeviceError(const String &message) override
	{
		obs_log(LOG_ERROR, "%s: device error: %s", name.c_str(), message.toStdString().c_str());
	}

	// Reader thread
	void run() override
	{
		while (!threadShouldExit()) {
			data_ready.wait(50.0);
			if (!threadShouldExit())
				drain();
		}
	}

	// Reader thread
	void drain()
	{
		std::lock_guard lock(mutex);

		const size_t capacity = (size_t)ring.capacity();

		for (const auto &client : clients) {
			const int planes = (int)get_audio_channels(client->speakers);
			if ((size_t)planes * capacity > client->scratch.size())
				client->scratch.assign((size_t)planes * capacity, 0.0f);
			float *scratch = client->scratch.data();

			ring.read(
				client->cursor,
				[&](const RingBlock &block) {
					route_block(block, client->route.data(), planes, channel_index, scratch,
						    capacity);
				},
				[&](const RingBlock &block) {
					obs_source_audio out = {};
					out.speakers = client->speakers;
					out.format = AUDIO_FORMAT_FLOAT_PLANAR;
					out.samples_per_sec = block.sample_rate;
					out.frames = block.frames;
					out.timestamp = block.timestamp;
					for (int i = 0; i < planes; i++)
						out.data[i] = reinterpret_cast<const uint8_t *>(scratch +
												(size_t)i * capacity);
					obs_source_output_audio(client->source, &out);
				});
		}
	}

	const std::string name;
	std::unique_ptr<AudioIODevice> device; // message thread

	// Guards clients, channel_names, channel_index and the ring's layout (configure() vs
	// read()). The callback writes to the ring without it.
	std::mutex mutex;
	std::vector<std::shared_ptr<Client>> clients;
	std::vector<std::string> channel_names;
	std::vector<int> channel_index; // device input channel -> callback channel, -1 if closed
	SampleRing ring;

	WaitableEvent data_ready;
};

std::mutex registry_mutex;
std::map<std::string, std::shared_ptr<AsioDevice>> registry;

std::shared_ptr<AsioDevice> get_device(const std::string &name)
{
	if (name.empty())
		return nullptr;
	std::lock_guard lock(registry_mutex);
	auto &device = registry[name];
	if (!device)
		device = std::make_shared<AsioDevice>(name);
	return device;
}

std::vector<std::string> input_channel_names(const char *device_name)
{
	auto device = get_device(device_name ? device_name : "");
	return device ? device->input_channel_names() : std::vector<std::string>{};
}

class AsioSource {
public:
	explicit AsioSource(obs_source_t *source) : client(std::make_shared<Client>(source)) {}

	~AsioSource()
	{
		std::lock_guard lock(mutex);
		if (device)
			device->detach(client);
	}

	void update(obs_data_t *settings)
	{
		const std::string name = obs_data_get_string(settings, "device_id");
		const auto speakers = (speaker_layout)obs_data_get_int(settings, "speaker_layout");
		const int channels = (int)get_audio_channels(speakers);

		Route route;
		route.fill(-1);
		for (int i = 0; i < channels && i < max_channels; i++)
			route[(size_t)i] = (int)obs_data_get_int(settings, ("route " + std::to_string(i)).c_str());

		std::lock_guard lock(mutex);
		auto next = get_device(name);
		if (next != device) {
			if (device)
				device->detach(client);
			device = next;
			// Detached: nothing else uses the client now.
			client->speakers = speakers;
			client->route = route;
			if (device)
				device->attach(client);
		} else if (device) {
			device->configure(client, speakers, route);
			device->refresh();
		}
	}

	std::shared_ptr<AsioDevice> current_device()
	{
		std::lock_guard lock(mutex);
		return device;
	}

private:
	std::mutex mutex; // serialises update and destroy
	std::shared_ptr<Client> client;
	std::shared_ptr<AsioDevice> device;
};

std::vector<speaker_layout> known_layouts = {
	SPEAKERS_MONO,    /**< Channels: MONO */
	SPEAKERS_STEREO,  /**< Channels: FL, FR */
	SPEAKERS_2POINT1, /**< Channels: FL, FR, LFE */
	SPEAKERS_4POINT0, /**< Channels: FL, FR, FC, RC */
	SPEAKERS_4POINT1, /**< Channels: FL, FR, FC, LFE, RC */
	SPEAKERS_5POINT1, /**< Channels: FL, FR, FC, LFE, RL, RR */
	SPEAKERS_7POINT1, /**< Channels: FL, FR, FC, LFE, RL, RR, SL, SR */
};

std::vector<std::string> known_layouts_str = {"Mono", "Stereo", "2.1", "4.0", "4.1", "5.1", "7.1"};

bool fill_out_channels_modified(obs_properties_t *props, obs_property_t *list, obs_data_t *settings)
{
	UNUSED_PARAMETER(props);

	obs_property_list_clear(list);
	obs_property_list_add_int(list, obs_module_text("Mute"), -1);

	const auto names = input_channel_names(obs_data_get_string(settings, "device_id"));
	for (size_t i = 0; i < names.size(); i++)
		obs_property_list_add_int(list, names[i].c_str(), (long long)i);

	return true;
}

void update_route_lists(obs_properties_t *props, obs_data_t *settings)
{
	const auto speakers = (speaker_layout)obs_data_get_int(settings, "speaker_layout");
	const int channels = (int)get_audio_channels(speakers);
	for (int i = 0; i < max_channels; i++) {
		const std::string name = "route " + std::to_string(i);
		obs_property_t *route = obs_properties_get(props, name.c_str());
		obs_property_set_modified_callback(route, fill_out_channels_modified);
		obs_property_set_visible(route, i < channels);
		fill_out_channels_modified(props, route, settings);
	}
}

bool asio_device_changed(void *data, obs_properties_t *props, obs_property_t *list, obs_data_t *settings)
{
	UNUSED_PARAMETER(data);
	const char *current = obs_data_get_string(settings, "device_id");

	bool found = false;
	const size_t count = obs_property_list_item_count(list);
	for (size_t i = 0; i < count; i++) {
		const char *id = obs_property_list_item_string(list, i);
		if (id && strcmp(id, current) == 0) {
			found = true;
			break;
		}
	}

	if (!found) {
		// A saved device that isn't installed now
		obs_property_list_insert_string(list, 0, " ", current);
		obs_property_list_item_disable(list, 0, true);
	} else {
		update_route_lists(props, settings);
	}

	obs_property_set_visible(obs_properties_get(props, "ctrl"), found && *current);
	return true;
}

bool asio_layout_changed(obs_properties_t *props, obs_property_t *list, obs_data_t *settings)
{
	UNUSED_PARAMETER(list);
	update_route_lists(props, settings);
	return true;
}

bool show_panel(obs_properties_t *props, obs_property_t *property, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(property);

	auto *source = static_cast<AsioSource *>(data);
	auto device = source ? source->current_device() : nullptr;
	if (device && MessageManager::existsAndIsCurrentThread())
		device->show_control_panel();
	return false;
}

void *asio_create(obs_data_t *settings, obs_source_t *source)
{
	auto *data = new AsioSource(source);
	data->update(settings);
	return data;
}

void asio_destroy(void *data)
{
	delete static_cast<AsioSource *>(data);
}

void asio_update(void *data, obs_data_t *settings)
{
	static_cast<AsioSource *>(data)->update(settings);
}

void asio_defaults(obs_data_t *settings)
{
	struct obs_audio_info aoi;
	obs_get_audio_info(&aoi);
	// default is muted channels
	for (int i = 0; i < max_channels; i++)
		obs_data_set_default_int(settings, ("route " + std::to_string(i)).c_str(), -1);

	obs_data_set_default_int(settings, "speaker_layout", aoi.speakers);
}

const char *asio_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return obs_module_text("AsioInput");
}

obs_properties_t *asio_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();

	obs_property_t *devices = obs_properties_add_list(props, "device_id", obs_module_text("Device"),
							  OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_set_modified_callback2(devices, asio_device_changed, data);
	for (const auto &name : device_type->getDeviceNames()) {
		const std::string id = name.toStdString();
		obs_property_list_add_string(devices, id.c_str(), id.c_str());
	}
	obs_property_set_long_description(devices, obs_module_text("Device.Desc"));

	obs_property_t *format = obs_properties_add_list(props, "speaker_layout", obs_module_text("Format"),
							 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (size_t i = 0; i < known_layouts.size(); i++)
		obs_property_list_add_int(format, known_layouts_str[i].c_str(), known_layouts[i]);
	obs_property_set_modified_callback(format, asio_layout_changed);

	for (int i = 0; i < max_channels; i++) {
		obs_property_t *route = obs_properties_add_list(props, ("route " + std::to_string(i)).c_str(),
								obs_module_text(("Route." + std::to_string(i)).c_str()),
								OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_set_long_description(route, obs_module_text(("Route.Desc." + std::to_string(i)).c_str()));
	}

	obs_property_t *panel =
		obs_properties_add_button2(props, "ctrl", obs_module_text("ControlPanel"), show_panel, data);
	auto *source = static_cast<AsioSource *>(data);
	obs_property_set_visible(panel, source && source->current_device());
	return props;
}

} // namespace

bool obs_module_load(void)
{
	// JUCE's message thread is OBS's UI thread, which loads modules; its event loop
	// dispatches JUCE's window messages (callAsync, and the ASIO device's reset timer).
	MessageManager::getInstance();

	device_type = AudioIODeviceType::createAudioIODeviceType_ASIO();
	if (!device_type) {
		obs_log(LOG_ERROR, "ASIO is not available");
		MessageManager::deleteInstance();
		return false;
	}
	device_type->scanForDevices();

	struct obs_source_info info = {};
	info.id = "asio_input_capture";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.create = asio_create;
	info.destroy = asio_destroy;
	info.update = asio_update;
	info.get_defaults = asio_defaults;
	info.get_name = asio_name;
	info.get_properties = asio_properties;
	info.icon_type = OBS_ICON_TYPE_AUDIO_INPUT;
	obs_register_source(&info);

	obs_log(LOG_INFO, "plugin loaded successfully (version %s, JUCE %s, %d ASIO device(s))", PLUGIN_VERSION,
		SystemStats::getJUCEVersion().toStdString().c_str(), device_type->getDeviceNames().size());
	return true;
}

void obs_module_unload(void)
{
	// Sources may still exist: OBS 33.1+ can call their destroy after this. Close every
	// driver here, on the message thread; after this, open/close requests are no-ops and a
	// destroy only detaches its client (each source keeps its AsioDevice alive).
	shutting_down = true;

	std::map<std::string, std::shared_ptr<AsioDevice>> devices;
	{
		std::lock_guard lock(registry_mutex);
		devices.swap(registry);
	}
	for (auto &entry : devices)
		entry.second->close();
	devices.clear();

	delete device_type;
	device_type = nullptr;
	MessageManager::deleteInstance();
}
