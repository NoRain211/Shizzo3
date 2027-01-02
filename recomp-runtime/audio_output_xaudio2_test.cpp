#include "audio_output.h"
#include "audio_capture_xapo.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <xaudio2.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

/* Substitute only the API calls used by the backend; this test cannot open an
   audio device. Keep checks active in release builds too. */
static void check(bool condition)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL audio output backend\n");
        std::abort();
    }
}

struct FakeSource {
    WAVEFORMATEX format{};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<DWORD> destroyed_thread{0};
    float volume = 1.0f;
    float ratio = 1.0f;
    UINT64 played = 0;
    HRESULT submit_error = S_OK;
    std::vector<XAUDIO2_BUFFER> queued;

    void DestroyVoice()
    {
        check(!destroyed.exchange(true));
        destroyed_thread.store(GetCurrentThreadId(), std::memory_order_release);
        queued.clear();
    }
    HRESULT Start() { started.store(true); return S_OK; }
    HRESULT Stop(UINT32 flags) { check(flags == 0); stopped.store(true); return S_OK; }
    void GetState(XAUDIO2_VOICE_STATE *state, UINT32 flags);
    HRESULT SetVolume(float gain) { volume = gain; return S_OK; }
    HRESULT SetFrequencyRatio(float value) { ratio = value; return S_OK; }
    HRESULT SubmitSourceBuffer(const XAUDIO2_BUFFER *buffer)
    {
        check(started.load() && !destroyed.load());
        if (FAILED(submit_error)) return submit_error;
        queued.push_back(*buffer);
        return S_OK;
    }
};

static std::mutex fake_mutex;
static std::vector<FakeSource *> fake_sources;
static FakeSource *current_source;
static std::map<void *, FakeSource *> allocations;
static unsigned com_balance, create_calls, release_calls;
static DWORD com_thread;
static bool create_unavailable, master_unavailable;
static const char *fake_gain;
static unsigned gain_reads;
static ULONGLONG fake_ticks = 10000;
static UINT32 fake_glitches;

static ULONGLONG fakeGetTickCount64() { return fake_ticks; }

void FakeSource::GetState(XAUDIO2_VOICE_STATE *state, UINT32 flags)
{
    check(!destroyed.load() && flags == 0);
    state->BuffersQueued = static_cast<UINT32>(queued.size());
    state->SamplesPlayed = played;
    current_source = this;
}

struct FakeMaster {
    float volume = 1.0f;
    HRESULT SetVolume(float gain) { volume = gain; return S_OK; }
    void DestroyVoice()
    {
        for (const auto *source : fake_sources) check(source->destroyed.load());
    }
};

struct FakeEngine {
    IXAudio2EngineCallback *callback = nullptr;
    FakeMaster master;
    HRESULT RegisterForCallbacks(IXAudio2EngineCallback *value)
    {
        callback = value;
        return S_OK;
    }
    void UnregisterForCallbacks(IXAudio2EngineCallback *value)
    {
        check(value == callback);
        callback = nullptr;
    }
    HRESULT CreateMasteringVoice(FakeMaster **out)
    {
        if (master_unavailable) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        *out = &master;
        return S_OK;
    }
    HRESULT CreateSourceVoice(FakeSource **out, const WAVEFORMATEX *format,
        UINT32 flags, float ratio)
    {
        check(format->wFormatTag == (format->wBitsPerSample == 32 ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM) &&
            format->nBlockAlign == format->nChannels * (format->wBitsPerSample / 8) &&
            format->nAvgBytesPerSec == format->nSamplesPerSec * format->nBlockAlign &&
            format->cbSize == 0 &&
            flags == 0 && ratio == 1.01f);
        *out = new FakeSource;
        (*out)->format = *format;
        fake_sources.push_back(*out);
        return S_OK;
    }
    void Release() { check(callback == nullptr); ++release_calls; }
    void GetPerformanceData(XAUDIO2_PERFORMANCE_DATA *data)
    {
        *data = {};
        data->GlitchesSinceEngineStarted = fake_glitches;
    }
};

