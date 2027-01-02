// SPDX-License-Identifier: GPL-3.0-or-later
/* SDL3 host audio backend (macOS/Linux). Mirrors audio_output_xaudio2.cpp:
   one SDL_AudioStream per guest voice, a small silence cushion on start or
   starvation, an inaudible pitch trim that holds that cushion against the
   device's real consumption rate, and periodic reopen on device loss. */
#include "audio_output.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kVoiceCount = RECOMP_AUDIO_OUTPUT_SLOTS; // guest voices, the reverb return and the Jukebox
constexpr uint32_t kMaxBufferBytes = 160000;
constexpr uint32_t kMinSampleRate = 1000;
constexpr uint32_t kMaxSampleRate = 200000;
/* Silence queued ahead of a new or starved voice so producer jitter (pump
   wakeups, game-thread hitches) is absorbed instead of heard as gaps. */
constexpr uint32_t kPrerollMs = 50;
/* The producer follows the host monotonic clock; the device follows its own
   crystal. Each voice trims its pitch by at most this much to stay level. */
constexpr float kRateTrim = 0.01f;
constexpr int kOutputRate = 48000;
/* Opening a device can take milliseconds on the game thread. */
constexpr Uint64 kRetryMs = 2000;
constexpr uint32_t kMaxCaptureSeconds = 60;

struct SdlVoice {
    SDL_AudioStream *stream;
    uint32_t sample_rate, channels, bits_per_sample;
    float gain, ratio, level_ms;
    uint64_t bytes_submitted;
};

std::mutex audio_mutex;
std::atomic<SDL_AudioDeviceID> audio_device{0};
float master_gain = 1.0f;
SdlVoice voices[kVoiceCount];
bool reported_nonzero[kVoiceCount];
bool attempted, summary_printed, sdl_audio_quit_pending;
/* usable: a device is open, or lost and retried until shutdown. */
std::atomic<bool> muted{false}, usable{false};
/* SDL moves a default device to its successor by itself; a stream call that
   still fails sets device_failed, and the owner thread reopens. */
std::atomic<bool> device_failed{false};
bool outage_reported;
std::string device_error;
Uint64 next_retry_ms;
std::atomic<std::thread::id> owner_thread{};
std::vector<uint8_t> silence_buffer;

unsigned long long submitted_buffers, submitted_bytes, nonzero_buffers;
unsigned long long dropped_buffers, underruns, voice_resets;

/* RECOMP_AUDIO_CAPTURE=<file.wav> (or the older RECOMP_AUDIO_DUMP) records the
   final device mix for diagnosis. A capture never overwrites an existing file. */
FILE *dump_file;
std::vector<float> dump_samples;
std::atomic<size_t> dump_written{0};
int dump_channels, dump_rate;
SDL_AudioStream *dump_converter;
int dump_src_channels, dump_src_rate;
bool dump_converter_active, dump_converter_error_reported, dump_postmix_detached;
std::atomic<bool> dump_converter_failed{false}, fail_dump_read{false};
std::atomic<const char *> dump_converter_error{nullptr};

bool onOwnerThread()
{
    const std::thread::id owner = owner_thread.load(std::memory_order_relaxed);
    return owner == std::thread::id{} || owner == std::this_thread::get_id();
}

void writeWavHeader(FILE *file, uint32_t data_bytes, int channels, int rate)
{
    auto u32 = [file](uint32_t v) { std::fwrite(&v, 4, 1, file); };
    auto u16 = [file](uint16_t v) { std::fwrite(&v, 2, 1, file); };
    std::fseek(file, 0, SEEK_SET);
    std::fwrite("RIFF", 1, 4, file); u32(36 + data_bytes);
    std::fwrite("WAVEfmt ", 1, 8, file); u32(16);
    u16(3); /* IEEE float */
    u16(static_cast<uint16_t>(channels)); u32(static_cast<uint32_t>(rate));
    u32(static_cast<uint32_t>(rate * channels * 4));
    u16(static_cast<uint16_t>(channels * 4)); u16(32);
    std::fwrite("data", 1, 4, file); u32(data_bytes);
}

void markDumpConverterFailed(const char *reason)
{
    const char *expected = nullptr;
    dump_converter_error.compare_exchange_strong(
        expected, reason, std::memory_order_release, std::memory_order_relaxed);
    dump_converter_failed.store(true, std::memory_order_release);
}

