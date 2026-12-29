#include <oboe/Oboe.h>
#include <android/log.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>

namespace {
constexpr uint32_t kCapacity = 1u << 15;
constexpr uint32_t kMask = kCapacity - 1;
constexpr int kMaxChannels = 2;
constexpr char kTag[] = "RE3Oboe";

class AudioSink final : public oboe::AudioStreamDataCallback {
public:
    int open(int32_t rate, int32_t channels) {
        std::lock_guard<std::mutex> lock(control_);
        if (stream_) return 0;
        if (rate <= 0 || channels <= 0 || channels > kMaxChannels) return -1;
        channels_ = channels;
        read_.store(0, std::memory_order_relaxed);
        write_.store(0, std::memory_order_relaxed);
        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
               ->setFormat(oboe::AudioFormat::Float)
               ->setChannelCount(channels)
               ->setSampleRate(rate)
               ->setSharingMode(oboe::SharingMode::Shared)
               ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
               ->setDataCallback(this);
        auto result = builder.openStream(stream_);
        if (result != oboe::Result::OK) {
            builder.setPerformanceMode(oboe::PerformanceMode::None);
            result = builder.openStream(stream_);
        }
        if (result != oboe::Result::OK || !stream_) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "openStream failed: %s", oboe::convertToText(result));
            stream_.reset();
            return -1;
        }
        const int32_t burst = stream_->getFramesPerBurst();
        result = stream_->requestStart();
        if (result != oboe::Result::OK) {
            __android_log_print(ANDROID_LOG_ERROR, kTag, "requestStart failed: %s", oboe::convertToText(result));
            stream_->close();
            stream_.reset();
            return -1;
        }
        __android_log_print(ANDROID_LOG_INFO, kTag,
            "opened rate=%d channels=%d burst=%d buffer=%d sharing=%s performance=%s",
            stream_->getSampleRate(), stream_->getChannelCount(), burst,
            stream_->getBufferSizeInFrames(),
            oboe::convertToText(stream_->getSharingMode()),
            oboe::convertToText(stream_->getPerformanceMode()));
        burst_ = burst > 0 ? burst : 256;
        return 0;
    }

    void close() {
        std::lock_guard<std::mutex> lock(control_);
        if (stream_) {
            stream_->requestStop();
            stream_->close();
            stream_.reset();
        }
    }

    void pause() {
        if (stream_) stream_->requestPause();
    }
    void resume() {
        if (stream_) stream_->requestStart();
    }
    void clear() {
        read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
    }
    int queued() const {
        return static_cast<int>(write_.load(std::memory_order_acquire) -
                                read_.load(std::memory_order_acquire));
    }
    int burst() const { return burst_; }

    void write(const float *input, int frames) {
        if (!input || frames <= 0 || channels_ <= 0) return;
        uint32_t w = write_.load(std::memory_order_relaxed);
        const uint32_t r = read_.load(std::memory_order_acquire);
        const uint32_t freeFrames = kCapacity - (w - r);
        const uint32_t count = static_cast<uint32_t>(frames) < freeFrames
            ? static_cast<uint32_t>(frames) : freeFrames;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t slot = ((w + i) & kMask) * static_cast<uint32_t>(channels_);
            for (int ch = 0; ch < channels_; ++ch)
                ring_[slot + static_cast<uint32_t>(ch)] =
                    input[static_cast<size_t>(i) * static_cast<size_t>(channels_) + static_cast<size_t>(ch)];
        }
        write_.store(w + count, std::memory_order_release);
    }

    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *, void *audioData,
                                          int32_t numFrames) override {
        auto *out = static_cast<float *>(audioData);
        uint32_t r = read_.load(std::memory_order_relaxed);
        const uint32_t w = write_.load(std::memory_order_acquire);
        const uint32_t available = w - r;
        const uint32_t count = available < static_cast<uint32_t>(numFrames)
            ? available : static_cast<uint32_t>(numFrames);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t slot = ((r + i) & kMask) * static_cast<uint32_t>(channels_);
            for (int ch = 0; ch < channels_; ++ch)
                out[static_cast<size_t>(i) * static_cast<size_t>(channels_) + static_cast<size_t>(ch)] =
                    ring_[slot + static_cast<uint32_t>(ch)];
        }
        const size_t total = static_cast<size_t>(numFrames) * static_cast<size_t>(channels_);
        const size_t used = static_cast<size_t>(count) * static_cast<size_t>(channels_);
        if (used < total) std::memset(out + used, 0, (total - used) * sizeof(float));
        read_.store(r + count, std::memory_order_release);
        return oboe::DataCallbackResult::Continue;
    }

private:
    std::array<float, kCapacity * kMaxChannels> ring_{};
    std::atomic<uint32_t> read_{0}, write_{0};
    std::mutex control_;
    std::shared_ptr<oboe::AudioStream> stream_;
    int channels_ = 2;
    int burst_ = 256;
};

AudioSink g_sink;
} // namespace

extern "C" int w64_audio_sink_open(int rate, int channels) { return g_sink.open(rate, channels); }
extern "C" void w64_audio_sink_write(const float *frames, int count) { g_sink.write(frames, count); }
extern "C" int w64_audio_sink_queued(void) { return g_sink.queued(); }
extern "C" int w64_audio_sink_dev_frames(void) { return g_sink.burst(); }
extern "C" void w64_audio_sink_pause(void) { g_sink.pause(); }
extern "C" void w64_audio_sink_clear(void) { g_sink.clear(); }
extern "C" void w64_audio_sink_resume(void) { g_sink.resume(); }
