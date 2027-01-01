/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB Audio Class (UAC 1.0 and 2.0) driver: device binding, descriptor
 * discovery, audio framework registration, and Feature Unit mixer control.
 */

#include <drivers/audio/audio.h>
#include <drivers/usb/usb-audio.h>
#include <drivers/usb/usb.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/errno.h>

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* Control transfer timeout for mixer and clock queries. */
#define USB_AUDIO_CTL_TIMEOUT_MS	1000U

/* Extra descriptors per interface or alternate setting. */
#define USB_AUDIO_EXTRA_MAX		32U

/* The functions the driver table names, declared ahead of it. */
static int usb_audio_attach(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int usb_audio_detach(struct drv_usb_interface *interface, unsigned flags);
static int usb_audio_quiesce(struct drv_usb_interface *interface);

/*
 * The interfaces the driver binds: every AudioControl interface, of either
 * UAC version.  It never changes.
 */
static const struct drv_usb_id usb_audio_ids[] = {
	{
		.match_flags = DRV_USB_ID_IF_CLASS | DRV_USB_ID_IF_SUBCLASS,
		.interface_class = UAC_INTERFACE_CLASS,
		.interface_subclass = UAC_SUBCLASS_AUDIOCONTROL
	}
};

/*
 * USB driver table registered at boot; the USB core keeps it for as long as
 * the kernel runs.
 */
static struct drv_usb_driver usb_audio_driver = {
	.name = "usb-audio",
	.ids = usb_audio_ids,
	.id_count = sizeof(usb_audio_ids) / sizeof(usb_audio_ids[0]),
	.attach = usb_audio_attach,
	.detach = usb_audio_detach,
	.quiesce = usb_audio_quiesce
};

static int usb_audio_read_control(struct usb_audio *audio);
static int usb_audio_scan_streams(struct usb_audio *audio);
static int usb_audio_parse_stream_iface(struct usb_audio *audio, struct drv_usb_interface *iface);
static void usb_audio_query_uac2_rates(struct usb_audio *audio, struct uac_as_alt *alt);
static void usb_audio_build_formats(struct usb_audio *audio);
static void usb_audio_add_format(struct audio_format *formats, unsigned *count, uint32_t fmt, uint32_t channels, uint32_t rate);
static void usb_audio_init_mixer(struct usb_audio *audio);
static int usb_audio_fu_req(struct usb_audio *audio, uint8_t fu_id, uint8_t bm_req, uint8_t req, uint8_t cs, uint8_t ch, void *buf, size_t len);
static const struct uac_feature_unit *usb_audio_primary_fu(const struct usb_audio *audio);
static int usb_audio_hardware_volume(const struct usb_audio *audio);
static void usb_audio_free(struct usb_audio *audio);
static int usb_audio_op_prepare(void *priv, int capture, const struct audio_format *format, const struct drv_dma_buffer *buffer, uint32_t fragment_bytes, uint32_t fragment_count);
static int usb_audio_op_start(void *priv, int capture);
static void usb_audio_op_stop(void *priv, int capture);
static uint32_t usb_audio_op_position(void *priv, int capture);
static int usb_audio_op_get_volume(void *priv, struct audio_volume *volume);
static int usb_audio_op_set_volume(void *priv, const struct audio_volume *volume);

/*
 * Registers the USB Audio Class driver with the USB core.
 */
int
drv_usb_audio_driver_register(
	void)
{
	int error;

	/* Offers the driver for every AudioControl interface. */
	error = drv_usb_driver_register(&usb_audio_driver);
	if (error != 0)
		return error;

	/* Succeeded: driver registered. */
	return 0;
}

/* Probes and binds a USB AudioControl interface and its AudioStreaming siblings. */
static int
usb_audio_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	const struct drv_usb_interface_descriptor *idesc;
	const struct drv_usb_device_descriptor *ddesc;
	struct drv_usb_bus *bus;
	struct usb_audio *audio;
	struct drv_dma_device *dma;
	unsigned bus_number;
	unsigned port;
	int hardware_volume;
	int error;

	UNUSED_PARAMETER(id);

	/* Allocates the device's state, zeroed. */
	audio = kern_calloc(1U, sizeof(*audio));
	if (audio == NULL)
		return ENOMEM;

	/* Records the interface and the device it belongs to. */
	audio->control_iface = interface;
	audio->control_iface_num = (uint8_t)drv_usb_interface_number(interface);
	audio->device = drv_usb_interface_device(interface);
	audio->speed = drv_usb_device_speed(audio->device);

	/* The interface protocol names the UAC version; anything else is 1.0. */
	idesc = drv_usb_interface_descriptor(interface);
	if (idesc != NULL && idesc->interface_protocol == UAC_PROTO_V2)
		audio->version = UAC_VERSION_2;
	else
		audio->version = UAC_VERSION_1;

	/* Names the device by its bus and port for the log. */
	bus = drv_usb_device_bus(audio->device);
	bus_number = drv_usb_bus_number(bus);
	port = drv_usb_device_port(audio->device);
	kern_snprintf(audio->tag, sizeof(audio->tag), "%u-%u",
		      bus_number, port);

	/* Takes the product string, or a generic name when there is none. */
	ddesc = drv_usb_device_descriptor(audio->device);
	kern_snprintf(audio->product, sizeof(audio->product), "USB Audio");
	if (ddesc != NULL && ddesc->product_string != 0U)
		(void)drv_usb_device_get_string(audio->device, ddesc->product_string, 0, audio->product, sizeof(audio->product));

	/* Prepares the lock that serializes the framework's calls with detach. */
	error = mutex_init(&audio->mutex, LOCK_RANK_DEVICE, "usb-audio");
	if (error != 0) {
		kern_free(audio);
		return error;
	}

	/* Prepares both directions as idle. */
	usb_audio_stream_init(audio, &audio->playback, 0U);
	usb_audio_stream_init(audio, &audio->capture, 1U);

	/* Reads the AudioControl topology. */
	error = usb_audio_read_control(audio);
	if (error != 0) {
		usb_audio_free(audio);
		return error;
	}

	/* Claims the AudioStreaming interfaces and collects their formats. */
	error = usb_audio_scan_streams(audio);
	if (error != 0) {
		usb_audio_free(audio);
		return error;
	}

	/* Builds the format lists; a device with none is of no use. */
	usb_audio_build_formats(audio);
	if (audio->format_count == 0U && audio->capture_format_count == 0U) {
		kern_logf("usb-audio: %s: no supported PCM formats\n", audio->tag);
		usb_audio_free(audio);
		return ENODEV;
	}

	/* Reads the volume range of the Feature Unit. */
	usb_audio_init_mixer(audio);

	/*
	 * Each direction exactly as its interface offers it; a direction
	 * without a PCM format the framework takes is not offered.  A device
	 * that only records gives its list as the one list.
	 */
	audio->ops.playback = 0U;
	if (audio->playback.available != 0U && audio->format_count != 0U)
		audio->ops.playback = 1U;

	/* Capture is offered by the same test on its own list. */
	audio->ops.capture = 0U;
	if (audio->capture.available != 0U && audio->capture_format_count != 0U)
		audio->ops.capture = 1U;

	/* With playback, the capture list is separate; alone, it is the list. */
	if (audio->ops.playback != 0U) {
		audio->ops.formats = audio->formats;
		audio->ops.format_count = audio->format_count;

		/* A device that also records offers the capture's own list. */
		if (audio->ops.capture != 0U) {
			audio->ops.capture_formats = audio->capture_formats;
			audio->ops.capture_format_count = audio->capture_format_count;
		}
	} else {
		audio->ops.formats = audio->capture_formats;
		audio->ops.format_count = audio->capture_format_count;
	}

	/* Fills in the stream operations. */
	audio->ops.prepare = usb_audio_op_prepare;
	audio->ops.start = usb_audio_op_start;
	audio->ops.stop = usb_audio_op_stop;
	audio->ops.position = usb_audio_op_position;

	/*
	 * The volume only when the Feature Unit can set its level; without
	 * one the mixer refuses a set (ENOTSUP), so audiod scales instead.
	 */
	hardware_volume = usb_audio_hardware_volume(audio);
	if (hardware_volume) {
		audio->ops.get_volume = usb_audio_op_get_volume;
		audio->ops.set_volume = usb_audio_op_set_volume;
	}

	/* Lets detach and quiesce find the state from the interface. */
	error = drv_usb_interface_set_driver_data(interface, audio);
	if (error != 0) {
		usb_audio_free(audio);
		return error;
	}

	/* Publishes the device to the audio framework. */
	dma = drv_usb_device_dma(audio->device);
	error = drv_audio_register(&audio->ops, audio, dma, &audio->audio_dev);
	if (error != 0) {
		(void)drv_usb_interface_set_driver_data(interface, NULL);
		usb_audio_free(audio);
		return error;
	}

	/* Records what was bound. */
	kern_logf_debug(KERN_LOG_CLASS_USB,
		"usb-audio: %s: %s (UAC %u.0, playback=%u, capture=%u, formats=%u)\n",
		audio->tag,
		audio->product,
		(unsigned)audio->version,
		audio->playback.available,
		audio->capture.available,
		audio->format_count + audio->capture_format_count);

	/* Succeeded: /dev/dspN and /dev/mixerN published. */
	return 0;
}

