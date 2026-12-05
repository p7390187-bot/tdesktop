/*
64Gram fork: microphone boost and local recording for calls.
*/
#include "calls/calls_audio_tap.h"

#include "api/api_common.h"
#include "apiwrap.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "main/main_session.h"
#include "settings.h"
#include "core/enhanced_settings.h"
#include "storage/storage_media_prepare.h"
#include "storage/localimageloader.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ffmpeg/ffmpeg_bytes_io_wrap.h"
#include "media/audio/media_audio.h"
#include "styles/style_boxes.h"

#include <api/make_ref_counted.h>
#include <modules/audio_device/include/audio_device.h>

#include <QtCore/QDir>
#include <QtCore/QDateTime>

#include <atomic>
#include <cmath>
#include <numeric>

namespace Calls::AudioTap {
namespace {

[[nodiscard]] QString BoostKey(bool forCalls) {
	return forCalls ? u"mic_boost_call_db"_q : u"mic_boost_chat_db"_q;
}

class TransportWrap final : public webrtc::AudioTransport {
public:
	explicit TransportWrap(std::shared_ptr<Tap> tap) : _tap(std::move(tap)) {
	}

	void setInner(webrtc::AudioTransport *inner) {
		_inner.store(inner);
	}

	int32_t RecordedDataIsAvailable(
			const void *audioSamples,
			size_t nSamples,
			size_t nBytesPerSample,
			size_t nChannels,
			uint32_t samplesPerSec,
			uint32_t totalDelayMS,
			int32_t clockDrift,
			uint32_t currentMicLevel,
			bool keyPressed,
			uint32_t &newMicLevel) override {
		return RecordedDataIsAvailable(
			audioSamples,
			nSamples,
			nBytesPerSample,
			nChannels,
			samplesPerSec,
			totalDelayMS,
			clockDrift,
			currentMicLevel,
			keyPressed,
			newMicLevel,
			absl::nullopt);
	}

	int32_t RecordedDataIsAvailable(
			const void *audioSamples,
			size_t nSamples,
			size_t nBytesPerSample,
			size_t nChannels,
			uint32_t samplesPerSec,
			uint32_t totalDelayMS,
			int32_t clockDrift,
			uint32_t currentMicLevel,
			bool keyPressed,
			uint32_t &newMicLevel,
			absl::optional<int64_t> estimatedCaptureTimeNS) override {
		const auto inner = _inner.load();
		if (!inner) {
			return 0;
		}
		const auto pcm16 = (nChannels > 0)
			&& (nBytesPerSample == nChannels * sizeof(int16));
		auto data = audioSamples;
		if (pcm16 && audioSamples) {
			const auto count = nSamples * nChannels;
			const auto gain = GainFromDb(BoostDb(true));
			if (gain != 1.f) {
				_boosted.assign(
					static_cast<const int16*>(audioSamples),
					static_cast<const int16*>(audioSamples) + count);
				ApplyGain(_boosted.data(), count, gain);
				data = _boosted.data();
			}
			if (const auto sink = _tap->sink()) {
				sink->recorded(
					static_cast<const int16*>(data),
					nSamples,
					nChannels,
					samplesPerSec);
			}
		}
		return inner->RecordedDataIsAvailable(
			data,
			nSamples,
			nBytesPerSample,
			nChannels,
			samplesPerSec,
			totalDelayMS,
			clockDrift,
			currentMicLevel,
			keyPressed,
			newMicLevel,
			estimatedCaptureTimeNS);
	}

	int32_t NeedMorePlayData(
			size_t nSamples,
			size_t nBytesPerSample,
			size_t nChannels,
			uint32_t samplesPerSec,
			void *audioSamples,
			size_t &nSamplesOut,
			int64_t *elapsed_time_ms,
			int64_t *ntp_time_ms) override {
		const auto inner = _inner.load();
		if (!inner) {
			nSamplesOut = 0;
			return 0;
		}
		const auto result = inner->NeedMorePlayData(
			nSamples,
			nBytesPerSample,
			nChannels,
			samplesPerSec,
			audioSamples,
			nSamplesOut,
			elapsed_time_ms,
			ntp_time_ms);
		if ((nChannels > 0)
			&& (nBytesPerSample == nChannels * sizeof(int16))
			&& audioSamples
			&& nSamplesOut) {
			if (const auto sink = _tap->sink()) {
				sink->playout(
					static_cast<const int16*>(audioSamples),
					nSamplesOut,
					nChannels,
					samplesPerSec);
			}
		}
		return result;
	}

