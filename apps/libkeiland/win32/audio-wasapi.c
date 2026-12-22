/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WASAPI device of the sound streams (a stream of the default render
 * device in shared mode, driven by an event), and the watch of the default
 * device.
 *
 * The audio engine converts the format and the rate (AUTOCONVERTPCM), so
 * the stream's own format is opened as it is.  Every call is made on the
 * pump's thread, which has COM in the multithreaded apartment.  A call
 * that fails says the device is gone (unplugged, disabled, its format or
 * its service changed): the pump then opens the default device again.
 *
 * The interface and class identifiers are written here: no library of the
 * link has them, and a header that defines them would define them in each
 * file that includes it.
 */

#define COBJMACROS

#include "apps/libkeiland/win32/audio-win32.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ksmedia.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* How long the engine buffers, in 100-nanosecond units: 40 ms, as the latency asked of the Linux device. */
#define WASAPI_BUFFER_HNS	400000LL

/* The 100-nanosecond units of a second. */
#define WASAPI_HNS		10000000ULL

/* The bytes of a line the device says. */
#define WASAPI_LINE_MAX		128U

/* The class of the device enumerator. */
static const GUID wasapi_clsid_enumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };

/* The interfaces the file asks for. */
static const GUID wasapi_iid_enumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID wasapi_iid_client = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const GUID wasapi_iid_render = { 0xf294acfc, 0x3146, 0x4483, { 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2 } };
static const GUID wasapi_iid_clock = { 0xcd63314f, 0x3fba, 0x4a1b, { 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7 } };
static const GUID wasapi_iid_notify = { 0x7991eec9, 0x7e89, 0x4d85, { 0x83, 0x90, 0x6c, 0x70, 0x3c, 0xec, 0x60, 0xc0 } };

/* The sample formats of a wave format that carries more than 16 bits or a float. */
static const GUID wasapi_subtype_pcm = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID wasapi_subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

/*
 * One open WASAPI device.
 *
 * Only the pump's thread touches it.  id is the device's identifier (to
 * tell it from a new default), device_written the frames written since the
 * last reset (the silence too), clock_frequency the unit of the device
 * clock's position.
 */
struct audio_device {
	IAudioClient *client;
	IAudioRenderClient *render;
	IAudioClock *clock;
	HANDLE event;
	LPWSTR id;
	unsigned rate;
	unsigned frame_bytes;
	unsigned buffer_frames;
	unsigned period;
	UINT64 clock_frequency;
	uint64_t device_written;
	unsigned started;
};

/*
 * The watch of the default device: what is told of a change.  It is
 * called by the system on threads of its own, so it only sets its mark and
 * signals the pump, which does the rest.  The system may hold references
 * (and be in a call) after the watch is stopped, so the record goes with
 * the last reference, and it keeps nothing of the stream: the mark is its
 * own and wake is its own handle of the pump's event.
 */
struct audio_watcher {
	IMMNotificationClient notify;
	IMMDeviceEnumerator *enumerator;
	volatile LONG references;
	HANDLE wake;
	volatile LONG mark;
};

static unsigned wasapi_open(const struct audio_device_format *format, struct audio_device **device);
static HANDLE wasapi_event(struct audio_device *device);
static unsigned wasapi_period(struct audio_device *device);
static long wasapi_avail(struct audio_device *device);
static long wasapi_write(struct audio_device *device, const void *frames, unsigned long count);
static long wasapi_silence(struct audio_device *device, unsigned long count);
static long wasapi_delay(struct audio_device *device);
static int wasapi_pause(struct audio_device *device, int on);
static int wasapi_drop(struct audio_device *device);
static int wasapi_idle(struct audio_device *device);
static void wasapi_close(struct audio_device *device);
static unsigned wasapi_error(HRESULT result);
static void wasapi_release(struct audio_device *device);
static long wasapi_padding(struct audio_device *device);
static long wasapi_put(struct audio_device *device, const void *frames, unsigned long count, DWORD flags);
static HRESULT wasapi_default_id(IMMDeviceEnumerator *enumerator, IMMDevice **endpoint, LPWSTR *id);
static HRESULT STDMETHODCALLTYPE watch_query(IMMNotificationClient *self, REFIID iid, void **out);
static ULONG STDMETHODCALLTYPE watch_add(IMMNotificationClient *self);
static ULONG STDMETHODCALLTYPE watch_release(IMMNotificationClient *self);
static HRESULT STDMETHODCALLTYPE watch_state(IMMNotificationClient *self, LPCWSTR id, DWORD state);
static HRESULT STDMETHODCALLTYPE watch_added(IMMNotificationClient *self, LPCWSTR id);
static HRESULT STDMETHODCALLTYPE watch_removed(IMMNotificationClient *self, LPCWSTR id);
static HRESULT STDMETHODCALLTYPE watch_default(IMMNotificationClient *self, EDataFlow flow, ERole role, LPCWSTR id);
static HRESULT STDMETHODCALLTYPE watch_property(IMMNotificationClient *self, LPCWSTR id, const PROPERTYKEY key);
static void watch_signal(struct audio_watcher *watcher);