/* Detaches the USB Audio device, deferring cleanup if /dev/dspN is still open. */
static int
usb_audio_detach(
	struct drv_usb_interface *interface,
	unsigned flags)
{
	struct usb_audio *audio;
	int p_err;
	int c_err;
	int error;

	UNUSED_PARAMETER(flags);

	/* An interface without state was never bound. */
	audio = drv_usb_interface_driver_data(interface);
	if (audio == NULL)
		return 0;

	/* The program that holds /dev/dspN is told first, so that it closes and the unregister below can go on. */
	if (audio->audio_dev != NULL)
		drv_audio_disconnect(audio->audio_dev);

	/* Marks the device gone and stops both directions, so no new transfer starts. */
	mutex_lock(&audio->mutex);

	audio->disconnected = 1U;
	p_err = usb_audio_stream_stop(&audio->playback);
	c_err = usb_audio_stream_stop(&audio->capture);

	mutex_unlock(&audio->mutex);

	/* A playback transfer the controller still holds keeps the state alive. */
	if (p_err != 0)
		return p_err;

	/* So does a capture one. */
	if (c_err != 0)
		return c_err;

	/* Withdraws the audio device; while it is open this is refused. */
	if (audio->audio_dev != NULL) {
		error = drv_audio_unregister(audio->audio_dev);
		if (error != 0) {
			audio->unregister_pending = 1U;
			return error;
		}

		/* The framework no longer holds the device. */
		audio->audio_dev = NULL;
	}

	/* Releases the state now that nothing refers to it. */
	(void)drv_usb_interface_set_driver_data(interface, NULL);
	usb_audio_free(audio);

	/* Succeeded: audio device unregistered and freed. */
	return 0;
}