static FakeEngine fake_engine;
static void fakeCaptureAttach(FakeMaster *) {}
static void fakeCaptureSave() {}

static HRESULT fakeCreate(FakeEngine **out, UINT32 flags, XAUDIO2_PROCESSOR cpu)
{
    check(flags == 0 && cpu == XAUDIO2_DEFAULT_PROCESSOR);
    ++create_calls;
    if (create_unavailable) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    *out = &fake_engine;
    return S_OK;
}

static HRESULT fakeComInitialize(void *, DWORD flags)
{
    check(flags == COINIT_MULTITHREADED);
    com_thread = GetCurrentThreadId();
    ++com_balance;
    return S_OK;
}

static void fakeComUninitialize()
{
    check(com_balance == 1 && com_thread == GetCurrentThreadId());
    --com_balance;
}

/* Track frees separately from XAudio2 so a premature release fails even when
   the allocator leaves the old PCM bytes intact. */
namespace test_std {
using std::atomic;
using std::fprintf;
using std::isfinite;
using std::memcpy;
using std::memset;
using std::memory_order_acquire;
using std::memory_order_relaxed;
using std::memory_order_release;
using std::nothrow;
using std::pow;
using std::strtod;

const char *getenv(const char *name)
{
    check(std::strcmp(name, "RECOMP_AUDIO_GAIN") == 0);
    ++gain_reads;
    return fake_gain;
}

void *realloc(void *old, size_t size)
{
    std::lock_guard<std::mutex> lock(fake_mutex);
    check(current_source && !current_source->destroyed.load());
    for (const auto &buffer : current_source->queued)
        check(buffer.pAudioData != old);
    void *data = std::realloc(old, size);
    if (data) {
        allocations.erase(old);
        allocations[data] = current_source;
    }
    return data;
}

void free(void *data)
{
    if (!data) return;
    std::lock_guard<std::mutex> lock(fake_mutex);
    auto allocation = allocations.find(data);
    check(allocation != allocations.end() && allocation->second->destroyed.load());
    allocations.erase(allocation);
    std::free(data);
}
}

#define IXAudio2 FakeEngine
#define IXAudio2MasteringVoice FakeMaster
#define IXAudio2SourceVoice FakeSource
#define XAudio2Create fakeCreate
#define CoInitializeEx fakeComInitialize
#define CoUninitialize fakeComUninitialize
#define GetTickCount64 fakeGetTickCount64
#define std test_std
#define recomp_audio_capture_attach fakeCaptureAttach
#define recomp_audio_capture_save fakeCaptureSave
#include "audio_output_xaudio2.cpp"
#undef recomp_audio_capture_save
#undef recomp_audio_capture_attach
#undef std
#undef GetTickCount64
#undef CoUninitialize
#undef CoInitializeEx
#undef XAudio2Create
#undef IXAudio2SourceVoice
#undef IXAudio2MasteringVoice
#undef IXAudio2

