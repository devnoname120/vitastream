#include <obs-module.h>
#include <media-io/video-scaler.h>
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
	atomic_bool visible;
	atomic_uint requested, outputs;
	unsigned last_request, last_report;
	uint64_t confirm_by;
	unsigned session, wire, pending_scans;
	video_scaler_t *scaler;
	uint8_t *scaled;
	struct obs_source_frame frame;
	struct vs_stamp last;
	uint64_t epoch, origin, elapsed, audio_origin;
	unsigned frames, gaps, repeats, lost;
	uint8_t first[VS_IMAGE_BYTES];
};

static bool running(void *context)
{
	struct capture *c = context;
	return !atomic_load(&c->shutdown) && atomic_load(&c->visible) &&
		c->session == atomic_load(&c->requested);
}

static unsigned local_outputs(void *context)
{
	struct capture *c = context;
	return atomic_load(&c->outputs);
}

static unsigned output_settings(obs_data_t *settings)
{
	return (obs_data_get_bool(settings, "screen_off") ? VS_SCREEN_OFF : 0) |
	       (obs_data_get_bool(settings, "audio_off") ? VS_AUDIO_OFF : 0);
}

static struct video_scale_info format(unsigned size)
{
	return (struct video_scale_info){
		.format = VIDEO_FORMAT_NV12, .range = VIDEO_RANGE_FULL,
		.colorspace = VIDEO_CS_601, .width = vs_sizes[size].width,
		.height = vs_sizes[size].height
	};
}

static bool configure(void *context, unsigned wire_mode)
{
	struct capture *c = context;
	c->wire = wire_mode;
	unsigned input = wire_mode & VS_SIZE_MASK;
	unsigned output = c->session & VS_SIZE_MASK;
	struct video_scale_info src = format(input), dst = format(output);
	c->frame.width = dst.width;
	c->frame.height = dst.height;
	c->frame.linesize[0] = c->frame.linesize[1] = dst.width;
	if (input == output)
		return true;

	/* Upscale 720p on the host. Older consoles also need host downscaling. */
	if (video_scaler_create(&c->scaler, &dst, &src, VIDEO_SCALE_BICUBIC) != VIDEO_SCALER_SUCCESS)
		return false;
	c->scaled = bmalloc(vs_image_bytes(output));
	return true;
}

static void output(struct capture *c, const uint8_t *pixels, uint64_t timestamp)
{
	uint8_t *buffer = c->scaler ? c->scaled : (uint8_t *)pixels;
	c->frame.data[0] = buffer;
	c->frame.data[1] = buffer + c->frame.width * c->frame.height;
	if (c->scaler) {
		const struct vs_size *src = &vs_sizes[c->wire & VS_SIZE_MASK];
		const uint8_t *in[MAX_AV_PLANES] = {pixels, pixels + src->width * src->height};
		uint32_t pitch[MAX_AV_PLANES] = {src->width, src->width};
		if (!video_scaler_scale(c->scaler, c->frame.data, c->frame.linesize, in, pitch))
			return;
	}
	c->frame.timestamp = timestamp - c->epoch;
	obs_source_output_video(c->source, &c->frame);
}