/* The calls of the notification client. */
static IMMNotificationClientVtbl watch_vtbl = {
	watch_query,
	watch_add,
	watch_release,
	watch_state,
	watch_added,
	watch_removed,
	watch_default,
	watch_property
};

/* The device calls of WASAPI. */
const struct audio_device_ops audio_wasapi_ops = {
	wasapi_open,
	wasapi_event,
	wasapi_period,
	wasapi_avail,
	wasapi_write,
	wasapi_silence,
	wasapi_delay,
	wasapi_pause,
	wasapi_drop,
	wasapi_idle,
	wasapi_close
};

/*
 * Starts watching the default render device.
 */
struct audio_watcher *
audio_watcher_start(
	HANDLE wake)
{
	struct audio_watcher *watcher;
	HRESULT result;
	BOOL duplicated;

	/* The record, which the system's calls reach. */
	watcher = calloc(1, sizeof(*watcher));
	if (watcher == NULL)
		return NULL;

	/* What the calls do: set the mark and signal the pump, through a handle of the record's own (the stream may go first). */
	watcher->notify.lpVtbl = &watch_vtbl;
	watcher->references = 1;
	duplicated = DuplicateHandle(GetCurrentProcess(), wake, GetCurrentProcess(), &watcher->wake, 0, FALSE, DUPLICATE_SAME_ACCESS);
	if (!duplicated) {
		free(watcher);
		return NULL;
	}

	/* The device enumerator. */
	result = CoCreateInstance(&wasapi_clsid_enumerator, NULL, CLSCTX_ALL, &wasapi_iid_enumerator, (void **)&watcher->enumerator);
	if (FAILED(result)) {
		(void)CloseHandle(watcher->wake);
		free(watcher);
		return NULL;
	}

	/* The enumerator tells the changes to the record. */
	result = IMMDeviceEnumerator_RegisterEndpointNotificationCallback(watcher->enumerator, &watcher->notify);
	if (FAILED(result)) {
		/* The record goes with its last reference (the enumerator may have taken one). */
		IMMDeviceEnumerator_Release(watcher->enumerator);
		watcher->enumerator = NULL;
		(void)IMMNotificationClient_Release(&watcher->notify);
		return NULL;
	}

	/* Succeeded: the default device is watched. */
	return watcher;
}

/*
 * Stops watching.
 */
void
audio_watcher_stop(
	struct audio_watcher *watcher)
{
	HRESULT result;

	/* Nothing watched. */
	if (watcher == NULL)
		return;

	/* The enumerator no longer calls the record. */
	result = IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(watcher->enumerator, &watcher->notify);
	(void)result;
	IMMDeviceEnumerator_Release(watcher->enumerator);
	watcher->enumerator = NULL;

	/* The pump's reference: the record goes with the last, which the system may still hold. */
	(void)IMMNotificationClient_Release(&watcher->notify);
}

/*
 * Takes the mark of a change.
 */
LONG
audio_watcher_take(
	struct audio_watcher *watcher)
{
	LONG mark;

	/* Nothing watched. */
	if (watcher == NULL)
		return 0;

	/* The mark, cleared. */
	mark = InterlockedExchange(&watcher->mark, 0);

	/* Succeeded: whether a change was told. */
	return mark;
}

/*
 * Tells whether the default render device is another than a device plays on.
 */
int
audio_wasapi_default_differs(
	struct audio_device *device)
{
	IMMDeviceEnumerator *enumerator;
	IMMDevice *endpoint;
	LPWSTR id;
	HRESULT result;
	int difference;
	int differs;