	void PullRenderData(
			int bits_per_sample,
			int sample_rate,
			size_t number_of_channels,
			size_t number_of_frames,
			void *audio_data,
			int64_t *elapsed_time_ms,
			int64_t *ntp_time_ms) override {
		if (const auto inner = _inner.load()) {
			inner->PullRenderData(
				bits_per_sample,
				sample_rate,
				number_of_channels,
				number_of_frames,
				audio_data,
				elapsed_time_ms,
				ntp_time_ms);
		}
	}

private:
	const std::shared_ptr<Tap> _tap;
	std::atomic<webrtc::AudioTransport*> _inner = nullptr;
	std::vector<int16> _boosted;

};

class DeviceWrap : public webrtc::AudioDeviceModule {
public:
	DeviceWrap(
		Webrtc::AudioDeviceModulePtr inner,
		std::shared_ptr<Tap> tap)
	: _inner(std::move(inner))
	, _transport(std::move(tap)) {
	}

	int32_t ActiveAudioLayer(AudioLayer *audioLayer) const override {
		return _inner->ActiveAudioLayer(audioLayer);
	}
	int32_t RegisterAudioCallback(
			webrtc::AudioTransport *audioCallback) override {
		_transport.setInner(audioCallback);
		return _inner->RegisterAudioCallback(
			audioCallback ? &_transport : nullptr);
	}
	int32_t Init() override { return _inner->Init(); }
	int32_t Terminate() override { return _inner->Terminate(); }
	bool Initialized() const override { return _inner->Initialized(); }
	int16_t PlayoutDevices() override { return _inner->PlayoutDevices(); }
	int16_t RecordingDevices() override {
		return _inner->RecordingDevices();
	}
	int32_t PlayoutDeviceName(
			uint16_t index,
			char name[webrtc::kAdmMaxDeviceNameSize],
			char guid[webrtc::kAdmMaxGuidSize]) override {
		return _inner->PlayoutDeviceName(index, name, guid);
	}
	int32_t RecordingDeviceName(
			uint16_t index,
			char name[webrtc::kAdmMaxDeviceNameSize],
			char guid[webrtc::kAdmMaxGuidSize]) override {
		return _inner->RecordingDeviceName(index, name, guid);
	}
	int32_t SetPlayoutDevice(uint16_t index) override {
		return _inner->SetPlayoutDevice(index);
	}
	int32_t SetPlayoutDevice(WindowsDeviceType device) override {
		return _inner->SetPlayoutDevice(device);
	}
	int32_t SetRecordingDevice(uint16_t index) override {
		return _inner->SetRecordingDevice(index);
	}
	int32_t SetRecordingDevice(WindowsDeviceType device) override {
		return _inner->SetRecordingDevice(device);
	}
	int32_t PlayoutIsAvailable(bool *available) override {
		return _inner->PlayoutIsAvailable(available);
	}
	int32_t InitPlayout() override { return _inner->InitPlayout(); }
	bool PlayoutIsInitialized() const override {
		return _inner->PlayoutIsInitialized();
	}
	int32_t RecordingIsAvailable(bool *available) override {
		return _inner->RecordingIsAvailable(available);
	}
	int32_t InitRecording() override { return _inner->InitRecording(); }
	bool RecordingIsInitialized() const override {
		return _inner->RecordingIsInitialized();
	}
	int32_t StartPlayout() override { return _inner->StartPlayout(); }
	int32_t StopPlayout() override { return _inner->StopPlayout(); }
	bool Playing() const override { return _inner->Playing(); }
	int32_t StartRecording() override { return _inner->StartRecording(); }
	int32_t StopRecording() override { return _inner->StopRecording(); }
	bool Recording() const override { return _inner->Recording(); }
	int32_t InitSpeaker() override { return _inner->InitSpeaker(); }
	bool SpeakerIsInitialized() const override {
		return _inner->SpeakerIsInitialized();
	}
	int32_t InitMicrophone() override { return _inner->InitMicrophone(); }
	bool MicrophoneIsInitialized() const override {
		return _inner->MicrophoneIsInitialized();
	}
	int32_t SpeakerVolumeIsAvailable(bool *available) override {
		return _inner->SpeakerVolumeIsAvailable(available);
	}
	int32_t SetSpeakerVolume(uint32_t volume) override {
		return _inner->SetSpeakerVolume(volume);
	}
	int32_t SpeakerVolume(uint32_t *volume) const override {
		return _inner->SpeakerVolume(volume);
	}
	int32_t MaxSpeakerVolume(uint32_t *maxVolume) const override {
		return _inner->MaxSpeakerVolume(maxVolume);
	}
	int32_t MinSpeakerVolume(uint32_t *minVolume) const override {
		return _inner->MinSpeakerVolume(minVolume);
	}
	int32_t MicrophoneVolumeIsAvailable(bool *available) override {
		return _inner->MicrophoneVolumeIsAvailable(available);
	}
	int32_t SetMicrophoneVolume(uint32_t volume) override {
		return _inner->SetMicrophoneVolume(volume);
	}
	int32_t MicrophoneVolume(uint32_t *volume) const override {
		return _inner->MicrophoneVolume(volume);
	}
	int32_t MaxMicrophoneVolume(uint32_t *maxVolume) const override {
		return _inner->MaxMicrophoneVolume(maxVolume);
	}
	int32_t MinMicrophoneVolume(uint32_t *minVolume) const override {
		return _inner->MinMicrophoneVolume(minVolume);
	}
	int32_t SpeakerMuteIsAvailable(bool *available) override {
		return _inner->SpeakerMuteIsAvailable(available);
	}
	int32_t SetSpeakerMute(bool enable) override {
		return _inner->SetSpeakerMute(enable);
	}
	int32_t SpeakerMute(bool *enabled) const override {
		return _inner->SpeakerMute(enabled);
	}
	int32_t MicrophoneMuteIsAvailable(bool *available) override {
		return _inner->MicrophoneMuteIsAvailable(available);
	}
	int32_t SetMicrophoneMute(bool enable) override {
		return _inner->SetMicrophoneMute(enable);
	}
	int32_t MicrophoneMute(bool *enabled) const override {
		return _inner->MicrophoneMute(enabled);
	}
	int32_t StereoPlayoutIsAvailable(bool *available) const override {
		return _inner->StereoPlayoutIsAvailable(available);
	}
	int32_t SetStereoPlayout(bool enable) override {
		return _inner->SetStereoPlayout(enable);
	}
	int32_t StereoPlayout(bool *enabled) const override {
		return _inner->StereoPlayout(enabled);
	}
	int32_t StereoRecordingIsAvailable(bool *available) const override {
		return _inner->StereoRecordingIsAvailable(available);
	}
	int32_t SetStereoRecording(bool enable) override {
		return _inner->SetStereoRecording(enable);
	}
	int32_t StereoRecording(bool *enabled) const override {
		return _inner->StereoRecording(enabled);
	}
	int32_t PlayoutDelay(uint16_t *delayMS) const override {
		return _inner->PlayoutDelay(delayMS);
	}
	bool BuiltInAECIsAvailable() const override {
		return _inner->BuiltInAECIsAvailable();
	}
	bool BuiltInAGCIsAvailable() const override {
		return _inner->BuiltInAGCIsAvailable();
	}
	bool BuiltInNSIsAvailable() const override {
		return _inner->BuiltInNSIsAvailable();
	}
	int32_t EnableBuiltInAEC(bool enable) override {
		return _inner->EnableBuiltInAEC(enable);
	}
	int32_t EnableBuiltInAGC(bool enable) override {
		return _inner->EnableBuiltInAGC(enable);
	}
	int32_t EnableBuiltInNS(bool enable) override {
		return _inner->EnableBuiltInNS(enable);
	}
	int32_t GetPlayoutUnderrunCount() const override {
		return _inner->GetPlayoutUnderrunCount();
	}
	absl::optional<Stats> GetStats() const override {
		return _inner->GetStats();
	}

private:
	const Webrtc::AudioDeviceModulePtr _inner;
	TransportWrap _transport;

};

// Mono at kRate from any interleaved 16 bit input, appended to out.
void AppendMono(
		std::vector<int16> &out,
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate,
		uint32 targetRate) {
	if (!frames || !channels || !rate) {
		return;
	}
	const auto mono = [&](size_t frame) {
		auto sum = 0;
		for (auto c = size_t(); c != channels; ++c) {
			sum += samples[frame * channels + c];
		}
		return sum / int(channels);
	};
	if (rate == targetRate) {
		for (auto i = size_t(); i != frames; ++i) {
			out.push_back(int16(mono(i)));
		}
		return;
	}
	const auto count = size_t(uint64(frames) * targetRate / rate);
	for (auto i = size_t(); i != count; ++i) {
		const auto position = double(i) * rate / targetRate;
		const auto index = std::min(size_t(position), frames - 1);
		const auto next = std::min(index + 1, frames - 1);
		const auto t = position - double(index);
		out.push_back(int16(mono(index) * (1. - t) + mono(next) * t));
	}
}

} // namespace

int BoostDb(bool forCalls) {
	return std::clamp(GetEnhancedInt(BoostKey(forCalls)), 0, kMaxBoostDb);
}

void SetBoostDb(bool forCalls, int db) {
	SetEnhancedValue(BoostKey(forCalls), std::clamp(db, 0, kMaxBoostDb));
	EnhancedSettings::Write();
}

float GainFromDb(int db) {
	return (db <= 0) ? 1.f : float(std::pow(10., db / 20.));
}

void ApplyGain(int16 *samples, size_t count, float gain) {
	if (gain == 1.f) {
		return;
	}
	for (auto i = size_t(); i != count; ++i) {
		const auto value = samples[i] * gain;
		samples[i] = int16(std::clamp(value, -32768.f, 32767.f));
	}
}

void Tap::setSink(std::shared_ptr<Sink> sink) {
	auto lock = std::lock_guard(_mutex);
	_sink = std::move(sink);
}

std::shared_ptr<Sink> Tap::sink() const {
	auto lock = std::lock_guard(_mutex);
	return _sink;
}

auto WrappedCreator(
	Fn<void(Fn<void(Webrtc::DeviceResolvedId)>)> saveSetDeviceIdCallback,
	std::shared_ptr<Tap> tap)
-> std::function<Webrtc::AudioDeviceModulePtr(webrtc::TaskQueueFactory*)> {
	return [=](webrtc::TaskQueueFactory *factory)
	-> Webrtc::AudioDeviceModulePtr {
		auto inner = Webrtc::CreateAudioDeviceModule(
			factory,
			saveSetDeviceIdCallback);
		if (!inner) {
			return nullptr;
		}
		return rtc::make_ref_counted<DeviceWrap>(std::move(inner), tap);
	};
}

namespace {

struct EncodedVoice {
	QByteArray bytes;
	VoiceWaveform waveform;
	crl::time duration = 0;
};

// Same reduction as Media::Capture does for voice messages: 100 values 0..31.
[[nodiscard]] VoiceWaveform ReduceWaveform(const std::vector<uchar> &levels) {
	constexpr auto kCount = int64(Media::Player::kWaveformSamplesCount);
	const auto count = int64(levels.size());
	if (count < kCount) {
		return {};
	}
	auto peaks = std::vector<int64>();
	peaks.reserve(kCount + 1);
	auto peak = int64(0);
	auto sum = int64(0);
	for (const auto level : levels) {
		peak = std::max(peak, int64(level) * 256);
		sum += kCount;
		if (sum >= count) {
			sum -= count;
			peaks.push_back(peak);
			peak = 0;
		}
	}
	const auto total = std::accumulate(begin(peaks), end(peaks), int64(0));
	const auto norm = std::max(
		int64((total * 18) / (int64(peaks.size()) * 10)),
		int64(2500));
	auto result = VoiceWaveform(int(peaks.size()));
	for (auto i = 0; i != int(peaks.size()); ++i) {
		result[i] = char(std::min(peaks[i], norm) * 31 / norm);
	}
	return result;
}

// The recorder's mono s16 WAV -> OGG/Opus, set up like Media::Capture
// encodes voice messages, so it is sent and played as a real voice message.
[[nodiscard]] std::optional<EncodedVoice> EncodeVoice(
		const QString &path,
		int rate) {
	constexpr auto kWavHeader = 44;
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)
		|| file.size() <= kWavHeader
		|| !file.seek(kWavHeader)) {
		return std::nullopt;
	}
	auto res = 0;
	const auto fail = [&](const char *what) {
		LOG(("Call record: voice encode failed at %1, result %2."
			).arg(QString::fromLatin1(what)
			).arg(res));
		return std::nullopt;
	};

