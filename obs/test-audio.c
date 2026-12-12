/* macOS host test. Inject synthetic HAL buffers into the same callback used
 * by the live device. The OBS source stays hidden, so USB is never opened. */
#include <assert.h>
#include <stdio.h>
#include "audio.c"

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

static void test_pcm(obs_source_t *source)
{
	struct vs_audio a = {0};
	for (unsigned i = 0; i < 768; i++) {
		stereo[i][0] = (float)i / 1024;
		stereo[i][1] = -(float)i / 2048;
	}
	AudioBufferList list = {.mNumberBuffers = 1, .mBuffers = {{2, sizeof(stereo), stereo}}};
	AudioTimeStamp time = {.mHostTime = AudioGetCurrentHostTime()};
	start_ns = AudioConvertHostTimeToNanos(time.mHostTime) - VS_AUDIO_DELAY_NS;

	obs_source_add_audio_capture_callback(source, check_samples, NULL);
	input(0, NULL, &list, &time, NULL, NULL, &a);
	assert(!a.written);
	time.mFlags = kAudioTimeStampHostTimeValid;
	input(0, NULL, &list, &time, NULL, NULL, &a);
	assert(a.written == 2);
	vs_audio_pump(&a, source, 0, 0);
	assert(samples == 768 && a.read == a.written);

	/* Rebase onto a shared epoch. A 1 ms video lead discards 48 audio
	 * frames, including the corresponding timestamp adjustment. */
	const uint64_t epoch = start_ns - 1000000000;
	input(0, NULL, &list, &time, NULL, NULL, &a);
	samples = 48;
	start_ns -= epoch;
	vs_audio_pump(&a, source, epoch, epoch + start_ns + 1000000);
	assert(samples == 768 && a.read == a.written);
	input(0, NULL, &list, &time, NULL, NULL, &a);
	vs_audio_pump(&a, source, epoch, epoch + start_ns + 50000000);
	assert(samples == 768 && a.read == a.written);
	obs_source_remove_audio_capture_callback(source, check_samples, NULL);

	/* A full queue can't overwrite data the consumer still owns. */
	for (unsigned i = 0; i < BLOCKS / 2 + 1; i++)
		input(0, NULL, &list, &time, NULL, NULL, &a);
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

int main(int argc, char **argv)
{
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
	obs_properties_t *props = obs_source_properties(source);
	obs_property_t *mode = obs_properties_get(props, "panel_60");
	assert(mode && obs_property_get_type(mode) == OBS_PROPERTY_BOOL);
	obs_properties_destroy(props);
	obs_data_t *settings = obs_source_get_settings(source);
	assert(!obs_data_get_bool(settings, "panel_60"));
	obs_data_release(settings);
	settings = obs_data_create();
	obs_data_set_bool(settings, "panel_60", true);
	obs_source_update(source, settings);
	obs_data_release(settings);
	settings = obs_source_get_settings(source);
	assert(obs_data_get_bool(settings, "panel_60"));
	obs_data_release(settings);
	obs_source_set_audio_mixers(source, 0);
	obs_source_load(source);
	assert(obs_source_get_audio_mixers(source) == 0x3f);
	test_pcm(source);
	obs_source_set_audio_mixers(source, 0);
	obs_source_save(source);
	obs_source_load(source);
	assert(!obs_source_get_audio_mixers(source));
	obs_source_release(source);
	obs_wait_for_destroy_queue();
	obs_shutdown();
	puts("VitaStream OBS stereo, timestamps, queue capacity, mixer migration and panel mode passed");
	return 0;
}
