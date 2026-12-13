#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <util/platform.h>
#include "audio-internal.h"
#ifdef __APPLE__
#include "audio-mac.c"
#elif defined(__linux__)
#include <obs-nix-platform.h>
#include <X11/Xlib.h>
#endif
#include "receiver.h"
#include "wasapi-clock.h"

static float stereo[768][2];
static unsigned samples;
static uint64_t start_ns;

static void check_samples(void *ctx, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	(void)ctx;
	(void)source;
	assert(!muted && audio->data[0] && audio->data[1]);
	assert(audio->timestamp == start_ns + (uint64_t)samples * 1000000000 / RATE);
	assert(samples + audio->frames <= 768);
	for (unsigned i = 0; i < audio->frames; i++, samples++) {
		assert(((float *)audio->data[0])[i] == stereo[samples][0]);
		assert(((float *)audio->data[1])[i] == stereo[samples][1]);
	}
}

static bool running(void *context)
{
	unsigned *polls = context;
	return ++*polls <= BLOCKS;
}

static void test_wasapi_clock(void)
{
	struct vs_wasapi_clock clock = {0};
	/* First four packets from Windows on ARM64. The fourth arrived
	 * 1.82 s later, with no data-discontinuity flag. */
	assert(vs_wasapi_timestamp(&clock, 0, 3159127017, true) == 315912701700ULL);
	assert(vs_wasapi_timestamp(&clock, 480, 3159227254, false) == 315922701700ULL);
	assert(vs_wasapi_timestamp(&clock, 960, 3159329400, false) == 315932701700ULL);
	assert(vs_wasapi_timestamp(&clock, 1440, 3177544264, false) == 317754426400ULL);
	/* A missed 480-frame packet leaves its 10 ms gap intact. */
	assert(vs_wasapi_timestamp(&clock, 2400, 3177744300, false) == 317774426400ULL);
	assert(vs_wasapi_timestamp(&clock, 0, 3177844300, false) == 317784430000ULL);
	assert(vs_wasapi_timestamp(&clock, 480, 3177970000, true) == 317797000000ULL);
}

static void test_pcm(obs_source_t *source)
{
	struct vs_audio a = {0};
	for (unsigned i = 0; i < 768; i++) {
		stereo[i][0] = (float)i / 1024;
		stereo[i][1] = -(float)i / 2048;
	}
	obs_source_add_audio_capture_callback(source, check_samples, NULL);
	uint64_t timestamp = os_gettime_ns();
#ifdef __APPLE__
	/* Exercise the real callback, including a missing hardware timestamp. */
	AudioBufferList list = {.mNumberBuffers = 1, .mBuffers = {{2, sizeof(stereo), stereo}}};
	AudioTimeStamp time = {.mHostTime = AudioGetCurrentHostTime()};
	timestamp = AudioConvertHostTimeToNanos(time.mHostTime);
	input(0, NULL, &list, &time, NULL, NULL, &a);
	assert(!a.written);
	time.mFlags = kAudioTimeStampHostTimeValid;
	input(0, NULL, &list, &time, NULL, NULL, &a);
#else
	vs_audio_push(&a, stereo, AUDIO_FORMAT_FLOAT, 768, timestamp);
#endif
	start_ns = timestamp - VS_AUDIO_DELAY_NS;
	assert(a.written == 2);
	vs_audio_pump(&a, source, 0, 0);
	assert(samples == 768 && a.read == a.written);

	/* Rebase onto a shared epoch. A 1 ms video lead discards 48 audio
	 * frames, including the corresponding timestamp adjustment. */
	const uint64_t epoch = start_ns - 1000000000;
	vs_audio_push(&a, stereo, AUDIO_FORMAT_FLOAT, 768, timestamp);
	samples = 48;
	start_ns -= epoch;
	vs_audio_pump(&a, source, epoch, epoch + start_ns + 1000000);
	assert(samples == 768 && a.read == a.written);
	vs_audio_push(&a, stereo, AUDIO_FORMAT_FLOAT, 768, timestamp);
	vs_audio_pump(&a, source, epoch, epoch + start_ns + 50000000);
	assert(samples == 768 && a.read == a.written);
	obs_source_remove_audio_capture_callback(source, check_samples, NULL);

	/* Linux and Windows deliver signed 16-bit interleaved PCM. */
	int16_t pcm[768][2];
	for (unsigned i = 0; i < 768; i++) {
		pcm[i][0] = i * 32;
		pcm[i][1] = -(int)i * 16;
	}
	vs_audio_push(&a, pcm, AUDIO_FORMAT_16BIT, 768, timestamp);
	assert(a.written - a.read == 2);
	for (unsigned i = 0; i < 768; i++) {
		struct block *b = &a.queue[(a.read + i / FRAMES) % BLOCKS];
		assert(b->pcm[i % FRAMES][0] == stereo[i][0]);
		assert(b->pcm[i % FRAMES][1] == stereo[i][1]);
	}
	a.read = a.written;
	vs_audio_push(&a, NULL, AUDIO_FORMAT_16BIT, 768, timestamp);
	assert(a.written - a.read == 2);
	for (unsigned i = 0; i < 768; i++) {
		struct block *b = &a.queue[(a.read + i / FRAMES) % BLOCKS];
		assert(!b->pcm[i % FRAMES][0] && !b->pcm[i % FRAMES][1]);
	}
	a.read = a.written;

	/* A full queue can't overwrite data the consumer still owns. */
	for (unsigned i = 0; i < BLOCKS / 2 + 1; i++)
		vs_audio_push(&a, stereo, AUDIO_FORMAT_FLOAT, 768, timestamp);
	assert(a.written - a.read == BLOCKS && a.overruns == 1);

	/* Feed a full continuous window. The startup wait should complete
	 * without another callback, and honour a stop immediately. */
	for (unsigned i = 0; i < BLOCKS; i++) {
		struct block *block = &a.queue[(a.read + i) % BLOCKS];
		block->frames = FRAMES;
		block->timestamp = start_ns + (uint64_t)i * FRAMES * 1000000000 / RATE;
	}
	unsigned polls = 0;
	vs_audio_prime(&a, running, &polls);
	assert(polls == BLOCKS && a.read == a.written);
	vs_audio_prime(&a, running, &polls);
	assert(polls == BLOCKS + 1);
}