	auto out = FFmpeg::WriteBytesWrap();
	auto io = avio_alloc_context(
		static_cast<uchar*>(av_malloc(FFmpeg::kAVBlockSize)),
		FFmpeg::kAVBlockSize,
		1,
		&out,
		nullptr,
		&FFmpeg::WriteBytesWrap::Write,
		&FFmpeg::WriteBytesWrap::Seek);
	auto format = (AVFormatContext*)nullptr;
	auto codec = (AVCodecContext*)nullptr;
	auto frame = av_frame_alloc();
	auto packet = av_packet_alloc();
	const auto guard = gsl::finally([&] {
		av_packet_free(&packet);
		av_frame_free(&frame);
		avcodec_free_context(&codec);
		if (format) {
			avformat_free_context(format);
		}
		if (io) {
			av_freep(&io->buffer);
			avio_context_free(&io);
		}
	});
	if (!io || !frame || !packet) {
		return fail("alloc");
	}
	const auto muxer = av_guess_format("opus", nullptr, nullptr);
	if (!muxer) {
		return fail("muxer");
	}
	res = avformat_alloc_output_context2(
		&format,
		(AVOutputFormat*)muxer, // non-const in older FFmpeg
		nullptr,
		nullptr);
	if (res < 0 || !format) {
		return fail("context");
	}
	format->pb = io;
	format->flags |= AVFMT_FLAG_CUSTOM_IO;
	const auto encoder = avcodec_find_encoder(muxer->audio_codec);
	const auto stream = encoder
		? avformat_new_stream(format, encoder)
		: nullptr;
	codec = encoder ? avcodec_alloc_context3(encoder) : nullptr;
	if (!stream || !codec) {
		return fail("encoder");
	}
	codec->sample_fmt = AV_SAMPLE_FMT_FLTP;
	codec->bit_rate = 32000;
	codec->ch_layout = AV_CHANNEL_LAYOUT_MONO;
	codec->sample_rate = rate;
	codec->time_base = AVRational{ 1, rate };
	if (format->oformat->flags & AVFMT_GLOBALHEADER) {
		codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	}
	if ((res = avcodec_open2(codec, encoder, nullptr)) < 0) {
		return fail("open");
	} else if ((res = avcodec_parameters_from_context(
			stream->codecpar,
			codec)) < 0) {
		return fail("parameters");
	}
	stream->time_base = codec->time_base;
	if ((res = avformat_write_header(format, nullptr)) < 0) {
		return fail("header");
	}