/* Halts running streams during USB core suspend or reset. */
static int
usb_audio_quiesce(
	struct drv_usb_interface *interface)
{
	struct usb_audio *audio;
	int p_err;
	int c_err;

	/* An interface without state has nothing running. */
	audio = drv_usb_interface_driver_data(interface);
	if (audio == NULL)
		return 0;

	/* Stops both directions. */
	mutex_lock(&audio->mutex);

	p_err = usb_audio_stream_stop(&audio->playback);
	c_err = usb_audio_stream_stop(&audio->capture);

	mutex_unlock(&audio->mutex);

	/* Reports a playback whose transfers did not retire. */
	if (p_err != 0)
		return p_err;

	/* Reports the same of the capture. */
	if (c_err != 0)
		return c_err;

	/* Succeeded: both streams quiesced. */
	return 0;
}

/* Parses class-specific AudioControl descriptors from the active alternate. */
static int
usb_audio_read_control(
	struct usb_audio *audio)
{
	const struct drv_usb_host_interface *alt;
	const void *descs[USB_AUDIO_EXTRA_MAX];
	size_t lengths[USB_AUDIO_EXTRA_MAX];
	unsigned count;
	unsigned index;
	int error;

	/* An interface with no active setting cannot be read. */
	alt = drv_usb_interface_active_alternate(audio->control_iface);
	if (alt == NULL)
		return ENODEV;

	/* Bounds the descriptors to the local tables. */
	count = drv_usb_host_interface_extra_count(alt);
	if (count > USB_AUDIO_EXTRA_MAX)
		count = USB_AUDIO_EXTRA_MAX;

	/* Collects each class-specific descriptor; a failed one is left empty. */
	for (index = 0U; index < count; index++) {
		error = drv_usb_host_interface_extra(alt, index, &descs[index], &lengths[index]);
		if (error != 0) {
			descs[index] = NULL;
			lengths[index] = 0U;
		}
	}

	/* Builds the topology from them. */
	error = uac_desc_parse_ac(audio->version, descs, lengths, count, &audio->control);
	if (error != 0)
		return error;

	/* Succeeded: the topology is known. */
	return 0;
}

/* Claims and parses AudioStreaming interfaces associated with AudioControl. */
static int
usb_audio_scan_streams(
	struct usb_audio *audio)
{
	struct drv_usb_configuration *cfg;
	struct drv_usb_interface *iface;
	const struct drv_usb_interface_descriptor *idesc;
	unsigned count;
	unsigned index;
	int error;

	/* A device without a configuration has no interfaces. */
	cfg = drv_usb_device_active_configuration(audio->device);
	if (cfg == NULL)
		return ENODEV;

	/* UAC 1.0 names its streaming interfaces in the header. */
	if (audio->version == UAC_VERSION_1 && audio->control.stream_interface_count > 0U) {
		/* Takes each listed interface. */
		for (index = 0U; index < audio->control.stream_interface_count; index++) {
			iface = drv_usb_configuration_find_interface(cfg, audio->control.stream_interfaces[index]);
			if (iface == NULL)
				continue;

			/* An interface another driver holds is skipped. */
			error = drv_usb_interface_claim(audio->control_iface, iface);
			if (error != 0)
				continue;

			/* Remembers the claim so free can release it. */
			if (audio->claimed_count < USB_AUDIO_STREAM_IFACES_MAX) {
				audio->claimed_ifaces[audio->claimed_count] = iface;
				audio->claimed_count++;
			}

			/* Records the formats of its alternate settings. */
			(void)usb_audio_parse_stream_iface(audio, iface);
		}

		/* Succeeded: the listed interfaces are parsed. */
		return 0;
	}