	/* The enumerator. */
	enumerator = NULL;
	result = CoCreateInstance(&wasapi_clsid_enumerator, NULL, CLSCTX_ALL, &wasapi_iid_enumerator, (void **)&enumerator);
	if (FAILED(result))
		return 0;

	/* The default device and its identifier. */
	endpoint = NULL;
	id = NULL;
	result = wasapi_default_id(enumerator, &endpoint, &id);
	if (FAILED(result)) {
		IMMDeviceEnumerator_Release(enumerator);
		return 0;
	}

	/* The identifiers compared. */
	differs = 0;
	difference = wcscmp(id, device->id);
	if (difference != 0)
		differs = 1;

	/* What was asked for goes. */
	CoTaskMemFree(id);
	IMMDevice_Release(endpoint);
	IMMDeviceEnumerator_Release(enumerator);

	/* Succeeded: whether another device is the default. */
	return differs;
}

/* Opens the default render device for a format. */
static unsigned
wasapi_open(
	const struct audio_device_format *format,
	struct audio_device **result)
{
	struct audio_device *device;
	IMMDeviceEnumerator *enumerator;
	IMMDevice *endpoint;
	WAVEFORMATEXTENSIBLE wave;
	REFERENCE_TIME default_period;
	REFERENCE_TIME minimum_period;
	UINT32 frames;
	unsigned bits;
	HRESULT status;
	unsigned error;
	char line[WASAPI_LINE_MAX];

	/* The record. */
	device = calloc(1, sizeof(*device));
	if (device == NULL)
		return KL_AUDIO_ERROR_NO_MEMORY;

	/* What the device is opened for. */
	device->rate = format->rate;
	device->frame_bytes = format->frame_bytes;

	/* The enumerator, the default render device and its identifier. */
	enumerator = NULL;
	endpoint = NULL;
	status = CoCreateInstance(&wasapi_clsid_enumerator, NULL, CLSCTX_ALL, &wasapi_iid_enumerator, (void **)&enumerator);
	if (FAILED(status)) {
		error = wasapi_error(status);
		free(device);
		return error;
	}

	status = wasapi_default_id(enumerator, &endpoint, &device->id);
	IMMDeviceEnumerator_Release(enumerator);
	if (FAILED(status)) {
		error = wasapi_error(status);
		free(device);
		return error;
	}

	/* The device's audio client. */
	status = IMMDevice_Activate(endpoint, &wasapi_iid_client, CLSCTX_ALL, NULL, (void **)&device->client);
	IMMDevice_Release(endpoint);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	/* The format as the stream has it: the engine converts it to the device's. */
	bits = 32U;
	if (format->format == KL_AUDIO_WIRE_FORMAT_S16_LE)
		bits = 16U;
	memset(&wave, 0, sizeof(wave));
	wave.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	wave.Format.nChannels = (WORD)format->channels;
	wave.Format.nSamplesPerSec = format->rate;
	wave.Format.wBitsPerSample = (WORD)bits;
	wave.Format.nBlockAlign = (WORD)format->frame_bytes;
	wave.Format.nAvgBytesPerSec = format->rate * format->frame_bytes;
	wave.Format.cbSize = (WORD)(sizeof(wave) - sizeof(wave.Format));
	wave.Samples.wValidBitsPerSample = (WORD)bits;
	wave.dwChannelMask = SPEAKER_FRONT_CENTER;
	if (format->channels == 2U)
		wave.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	wave.SubFormat = wasapi_subtype_pcm;
	if (format->format == KL_AUDIO_WIRE_FORMAT_F32_LE)
		wave.SubFormat = wasapi_subtype_float;

	/* Shared mode, driven by an event, with the engine converting the format and the rate. */
	status = IAudioClient_Initialize(device->client,
					 AUDCLNT_SHAREMODE_SHARED,
					 AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
					 WASAPI_BUFFER_HNS,
					 0,
					 &wave.Format,
					 NULL);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	/* The event the engine sets when it wants frames. */
	device->event = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (device->event == NULL) {
		wasapi_release(device);
		return KL_AUDIO_ERROR_NO_MEMORY;
	}