	const auto frameSize = (codec->frame_size > 0)
		? codec->frame_size
		: (rate / 50);
	frame->format = codec->sample_fmt;
	frame->nb_samples = frameSize;
	frame->sample_rate = rate;
	av_channel_layout_copy(&frame->ch_layout, &codec->ch_layout);
	if ((res = av_frame_get_buffer(frame, 0)) < 0) {
		return fail("frame");
	}
	const auto drain = [&] {
		while (true) {
			res = avcodec_receive_packet(codec, packet);
			if (res == AVERROR(EAGAIN) || res == AVERROR_EOF) {
				return true;
			} else if (res < 0) {
				return false;
			}
			av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
			packet->stream_index = stream->index;
			res = av_interleaved_write_frame(format, packet);
			av_packet_unref(packet);
			if (res < 0) {
				return false;
			}
		}
	};

	auto pcm = std::vector<int16>(frameSize);
	auto levels = std::vector<uchar>();
	const auto levelEach = rate / 100;
	auto levelCount = 0;
	auto levelPeak = 0;
	auto samples = int64(0);
	while (true) {
		const auto read = file.read(
			reinterpret_cast<char*>(pcm.data()),
			qint64(frameSize) * qint64(sizeof(int16)));
		if (read < 0) {
			return fail("read");
		}
		const auto count = int(read / qint64(sizeof(int16)));
		if (!count) {
			break;
		}
		if ((res = av_frame_make_writable(frame)) < 0) {
			return fail("writable");
		}
		const auto data = reinterpret_cast<float*>(frame->data[0]);
		for (auto i = 0; i != frameSize; ++i) {
			const auto value = (i < count) ? int(pcm[i]) : 0;
			data[i] = float(value) / 32768.f;
			if (i < count) {
				levelPeak = std::max(levelPeak, std::abs(value));
				if (++levelCount == levelEach) {
					levels.push_back(uchar(std::min(levelPeak / 256, 255)));
					levelCount = levelPeak = 0;
				}
			}
		}
		frame->pts = samples;
		samples += count;
		if ((res = avcodec_send_frame(codec, frame)) < 0) {
			return fail("send");
		} else if (!drain()) {
			return fail("write");
		}
	}
	if ((res = avcodec_send_frame(codec, nullptr)) < 0 || !drain()) {
		return fail("flush");
	} else if ((res = av_write_trailer(format)) < 0) {
		return fail("trailer");
	} else if (!samples) {
		return std::nullopt;
	}
	return EncodedVoice{
		.bytes = std::move(out.content),
		.waveform = ReduceWaveform(levels),
		.duration = samples * crl::time(1000) / rate,
	};
}