static void check_rates(obs_property_t *rates, bool hd)
{
	static const char *labels[] = {"60 FPS (overdrive)", "59.94 FPS (vita default)",
				       "30 FPS", "29.97 FPS"};
	static const int values[] = {6000, 5994, 3000, 2997};
	size_t count = hd ? 2 : 4;
	assert(obs_property_list_item_count(rates) == count);
	for (size_t i = 0; i < count; i++) {
		size_t j = hd ? i + 2 : i;
		assert(!strcmp(obs_property_list_item_name(rates, i), labels[j]));
		assert(obs_property_list_item_int(rates, i) == values[j]);
	}
}

static void test_modes(obs_source_t *source)
{
	obs_properties_t *props = obs_source_properties(source);
	obs_property_t *resolution = obs_properties_get(props, "resolution");
	obs_property_t *fps = obs_properties_get(props, "fps");
	assert(!obs_properties_get(props, "panel_60"));
	assert(obs_property_get_type(obs_properties_get(props, "screen_off")) == OBS_PROPERTY_BOOL);
	assert(obs_property_get_type(obs_properties_get(props, "audio_off")) == OBS_PROPERTY_BOOL);
	assert(resolution && obs_property_get_type(resolution) == OBS_PROPERTY_LIST);
	assert(fps && obs_property_get_type(fps) == OBS_PROPERTY_LIST);
	assert(obs_property_list_item_count(resolution) == VS_SIZE_COUNT);
	obs_data_t *settings = obs_source_get_settings(source);
	assert(obs_data_get_int(settings, "resolution") == VS_NATIVE);
	assert(obs_data_get_int(settings, "fps") == 5994);
	assert(!obs_data_get_bool(settings, "screen_off") && !obs_data_get_bool(settings, "audio_off"));
	for (unsigned mask = 0; mask <= VS_OUTPUT_MASK; mask++) {
		obs_data_t *change = obs_data_create();
		obs_data_set_bool(change, "screen_off", mask & VS_SCREEN_OFF);
		obs_data_set_bool(change, "audio_off", mask & VS_AUDIO_OFF);
		obs_source_update(source, change);
		obs_data_release(change);
		obs_data_t *saved = obs_save_source(source);
		obs_data_t *values = obs_data_get_obj(saved, "settings");
		assert(obs_data_get_bool(values, "screen_off") == !!(mask & VS_SCREEN_OFF));
		assert(obs_data_get_bool(values, "audio_off") == !!(mask & VS_AUDIO_OFF));
		assert(obs_data_get_int(values, "fps") == 5994);
		obs_data_release(values);
		obs_data_release(saved);
	}
	check_rates(fps, false);
	unsigned seen = 0;
	for (size_t i = 0; i < VS_SIZE_COUNT; i++) {
		unsigned size = obs_property_list_item_int(resolution, i);
		assert(size < VS_SIZE_COUNT);
		seen |= 1u << size;
		obs_data_set_int(settings, "resolution", size);
		obs_property_modified(resolution, settings);
		check_rates(fps, size == VS_720);
	}
	assert(seen == (1u << VS_SIZE_COUNT) - 1);
	for (int rate = 5994; rate <= 6000; rate += 6) {
		obs_data_set_int(settings, "fps", rate);
		obs_data_set_int(settings, "resolution", VS_720);
		assert(obs_property_modified(resolution, settings));
		assert(obs_data_get_int(settings, "fps") == rate / 2);
		check_rates(fps, true);
		obs_data_set_int(settings, "resolution", VS_NATIVE);
		assert(obs_property_modified(resolution, settings));
		check_rates(fps, false);
	}
	obs_data_release(settings);
	obs_properties_destroy(props);

	/* A saved checkbox migrates even if no properties window is opened. */
	for (int enabled = 0; enabled <= 1; enabled++) {
		obs_data_t *legacy = obs_data_create();
		obs_data_set_bool(legacy, "panel_60", enabled);
		obs_source_t *prior = obs_source_create_private("vitastream_usb", "Legacy", legacy);
		assert(prior);
		settings = obs_source_get_settings(prior);
		assert(obs_data_get_int(settings, "fps") == (enabled ? 6000 : 5994));
		assert(!obs_data_has_user_value(settings, "panel_60"));
		obs_data_release(settings);
		obs_source_release(prior);
		obs_data_release(legacy);
	}
}