	status = IAudioClient_SetEventHandle(device->client, device->event);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	/* The frames of the buffer. */
	frames = 0U;
	status = IAudioClient_GetBufferSize(device->client, &frames);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}
	device->buffer_frames = frames;

	/* The frames of the engine's period. */
	default_period = 0;
	minimum_period = 0;
	status = IAudioClient_GetDevicePeriod(device->client, &default_period, &minimum_period);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}
	device->period = (unsigned)(((uint64_t)format->rate * (uint64_t)default_period) / WASAPI_HNS);
	if (device->period == 0U)
		device->period = 1U;

	/* The service that takes the frames. */
	status = IAudioClient_GetService(device->client, &wasapi_iid_render, (void **)&device->render);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	/* The service that tells the position played, and its unit. */
	status = IAudioClient_GetService(device->client, &wasapi_iid_clock, (void **)&device->clock);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	status = IAudioClock_GetFrequency(device->clock, &device->clock_frequency);
	if (FAILED(status)) {
		error = wasapi_error(status);
		wasapi_release(device);
		return error;
	}

	/* The line that tells what was opened (the buffer is expected to be about 4% of the rate). */
	snprintf(line, sizeof(line), "keiland: sound: wasapi rate %u buffer %u period %u", device->rate, device->buffer_frames, device->period);
	audio_say(line);

	/* Succeeded: the device is open, stopped. */
	*result = device;
	return KL_AUDIO_ERROR_NONE;
}

/* Gives the event the engine sets when it wants frames. */
static HANDLE
wasapi_event(
	struct audio_device *device)
{
	/* Succeeded: the event. */
	return device->event;
}

/* Gives the frames of the engine's period. */
static unsigned
wasapi_period(
	struct audio_device *device)
{
	/* Succeeded: the period. */
	return device->period;
}

/* Gives the frames the device takes now. */
static long
wasapi_avail(
	struct audio_device *device)
{
	long padding;

	/* The frames in the buffer. */
	padding = wasapi_padding(device);
	if (padding < 0)
		return -1;

	/* Succeeded: the room is the buffer less them. */
	return (long)device->buffer_frames - padding;
}

/* Gives the device frames. */
static long
wasapi_write(
	struct audio_device *device,
	const void *frames,
	unsigned long count)
{
	long done;

	/* The frames, as they are. */
	done = wasapi_put(device, frames, count, 0U);

	/* Succeeded, or the device is gone. */
	return done;
}

/* Gives the device frames of silence. */
static long
wasapi_silence(
	struct audio_device *device,
	unsigned long count)
{
	long done;

	/* The frames marked silent: the engine plays zeros and the memory is not touched. */
	done = wasapi_put(device, NULL, count, AUDCLNT_BUFFERFLAGS_SILENT);

	/* Succeeded, or the device is gone. */
	return done;
}

/* Gives the frames written to the device and not yet played. */
static long
wasapi_delay(
	struct audio_device *device)
{
	UINT64 position;
	UINT64 counter;
	uint64_t played;
	uint64_t held;
	long padding;
	HRESULT status;

	/* The device clock's position, in frames. */
	position = 0U;
	counter = 0U;
	status = IAudioClock_GetPosition(device->clock, &position, &counter);
	if (FAILED(status)) {
		/* The clock does not answer: the frames in the buffer are what is held. */
		padding = wasapi_padding(device);
		if (padding < 0)
			return 0;
		return padding;
	}

	/* What was written and the clock has not played (a clock that stopped cannot make it more than a long holds). */
	played = audio_math_frames_from_position(position, device->clock_frequency, device->rate);
	held = audio_math_delay(device->device_written, played);
	if (held > (uint64_t)LONG_MAX)
		held = (uint64_t)LONG_MAX;

	/* Succeeded: the frames held. */
	return (long)held;
}

/* Stops (on 1) or starts (on 0) the device playing. */
static int
wasapi_pause(
	struct audio_device *device,
	int on)
{
	HRESULT status;

	/* A pause: the engine stops reading the buffer, which keeps what it holds. */
	if (on) {
		if (device->started) {
			status = IAudioClient_Stop(device->client);
			if (FAILED(status))
				return -1;
			device->started = 0U;
		}
		return 0;
	}

	/* A start (already started is no failure). */
	if (!device->started) {
		status = IAudioClient_Start(device->client);
		if (FAILED(status) && status != AUDCLNT_E_NOT_STOPPED)
			return -1;
		device->started = 1U;
	}

	/* Succeeded: the device runs. */
	return 0;
}