void SendRecordAsFile(
		not_null<Main::Session*> session,
		const QString &path,
		const QString &title) {
	auto list = Storage::PrepareMediaList(
		QStringList{ path },
		st::sendMediaPreviewSize,
		session->premium());
	if (list.error != Ui::PreparedList::Error::None || list.files.empty()) {
		LOG(("Call record: could not prepare '%1'.").arg(path));
		return;
	}
	list.files.front().caption = TextWithTags{ title };
	auto action = Api::SendAction(session->data().history(session->user()));
	action.clearDraft = false;
	session->api().sendFiles(
		std::move(list),
		SendMediaType::File,
		nullptr,
		action);
}

} // namespace

Recorder::Recorder(not_null<Main::Session*> session, QString title)
: _session(session)
, _title(std::move(title))
, _flushTimer([=] { flush(); }) {
}

Recorder::~Recorder() {
	if (!_finished && _file.isOpen()) {
		flush();
		writeHeader(uint32(std::min(_written, uint64(0xFFFFFFFFU - 36))));
		_file.close();
	}
}

bool Recorder::start() {
	const auto folder = QDir::tempPath() + u"/64gram_records/"_q;
	QDir().mkpath(folder);
	_path = folder
		+ u"record_%1.wav"_q.arg(
			QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q));
	_file.setFileName(_path);
	if (!_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		LOG(("Call record: could not open '%1'.").arg(_path));
		return false;
	}
	writeHeader(0);
	_started = crl::now();
	_flushTimer.callEach(1000);
	return true;
}