void reportDumpConverterFailureLocked()
{
    if (!dump_converter_error_reported && dump_converter_failed.load(std::memory_order_acquire)) {
        const char *reason = dump_converter_error.load(std::memory_order_acquire);
        std::fprintf(stderr, "[audio-output] capture conversion failed: %s\n",
            reason ? reason : "unknown error");
        dump_converter_error_reported = true;
    }
}

bool drainDumpConverter()
{
    if (!dump_file || !dump_converter || dump_channels <= 0) return true;
    const size_t pos = dump_written.load(std::memory_order_relaxed);
    if (pos >= dump_samples.size()) return true;
    const size_t frame_bytes = static_cast<size_t>(dump_channels) * sizeof(float);
    const size_t avail_bytes = (dump_samples.size() - pos) * sizeof(float);
    const size_t max_int_aligned = static_cast<size_t>(INT_MAX) - (static_cast<size_t>(INT_MAX) % frame_bytes);
    const int max_bytes = static_cast<int>(std::min(avail_bytes, max_int_aligned));
    if (max_bytes <= 0) return true;
    const int got = fail_dump_read.load(std::memory_order_relaxed)
        ? -1
        : SDL_GetAudioStreamData(dump_converter, dump_samples.data() + pos, max_bytes);
    if (got < 0) {
        markDumpConverterFailed("SDL_GetAudioStreamData failed");
        SDL_ClearAudioStream(dump_converter);
        return false;
    }
    if (got > 0) {
        dump_written.store(pos + static_cast<size_t>(got) / sizeof(float), std::memory_order_release);
    }
    return true;
}

bool flushDumpConverter()
{
    if (!dump_converter) return true;
    if (!SDL_FlushAudioStream(dump_converter)) {
        markDumpConverterFailed("SDL_FlushAudioStream failed");
        SDL_ClearAudioStream(dump_converter);
        return false;
    }
    const bool ok = drainDumpConverter();
    dump_converter_active = false;
    return ok;
}

void drainAndDestroyDumpConverter()
{
    reportDumpConverterFailureLocked();
    if (dump_converter) {
        if (!dump_converter_failed.load(std::memory_order_acquire) && dump_converter_active) {
            flushDumpConverter();
            reportDumpConverterFailureLocked();
        }
        SDL_DestroyAudioStream(dump_converter);
        dump_converter = nullptr;
    }
    dump_src_channels = 0;
    dump_src_rate = 0;
    dump_converter_active = false;
    dump_converter_failed.store(false, std::memory_order_release);
    dump_converter_error.store(nullptr, std::memory_order_release);
    dump_converter_error_reported = false;
}

void SDLCALL dumpPostmix(void *, const SDL_AudioSpec *spec, float *buffer, int buflen)
{
    if (!dump_file || buflen <= 0 || spec->channels <= 0 || spec->freq <= 0) return;
    if (dump_written.load(std::memory_order_relaxed) >= dump_samples.size()) return;
    if (spec->channels == dump_channels && spec->freq == dump_rate) {
        if (dump_converter_active) flushDumpConverter();
        const size_t pos = dump_written.load(std::memory_order_relaxed);
        if (pos >= dump_samples.size()) return;
        const size_t count = static_cast<size_t>(buflen) / sizeof(float);
        const size_t copy = std::min(count, dump_samples.size() - pos);
        std::memcpy(dump_samples.data() + pos, buffer, copy * sizeof(float));
        dump_written.store(pos + copy, std::memory_order_release);
        return;
    }
    if (dump_converter_failed.load(std::memory_order_relaxed)) return;
    const SDL_AudioSpec src_spec{SDL_AUDIO_F32, spec->channels, spec->freq};
    const SDL_AudioSpec dst_spec{SDL_AUDIO_F32, dump_channels, dump_rate};
    if (!dump_converter) {
        dump_converter = SDL_CreateAudioStream(&src_spec, &dst_spec);
        if (!dump_converter) {
            markDumpConverterFailed("SDL_CreateAudioStream failed");
            return;
        }
        dump_src_channels = spec->channels;
        dump_src_rate = spec->freq;
        dump_converter_active = true;
    } else if (!dump_converter_active || spec->channels != dump_src_channels || spec->freq != dump_src_rate) {
        if (dump_converter_active && !flushDumpConverter()) return;
        if (!SDL_ClearAudioStream(dump_converter) ||
            !SDL_SetAudioStreamFormat(dump_converter, &src_spec, &dst_spec)) {
            markDumpConverterFailed("SDL_SetAudioStreamFormat failed");
            SDL_ClearAudioStream(dump_converter);
            return;
        }
        dump_src_channels = spec->channels;
        dump_src_rate = spec->freq;
        dump_converter_active = true;
    }
    if (!SDL_PutAudioStreamData(dump_converter, buffer, buflen)) {
        markDumpConverterFailed("SDL_PutAudioStreamData failed");
        SDL_ClearAudioStream(dump_converter);
        return;
    }
    drainDumpConverter();
}

