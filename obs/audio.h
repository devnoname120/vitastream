#pragma once

#include <obs.h>

/* Owned by the USB worker across video-only mode changes. */
struct libusb_device;
struct vs_audio;
struct vs_audio *vs_audio_start(struct libusb_device *device);
void vs_audio_prime(struct vs_audio *audio, bool (*running)(void *), void *context);
bool vs_audio_pump(struct vs_audio *audio, obs_source_t *source, uint64_t epoch, uint64_t first_video);
void vs_audio_stop(struct vs_audio *audio);