	/* Otherwise takes every AudioStreaming interface of the configuration. */
	count = drv_usb_configuration_interface_count(cfg);
	for (index = 0U; index < count; index++) {
		iface = drv_usb_configuration_interface(cfg, index);
		if (iface == NULL || iface == audio->control_iface)
			continue;

		/* An interface without a descriptor cannot be classified. */
		idesc = drv_usb_interface_descriptor(iface);
		if (idesc == NULL)
			continue;

		/* Only AudioStreaming interfaces carry formats. */
		if (idesc->interface_class != UAC_INTERFACE_CLASS ||
		    idesc->interface_subclass != UAC_SUBCLASS_AUDIOSTREAMING)
			continue;

		/* An interface another driver holds is skipped. */
		error = drv_usb_interface_claim(audio->control_iface, iface);
		if (error != 0)
			continue;

		/* Remembers the claim so free can release it. */
		if (audio->claimed_count < USB_AUDIO_STREAM_IFACES_MAX) {
			audio->claimed_ifaces[audio->claimed_count] = iface;
			audio->claimed_count++;
		}

		/* Records the formats of its alternate settings. */
		(void)usb_audio_parse_stream_iface(audio, iface);
	}

	/* Succeeded: the streaming interfaces are parsed. */
	return 0;
}

/* Parses all non-zero alternates of one AudioStreaming interface. */
static int
usb_audio_parse_stream_iface(
	struct usb_audio *audio,
	struct drv_usb_interface *iface)
{
	unsigned alt_count;
	unsigned alt_idx;
	const struct drv_usb_host_interface *hif;
	const struct drv_usb_interface_descriptor *idesc;
	const void *descs[USB_AUDIO_EXTRA_MAX];
	size_t lengths[USB_AUDIO_EXTRA_MAX];
	unsigned extra_cnt;
	unsigned ep_cnt;
	unsigned i;
	struct drv_usb_endpoint *ep;
	const struct drv_usb_endpoint_descriptor *epd;
	struct uac_as_alt parsed;
	struct usb_audio_stream *target;
	int error;

	/* Walks every alternate setting; setting 0 carries no bandwidth. */
	alt_count = drv_usb_interface_alternate_count(iface);
	for (alt_idx = 0U; alt_idx < alt_count; alt_idx++) {
		hif = drv_usb_interface_alternate(iface, alt_idx);
		if (hif == NULL)
			continue;

		/* Skips the idle setting. */
		idesc = drv_usb_host_interface_descriptor(hif);
		if (idesc == NULL || idesc->alternate_setting == 0U)
			continue;

		/* Bounds the class descriptors to the local tables. */
		extra_cnt = drv_usb_host_interface_extra_count(hif);
		if (extra_cnt > USB_AUDIO_EXTRA_MAX)
			extra_cnt = USB_AUDIO_EXTRA_MAX;

		/* Collects each class-specific descriptor; a failed one is left empty. */
		for (i = 0U; i < extra_cnt; i++) {
			error = drv_usb_host_interface_extra(hif, i, &descs[i], &lengths[i]);
			if (error != 0) {
				descs[i] = NULL;
				lengths[i] = 0U;
			}
		}

		/* Reads the format the setting offers; a malformed one is skipped. */
		error = uac_desc_parse_as_alt(audio->version,
					      idesc->interface_number,
					      idesc->alternate_setting,
					      descs,
					      lengths,
					      extra_cnt,
					      &parsed);
		if (error != 0)
			continue;

		/* Adds the data and feedback endpoints of the setting. */
		ep_cnt = drv_usb_host_interface_endpoint_count(hif);
		for (i = 0U; i < ep_cnt; i++) {
			ep = drv_usb_host_interface_endpoint(hif, i);
			if (ep == NULL)
				continue;

			/* An endpoint without a descriptor cannot be classified. */
			epd = drv_usb_endpoint_descriptor(ep);
			if (epd == NULL)
				continue;

			/* Takes the packet size without the high-bandwidth bits. */
			uac_desc_add_ep(&parsed,
					epd->address,
					epd->attributes,
					epd->maximum_packet_size & 0x07ffU,
					epd->interval,
					0U);
		}

		/* A setting with no path to a terminal is skipped. */
		error = uac_desc_resolve_path(&audio->control, &parsed);
		if (error != 0)
			continue;

		/* UAC 2.0 keeps the rates in the Clock Source, not in the format. */
		if (audio->version == UAC_VERSION_2 && parsed.clock_id != 0U)
			usb_audio_query_uac2_rates(audio, &parsed);

		/* The first interface of a direction owns it. */
		target = (parsed.capture != 0U) ? &audio->capture : &audio->playback;
		if (target->usb_iface == NULL) {
			target->usb_iface = iface;
			target->iface_number = idesc->interface_number;
		}

		/* Keeps the setting when it belongs to that interface. */
		if (target->usb_iface == iface && target->alt_count < UAC_ALTS_MAX) {
			target->alts[target->alt_count] = parsed;
			target->alt_count++;
			target->available = 1U;
		}
	}

	/* Succeeded: the interface's settings are recorded. */
	return 0;
}

