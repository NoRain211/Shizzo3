#ifndef DOAXBV_RECOMP_AUDIO_OUTPUT_H
#define DOAXBV_RECOMP_AUDIO_OUTPUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DirectSound buffers use slots 0..255 and its reverb return 256; the
   Jukebox's preview (jukebox.c) plays on 259. */
enum { RECOMP_AUDIO_OUTPUT_JUKEBOX_SLOT = 259, RECOMP_AUDIO_OUTPUT_SLOTS = 260 };

/* Call on the runtime thread; the first call makes it the owner. A device that
   is missing or lost leaves guest audio timing unchanged: output goes silent,
   the master gain is kept, and later owner-thread calls (DirectSoundDoWork
   makes one each pass) try to open it again every 2 s.
   RECOMP_AUDIO_GAIN is the host master gain (0..1, default 1); zero stays muted.
   RECOMP_AUDIO_CAPTURE optionally records the mixed float WAV (first 60 s).
   Calls are serialized internally; lock order is dsound audio_lock -> backend. */
void recomp_audio_output_initialize(void);
void recomp_audio_output_shutdown(void);
void recomp_audio_output_reset_voice(uint32_t slot);
/* Nonzero while a device is open and healthy. */
int recomp_audio_output_enabled(void);
/* Replaces RECOMP_AUDIO_GAIN's gain while the game runs; zero when output is
   muted at startup, disabled by a fatal host error, or shut down. A gain set
   while a device is temporarily lost applies when it reopens. */
int recomp_audio_output_set_gain(float gain);

/* Copies PCM before returning; never retains a guest-memory pointer.
   Slots: below RECOMP_AUDIO_OUTPUT_SLOTS. PCM: 1000..200000 Hz, mono/stereo, unsigned 8 bit, signed
   16 bit, or 32-bit IEEE float (1.0 = full scale; values beyond +/-1 allowed).
   Each submission is frame-aligned and at most 160000 bytes. A full queue
   drops the incoming chunk without waiting. A new or starved voice first
   queues 50 ms of silence as a jitter cushion, then trims its pitch by at most
   1% to hold that cushion against the device's actual consumption rate. */
void recomp_audio_output_submit(
    uint32_t slot, const uint8_t *pcm, uint32_t bytes,
    uint32_t sample_rate, uint32_t channels, uint32_t bits_per_sample,
    int32_t volume_hundredth_db);

#ifdef __cplusplus
}
#endif

#endif