/* Drops the frames the device holds. */
static int
wasapi_drop(
	struct audio_device *device)
{
	unsigned was_started;
	HRESULT status;

	/* Reset needs the device stopped. */
	was_started = device->started;
	if (was_started) {
		status = IAudioClient_Stop(device->client);
		if (FAILED(status))
			return -1;
		device->started = 0U;
	}

	/* The buffer's frames and the clock's position go (the clock restarts at 0). */
	status = IAudioClient_Reset(device->client);
	if (FAILED(status))
		return -1;
	device->device_written = 0U;

	/* A running stream keeps running after a flush. */
	if (was_started) {
		status = IAudioClient_Start(device->client);
		if (FAILED(status))
			return -1;
		device->started = 1U;
	}

	/* Succeeded: the device holds nothing. */
	return 0;
}

/* Tells whether the device played out what it holds (1), or not (0); -1 when it is gone. */
static int
wasapi_idle(
	struct audio_device *device)
{
	long padding;

	/* The frames still in the buffer. */
	padding = wasapi_padding(device);
	if (padding < 0)
		return -1;

	/* Frames left. */
	if (padding != 0)
		return 0;

	/* Succeeded: the buffer is empty. */
	return 1;
}

/* Closes the device. */
static void
wasapi_close(
	struct audio_device *device)
{
	HRESULT status;

	/* A running device is stopped first. */
	if (device->started) {
		status = IAudioClient_Stop(device->client);
		(void)status;
		device->started = 0U;
	}

	/* What it holds, and the record. */
	wasapi_release(device);
}

/* Gives the wire's error for the result of a call that failed. */
static unsigned
wasapi_error(
	HRESULT result)
{
	/* No device. */
	if (result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
		return KL_AUDIO_ERROR_NO_DEVICE;

	/* A format the device or the engine does not take. */
	if (result == AUDCLNT_E_UNSUPPORTED_FORMAT || result == E_INVALIDARG)
		return KL_AUDIO_ERROR_UNSUPPORTED;

	/* The device is held by a program that does not share it. */
	if (result == AUDCLNT_E_DEVICE_IN_USE)
		return KL_AUDIO_ERROR_UNAVAILABLE;

	/* No memory. */
	if (result == E_OUTOFMEMORY)
		return KL_AUDIO_ERROR_NO_MEMORY;

	/* Any other failure. */
	return KL_AUDIO_ERROR_FAILED;
}

/* Lets go of what a device holds, whatever it got as far as holding, and its record. */
static void
wasapi_release(
	struct audio_device *device)
{
	/* The services, the client, the event and the identifier, each when it was made. */
	if (device->clock != NULL)
		IAudioClock_Release(device->clock);
	if (device->render != NULL)
		IAudioRenderClient_Release(device->render);
	if (device->client != NULL)
		IAudioClient_Release(device->client);
	if (device->event != NULL)
		(void)CloseHandle(device->event);
	if (device->id != NULL)
		CoTaskMemFree(device->id);

	/* The record. */
	free(device);
}

/* Gives the frames in the buffer, or -1 when the device is gone. */
static long
wasapi_padding(
	struct audio_device *device)
{
	UINT32 padding;
	HRESULT status;

	/* The engine's count. */
	padding = 0U;
	status = IAudioClient_GetCurrentPadding(device->client, &padding);
	if (FAILED(status))
		return -1;

	/* Succeeded: the frames in the buffer. */
	return (long)padding;
}

/* Puts frames (or silence) into the buffer; gives how many, or -1 when the device is gone. */
static long
wasapi_put(
	struct audio_device *device,
	const void *frames,
	unsigned long count,
	DWORD flags)
{
	BYTE *buffer;
	HRESULT status;

	/* Nothing to put. */
	if (count == 0UL)
		return 0;

	/* The room in the buffer. */
	buffer = NULL;
	status = IAudioRenderClient_GetBuffer(device->render, (UINT32)count, &buffer);
	if (FAILED(status))
		return -1;

	/* The frames, when they are not silence. */
	if (frames != NULL)
		memcpy(buffer, frames, (size_t)count * device->frame_bytes);

	/* The frames handed to the engine. */
	status = IAudioRenderClient_ReleaseBuffer(device->render, (UINT32)count, flags);
	if (FAILED(status))
		return -1;

	/* Counted for the position played. */
	device->device_written += count;

	/* Succeeded: the frames put. */
	return (long)count;
}

/* Gives the default render device (the console role, the one the settings name) and its identifier. */
static HRESULT
wasapi_default_id(
	IMMDeviceEnumerator *enumerator,
	IMMDevice **endpoint,
	LPWSTR *id)
{
	HRESULT status;

	/* The device. */
	status = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, endpoint);
	if (FAILED(status))
		return status;

	/* Its identifier. */
	status = IMMDevice_GetId(*endpoint, id);
	if (FAILED(status)) {
		IMMDevice_Release(*endpoint);
		*endpoint = NULL;
		return status;
	}

	/* Succeeded: the device and its identifier. */
	return S_OK;
}

