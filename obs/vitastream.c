#include <obs-module.h>
#include <util/platform.h>
#include <libusb.h>
#include <pthread.h>
#include <stdatomic.h>
#include "receiver.h"
#include "audio.h"

OBS_DECLARE_MODULE()

struct capture {
	obs_source_t *source;
	struct vs_audio *audio;
	uint64_t retry_audio;
	pthread_t worker;
	atomic_bool shutdown;
	atomic_bool visible, request_60;
	bool session_60;
	struct obs_source_frame frame;
	struct vs_stamp last;
	uint64_t epoch, origin, elapsed;
	unsigned frames, gaps, repeats, lost;
	uint8_t first[VS_IMAGE_BYTES];
};

static bool running(void *context)
{
	struct capture *c = context;
	return !atomic_load(&c->shutdown) && atomic_load(&c->visible) &&
		c->session_60 == atomic_load(&c->request_60);
}

static void output(struct capture *c, const uint8_t *pixels, uint64_t timestamp)
{
	c->frame.data[0] = (uint8_t *)pixels;
	c->frame.data[1] = (uint8_t *)pixels + VS_Y_BYTES;
	c->frame.timestamp = timestamp - c->epoch;
	obs_source_output_video(c->source, &c->frame);
}

static void receive_frame(void *context, const struct vs_stamp *stamp, const uint8_t *pixels)
{
	struct capture *c = context;
	uint64_t now = os_gettime_ns();
	bool at_60 = (stamp->vblank & VS_TIMING_60) != 0;
	if (c->session_60 && (!c->frames || ((stamp->vblank ^ c->last.vblank) & VS_TIMING_60))) {
		if (at_60)
			blog(LOG_INFO, "[VitaStream] Vita confirmed 60 Hz panel mode");
		else
			blog(LOG_WARNING, "[VitaStream] 60 Hz unconfirmed, using the Vita's 59.94 Hz cadence");
	}
	/* SceDisplayGetVcountInternal returns the low 16 bits. */
	uint16_t step = (uint16_t)(stamp->vblank - c->last.vblank);
	if (c->frames) {
		if (stamp->sequence != c->last.sequence + 1)
			c->lost++;
		if (step == 0) {
			c->repeats++;
			c->last = *stamp;
			return;
		}
		if (step > 1)
			c->gaps += step - 1;
	}
	c->last = *stamp;
	if (!c->frames || step > 60) {
		/* Prime libobs with two complete frames. Once primed, the async
		 * source's timestamp queue absorbs jitter without a second timer. */
		c->origin = now;
		c->elapsed = 0;
		memcpy(c->first, pixels, VS_IMAGE_BYTES);
		c->frames++;
		return;
	}
	if (!c->elapsed) {
		/* libobs tests the next timestamp with a strict ">" comparison.
		 * Give the first tick 1 ns of lead so equality does not cause an
		 * extra display of the first image. */
		output(c, c->first, c->origin + 1);
	}
	/* Match libobs's integer period. Keep a continuous timeline even if
	 * the console falls back to stock timing during a session. */
	c->elapsed += step * vs_video_period(stamp->vblank);
	output(c, pixels, c->origin + c->elapsed);
	c->frames++;
}

static void service_audio(void *context)
{
	struct capture *c = context;
	if (c->audio) {
		if (c->elapsed)
			vs_audio_pump(c->audio, c->source, c->epoch, c->origin);
	} else if (os_gettime_ns() >= c->retry_audio) {
		c->audio = vs_audio_start();
		if (c->audio) {
			if (!c->retry_audio)
				vs_audio_prime(c->audio, running, c);
			blog(LOG_INFO, "[VitaStream] USB audio started at 48 kHz stereo");
		} else if (!c->retry_audio) {
			blog(LOG_WARNING, "[VitaStream] Waiting for the Vita USB audio input");
		}
		c->retry_audio = os_gettime_ns() + 1000000000ULL;
	}
}