static void waitDestroyed(const FakeSource *source)
{
    for (int i = 0; i < 2000 && source->destroyed_thread.load(std::memory_order_acquire) == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(source->destroyed.load(std::memory_order_acquire) &&
        source->destroyed_thread.load(std::memory_order_acquire) != 0);
}

static bool allocationsEmpty()
{
    std::lock_guard<std::mutex> lock(fake_mutex);
    return allocations.empty();
}

static void resetLifecycle()
{
    attempted = false;
    summary_printed = false;
    outage_reported = false;
    opening = false;
    next_retry_ms = 0;
    usable.store(false);
    muted.store(false);
    engine_open.store(false);
    owner_thread.store(0);
    critical_error.store(S_OK);
}

int main()
{
    uint8_t pcm[8] = {1, 0, 2, 0, 3, 0, 4, 0};
    const char *muted_values[] = {
        "0", "", "garbage", "nan", "inf", "-0.1", "1.01", "1x"};
    for (const char *value : muted_values) {
        resetLifecycle();
        fake_gain = value;
        const unsigned reads = gain_reads;
        recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
        recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
        check(!engine && !recomp_audio_output_enabled() &&
            !recomp_audio_output_set_gain(0.5f) &&
            create_calls == 0 && com_balance == 0 &&
            gain_reads == reads + 1);
    }

    /* Missing device at startup stays usable and retries every kRetryMs. */
    resetLifecycle();
    fake_gain = "1";
    create_unavailable = true;
    recomp_audio_output_initialize();
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(!engine && !recomp_audio_output_enabled() && create_calls == 1 && com_balance == 0);
    /* Gain changes during an outage stick and apply once the device appears. */
    check(recomp_audio_output_set_gain(0.4f));
    fake_ticks += kRetryMs - 1;
    recomp_audio_output_initialize();
    check(!engine && create_calls == 1);
    create_unavailable = false;
    fake_ticks += 1;
    recomp_audio_output_initialize();
    check(engine && recomp_audio_output_enabled() && create_calls == 2 &&
        std::fabs(fake_engine.master.volume - 0.4f) < 0.00001f);
    recomp_audio_output_shutdown();
    recomp_audio_output_shutdown();
    check(release_calls == 1 && com_balance == 0);

    /* Begin a separate process lifecycle inside this test translation unit. */
    resetLifecycle();
    master_unavailable = true;
    recomp_audio_output_initialize();
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(!engine && !master && !fake_engine.callback && !callback_registered &&
        create_calls == 3 && release_calls == 2 && com_balance == 0 &&
        fake_sources.empty() && allocationsEmpty() && submitted_buffers == 0);
    recomp_audio_output_shutdown();
    recomp_audio_output_shutdown();
    check(release_calls == 2);

    resetLifecycle();
    master_unavailable = false;
    fake_gain = nullptr;
    recomp_audio_output_initialize();
    check(fake_engine.master.volume == 1.0f);
    check(recomp_audio_output_set_gain(0.5f) && fake_engine.master.volume == 0.5f);
    check(!recomp_audio_output_set_gain(-0.1f) && !recomp_audio_output_set_gain(1.5f));
    recomp_audio_output_shutdown();
    check(!recomp_audio_output_set_gain(1.0f));

    resetLifecycle();
    fake_gain = "0.02";
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 1000);
    FakeSource *source = voices[0].source;
    /* A new voice starts behind 50 ms (400 frames) of silence. */
    check(source && source->queued.size() == 2 && source->volume == 1.0f);
    check(source->queued[0].AudioBytes == 800);
    for (uint32_t i = 0; i < 800; ++i) check(source->queued[0].pAudioData[i] == 0);
    check(std::fabs(fake_engine.master.volume - 0.02f) < 0.00001f);
    const uint8_t *copy = source->queued[1].pAudioData;
    check(copy != pcm && std::memcmp(copy, pcm, sizeof pcm) == 0);
    std::memset(pcm, 0, sizeof pcm);
    check(copy[0] == 1 && nonzero_buffers == 1);

    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, -2000);
    check(std::fabs(source->volume - 0.1f) < 0.00001f);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, -20000);
    check(source->volume == 0.0f);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(source->volume == 1.0f);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, -10000);
    check(submitted_buffers == 5 && dropped_buffers == 0 &&
        source->queued.size() == 6 && source->volume == 0.0f);
    while (voices[0].queued < 16)
        recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(dropped_buffers == 1 && source->queued.size() == 16);

    /* Growing a slot must only reallocate retired buffers. */
    const uint8_t *active = source->queued[2].pAudioData;
    source->queued.erase(source->queued.begin(), source->queued.begin() + 2);
    uint8_t larger[1000] = {};
    recomp_audio_output_submit(0, larger, sizeof larger, 8000, 1, 16, 0);
    check(source->queued.size() == 15 && source->queued[0].pAudioData == active &&
        voices[0].front == 2 && voices[0].queued == 15 && underruns == 0);

    /* A drained voice counts an underrun and rebuilds its cushion. */
    source->queued.clear();
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(underruns == 1 && source->queued.size() == 2 &&
        source->queued[0].AudioBytes == 800 && source->queued[1].AudioBytes == 8);
    recomp_audio_output_reset_voice(0);
    /* Reset stops the voice synchronously and retires DestroyVoice to the reaper thread. */
    check(source->stopped.load() && !voices[0].source);
    waitDestroyed(source);
    check(source->destroyed_thread.load() != GetCurrentThreadId());
    for (int i = 0; i < 2000 && !allocationsEmpty(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check(allocationsEmpty());

    /* The pitch trim slows a short queue and speeds up a long one. */
    recomp_audio_output_submit(2, pcm, sizeof pcm, 8000, 1, 16, 0);
    source = voices[2].source;
    check(source->ratio == 1.0f);
    source->played = 404;
    recomp_audio_output_submit(2, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(source->ratio < 1.0f);
    for (int i = 0; i < 4; ++i)
        recomp_audio_output_submit(2, larger, sizeof larger, 8000, 1, 16, 0);
    check(source->ratio > 1.0f && source->ratio <= 1.0f + kRateTrim);

    std::memset(pcm, 0x80, sizeof pcm);
    recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0);
    check(nonzero_buffers == 1);
    check(voices[1].source->queued[0].AudioBytes == 400);
    for (uint32_t i = 0; i < 400; ++i)
        check(voices[1].source->queued[0].pAudioData[i] == 0x80);
    pcm[0] = 0;
    recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0);
    check(nonzero_buffers == 2 && reported_nonzero[1]);
    source = voices[1].source;
    recomp_audio_output_submit(1, pcm, sizeof pcm, 16000, 2, 16, 0);
    check(source->stopped.load() && voices[1].sample_rate == 16000 &&
        voices[1].channels == 2 && voices[1].bits_per_sample == 16);
    waitDestroyed(source);

    auto submitted = submitted_buffers;
    recomp_audio_output_submit(RECOMP_AUDIO_OUTPUT_SLOTS, pcm, sizeof pcm, 8000, 1, 16, 0);
    recomp_audio_output_submit(0, nullptr, sizeof pcm, 8000, 1, 16, 0);
    recomp_audio_output_submit(0, pcm, 160001, 8000, 1, 16, 0);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 999, 1, 16, 0);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 200001, 1, 16, 0);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 3, 16, 0);
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 24, 0);
    recomp_audio_output_submit(0, pcm, 7, 8000, 2, 16, 0);
    check(submitted_buffers == submitted && dropped_buffers == 9);

    /* Float keeps headroom, signed-zero silence, and byte/frame accounting. */
    float float_pcm[] = {0.0f, -0.0f, 1.5f, -1.5f};
    const uint8_t *float_bytes = reinterpret_cast<const uint8_t *>(float_pcm);
    const auto nonzero_before = nonzero_buffers;
    const auto bytes_before = submitted_bytes;
    source = voices[1].source;
    recomp_audio_output_submit(1, float_bytes, sizeof float_pcm, 48000, 2, 32, -2000);
    waitDestroyed(source);
    source = voices[1].source;
    check(source && source->format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT &&
        source->format.wBitsPerSample == 32 && source->format.nBlockAlign == 8 &&
        source->format.nSamplesPerSec == 48000 && source->format.nChannels == 2 &&
        source->queued.size() == 2 && source->queued[0].AudioBytes == 19200 &&
        source->queued[1].AudioBytes == sizeof float_pcm && source->ratio == 1.0f);
    for (uint32_t i = 0; i < 19200; ++i) check(source->queued[0].pAudioData[i] == 0);
    check(source->queued[1].pAudioData != float_bytes &&
        std::memcmp(source->queued[1].pAudioData, float_bytes, sizeof float_pcm) == 0 &&
        std::fabs(source->volume - 0.1f) < 0.00001f &&
        nonzero_buffers == nonzero_before + 1 &&
        submitted_bytes == bytes_before + sizeof float_pcm);
    float_pcm[2] = float_pcm[3] = -0.0f;
    source->played = 2402;
    recomp_audio_output_submit(1, float_bytes, sizeof float_pcm, 48000, 2, 32, 0);
    check(source->ratio < 1.0f && nonzero_buffers == nonzero_before + 1);
    const auto underruns_before = underruns;
    source->played = voices[1].bytes_submitted / 8;
    source->queued.clear();
    recomp_audio_output_submit(1, float_bytes, sizeof float_pcm, 48000, 2, 32, 0);
    check(underruns == underruns_before + 1 && source->queued.size() == 2 &&
        source->queued[0].AudioBytes == 19200 && source->queued[1].AudioBytes == sizeof float_pcm);
    while (voices[1].queued < kQueueSize)
        recomp_audio_output_submit(1, float_bytes, sizeof float_pcm, 48000, 2, 32, 0);
    submitted = submitted_buffers;
    const auto dropped = dropped_buffers;
    recomp_audio_output_submit(1, float_bytes, sizeof float_pcm, 48000, 2, 32, 0);
    recomp_audio_output_submit(1, float_bytes, sizeof float_pcm - 4, 48000, 2, 32, 0);
    check(submitted_buffers == submitted && dropped_buffers == dropped + 2 &&
        source->queued.size() == kQueueSize && nonzero_buffers == nonzero_before + 1);

    /* Device loss via critical error: off-owner thread stops submitting and leaves
       COM teardown to the owner; owner tears down, waits kRetryMs, then reopens. */
    fake_glitches = 3;
    const unsigned releases_before = release_calls;
    const unsigned creates_before = create_calls;
    fake_engine.callback->OnCriticalError(XAUDIO2_E_DEVICE_INVALIDATED);
    check(engine && !recomp_audio_output_enabled() && !allocationsEmpty());
    std::thread([&] { recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0); }).join();
    check(engine && release_calls == releases_before && com_balance == 1 &&
        submitted_buffers == submitted);
    recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0);
    check(!engine && allocationsEmpty() && submitted_buffers == submitted &&
        release_calls == releases_before + 1 && com_balance == 0 && engine_glitches == 3);
    /* Before kRetryMs elapses, owner calls do not retry. */
    recomp_audio_output_initialize();
    check(!engine && create_calls == creates_before);
    /* After kRetryMs, owner reopens and audio resumes with preserved master gain. */
    fake_ticks += kRetryMs;
    recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0);
    check(engine && recomp_audio_output_enabled() && create_calls == creates_before + 1 &&
        submitted_buffers == submitted + 1 &&
        std::fabs(fake_engine.master.volume - 0.02f) < 0.00001f);

    /* Fatal XAudio2 misuse on a healthy device disables output permanently. */
    voices[1].source->submit_error = XAUDIO2_E_INVALID_CALL;
    fake_glitches = 2;
    recomp_audio_output_submit(1, pcm, sizeof pcm, 8000, 1, 8, 0);
    check(!engine && !recomp_audio_output_enabled() && !recomp_audio_output_set_gain(0.5f) &&
        engine_glitches == 5);
    fake_ticks += kRetryMs * 2;
    recomp_audio_output_initialize();
    check(!engine && create_calls == creates_before + 1);

    recomp_audio_output_shutdown();
    recomp_audio_output_shutdown();
    check(release_calls == releases_before + 2 && com_balance == 0);

    /* Off-owner shutdown (watchdog exit) releases engine and reaper without
       calling CoUninitialize on the wrong thread. */
    resetLifecycle();
    fake_gain = "1";
    recomp_audio_output_submit(0, pcm, sizeof pcm, 8000, 1, 16, 0);
    check(engine && com_balance == 1);
    std::thread([] { recomp_audio_output_shutdown(); }).join();
    check(!engine && !recomp_audio_output_enabled() && com_balance == 1 && com_initialized);
    /* Clean up the test's COM balance on the owner thread. */
    fakeComUninitialize();
    com_initialized = false;

    for (auto *voice : fake_sources) delete voice;
    std::puts("PASS audio output ownership, FIFO, overflow, volume, recovery, reaper, failures");
    return 0;
}