/* Queries UAC 2.0 Clock Source supported sample rates via RANGE request. */
static void
usb_audio_query_uac2_rates(
	struct usb_audio *audio,
	struct uac_as_alt *alt)
{
	uint8_t buf[64];
	size_t actual;
	int error;

	/* Asks the Clock Source for its frequency ranges. */
	actual = 0U;
	error = drv_usb_control(audio->device,
				DRV_USB_DIR_IN | DRV_USB_REQUEST_CLASS | DRV_USB_RECIP_INTERFACE,
				UAC2_RANGE,
				(uint16_t)(UAC_CS_SAM_FREQ_CONTROL << 8),
				(uint16_t)(((uint16_t)alt->clock_id << 8) | audio->control_iface_num),
				buf,
				sizeof(buf),
				USB_AUDIO_CTL_TIMEOUT_MS,
				&actual);

	/* A device that answers replaces the alternate's rates. */
	if (error == 0 && actual >= 2U)
		(void)uac_desc_parse_clock_ranges(buf, actual, alt);

	/* Succeeded: the alternate holds what the clock offers, if it answered. */
	return;
}

/* Builds the deduplicated playback and capture audio_format tables exposed to drv_audio_register(). */
static void
usb_audio_build_formats(
	struct usb_audio *audio)
{
	static const uint32_t common_rates[] = { 48000U, 44100U, 96000U, 32000U, 16000U };
	const struct usb_audio_stream *streams[2];
	struct audio_format *formats[2];
	unsigned *counts[2];
	unsigned s;
	unsigned a;
	unsigned r;
	const struct uac_as_alt *alt;
	uint32_t uapi_fmt;
	int supported;

	/* Pairs each direction with its list. */
	streams[0] = &audio->playback;
	streams[1] = &audio->capture;
	formats[0] = audio->formats;
	formats[1] = audio->capture_formats;
	counts[0] = &audio->format_count;
	counts[1] = &audio->capture_format_count;

	/* Lists each direction's formats and rates. */
	for (s = 0U; s < 2U; s++) {
		/* A direction without an interface lists nothing. */
		if (streams[s]->available == 0U)
			continue;

		/* Adds what each alternate setting offers. */
		for (a = 0U; a < streams[s]->alt_count; a++) {
			alt = &streams[s]->alts[a];

			/* Only PCM of a channel count the framework takes. */
			if (alt->is_pcm == 0U || alt->channels == 0U || alt->channels > USB_AUDIO_PCM_CHANNELS_MAX)
				continue;

			/*
			 * A sample's bits are left-justified in its subslot, so a
			 * 24-bit sample in four bytes is S32_LE whose low byte the
			 * device ignores, as a 32-bit one is.
			 */
			if (alt->subslot_size == 1U && alt->bit_resolution == 8U)
				uapi_fmt = KERN_AUDIO_FORMAT_U8;
			else if (alt->subslot_size == 2U && alt->bit_resolution == 16U)
				uapi_fmt = KERN_AUDIO_FORMAT_S16_LE;
			else if (alt->subslot_size == 3U && alt->bit_resolution == 24U)
				uapi_fmt = KERN_AUDIO_FORMAT_S24_3LE;
			else if (alt->subslot_size == 4U && (alt->bit_resolution == 24U || alt->bit_resolution == 32U))
				uapi_fmt = KERN_AUDIO_FORMAT_S32_LE;
			else
				continue;

			/* Adds each discrete rate. */
			for (r = 0U; r < alt->rate_count; r++)
				usb_audio_add_format(formats[s], counts[s], uapi_fmt, alt->channels, alt->rates[r]);

			/* A continuous span is offered at the usual rates inside it. */
			if (alt->continuous_rates != 0U) {
				/* Tries each usual rate. */
				for (r = 0U; r < sizeof(common_rates) / sizeof(common_rates[0]); r++) {
					supported = uac_desc_alt_supports_rate(alt, common_rates[r]);
					if (supported != 0)
						usb_audio_add_format(formats[s], counts[s], uapi_fmt, alt->channels, common_rates[r]);
				}
			}
		}
	}

	/* Succeeded: both lists are built. */
	return;
}

/* Appends a format entry to one direction's list if not already present. */
static void
usb_audio_add_format(
	struct audio_format *formats,
	unsigned *count,
	uint32_t fmt,
	uint32_t channels,
	uint32_t rate)
{
	unsigned i;

	/* A zero rate or a full list adds nothing. */
	if (rate == 0U || *count >= USB_AUDIO_FORMATS_MAX)
		return;

	/* A format already listed is not repeated. */
	for (i = 0U; i < *count; i++) {
		/* The same layout and rate is already there. */
		if (formats[i].format == fmt &&
		    formats[i].channels == channels &&
		    formats[i].rate == rate)
			return;
	}

	/* Appends the entry. */
	formats[*count].format = fmt;
	formats[*count].channels = channels;
	formats[*count].rate = rate;
	formats[*count].reserved = 0U;
	(*count)++;

	/* Succeeded: the list offers the format. */
	return;
}

