/*
64Gram fork: microphone boost and local recording for calls.
*/
#pragma once

#include "webrtc/webrtc_create_adm.h"
#include "base/timer.h"

#include <QtCore/QFile>

#include <mutex>

namespace webrtc {
class TaskQueueFactory;
} // namespace webrtc

namespace Main {
class Session;
} // namespace Main

namespace Calls::AudioTap {

// Enhanced settings: "mic_boost_call_db" (calls and voice chats),
// "mic_boost_chat_db" (voice and round messages), 0..100.
inline constexpr auto kMaxBoostDb = 100;
[[nodiscard]] int BoostDb(bool forCalls);
void SetBoostDb(bool forCalls, int db);
[[nodiscard]] float GainFromDb(int db);

// Multiplies 16 bit samples with saturation.
void ApplyGain(int16 *samples, size_t count, float gain);

// Receives audio from the wrapped device, called on audio threads.
class Sink {
public:
	virtual ~Sink() = default;
	virtual void playout(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) = 0;
	virtual void recorded(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) = 0;
};

// Shared between the wrapped device (audio threads) and the UI.
class Tap final {
public:
	void setSink(std::shared_ptr<Sink> sink);
	[[nodiscard]] std::shared_ptr<Sink> sink() const;

private:
	mutable std::mutex _mutex;
	std::shared_ptr<Sink> _sink;

};

// Wraps the normal device module: boost from BoostDb(true), audio to tap.
[[nodiscard]] auto WrappedCreator(
	Fn<void(Fn<void(Webrtc::DeviceResolvedId)>)> saveSetDeviceIdCallback,
	std::shared_ptr<Tap> tap)
-> std::function<Webrtc::AudioDeviceModulePtr(webrtc::TaskQueueFactory*)>;

// Mixes what you hear and your microphone into a mono 48 kHz WAV file,
// written to disk every second, then sends it to Saved Messages.
class Recorder final : public Sink {
public:
	Recorder(not_null<Main::Session*> session, QString title);
	~Recorder();

	[[nodiscard]] bool start();
	// Finishes the file and uploads it, the object can be dropped after.
	void finish();
	[[nodiscard]] crl::time duration() const;

	void playout(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) override;
	void recorded(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) override;

private:
	static constexpr auto kRate = 48000;

	void flush();
	void writeHeader(uint32 dataBytes);

	const not_null<Main::Session*> _session;
	const QString _title;
	QString _path;
	QFile _file;
	uint64 _written = 0;
	crl::time _started = 0;
	bool _finished = false;

	std::mutex _mutex;
	std::vector<int16> _pending; // mixed, waiting for disk
	std::vector<int16> _mic; // microphone not yet mixed
	base::Timer _flushTimer;

};

} // namespace Calls::AudioTap