/* Gives the interface of the notification client the system asks for. */
static HRESULT STDMETHODCALLTYPE
watch_query(
	IMMNotificationClient *self,
	REFIID iid,
	void **out)
{
	/* Only the notification client's interface (and IUnknown) is there. */
	if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &wasapi_iid_notify)) {
		*out = self;
		IMMNotificationClient_AddRef(self);
		return S_OK;
	}

	/* Any other interface is not there. */
	*out = NULL;
	return E_NOINTERFACE;
}

/* Counts a reference. */
static ULONG STDMETHODCALLTYPE
watch_add(
	IMMNotificationClient *self)
{
	struct audio_watcher *watcher;
	LONG references;

	/* The record the client is in. */
	watcher = (struct audio_watcher *)self;
	references = InterlockedIncrement(&watcher->references);

	/* Succeeded: the count. */
	return (ULONG)references;
}

/* Gives a reference back; the last frees the record. */
static ULONG STDMETHODCALLTYPE
watch_release(
	IMMNotificationClient *self)
{
	struct audio_watcher *watcher;
	LONG references;

	/* The record the client is in. */
	watcher = (struct audio_watcher *)self;
	references = InterlockedDecrement(&watcher->references);

	/* The last reference: the handle and the record. */
	if (references == 0) {
		(void)CloseHandle(watcher->wake);
		free(watcher);
	}

	/* Succeeded: the count. */
	return (ULONG)references;
}

/* A device's state changed (one may have become usable): the pump looks again. */
static HRESULT STDMETHODCALLTYPE
watch_state(
	IMMNotificationClient *self,
	LPCWSTR id,
	DWORD state)
{
	/* The device and its state do not matter, only that something changed. */
	(void)id;
	(void)state;
	watch_signal((struct audio_watcher *)self);

	/* Succeeded. */
	return S_OK;
}

/* A device was added: the pump looks again. */
static HRESULT STDMETHODCALLTYPE
watch_added(
	IMMNotificationClient *self,
	LPCWSTR id)
{
	/* Which device does not matter. */
	(void)id;
	watch_signal((struct audio_watcher *)self);

	/* Succeeded. */
	return S_OK;
}

/* A device was removed: a stream playing on it finds out by its calls failing. */
static HRESULT STDMETHODCALLTYPE
watch_removed(
	IMMNotificationClient *self,
	LPCWSTR id)
{
	/* Nothing to do. */
	(void)self;
	(void)id;

	/* Succeeded. */
	return S_OK;
}

/* The default device changed: for the console role of the render flow, the pump looks again. */
static HRESULT STDMETHODCALLTYPE
watch_default(
	IMMNotificationClient *self,
	EDataFlow flow,
	ERole role,
	LPCWSTR id)
{
	/* Which device does not matter, only that the default one is another. */
	(void)id;
	if (flow == eRender && role == eConsole)
		watch_signal((struct audio_watcher *)self);

	/* Succeeded. */
	return S_OK;
}

/* A device's property changed: nothing the pump needs. */
static HRESULT STDMETHODCALLTYPE
watch_property(
	IMMNotificationClient *self,
	LPCWSTR id,
	const PROPERTYKEY key)
{
	/* Nothing to do. */
	(void)self;
	(void)id;
	(void)key;

	/* Succeeded. */
	return S_OK;
}

/* Marks that the default device may have changed and wakes the pump (no call of WASAPI is made here). */
static void
watch_signal(
	struct audio_watcher *watcher)
{
	/* The mark the pump takes, and the wake that makes it look. */
	(void)InterlockedExchange(&watcher->mark, 1);
	(void)SetEvent(watcher->wake);
}