/* Caches Feature Unit volume range (GET_MIN/GET_MAX/GET_RES) at probe time. */
static void
usb_audio_init_mixer(
	struct usb_audio *audio)
{
	const struct uac_feature_unit *fu;
	uint8_t ch;
	uint8_t buf[16];
	int error;

	/* Starts at full volume, unmuted, with no range known. */
	audio->cached_vol.left = 100U;
	audio->cached_vol.right = 100U;
	audio->cached_vol.muted = 0U;
	audio->vol_range.valid = 0U;

	/* A device without a volume control has no range to read. */
	fu = usb_audio_primary_fu(audio);
	if (fu == NULL || fu->has_volume == 0U)
		return;

	/* The master channel when it has the control, else the first one. */
	ch = (fu->master_volume != 0U) ? 0U : 1U;

	/* UAC 1.0 asks for each limit; UAC 2.0 gets them in one range. */
	if (audio->version == UAC_VERSION_1) {
		/* Reads the minimum, in 1/256 dB. */
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, UAC1_GET_MIN, UAC_FU_VOLUME_CONTROL, ch, buf, 2U);
		if (error != 0)
			return;

		/* The value comes little-endian. */
		audio->vol_range.min_db = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));

		/* Reads the maximum. */
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, UAC1_GET_MAX, UAC_FU_VOLUME_CONTROL, ch, buf, 2U);
		if (error != 0)
			return;

		/* Keeps the maximum, little-endian too. */
		audio->vol_range.max_db = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));

		/* Reads the step, taking 1 dB when the device does not say. */
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, UAC1_GET_RES, UAC_FU_VOLUME_CONTROL, ch, buf, 2U);
		if (error == 0)
			audio->vol_range.res_db = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
		else
			audio->vol_range.res_db = 256;
	} else {
		/* Reads the first range of the volume. */
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, UAC2_RANGE, UAC_FU_VOLUME_CONTROL, ch, buf, 8U);
		if (error != 0)
			return;

		/* The range holds its count, then minimum, maximum and step. */
		audio->vol_range.min_db = (int16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
		audio->vol_range.max_db = (int16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
		audio->vol_range.res_db = (int16_t)((uint16_t)buf[6] | ((uint16_t)buf[7] << 8));
	}

	/* Only a span with a positive width can scale percent. */
	if (audio->vol_range.max_db > audio->vol_range.min_db)
		audio->vol_range.valid = 1U;

	/* Succeeded: the range is cached. */
	return;
}

/* Issues a class-specific control request to a Feature Unit. */
static int
usb_audio_fu_req(
	struct usb_audio *audio,
	uint8_t fu_id,
	uint8_t dir,
	uint8_t req,
	uint8_t cs,
	uint8_t ch,
	void *buf,
	size_t len)
{
	int error;

	/* Addresses the control selector and channel of the unit. */
	error = drv_usb_control(audio->device,
				dir | DRV_USB_REQUEST_CLASS | DRV_USB_RECIP_INTERFACE,
				req,
				(uint16_t)(((uint16_t)cs << 8) | ch),
				(uint16_t)(((uint16_t)fu_id << 8) | audio->control_iface_num),
				buf,
				len,
				USB_AUDIO_CTL_TIMEOUT_MS,
				NULL);
	if (error != 0)
		return error;

	/* Succeeded: the device answered the request. */
	return 0;
}

/*
 * Returns the Feature Unit of the device's volume: playback's when it
 * plays (its output's volume, never the microphone's gain), else
 * capture's.
 */
static const struct uac_feature_unit *
usb_audio_primary_fu(
	const struct usb_audio *audio)
{
	unsigned i;

	/* Takes the first playback setting with a Feature Unit. */
	for (i = 0U; i < audio->playback.alt_count; i++) {
		/* This setting's path has one. */
		if (audio->playback.alts[i].fu.unit_id != 0U)
			return &audio->playback.alts[i].fu;
	}

	/* A device that plays without one has no volume of its own. */
	if (audio->playback.available != 0U)
		return NULL;

	/* A device that only records uses its capture's. */
	for (i = 0U; i < audio->capture.alt_count; i++) {
		/* This setting's path has one. */
		if (audio->capture.alts[i].fu.unit_id != 0U)
			return &audio->capture.alts[i].fu;
	}

	/* Reports that no setting has a Feature Unit. */
	return NULL;
}

/* Tells whether the device's Feature Unit can set the volume's level. */
static int
usb_audio_hardware_volume(
	const struct usb_audio *audio)
{
	const struct uac_feature_unit *fu;

	/* A writable level with a range read at probe time. */
	fu = usb_audio_primary_fu(audio);
	if (fu == NULL || fu->has_volume == 0U || fu->volume_rw == 0U)
		return 0;

	/* Without the range, percent cannot be made into dB. */
	if (audio->vol_range.valid == 0U)
		return 0;

	/* Succeeded: the unit's level can be set. */
	return 1;
}

/* Releases claimed interfaces and frees the usb_audio structure. */
static void
usb_audio_free(
	struct usb_audio *audio)
{
	unsigned i;