static void receive_frame(void *context, const struct vs_stamp *stamp, const uint8_t *pixels)
{
	struct capture *c = context;
	uint64_t now = os_gettime_ns();
	unsigned wanted = local_outputs(c);
	unsigned report = (stamp->vblank >> VS_OUTPUT_SHIFT) & VS_OUTPUT_MASK;
	if (!c->frames || wanted != c->last_request) {
		c->last_request = wanted;
		c->confirm_by = now + 1000000000ULL;
	}
	if ((!c->frames && report) || (c->frames && c->last_report != report))
		blog(LOG_INFO, "[VitaStream] Local display %s, local audio %s",
		     report & VS_SCREEN_OFF ? "blanked" : "normal",
		     report & VS_AUDIO_OFF ? "muted" : "normal");
	c->last_report = report;
	if (c->confirm_by && now >= c->confirm_by) {
		if ((wanted & report) != wanted)
			blog(LOG_WARNING, "[VitaStream] Local output setting unconfirmed. Check the Vita plugin and USB audio input.");
		c->confirm_by = 0;
	}
	bool at_60 = (stamp->vblank & VS_TIMING_60) != 0;
	if ((c->session & VS_OVERDRIVE) && (!c->frames || ((stamp->vblank ^ c->last.vblank) & VS_TIMING_60))) {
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
		unsigned expected = (c->wire & VS_HALF) ? 2 : 1;
		if (step > expected)
			c->gaps += step - expected;
	}
	c->last = *stamp;
	if (!c->frames || step > 60) {
		/* Prime libobs with two frames. Audio calibration uses native
		 * transfer time, so compensate for the shorter interrupt transfer
		 * at smaller sizes (one packet per 125 us microframe). */
		unsigned packets = vs_sizes[c->wire & VS_SIZE_MASK].packets;
		c->origin = now + (vs_sizes[VS_NATIVE].packets - packets) * 125000ULL;
		c->elapsed = 0;
		c->pending_scans = 0;
		memcpy(c->first, pixels, vs_image_bytes(c->wire & VS_SIZE_MASK));
		c->frames++;
		return;
	}
	c->frames++;
	/* Older USB protocols deliver every scan. Select by display parity,
	 * so a missing transfer cannot flip the half-rate sampling phase. */
	if ((c->session & VS_HALF) && !(c->wire & VS_HALF)) {
		c->pending_scans += step;
		if (c->pending_scans & 1)
			return;
		step = c->pending_scans;
		c->pending_scans = 0;
	}
	if (!c->elapsed) {
		/* libobs tests the next timestamp with a strict ">" comparison.
		 * Give the first tick 1 ns of lead so equality does not cause an
		 * extra display of the first image. */
		output(c, c->first, c->origin + 1);
	}
	/* Match libobs's integer period. Keep a continuous timeline even if
	 * the console falls back to stock timing during a session. */
	c->elapsed += vs_frame_duration(stamp->vblank, step, c->session & VS_HALF);
	output(c, pixels, c->origin + c->elapsed);
}

static void service_audio(void *context, struct libusb_device *device)
{
	struct capture *c = context;
	if (c->audio) {
		/* At half rate allow a render tick for the first picture to
		 * establish libobs's clock before delivering the first samples. */
		if (!c->audio_origin && c->elapsed && (!(c->session & VS_HALF) || c->frames >= 3))
			c->audio_origin = c->origin;
		/* Trim preroll only once per audio session. A change in video
		 * format must not discard PCM recorded during renegotiation. */
		if (c->audio_origin && !vs_audio_pump(c->audio, c->source, c->epoch, c->audio_origin)) {
			blog(LOG_WARNING, "[VitaStream] Lost USB audio input, retrying");
			vs_audio_stop(c->audio);
			c->audio = NULL;
			c->retry_audio = os_gettime_ns() + 1000000000ULL;
		}
	} else if (os_gettime_ns() >= c->retry_audio) {
		c->audio_origin = 0;
		c->audio = vs_audio_start(device);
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
		.context = c, .running = running, .frame = receive_frame, .service = service_audio,
		.configure = configure, .outputs = local_outputs
	};
#ifdef __APPLE__
	pthread_setname_np("VitaStream USB");
#else
	pthread_setname_np(pthread_self(), "VitaStream USB");
#endif
	int previous = 0;
	while (!atomic_load(&c->shutdown)) {
		c->session = atomic_load(&c->requested);
		receiver.mode = vs_wire_mode(c->session);
		if (!running(c)) {
			vs_audio_stop(c->audio);
			c->audio = NULL;
			os_sleep_ms(30);
			continue;
		}
		c->frames = c->gaps = c->repeats = c->lost = 0;
		c->elapsed = 0;
		c->retry_audio = 0;
		int rc = vs_receive(&receiver);
		/* A mode change restarts only the video pipes. Keep the same audio
		 * device open while the source remains visible. */
		if (rc || !atomic_load(&c->visible)) {
			vs_audio_stop(c->audio);
			c->audio = NULL;
		}
		video_scaler_destroy(c->scaler);
		c->scaler = NULL;
		bfree(c->scaled);
		c->scaled = NULL;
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
	vs_audio_stop(c->audio);
	return NULL;
}

/* Store rates in hundredths of a frame per second. The fractional
 * options use 60000/1001 and 30000/1001 for the actual timestamps. */
static const struct {
	const char *label;
	int value;
	unsigned flags;
} rates[] = {
	{"60 FPS (overdrive)", 6000, VS_OVERDRIVE},
	{"59.94 FPS (vita default)", 5994, 0},
	{"30 FPS", 3000, VS_OVERDRIVE | VS_HALF},
	{"29.97 FPS", 2997, VS_HALF}
};

static void defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "resolution", VS_NATIVE);
	obs_data_set_default_int(settings, "fps", 5994);
	obs_data_set_default_bool(settings, "screen_off", false);
	obs_data_set_default_bool(settings, "audio_off", false);
}

