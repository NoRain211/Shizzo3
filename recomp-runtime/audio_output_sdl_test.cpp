// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_output.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" void recomp_audio_output_test_reset(void);
extern "C" void recomp_audio_output_test_lose_device(void);
extern "C" void recomp_audio_output_test_retry_now(void);
extern "C" void recomp_audio_output_test_set_dump_postmix_detached(int detached);
extern "C" void recomp_audio_output_test_dump_postmix(int channels, int freq, float *buffer, int bytes);
extern "C" void recomp_audio_output_test_fail_dump_read(int fail);

static void check_fail(const char *expr, const char *file, int line)
{
    std::fprintf(stderr, "Check failed at %s:%d: %s\n", file, line, expr);
    std::abort();
}
#define CHECK(expr) do { if (!(expr)) check_fail(#expr, __FILE__, __LINE__); } while (0)

int main()
{
    // The dummy driver needs no audio device, so initialization must succeed.
    setenv("SDL_AUDIO_DRIVER", "dummy", 1);
    unsetenv("RECOMP_AUDIO_CAPTURE");
    unsetenv("RECOMP_AUDIO_DUMP");

    // Initially disabled before init
    CHECK(recomp_audio_output_enabled() == 0);

    // Test with valid gain first so real SDL audio initialization is exercised
    setenv("RECOMP_AUDIO_GAIN", "0.5", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    CHECK(recomp_audio_output_set_gain(0.75f) != 0);
    CHECK(recomp_audio_output_set_gain(-0.1f) == 0);
    CHECK(recomp_audio_output_set_gain(1.5f) == 0);

    // Test submitting audio
    std::vector<int16_t> pcm_stereo_16(480 * 2, 0);
    for (size_t i = 0; i < pcm_stereo_16.size(); ++i) {
        pcm_stereo_16[i] = static_cast<int16_t>(1000 * std::sin(i * 0.1));
    }

    // Submit stereo 48000 Hz 16-bit
    recomp_audio_output_submit(
        0, reinterpret_cast<const uint8_t *>(pcm_stereo_16.data()),
        static_cast<uint32_t>(pcm_stereo_16.size() * sizeof(int16_t)),
        48000, 2, 16, 0);

    // Submit mono 22050 Hz 8-bit
    std::vector<uint8_t> pcm_mono_8(220, 128);
    recomp_audio_output_submit(
        1, pcm_mono_8.data(), static_cast<uint32_t>(pcm_mono_8.size()),
        22050, 1, 8, -600);

    // Submit stereo 48000 Hz 32-bit float, as the HRTF mixer does
    std::vector<float> pcm_float(480 * 2, 0.25f);
    recomp_audio_output_submit(
        2, reinterpret_cast<const uint8_t *>(pcm_float.data()),
        static_cast<uint32_t>(pcm_float.size() * sizeof(float)),
        48000, 2, 32, 0);

    // Test invalid submissions (should be safely dropped)
    recomp_audio_output_submit(999, pcm_mono_8.data(), 10, 44100, 1, 8, 0); // invalid slot
    recomp_audio_output_submit(0, nullptr, 100, 44100, 1, 8, 0); // null pcm
    recomp_audio_output_submit(0, pcm_mono_8.data(), 3, 44100, 2, 16, 0); // unaligned block

    // Device loss on a bound voice is detected, cleared on owner thread, and reopened on retry.
    recomp_audio_output_test_lose_device();
    recomp_audio_output_submit(
        0, reinterpret_cast<const uint8_t *>(pcm_stereo_16.data()),
        static_cast<uint32_t>(pcm_stereo_16.size() * sizeof(int16_t)),
        48000, 2, 16, 0);
    CHECK(recomp_audio_output_enabled() == 0);
    // Non-owner thread does not reopen the device.
    std::thread([] { recomp_audio_output_initialize(); }).join();
    CHECK(recomp_audio_output_enabled() == 0);
    // Owner thread closes the lost device and waits for the retry window; gain still sticks.
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() == 0);
    CHECK(recomp_audio_output_set_gain(0.4f) != 0);
    // Once the retry window opens, the owner thread reopens and accepts audio again.
    recomp_audio_output_test_retry_now();
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    recomp_audio_output_submit(
        0, reinterpret_cast<const uint8_t *>(pcm_stereo_16.data()),
        static_cast<uint32_t>(pcm_stereo_16.size() * sizeof(int16_t)),
        48000, 2, 16, 0);
    CHECK(recomp_audio_output_enabled() != 0);

    // Test reset voice
    recomp_audio_output_reset_voice(0);
    recomp_audio_output_reset_voice(1);
    recomp_audio_output_reset_voice(255);

    // Shutdown
    recomp_audio_output_shutdown();
    CHECK(recomp_audio_output_enabled() == 0);
    CHECK(recomp_audio_output_set_gain(0.5f) == 0);

    // Capture format switch + off-owner (watchdog) shutdown flush inside a private temp dir.
    recomp_audio_output_test_reset();
    char temp_dir[] = "/tmp/doa3-audio-sdl-XXXXXX";
    CHECK(mkdtemp(temp_dir) != nullptr);
    const std::string dump_path = std::string(temp_dir) + "/capture.wav";
    setenv("RECOMP_AUDIO_CAPTURE", dump_path.c_str(), 1);
    setenv("RECOMP_AUDIO_GAIN", "1", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() != 0);
    recomp_audio_output_test_set_dump_postmix_detached(1);
    std::vector<float> mono_24k(240, 0.25f);
    recomp_audio_output_test_dump_postmix(1, 24000, mono_24k.data(),
        static_cast<int>(mono_24k.size() * sizeof(float)));
    std::vector<float> stereo_48k(480 * 2, 0.5f);
    recomp_audio_output_test_dump_postmix(2, 48000, stereo_48k.data(),
        static_cast<int>(stereo_48k.size() * sizeof(float)));
    recomp_audio_output_test_fail_dump_read(1);
    recomp_audio_output_test_dump_postmix(1, 24000, mono_24k.data(),
        static_cast<int>(mono_24k.size() * sizeof(float)));
    recomp_audio_output_initialize();
    // Shut down from a worker thread (as watchdog atexit does): device closes and WAV flushes.
    std::thread([] { recomp_audio_output_shutdown(); }).join();
    CHECK(recomp_audio_output_enabled() == 0);
    unsetenv("RECOMP_AUDIO_CAPTURE");
    FILE *wav = std::fopen(dump_path.c_str(), "rb");
    CHECK(wav != nullptr);
    std::fseek(wav, 0, SEEK_END);
    const long wav_size = std::ftell(wav);
    std::fclose(wav);
    std::remove(dump_path.c_str());
    rmdir(temp_dir);
    CHECK(wav_size > 44);

    // Reset attempted flag for muted lifecycle test
    recomp_audio_output_test_reset();

    // Initialize with 0 gain -> must stay disabled / muted
    setenv("RECOMP_AUDIO_GAIN", "0", 1);
    recomp_audio_output_initialize();
    CHECK(recomp_audio_output_enabled() == 0);
    CHECK(recomp_audio_output_set_gain(0.5f) == 0);

    recomp_audio_output_shutdown();

    std::printf("audio output SDL test passed\n");
    return 0;
}