void attachDumpCallback(SDL_AudioDeviceID dev, const SDL_AudioSpec &spec)
{
    if (!dump_file) return;
    if (spec.channels == dump_channels && spec.freq == dump_rate) {
        if (!SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr)) {
            std::fprintf(stderr, "[audio-output] capture stopped: postmix callback failed: %s\n", SDL_GetError());
        }
        return;
    }
    if (spec.channels <= 0 || spec.freq <= 0) {
        std::fprintf(stderr, "[audio-output] capture paused: invalid reopened format %dch/%dHz\n",
            spec.channels, spec.freq);
        return;
    }
    const SDL_AudioSpec src_spec{SDL_AUDIO_F32, spec.channels, spec.freq};
    const SDL_AudioSpec dst_spec{SDL_AUDIO_F32, dump_channels, dump_rate};
    dump_converter = SDL_CreateAudioStream(&src_spec, &dst_spec);
    if (!dump_converter) {
        std::fprintf(stderr, "[audio-output] capture stopped: failed to convert %dch/%dHz -> %dch/%dHz: %s\n",
            spec.channels, spec.freq, dump_channels, dump_rate, SDL_GetError());
        return;
    }
    dump_src_channels = spec.channels;
    dump_src_rate = spec.freq;
    dump_converter_active = true;
    if (!SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr)) {
        std::fprintf(stderr, "[audio-output] capture stopped: postmix callback failed: %s\n", SDL_GetError());
        SDL_DestroyAudioStream(dump_converter);
        dump_converter = nullptr;
        dump_src_channels = 0;
        dump_src_rate = 0;
        dump_converter_active = false;
        return;
    }
    std::fprintf(stderr, "[audio-output] capture converting %dch/%dHz -> %dch/%dHz\n",
        spec.channels, spec.freq, dump_channels, dump_rate);
}

std::string currentSdlError(const char *fallback)
{
    const char *err = SDL_GetError();
    return err && *err ? std::string(err) : std::string(fallback);
}

void markDeviceFailed(std::string detail)
{
    if (!device_failed.load(std::memory_order_relaxed)) {
        device_error = std::move(detail);
    }
    device_failed.store(true, std::memory_order_release);
}

void reportOutage(const char *what, const char *detail = nullptr)
{
    const char *reason = detail && *detail ? detail : SDL_GetError();
    if (!outage_reported) {
        std::fprintf(stderr, "[audio-output] %s, retrying: %s\n", what,
            reason && *reason ? reason : "unknown error");
    }
    outage_reported = true;
}

void dropBuffer(uint32_t slot, const char *reason)
{
    ++dropped_buffers;
    if (dropped_buffers <= 4 || (dropped_buffers & (dropped_buffers - 1)) == 0) {
        std::fprintf(stderr, "[audio-output] dropped=%llu slot=%u reason=%s\n",
            dropped_buffers, slot, reason);
    }
}

void destroyVoice(SdlVoice &voice)
{
    if (voice.stream) SDL_DestroyAudioStream(voice.stream);
    voice = {};
}

bool putData(SdlVoice &voice, uint32_t slot, const void *data, uint32_t bytes)
{
    if (!SDL_PutAudioStreamData(voice.stream, data, static_cast<int>(bytes))) {
        markDeviceFailed(currentSdlError("dry stream put failed"));
        dropBuffer(slot, "put-data");
        return false;
    }
    voice.bytes_submitted += bytes;
    return true;
}

