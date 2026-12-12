#pragma once

#include <obs.h>

/* Called by the USB worker only while it owns the Vita's video interface. */
struct vs_audio;
struct vs_audio *vs_audio_start(void);
void vs_audio_prime(struct vs_audio *audio, bool (*running)(void *), void *context);
void vs_audio_pump(struct vs_audio *audio, obs_source_t *source, uint64_t epoch, uint64_t first_video);
void vs_audio_stop(struct vs_audio *audio);
