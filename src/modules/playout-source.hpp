#pragma once

#include <obs.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>

namespace mediatap {

class PlayoutAudio {
public:
	explicit PlayoutAudio(obs_audio_info format) : format(format) {}

	void setLevels(float a, float b)
	{
		std::lock_guard lock(mutex);
		levels = {a, b};
		if (a == 0.f && b == 0.f)
			nextFrame = endFrame = 0;
	}

	void push(size_t deck, const audio_data &audio)
	{
		std::lock_guard lock(mutex);
		const float gain = levels[deck];
		if (gain == 0.f)
			return;
		const uint64_t rate = format.samples_per_sec;
		const uint64_t start = audio.timestamp / kSecond * rate +
			((audio.timestamp % kSecond) * rate + kSecond / 2) / kSecond;
		if (!nextFrame || start > endFrame + rate / 4) {
			nextFrame = start;
			endFrame = start;
		}
		const uint64_t end = start + audio.frames;
		if (end > nextFrame + capacity)
			nextFrame = end - capacity;
		while (endFrame < end) {
			ring[endFrame % capacity].fill(0.f);
			++endFrame;
		}
		for (size_t ch = 0; ch < get_audio_channels(format.speakers); ++ch) {
			const auto *samples = reinterpret_cast<const float *>(audio.data[ch]);
			if (!samples)
				continue;
			for (uint64_t frame = std::max(nextFrame, start); frame < end; ++frame)
				ring[frame % capacity][ch] += samples[frame - start] * gain;
		}
		lastPacket = std::chrono::steady_clock::now();
	}

	void send(obs_source_t *source)
	{
		obs_source_audio audio{};
		{
			std::lock_guard lock(mutex);
			const uint64_t rate = format.samples_per_sec;
			const bool draining = std::chrono::steady_clock::now() - lastPacket >
					      std::chrono::milliseconds(40);
			const uint64_t reserve = draining ? 0 : rate / 30;
			if (endFrame <= nextFrame + reserve)
				return;
			const auto count = static_cast<uint32_t>(std::min<uint64_t>(block, endFrame - nextFrame - reserve));
			audio.timestamp = nextFrame / rate * kSecond + (nextFrame % rate) * kSecond / rate;
			audio.frames = count;
			audio.samples_per_sec = format.samples_per_sec;
			audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
			audio.speakers = format.speakers;
			for (size_t ch = 0; ch < get_audio_channels(format.speakers); ++ch) {
				for (uint32_t i = 0; i < count; ++i)
					output[ch][i] = ring[(nextFrame + i) % capacity][ch];
				audio.data[ch] = reinterpret_cast<const uint8_t *>(output[ch].data());
			}
			nextFrame += count;
		}
		obs_source_output_audio(source, &audio);
	}

private:
	static constexpr uint64_t kSecond = 1000000000ULL;
	static constexpr size_t capacity = 32768;
	static constexpr size_t block = 4096;
	const obs_audio_info format;
	std::mutex mutex;
	std::array<float, 2> levels{};
	std::array<std::array<float, MAX_AV_PLANES>, capacity> ring;
	std::array<std::array<float, block>, MAX_AV_PLANES> output;
	uint64_t nextFrame = 0;
	uint64_t endFrame = 0;
	std::chrono::steady_clock::time_point lastPacket{};
};

inline constexpr char kPlayoutInputId[] = "mediatap_playout_engine";


struct PlayoutSource {
	obs_source_t *source;
	std::mutex mutex;
	obs_source_t *child = nullptr;


	obs_source_t *getChild()
	{
		std::lock_guard lock(mutex);
		return obs_source_get_ref(child);
	}

	void setChild(obs_source_t *next)
	{
		if (next && !obs_source_add_active_child(source, next))
			return;
		obs_source_t *previous;
		{
			std::lock_guard lock(mutex);
			previous = child;
			child = obs_source_get_ref(next);
		}
		if (previous) {
			obs_source_remove_active_child(source, previous);
			obs_source_release(previous);
		}
	}
};

inline void registerPlayoutSources()
{
	obs_source_info input{};
	input.id = kPlayoutInputId;
	input.type = OBS_SOURCE_TYPE_INPUT;
	input.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	input.get_name = [](void *) { return "MediaTap Playout"; };
	input.create = [](obs_data_t *, obs_source_t *source) -> void * { return new PlayoutSource{source}; };
	input.destroy = [](void *data) {
		auto *ctx = static_cast<PlayoutSource *>(data);
		ctx->setChild(nullptr);

		delete ctx;
	};
	input.enum_active_sources = [](void *data, obs_source_enum_proc_t callback, void *param) {
		auto *ctx = static_cast<PlayoutSource *>(data);
		if (auto *child = ctx->getChild()) {
			callback(ctx->source, child, param);
			obs_source_release(child);
		}
	};
	input.get_width = [](void *) -> uint32_t {
		obs_video_info video{};
		return obs_get_video_info(&video) ? video.base_width : 0;
	};
	input.get_height = [](void *) -> uint32_t {
		obs_video_info video{};
		return obs_get_video_info(&video) ? video.base_height : 0;
	};
	input.video_render = [](void *data, gs_effect_t *) {
		auto *ctx = static_cast<PlayoutSource *>(data);
		if (auto *engine = ctx->getChild()) {
			obs_source_video_render(engine);
			obs_source_release(engine);
		}
	};
	obs_register_source(&input);

}

} // namespace mediatap