void closeOutput(bool quit_subsystem = true)
{
    for (auto &voice : voices) destroyVoice(voice);
    const SDL_AudioDeviceID dev = audio_device.exchange(0, std::memory_order_acq_rel);
    if (dev != 0) {
        SDL_CloseAudioDevice(dev);
        drainAndDestroyDumpConverter();
        if (quit_subsystem) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            sdl_audio_quit_pending = false;
        } else {
            sdl_audio_quit_pending = true;
        }
    } else {
        drainAndDestroyDumpConverter();
        if (quit_subsystem && sdl_audio_quit_pending) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            sdl_audio_quit_pending = false;
        }
    }
    dump_postmix_detached = false;
    device_error.clear();
    device_failed.store(false, std::memory_order_release);
}

bool openMainDevice()
{
    const bool reopening = outage_reported;
    if (sdl_audio_quit_pending) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_audio_quit_pending = false;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        reportOutage("SDL audio init failed");
        return false;
    }
    /* Float output keeps headroom while SDL sums voices; it is CoreAudio's
       native format, so no extra integer conversion stage is added. */
    const SDL_AudioSpec want{SDL_AUDIO_F32, 2, kOutputRate};
    const SDL_AudioDeviceID dev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want);
    if (dev == 0) {
        reportOutage("SDL open audio device failed");
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    SDL_AudioSpec spec{};
    int frames = 0;
    if (!SDL_SetAudioDeviceGain(dev, master_gain)) {
        reportOutage("SDL set audio device gain failed");
        SDL_CloseAudioDevice(dev);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    if (!SDL_GetAudioDeviceFormat(dev, &spec, &frames) || spec.freq <= 0 || spec.channels <= 0) {
        reportOutage("SDL get audio device format failed");
        SDL_CloseAudioDevice(dev);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }

    const char *capture_path = std::getenv("RECOMP_AUDIO_CAPTURE");
    const char *dump_path = capture_path ? capture_path : std::getenv("RECOMP_AUDIO_DUMP");
    if (dump_file) {
        attachDumpCallback(dev, spec); /* a reopened device goes on with the recording */
    } else if (dump_path && *dump_path) {
        /* Skip the capture buffer allocation when an exclusive capture path
           already exists; wbx remains the final no-overwrite check. Allocate
           before opening so OOM never truncates a legacy RECOMP_AUDIO_DUMP. */
        bool skip_capture = false;
        if (capture_path) {
            if (FILE *existing = std::fopen(dump_path, "rb")) {
                std::fclose(existing);
                skip_capture = true;
            }
        }
        if (!skip_capture) {
            const size_t cap_samples = static_cast<size_t>(kMaxCaptureSeconds) *
                static_cast<size_t>(spec.freq) * static_cast<size_t>(spec.channels);
            bool allocated = false;
            try {
                dump_samples.resize(cap_samples);
                allocated = true;
            } catch (const std::bad_alloc &) {
                std::fprintf(stderr, "[audio-output] capture disabled: allocation failed\n");
            }
            if (allocated) {
                dump_file = std::fopen(dump_path, capture_path ? "wbx" : "wb");
                if (dump_file) {
                    dump_channels = spec.channels;
                    dump_rate = spec.freq;
                    dump_written.store(0, std::memory_order_relaxed);
                    writeWavHeader(dump_file, 0, dump_channels, dump_rate);
                    if (!SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr)) {
                        std::fprintf(stderr,
                            "[audio-output] capture disabled: postmix callback failed (%s); "
                            "incomplete file retained\n", SDL_GetError());
                        std::fclose(dump_file);
                        dump_file = nullptr;
                        dump_samples.clear();
                        dump_samples.shrink_to_fit();
                    }
                } else {
                    dump_samples.clear();
                    dump_samples.shrink_to_fit();
                }
            }
        }
    }
    if (!SDL_ResumeAudioDevice(dev)) {
        reportOutage("SDL resume audio device failed");
        SDL_CloseAudioDevice(dev);
        drainAndDestroyDumpConverter();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    audio_device.store(dev, std::memory_order_release);
    std::fprintf(stderr,
        "[audio-output] %s backend=sdl3 master_gain=%.6f driver=%s "
        "freq=%d channels=%d format=0x%04x frames=%d\n",
        reopening ? "reopened" : "initialized", static_cast<double>(master_gain),
        SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "unknown",
        spec.freq, spec.channels, static_cast<unsigned>(spec.format), frames);
    return true;
}

void openMissingDevice()
{
    if (audio_device.load(std::memory_order_relaxed) != 0 || SDL_GetTicks() < next_retry_ms) return;
    if (openMainDevice()) {
        outage_reported = false;
    } else {
        next_retry_ms = SDL_GetTicks() + kRetryMs;
    }
}

void initializeLocked()
{
    if (attempted) {
        if (!usable.load(std::memory_order_relaxed) || !onOwnerThread()) return;
        reportDumpConverterFailureLocked();
        if (device_failed.load(std::memory_order_relaxed)) {
            const std::string detail = device_error;
            reportOutage("device lost", detail.c_str());
            closeOutput();
            next_retry_ms = SDL_GetTicks() + kRetryMs;
        }
        openMissingDevice();
        return;
    }
    attempted = true;
    muted.store(false, std::memory_order_relaxed);
    usable.store(false, std::memory_order_relaxed);
    owner_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);

    double gain = 1.0;
    const char *setting = std::getenv("RECOMP_AUDIO_GAIN");
    if (setting) {
        char *end;
        gain = std::strtod(setting, &end);
        if (end == setting || *end != '\0' || !std::isfinite(gain) ||
            gain < 0.0 || gain > 1.0) {
            std::fprintf(stderr,
                "[audio-output] muted invalid RECOMP_AUDIO_GAIN (expected 0..1)\n");
            return;
        }
    }
    if (gain == 0.0) {
        muted.store(true, std::memory_order_relaxed);
        std::fprintf(stderr, "[audio-output] muted RECOMP_AUDIO_GAIN=0\n");
        return;
    }
    master_gain = static_cast<float>(gain);
    usable.store(true, std::memory_order_relaxed);
    next_retry_ms = 0;
    openMissingDevice();
}

} // namespace