static void *worker(void *context)
{
	struct capture *c = context;
	struct vs_receiver receiver = {
		.context = c, .running = running, .frame = receive_frame, .service = service_audio
	};
	pthread_setname_np("VitaStream USB");
	int previous = 0;
	while (!atomic_load(&c->shutdown)) {
		c->session_60 = atomic_load(&c->request_60);
		receiver.request_60 = c->session_60;
		if (!running(c)) {
			os_sleep_ms(30);
			continue;
		}
		c->frames = c->gaps = c->repeats = c->lost = 0;
		c->elapsed = 0;
		c->retry_audio = 0;
		int rc = vs_receive(&receiver);
		vs_audio_stop(c->audio);
		c->audio = NULL;
		if (c->frames) {
			blog(LOG_INFO, "[VitaStream] %u frames, %u missing vblanks, %u duplicate vblanks, %u sequence gaps",
			     c->frames, c->gaps, c->repeats, c->lost);
			obs_source_output_video(c->source, NULL);
		}
		if (rc && rc != previous)
			blog(LOG_WARNING, "[VitaStream] USB: %s. Waiting for the VitaStream OBS interface.",
			     libusb_error_name(rc));
		previous = rc;
		for (int i = 0; rc && i < 20 && running(c); i++)
			os_sleep_ms(50);
	}
	return NULL;
}

static void *create(obs_data_t *settings, obs_source_t *source)
{
	struct capture *c = bzalloc(sizeof(*c));
	c->source = source;
	/* Use the same relative timeline for both streams. Absolute host
	 * timestamps bypass OBS's asynchronous video timing adjustment for
	 * audio, leaving a render-phase-dependent error in the mixer. */
	c->epoch = os_gettime_ns();
	atomic_init(&c->shutdown, false);
	atomic_init(&c->visible, false);
	atomic_init(&c->request_60, obs_data_get_bool(settings, "panel_60"));
	c->frame.width = VS_WIDTH;
	c->frame.height = VS_HEIGHT;
	c->frame.linesize[0] = c->frame.linesize[1] = VS_WIDTH;
	c->frame.format = VIDEO_FORMAT_NV12;
	/* Match the full-range JPEG coefficients used in frame_convert_to_nv12. */
	c->frame.full_range = true;
	if (!video_format_get_parameters_for_format(VIDEO_CS_601, VIDEO_RANGE_FULL, VIDEO_FORMAT_NV12,
			c->frame.color_matrix, c->frame.color_range_min, c->frame.color_range_max) ||
	    pthread_create(&c->worker, NULL, worker, c)) {
		bfree(c);
		return NULL;
	}
	return c;
}

static void destroy(void *context)
{
	struct capture *c = context;
	atomic_store(&c->shutdown, true);
	pthread_join(c->worker, NULL);
	bfree(c);
}

static void show(void *context)
{
	struct capture *c = context;
	atomic_store(&c->visible, true);
}

static void hide(void *context)
{
	struct capture *c = context;
	atomic_store(&c->visible, false);
}

static void load(void *context, obs_data_t *settings)
{
	struct capture *c = context;
	/* Video-only scenes persisted a zero mixer mask. Enable the usual
	 * tracks once, preserving later manual routing (including no tracks). */
	if (!obs_data_has_user_value(settings, "audio_version") &&
	    !obs_source_get_audio_mixers(c->source))
		obs_source_set_audio_mixers(c->source, 0x3f);
	obs_data_set_int(settings, "audio_version", 1);
}

static void save(void *context, obs_data_t *settings)
{
	(void)context;
	obs_data_set_int(settings, "audio_version", 1);
}

static obs_properties_t *properties(void *context)
{
	(void)context;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *mode = obs_properties_add_bool(props, "panel_60",
		"60.000 Hz Vita display while capturing (experimental)");
	obs_property_set_long_description(mode,
		"Use 60 FPS in OBS Settings → Video for this mode. Leave unchecked for 59.94 FPS. "
		"Requires a matching VitaStream kernel plugin. Switching restarts capture.");
	return props;
}

static void update(void *context, obs_data_t *settings)
{
	struct capture *c = context;
	atomic_store(&c->request_60, obs_data_get_bool(settings, "panel_60"));
}

static const char *name(void *unused)
{
	(void)unused;
	return "VitaStream USB";
}

static struct obs_source_info input = {
	.id = "vitastream_usb",
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE,
	.get_name = name,
	.create = create,
	.get_properties = properties,
	.update = update,
	.destroy = destroy,
	.load = load,
	.save = save,
	.show = show,
	.hide = hide,
	.icon_type = OBS_ICON_TYPE_CAMERA
};

const char *obs_module_name(void)
{
	return "VitaStream";
}

const char *obs_module_description(void)
{
	return "Native 960×544 NV12 and 48 kHz stereo capture from a PS Vita over USB.";
}

bool obs_module_load(void)
{
	obs_register_source(&input);
	return true;
}