crl::time Recorder::duration() const {
	return _started ? (crl::now() - _started) : 0;
}

void Recorder::playout(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) {
	auto lock = std::lock_guard(_mutex);
	const auto from = _pending.size();
	AppendMono(_pending, samples, frames, channels, rate, kRate);
	const auto count = _pending.size() - from;
	const auto mixed = std::min(count, _mic.size());
	for (auto i = size_t(); i != mixed; ++i) {
		const auto sum = int(_pending[from + i]) + int(_mic[i]);
		_pending[from + i] = int16(std::clamp(sum, -32768, 32767));
	}
	_mic.erase(begin(_mic), begin(_mic) + mixed);
}

void Recorder::recorded(
		const int16 *samples,
		size_t frames,
		size_t channels,
		uint32 rate) {
	auto lock = std::lock_guard(_mutex);
	AppendMono(_mic, samples, frames, channels, rate, kRate);
	// No playout is coming (no output device?): keep the voice anyway.
	const auto limit = size_t(kRate / 2);
	if (_mic.size() > limit) {
		const auto extra = _mic.size() - limit;
		_pending.insert(end(_pending), begin(_mic), begin(_mic) + extra);
		_mic.erase(begin(_mic), begin(_mic) + extra);
	}
}

void Recorder::flush() {
	auto chunk = std::vector<int16>();
	{
		auto lock = std::lock_guard(_mutex);
		chunk.swap(_pending);
	}
	if (chunk.empty() || !_file.isOpen()) {
		return;
	}
	const auto bytes = qint64(chunk.size() * sizeof(int16));
	if (_file.write(reinterpret_cast<const char*>(chunk.data()), bytes)
		!= bytes) {
		LOG(("Call record: write failed, disk full?"));
		return;
	}
	_written += uint64(bytes);
	_file.flush();
}