	/* Gives back each claimed streaming interface. */
	for (i = 0U; i < audio->claimed_count; i++) {
		/* Only an entry that holds an interface is released. */
		if (audio->claimed_ifaces[i] != NULL)
			(void)drv_usb_interface_release(audio->control_iface, audio->claimed_ifaces[i]);
	}

	/* Frees the state itself. */
	kern_free(audio);

	/* Succeeded: nothing of the device remains. */
	return;
}

/* Audio framework prepare callback. */
static int
usb_audio_op_prepare(
	void *priv,
	int capture,
	const struct audio_format *format,
	const struct drv_dma_buffer *buffer,
	uint32_t fragment_bytes,
	uint32_t fragment_count)
{
	struct usb_audio *audio;
	struct usb_audio_stream *stream;
	int error;

	/* Refuses a call without a device. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL)
		return EINVAL;

	/* Prepares the direction unless the device is gone. */
	mutex_lock(&audio->mutex);

	/* A device pulled out takes no more requests. */
	if (audio->disconnected != 0U) {
		mutex_unlock(&audio->mutex);
		return ENODEV;
	}

	/* Selects the direction and binds its ring and format. */
	stream = (capture != 0) ? &audio->capture : &audio->playback;
	error = usb_audio_stream_prepare(stream, format, buffer, fragment_bytes, fragment_count);

	mutex_unlock(&audio->mutex);

	/* Reports a refused format or setup. */
	if (error != 0)
		return error;

	/* Succeeded: the direction is ready to start. */
	return 0;
}

/* Audio framework start callback. */
static int
usb_audio_op_start(
	void *priv,
	int capture)
{
	struct usb_audio *audio;
	struct usb_audio_stream *stream;
	int error;

	/* Refuses a call without a device. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL)
		return EINVAL;

	/* Starts the direction unless the device is gone. */
	mutex_lock(&audio->mutex);

	/* A device pulled out takes no more requests. */
	if (audio->disconnected != 0U) {
		mutex_unlock(&audio->mutex);
		return ENODEV;
	}

	/* Selects the direction and starts its transfers. */
	stream = (capture != 0) ? &audio->capture : &audio->playback;
	error = usb_audio_stream_start(stream);

	mutex_unlock(&audio->mutex);

	/* Reports why the transfers did not start. */
	if (error != 0)
		return error;

	/* Succeeded: the direction is moving. */
	return 0;
}

/* Audio framework stop callback. */
static void
usb_audio_op_stop(
	void *priv,
	int capture)
{
	struct usb_audio *audio;
	struct usb_audio_stream *stream;

	/* Ignores a call without a device. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL)
		return;

	/* Stops the direction; a transfer that stays is kept by the stream. */
	mutex_lock(&audio->mutex);

	stream = (capture != 0) ? &audio->capture : &audio->playback;
	(void)usb_audio_stream_stop(stream);

	mutex_unlock(&audio->mutex);

	/* Succeeded: the direction was asked to stop. */
	return;
}

/* Audio framework position callback (called under IRQ-safe lock). */
static uint32_t
usb_audio_op_position(
	void *priv,
	int capture)
{
	struct usb_audio *audio;
	struct usb_audio_stream *stream;
	uint32_t position;

	/* A call without a device is at the start of the ring. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL)
		return 0U;

	/* Asks the direction where it is. */
	stream = (capture != 0) ? &audio->capture : &audio->playback;
	position = usb_audio_stream_position(stream);

	/* Succeeded: reports the byte offset in the ring. */
	return position;
}

/* Audio framework get_volume callback. */
static int
usb_audio_op_get_volume(
	void *priv,
	struct audio_volume *volume)
{
	struct usb_audio *audio;
	const struct uac_feature_unit *fu;
	uint8_t req;
	uint8_t buf[2];
	uint8_t ch;
	int16_t raw;
	int32_t span;
	int32_t pct;
	int error;

	/* Refuses a call without a device or a result. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL || volume == NULL)
		return EINVAL;

	/* Reads the unit's state while the device is still there. */
	mutex_lock(&audio->mutex);

	/* A device pulled out takes no more requests. */
	if (audio->disconnected != 0U) {
		mutex_unlock(&audio->mutex);
		return ENODEV;
	}

	/* Starts from the last known volume, for a field the device does not answer. */
	*volume = audio->cached_vol;
	fu = usb_audio_primary_fu(audio);
	if (fu == NULL) {
		mutex_unlock(&audio->mutex);
		return ENOTSUP;
	}

	/* The current value is asked with a different request code by version. */
	req = (audio->version == UAC_VERSION_1) ? UAC1_GET_CUR : UAC2_CUR;