static unsigned read_settings(obs_data_t *settings)
{
	if (obs_data_has_user_value(settings, "panel_60")) {
		if (!obs_data_has_user_value(settings, "fps"))
			obs_data_set_int(settings, "fps", obs_data_get_bool(settings, "panel_60") ? 6000 : 5994);
		obs_data_unset_user_value(settings, "panel_60");
	}
	long long resolution = obs_data_get_int(settings, "resolution");
	if (resolution < 0 || resolution >= VS_SIZE_COUNT) {
		resolution = VS_NATIVE;
		obs_data_set_int(settings, "resolution", resolution);
	}
	long long fps = obs_data_get_int(settings, "fps");
	if (resolution == VS_720 && (fps == 6000 || fps == 5994)) {
		fps /= 2;
		obs_data_set_int(settings, "fps", fps);
	}
	for (size_t i = 0; i < sizeof(rates) / sizeof(*rates); i++)
		if (rates[i].value == fps)
			return (unsigned)resolution | rates[i].flags;

	obs_data_set_int(settings, "fps", resolution == VS_720 ? 2997 : 5994);
	return (unsigned)resolution | (resolution == VS_720 ? VS_HALF : 0);
}

static void populate_rates(obs_property_t *fps, bool hd)
{
	obs_property_list_clear(fps);
	for (size_t i = 0; i < sizeof(rates) / sizeof(*rates); i++)
		if (!hd || (rates[i].flags & VS_HALF))
			obs_property_list_add_int(fps, rates[i].label, rates[i].value);
}

static bool resolution_changed(obs_properties_t *props, obs_property_t *property, obs_data_t *settings)
{
	(void)property;
	bool hd = (read_settings(settings) & VS_SIZE_MASK) == VS_720;
	obs_property_t *fps = obs_properties_get(props, "fps");
	if (obs_property_list_item_count(fps) == (hd ? 2u : 4u))
		return false;
	populate_rates(fps, hd);
	return true;
}

static obs_properties_t *properties(void *context)
{
	(void)context;
	obs_properties_t *props = obs_properties_create();
	obs_property_t *size = obs_properties_add_list(props, "resolution", "Resolution",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(size, "1280×720 (upscaled)", VS_720);
	obs_property_list_add_int(size, "960×544 (native)", VS_NATIVE);
	obs_property_list_add_int(size, "896×504", VS_896);
	obs_property_list_add_int(size, "864×488", VS_864);
	obs_property_list_add_int(size, "480×272", VS_480);
	obs_property_set_modified_callback(size, resolution_changed);
	obs_property_t *fps = obs_properties_add_list(props, "fps", "Frame rate",
		OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	populate_rates(fps, false);
	obs_property_set_long_description(fps,
		"60 and 30 FPS use 60 Hz panel overdrive. 59.94 and 29.97 FPS use stock timing. "
		"Match the output rate in OBS Settings → Video. Changing modes restarts capture.");
	obs_property_t *screen = obs_properties_add_bool(props, "screen_off",
		"Turn off Vita screen while capturing");
	obs_property_set_long_description(screen,
		"Blank the Vita panel while this source is visible. OBS video stays active.");
	obs_property_t *audio = obs_properties_add_bool(props, "audio_off",
		"Mute Vita speakers and headphones while capturing");
	obs_property_set_long_description(audio,
		"Mute local playback while this source captures USB audio. OBS sound stays active.");
	return props;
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
	atomic_init(&c->outputs, output_settings(settings));
	atomic_init(&c->requested, read_settings(settings));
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

static void update(void *context, obs_data_t *settings)
{
	struct capture *c = context;
	atomic_store(&c->outputs, output_settings(settings));
	atomic_store(&c->requested, read_settings(settings));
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
	.get_defaults = defaults,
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
	return "Selectable NV12 video modes and 48 kHz stereo capture from a PS Vita over USB.";
}

bool obs_module_load(void)
{
	obs_register_source(&input);
	return true;
}