extern "C" int recomp_audio_output_enabled(void)
{
    if (device_failed.load(std::memory_order_acquire)) return 0;
    return audio_device.load(std::memory_order_acquire) != 0 ? 1 : 0;
}

extern "C" int recomp_audio_output_set_gain(float gain)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (!usable.load(std::memory_order_relaxed) || !std::isfinite(gain) ||
        gain < 0.0f || gain > 1.0f) {
        return 0;
    }
    master_gain = gain;
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    if (dev != 0 && !device_failed.load(std::memory_order_relaxed) &&
        !SDL_SetAudioDeviceGain(dev, gain)) {
        markDeviceFailed(currentSdlError("set audio device gain failed"));
    }
    return 1;
}

extern "C" void recomp_audio_output_initialize(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    initializeLocked();
}

extern "C" void recomp_audio_output_shutdown(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (onOwnerThread() && sdl_audio_quit_pending) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_audio_quit_pending = false;
    }
    if (summary_printed) return;
    /* Watchdog atexit can run off the owner thread: always close the device to
       stop postmix callbacks and flush capture before static destruction,
       leaving SDL_QuitSubSystem on the owner thread. */
    closeOutput(onOwnerThread());
    usable.store(false, std::memory_order_relaxed);
    muted.store(false, std::memory_order_relaxed);
    outage_reported = false;
    fail_dump_read.store(false, std::memory_order_relaxed);
    master_gain = 1.0f;
    if (dump_file) {
        const size_t written = dump_written.load(std::memory_order_acquire);
        if (!dump_samples.empty() && written >= dump_samples.size()) {
            std::fprintf(stderr, "[audio-output] capture truncated at %u seconds\n", kMaxCaptureSeconds);
        }
        const uint32_t data_bytes = static_cast<uint32_t>(written * sizeof(float));
        writeWavHeader(dump_file, data_bytes, dump_channels, dump_rate);
        if (written > 0) std::fwrite(dump_samples.data(), sizeof(float), written, dump_file);
        std::fclose(dump_file);
        dump_file = nullptr;
        dump_samples.clear();
        dump_samples.shrink_to_fit();
        dump_written.store(0, std::memory_order_relaxed);
    }
    attempted = true;
    summary_printed = true;
    std::fprintf(stderr,
        "[audio-output] summary submitted_buffers=%llu submitted_bytes=%llu "
        "nonzero_buffers=%llu dropped_buffers=%llu underruns=%llu voice_resets=%llu\n",
        submitted_buffers, submitted_bytes, nonzero_buffers, dropped_buffers,
        underruns, voice_resets);
}