	/* Reads the mute switch. */
	if (fu->has_mute != 0U) {
		ch = (fu->master_mute != 0U) ? 0U : 1U;
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, req, UAC_FU_MUTE_CONTROL, ch, buf, 1U);
		if (error == 0) {
			volume->muted = 0U;
			if (buf[0] != 0U)
				volume->muted = 1U;
		}
	}

	/* Reads the level and makes it percent of the range. */
	if (fu->has_volume != 0U && audio->vol_range.valid != 0U) {
		ch = (fu->master_volume != 0U) ? 0U : 1U;
		span = (int32_t)audio->vol_range.max_db - (int32_t)audio->vol_range.min_db;
		error = usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_IN, req, UAC_FU_VOLUME_CONTROL, ch, buf, 2U);
		if (error == 0) {
			raw = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
			pct = ((int32_t)(raw - audio->vol_range.min_db) * 100 + (span / 2)) / span;

			/* A level outside the range is clamped to it. */
			if (pct < 0)
				pct = 0;

			/* A level above the maximum is the maximum. */
			if (pct > 100)
				pct = 100;

			/* One control sets both sides. */
			volume->left = (uint32_t)pct;
			volume->right = (uint32_t)pct;
		}
	}

	/* Remembers what the device reported. */
	audio->cached_vol = *volume;

	mutex_unlock(&audio->mutex);

	/* Succeeded: the caller has the volume. */
	return 0;
}

/* Audio framework set_volume callback. */
static int
usb_audio_op_set_volume(
	void *priv,
	const struct audio_volume *volume)
{
	struct usb_audio *audio;
	const struct uac_feature_unit *fu;
	uint8_t req;
	uint8_t buf[2];
	uint8_t ch;
	int32_t span;
	int32_t db;
	uint32_t pct;

	/* Refuses a call without a device or a volume. */
	audio = (struct usb_audio *)priv;
	if (audio == NULL || volume == NULL)
		return EINVAL;

	/* Writes the unit's controls while the device is still there. */
	mutex_lock(&audio->mutex);

	/* A device pulled out takes no more requests. */
	if (audio->disconnected != 0U) {
		mutex_unlock(&audio->mutex);
		return ENODEV;
	}

	/* Keeps the requested volume within percent and the mute as 0 or 1. */
	audio->cached_vol = *volume;
	if (audio->cached_vol.left > 100U)
		audio->cached_vol.left = 100U;

	/* The right side has the same limit. */
	if (audio->cached_vol.right > 100U)
		audio->cached_vol.right = 100U;

	/* Any non-zero mute is one. */
	if (audio->cached_vol.muted != 0U)
		audio->cached_vol.muted = 1U;
	else
		audio->cached_vol.muted = 0U;

	/* A device without a volume unit cannot be set. */
	fu = usb_audio_primary_fu(audio);
	if (fu == NULL) {
		mutex_unlock(&audio->mutex);
		return ENOTSUP;
	}

	/* The current value is written with a different request code by version. */
	req = (audio->version == UAC_VERSION_1) ? UAC1_SET_CUR : UAC2_CUR;

	/* Writes the mute switch; a refusal is not reported. */
	if (fu->has_mute != 0U && fu->mute_rw != 0U) {
		ch = (fu->master_mute != 0U) ? 0U : 1U;
		buf[0] = (uint8_t)audio->cached_vol.muted;
		(void)usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_OUT, req, UAC_FU_MUTE_CONTROL, ch, buf, 1U);
	}

	/* Writes the level, converted from percent into the range's dB. */
	if (fu->has_volume != 0U && fu->volume_rw != 0U && audio->vol_range.valid != 0U) {
		span = (int32_t)audio->vol_range.max_db - (int32_t)audio->vol_range.min_db;

		/* One master control takes the mean of both sides. */
		if (fu->master_volume != 0U) {
			pct = (audio->cached_vol.left + audio->cached_vol.right) / 2U;
			db = (int32_t)audio->vol_range.min_db + ((int32_t)pct * span + 50) / 100;
			buf[0] = (uint8_t)(db & 0xff);
			buf[1] = (uint8_t)((db >> 8) & 0xff);
			(void)usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_OUT, req, UAC_FU_VOLUME_CONTROL, 0U, buf, 2U);
		} else {
			/* Channel 1 is the left side. */
			db = (int32_t)audio->vol_range.min_db + ((int32_t)audio->cached_vol.left * span + 50) / 100;
			buf[0] = (uint8_t)(db & 0xff);
			buf[1] = (uint8_t)((db >> 8) & 0xff);
			(void)usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_OUT, req, UAC_FU_VOLUME_CONTROL, 1U, buf, 2U);

			/* Channel 2 is the right side, when the stream has one. */
			if (fu->channels >= 2U) {
				db = (int32_t)audio->vol_range.min_db + ((int32_t)audio->cached_vol.right * span + 50) / 100;
				buf[0] = (uint8_t)(db & 0xff);
				buf[1] = (uint8_t)((db >> 8) & 0xff);
				(void)usb_audio_fu_req(audio, fu->unit_id, DRV_USB_DIR_OUT, req, UAC_FU_VOLUME_CONTROL, 2U, buf, 2U);
			}
		}
	}

	mutex_unlock(&audio->mutex);

	/* Succeeded: the unit was told the volume. */
	return 0;
}
