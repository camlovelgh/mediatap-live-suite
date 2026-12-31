#pragma once

#include "plugin-support.hpp"
#include <QString>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#endif

namespace mediatap {

class PaOutput {
public:
	PaOutput() : worker([this] { run(); }) {}
	~PaOutput()
	{
		stopping = true;
		worker.join();
	}

	void configure(const QString &id, unsigned rate)
	{
		std::lock_guard lock(mutex);
		if (device == id && sampleRate == rate)
			return;
		device = id;
		sampleRate = rate;
		++revision;
	}

	void setMix(float a, float b)
	{
		std::lock_guard lock(mutex);
		const std::array<float, 2> next{a, b};
		for (size_t i = 0; i < next.size(); ++i) {
			if (next[i] == 0)
				queue[i].clear();
		}
		if (a == 0 && b == 0 && (mix[0] != 0 || mix[1] != 0))
			++revision;
		mix = next;
	}

	void push(size_t deck, const float *left, const float *right, size_t frames)
	{
		std::lock_guard lock(mutex);
		if (mix[deck] == 0 || !connected)
			return;
		auto &samples = queue[deck];
		const size_t limit = sampleRate / 15;
		for (size_t i = 0; i < frames; ++i)
			samples.push_back({left[i], right ? right[i] : left[i]});
		while (samples.size() > limit)
			samples.pop_front();
	}

	std::atomic<float> volume{1.f};

private:
	using Frame = std::array<float, 2>;
	std::mutex mutex;
	std::array<std::deque<Frame>, 2> queue;
	std::array<float, 2> mix{};
	QString device;
	unsigned sampleRate = 0;
	unsigned revision = 0;
	std::atomic<bool> stopping{false};
	bool connected = false;
	std::thread worker;

	void run()
	{
#ifdef _WIN32
		if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
			return;
		while (!stopping) {
			QString id;
			unsigned rate, version;
			{
				std::lock_guard lock(mutex);
				rate = sampleRate;
				id = device;
				version = revision;
			}
			if (rate)
				render(id, rate, version);
			for (int i = 0; i < (rate ? 30 : 1) && !stopping; ++i) {
				Sleep(10);
				std::lock_guard lock(mutex);
				if (version != revision)
					break;
			}
		}
		CoUninitialize();
#endif
	}

#ifdef _WIN32
	void render(const QString &id, unsigned rate, unsigned version)
	{
		using Microsoft::WRL::ComPtr;
		ComPtr<IMMDeviceEnumerator> enumerator;
		ComPtr<IMMDevice> endpoint;
		ComPtr<IAudioClient> client;
		ComPtr<IAudioRenderClient> renderer;
		if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
					    IID_PPV_ARGS(&enumerator))))
			return;
		const HRESULT found = id.isEmpty()
			? enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)
			: enumerator->GetDevice(id.toStdWString().c_str(), &endpoint);
		if (FAILED(found) ||
		    FAILED(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
					      reinterpret_cast<void **>(client.GetAddressOf()))))
			return;
		WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, rate, rate * 8, 8, 32, 0};
		UINT32 capacity = 0;
		if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
			AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
			300000, 0, &format, nullptr)) ||
		    FAILED(client->GetBufferSize(&capacity)) ||
		    FAILED(client->GetService(IID_PPV_ARGS(&renderer))) || FAILED(client->Start()))
			return;
		{
			std::lock_guard lock(mutex);
			connected = true;
		}
		mt_info("[PA] WASAPI endpoint opened (%u Hz)", rate);
		bool reportedAudio = false;
		while (!stopping) {
			UINT32 padding = 0;
			if (FAILED(client->GetCurrentPadding(&padding)) || padding > capacity)
				break;
			const UINT32 count = capacity - padding;
			bool hasAudio = false;
			{
				std::lock_guard lock(mutex);
				if (version != revision)
					break;
				BYTE *bytes = nullptr;
				if (count && FAILED(renderer->GetBuffer(count, &bytes)))
					break;
				auto *out = reinterpret_cast<Frame *>(bytes);
				const float gain = volume.load();
				for (UINT32 i = 0; i < count; ++i) {
					Frame frame{};
					for (size_t deck = 0; deck < queue.size(); ++deck) {
						auto &samples = queue[deck];
						if (samples.empty())
							continue;
						hasAudio = true;
						for (size_t channel = 0; channel < frame.size(); ++channel)
							frame[channel] += samples.front()[channel] * mix[deck];
						samples.pop_front();
					}
					out[i] = {std::clamp(frame[0] * gain, -1.f, 1.f),
						  std::clamp(frame[1] * gain, -1.f, 1.f)};
				}
				if (count && FAILED(renderer->ReleaseBuffer(count, 0)))
					break;
			}
			if (hasAudio && !reportedAudio) {
				reportedAudio = true;
				mt_info("[PA] Playout audio reached the WASAPI output");
			}
			Sleep(4);
		}
		client->Stop();
		std::lock_guard lock(mutex);
		connected = false;
		for (auto &samples : queue)
			samples.clear();
	}
#endif
};

} // namespace mediatap