extern "C" void recomp_audio_output_test_reset(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (onOwnerThread() && sdl_audio_quit_pending) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_audio_quit_pending = false;
    }
    attempted = false;
    summary_printed = false;
    usable.store(false, std::memory_order_relaxed);
    muted.store(false, std::memory_order_relaxed);
    device_failed.store(false, std::memory_order_relaxed);
    outage_reported = false;
    device_error.clear();
    next_retry_ms = 0;
    fail_dump_read.store(false, std::memory_order_relaxed);
    dump_postmix_detached = false;
    dump_converter_active = false;
    dump_converter_failed.store(false, std::memory_order_relaxed);
    dump_converter_error.store(nullptr, std::memory_order_relaxed);
    dump_converter_error_reported = false;
    master_gain = 1.0f;
    owner_thread.store(std::thread::id{}, std::memory_order_relaxed);
}

/* Closes the device behind the backend's back, as a lost one. */
extern "C" void recomp_audio_output_test_lose_device(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    if (dev != 0) SDL_CloseAudioDevice(dev);
}

extern "C" void recomp_audio_output_test_retry_now(void)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    next_retry_ms = 0;
}

extern "C" void recomp_audio_output_test_set_dump_postmix_detached(int detached)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    const bool want_detached = detached != 0;
    if (dev == 0) {
        dump_postmix_detached = false;
        return;
    }
    if (want_detached && !dump_postmix_detached) {
        dump_postmix_detached = SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    } else if (!want_detached && dump_postmix_detached) {
        SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr);
        dump_postmix_detached = false;
    }
}

extern "C" void recomp_audio_output_test_dump_postmix(int channels, int freq, float *buffer, int bytes)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    const bool temp_detach = dev != 0 && !dump_postmix_detached &&
        SDL_SetAudioPostmixCallback(dev, nullptr, nullptr);
    const SDL_AudioSpec spec{SDL_AUDIO_F32, channels, freq};
    dumpPostmix(nullptr, &spec, buffer, bytes);
    if (temp_detach) SDL_SetAudioPostmixCallback(dev, dumpPostmix, nullptr);
}

extern "C" void recomp_audio_output_test_fail_dump_read(int fail)
{
    fail_dump_read.store(fail != 0, std::memory_order_relaxed);
}

extern "C" void recomp_audio_output_reset_voice(uint32_t slot)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    if (slot < kVoiceCount && voices[slot].stream) {
        ++voice_resets;
        destroyVoice(voices[slot]);
        reported_nonzero[slot] = false;
    }
}