int main(int argc, char **argv)
{
#ifdef __linux__
	Display *display = XOpenDisplay(NULL);
	assert(display);
	obs_set_nix_platform(OBS_NIX_PLATFORM_X11_EGL);
	obs_set_nix_platform_display(display);
#endif
	assert(argc == 3 && obs_startup("en-US", NULL, NULL));
	struct obs_audio_info info = {.samples_per_sec = RATE, .speakers = SPEAKERS_STEREO};
	assert(obs_reset_audio(&info));
	struct obs_video_info video = {
		.graphics_module = argv[2], .fps_num = 60000, .fps_den = 1001,
		.base_width = 960, .base_height = 544, .output_width = 960, .output_height = 544,
		.output_format = VIDEO_FORMAT_NV12, .colorspace = VIDEO_CS_601,
		.range = VIDEO_RANGE_FULL, .scale_type = OBS_SCALE_DISABLE
	};
	assert(obs_reset_video(&video) == OBS_VIDEO_SUCCESS);
	obs_module_t *module = NULL;
	assert(obs_open_module(&module, argv[1], ".") == MODULE_SUCCESS && obs_init_module(module));
	obs_post_load_modules();

	obs_source_t *source = obs_source_create("vitastream_usb", "Test", NULL, NULL);
	assert(source && (obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO));
	obs_source_set_audio_mixers(source, 0);
	obs_source_load(source);
	assert(obs_source_get_audio_mixers(source) == 0x3f);
	test_modes(source);
	test_wasapi_clock();
	test_pcm(source);
	obs_source_set_audio_mixers(source, 0);
	obs_source_save(source);
	obs_source_load(source);
	assert(!obs_source_get_audio_mixers(source));
	obs_source_release(source);
	obs_wait_for_destroy_queue();
	obs_shutdown();
#ifdef __linux__
	XCloseDisplay(display);
#endif
	puts("VitaStream OBS stereo, timestamps, queue capacity, mixer migration and capture modes passed");
	return 0;
}