void Recorder::writeHeader(uint32 dataBytes) {
	const auto position = _file.pos();
	_file.seek(0);
	auto header = QByteArray();
	const auto put32 = [&](uint32 value) {
		header.append(char(value & 0xFF));
		header.append(char((value >> 8) & 0xFF));
		header.append(char((value >> 16) & 0xFF));
		header.append(char((value >> 24) & 0xFF));
	};
	const auto put16 = [&](uint16 value) {
		header.append(char(value & 0xFF));
		header.append(char((value >> 8) & 0xFF));
	};
	header.append("RIFF", 4);
	put32(36 + dataBytes);
	header.append("WAVEfmt ", 8);
	put32(16);
	put16(1); // PCM
	put16(1); // mono
	put32(kRate);
	put32(kRate * sizeof(int16));
	put16(sizeof(int16));
	put16(16);
	header.append("data", 4);
	put32(dataBytes);
	_file.write(header);
	if (position > 0) {
		_file.seek(position);
	}
}

void Recorder::finish() {
	if (_finished || !_file.isOpen()) {
		return;
	}
	_finished = true;
	_flushTimer.cancel();
	flush();
	// WAV size field is 32 bit: ~6 hours of 48 kHz mono.
	writeHeader(uint32(std::min(_written, uint64(0xFFFFFFFFU - 36))));
	_file.close();
	if (!_written) {
		QFile::remove(_path);
		return;
	}
	// Encode off the main thread: an hour of audio is ~350 MB of WAV.
	const auto weak = base::make_weak(_session.get());
	const auto path = _path;
	const auto title = _title;
	crl::async([=] {
		auto voice = std::make_shared<std::optional<EncodedVoice>>(
			EncodeVoice(path, kRate));
		crl::on_main([=] {
			const auto session = weak.get();
			if (!session) {
				return;
			} else if (!*voice) {
				SendRecordAsFile(session, path, title); // WAV fallback
				return;
			}
			QFile::remove(path);
			auto &encoded = **voice;
			auto action = Api::SendAction(
				session->data().history(session->user()));
			action.clearDraft = false;
			session->api().sendVoiceMessage(
				std::move(encoded.bytes),
				std::move(encoded.waveform),
				encoded.duration,
				false,
				action,
				TextWithTags{ title });
		});
	});
}

} // namespace Calls::AudioTap

namespace Calls {

std::shared_ptr<AudioTap::Tap> MakeAudioTap() {
	return std::make_shared<AudioTap::Tap>();
}

} // namespace Calls