extern "C" void recomp_audio_output_submit(
    uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t sample_rate, uint32_t channels, uint32_t bits_per_sample,
    int32_t volume_hundredth_db)
{
    std::lock_guard<std::mutex> lock(audio_mutex);
    initializeLocked();
    const SDL_AudioDeviceID dev = audio_device.load(std::memory_order_relaxed);
    if (dev == 0 || device_failed.load(std::memory_order_relaxed) || bytes == 0) return;
    if (slot >= kVoiceCount || !pcm || bytes > kMaxBufferBytes ||
        sample_rate < kMinSampleRate || sample_rate > kMaxSampleRate ||
        (channels != 1 && channels != 2) ||
        (bits_per_sample != 8 && bits_per_sample != 16 && bits_per_sample != 32)) {
        dropBuffer(slot, "invalid-pcm");
        return;
    }
    const uint32_t block_align = channels * (bits_per_sample / 8);
    if (bytes % block_align != 0) {
        dropBuffer(slot, "partial-frame");
        return;
    }

    SdlVoice &voice = voices[slot];
    if (voice.stream && SDL_GetAudioStreamDevice(voice.stream) == 0) {
        markDeviceFailed("dry stream detached from device");
        dropBuffer(slot, "detached");
        return;
    }
    if (voice.stream && (voice.sample_rate != sample_rate ||
        voice.channels != channels || voice.bits_per_sample != bits_per_sample)) {
        destroyVoice(voice);
        reported_nonzero[slot] = false;
    }
    if (!voice.stream) {
        SDL_AudioSpec src{};
        /* 32-bit voices are IEEE float, 1.0 full scale (DOA3's HRTF mix). */
        src.format = bits_per_sample == 8 ? SDL_AUDIO_U8
            : bits_per_sample == 16 ? SDL_AUDIO_S16LE : SDL_AUDIO_F32LE;
        src.channels = static_cast<int>(channels);
        src.freq = static_cast<int>(sample_rate);
        voice.stream = SDL_CreateAudioStream(&src, nullptr);
        if (!voice.stream) {
            dropBuffer(slot, "create-stream");
            return;
        }
        if (!SDL_BindAudioStream(dev, voice.stream)) {
            markDeviceFailed(currentSdlError("bind audio stream failed"));
            dropBuffer(slot, "bind-stream");
            destroyVoice(voice);
            return;
        }
        voice.sample_rate = sample_rate;
        voice.channels = channels;
        voice.bits_per_sample = bits_per_sample;
        voice.gain = 1.0f;
        voice.ratio = 1.0f;
        voice.level_ms = kPrerollMs;
    }

    if (volume_hundredth_db < -10000) volume_hundredth_db = -10000;
    if (volume_hundredth_db > 0) volume_hundredth_db = 0;
    const float gain = volume_hundredth_db == -10000 ? 0.0f :
        std::pow(10.0f, volume_hundredth_db / 2000.0f);
    if (gain != voice.gain) {
        voice.gain = gain;
        SDL_SetAudioStreamGain(voice.stream, gain);
    }

    const int queued = SDL_GetAudioStreamQueued(voice.stream);
    if (queued > 0 && static_cast<uint32_t>(queued) >= kMaxBufferBytes) {
        dropBuffer(slot, "queue-full");
        return;
    }
    const bool starved = queued <= 0;
    if (starved && voice.bytes_submitted > 0) ++underruns;
    const uint8_t silence = bits_per_sample == 8 ? 0x80 : 0;
    float queued_ms = queued > 0 ?
        static_cast<float>(queued / block_align) * 1000.0f / sample_rate : 0.0f;
    if (starved) {
        const uint32_t preroll = sample_rate * kPrerollMs / 1000 * block_align;
        if (silence_buffer.size() < preroll) silence_buffer.resize(preroll);
        std::memset(silence_buffer.data(), silence, preroll);
        if (!putData(voice, slot, silence_buffer.data(), preroll)) return;
        queued_ms = static_cast<float>(kPrerollMs);
        voice.level_ms = queued_ms;
    }
    voice.level_ms += (queued_ms - voice.level_ms) / 16.0f; /* smooths pump jitter */
    float ratio = 1.0f + (voice.level_ms - kPrerollMs) / 10000.0f;
    if (ratio < 1.0f - kRateTrim) ratio = 1.0f - kRateTrim;
    if (ratio > 1.0f + kRateTrim) ratio = 1.0f + kRateTrim;
    if (std::fabs(ratio - voice.ratio) >= 0.0005f) {
        voice.ratio = ratio;
        SDL_SetAudioStreamFrequencyRatio(voice.stream, ratio);
    }
    if (!putData(voice, slot, pcm, bytes)) return;

    ++submitted_buffers;
    submitted_bytes += bytes;
    bool nonzero = false;
    if (bits_per_sample == 32) {
        for (uint32_t i = 0; i < bytes && !nonzero; i += sizeof(float)) {
            float sample;
            std::memcpy(&sample, pcm + i, sizeof sample);
            nonzero = sample != 0.0f;
        }
    } else {
        for (uint32_t i = 0; i < bytes && !nonzero; ++i) nonzero = pcm[i] != silence;
    }
    if (nonzero) ++nonzero_buffers;
    if (submitted_buffers == 1 || (nonzero && !reported_nonzero[slot])) {
        std::fprintf(stderr,
            "[audio-output] submitted slot=%u bytes=%u rate=%u channels=%u "
            "bits=%u nonzero=%u gain=%.6f\n",
            slot, bytes, sample_rate, channels, bits_per_sample,
            nonzero ? 1u : 0u, static_cast<double>(gain));
    }
    if (nonzero) reported_nonzero[slot] = true;
}
