/*
 * TvpiAudio.driver -- the Pi's HDMI sound for tvOS's audio server.
 *
 * audiomxd finds its devices through CoreAudio's HAL, and the HAL takes plug-ins (AudioServerPlugIn.h) from
 * /System/Library/Audio/Plug-Ins/HAL. This one has one device: its UID is "HDMI", the name by which tvOS's own virtual
 * audio device looks for the HDMI output, with one stream (16-bit stereo, 48 kHz) and a volume. The kernel does the rest
 * (/dev/tvpi-audio, bsd/dev/arm/bcm_hdmi_audio.c): each frame has a number there, so what the HAL mixed for a sample time is
 * written at that number, and the frame that is played now is the device's clock.
 */
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { PLUGIN = kAudioObjectPlugInObject, DEVICE = 2, STREAM = 3, VOLUME = 4 };

#define UID             CFSTR("HDMI")
#define MAKER           CFSTR("rpi-xnu")
#define RATE            48000.0
#define PERIOD          16384u          /* frames between two of the clock's marks */
#define SAFETY          1024u           /* frames before their time that the mix is written, at the least: 21 ms */
#define LEAST_BUFFER    512u            /* a game asks for a few ms; each cycle costs the audio server the same work */
#define LOWEST_DB       -48.0f

struct position {                       /* read() of /dev/tvpi-audio */
	uint64_t frame, mach_time, late, far;
};

static AudioServerPlugInHostRef host;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int sound = -1;
static unsigned running;
static uint64_t base;                   /* the kernel's number of the HAL's frame 0 */
static uint64_t mark, mark_time, seed;  /* the clock's last mark, in frames, and when it was */
static double ticks_per_frame;
static float volume = 1;                /* 0 to 1, as a slider's place */
static _Atomic int32_t gain = 65536;    /* what it does to a sample */

static const AudioStreamBasicDescription format = {
	.mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
	.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
	.mBytesPerPacket = 4, .mFramesPerPacket = 1, .mBytesPerFrame = 4, .mChannelsPerFrame = 2, .mBitsPerChannel = 16,
};

static float to_db(float v) { return LOWEST_DB * (1 - fminf(fmaxf(v, 0), 1)); }
static float from_db(float db) { return fminf(fmaxf(1 - db / LOWEST_DB, 0), 1); }

/* ---- Properties ---- */

struct value {
	UInt32 size;
	bool known;                     /* (an empty list is a value too) */
	union {
		UInt32 word[4];
		Float32 number;
		Float64 rate;
		CFStringRef string;
		AudioValueRange range;
		AudioChannelLayout layout;
		AudioStreamBasicDescription format;
		AudioStreamRangedDescription formats;
	};
};

#define GIVE(member, x)         ((struct value) { .size = sizeof(((struct value *)0)->member), .known = true, .member = (x) })
#define WORD(x)                 ((struct value) { .size = 4, .known = true, .word = { (UInt32)(x) } })
#define WORDS(n, ...)           ((struct value) { .size = 4 * (n), .known = true, .word = { __VA_ARGS__ } })
#define NONE                    ((struct value) { .known = true })

static struct value
common_property(AudioObjectID object, AudioObjectPropertySelector what)
{
	static const struct { AudioClassID base, class; AudioObjectID owner; } about[] = {
		[PLUGIN] = { kAudioObjectClassID, kAudioPlugInClassID, kAudioObjectUnknown },
		[DEVICE] = { kAudioObjectClassID, kAudioDeviceClassID, PLUGIN },
		[STREAM] = { kAudioObjectClassID, kAudioStreamClassID, DEVICE },
		[VOLUME] = { kAudioLevelControlClassID, kAudioVolumeControlClassID, DEVICE },
	};

	switch (what) {
	case kAudioObjectPropertyBaseClass: return WORD(about[object].base);
	case kAudioObjectPropertyClass: return WORD(about[object].class);
	case kAudioObjectPropertyOwner: return WORD(about[object].owner);
	case kAudioObjectPropertyManufacturer: return GIVE(string, MAKER);
	case kAudioObjectPropertyName: return GIVE(string, UID);
	case kAudioObjectPropertyOwnedObjects: return NONE;
	case 'cust': return NONE;       /* properties of our own */
	default: return (struct value) { 0 };
	}
}

static struct value
plugin_property(AudioObjectPropertySelector what, UInt32 qualifier_size, const void *qualifier)
{
	switch (what) {
	case kAudioObjectPropertyOwnedObjects:
	case kAudioPlugInPropertyDeviceList: return WORD(DEVICE);
	case kAudioPlugInPropertyBoxList:
	case kAudioPlugInPropertyClockDeviceList: return NONE;
	case kAudioPlugInPropertyTranslateUIDToBox:
	case kAudioPlugInPropertyTranslateUIDToClockDevice: return WORD(kAudioObjectUnknown);
	case kAudioPlugInPropertyTranslateUIDToDevice: {
		CFStringRef uid = qualifier_size == sizeof(uid) && qualifier != NULL ? *(const CFStringRef *)qualifier : NULL;

		return WORD(uid != NULL && CFEqual(uid, UID) ? DEVICE : kAudioObjectUnknown);
	}
	case kAudioPlugInPropertyResourceBundle: return GIVE(string, CFSTR(""));
	default: return common_property(PLUGIN, what);
	}
}

static struct value
device_property(const AudioObjectPropertyAddress *address, UInt32 qualifier_size, const void *qualifier)
{
	bool output = address->mScope != kAudioObjectPropertyScopeInput;

	switch (address->mSelector) {
	case kAudioObjectPropertyOwnedObjects: return output ? WORDS(2, STREAM, VOLUME) : NONE;
	case kAudioDevicePropertyStreams: return output ? WORD(STREAM) : NONE;
	case kAudioObjectPropertyControlList: return WORD(VOLUME);
	case kAudioDevicePropertyDeviceUID:
	case kAudioDevicePropertyModelUID: return GIVE(string, UID);
	case kAudioDevicePropertyTransportType: return WORD(kAudioDeviceTransportTypeHDMI);
	case kAudioDevicePropertyRelatedDevices: return WORD(DEVICE);
	case kAudioDevicePropertyClockDomain: return WORD(0);
	case kAudioDevicePropertyDeviceIsAlive: return WORD(1);
	case kAudioDevicePropertyDeviceIsRunning: return WORD(running != 0);
	case kAudioDevicePropertyDeviceCanBeDefaultDevice:
	case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: return WORD(output);
	case kAudioDevicePropertyIsHidden: return WORD(0);
	case kAudioDevicePropertyLatency: return WORD(0);       /* what is written is played at its number */
	case kAudioDevicePropertySafetyOffset: return WORD(output ? SAFETY : 0);
	case kAudioDevicePropertyZeroTimeStampPeriod: return WORD(PERIOD);
	case kAudioDevicePropertyNominalSampleRate: return GIVE(rate, RATE);
	case kAudioDevicePropertyAvailableNominalSampleRates: return GIVE(range, ((AudioValueRange) { RATE, RATE }));
	case kAudioDevicePropertyPreferredChannelsForStereo: return WORDS(2, 1, 2);
	case kAudioDevicePropertyPreferredChannelLayout: {
		struct value v = { .known = output };

		if (output) {
			v.size = offsetof(AudioChannelLayout, mChannelDescriptions);
			v.layout.mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
		}
		return v;
	}
	case 'oink': return WORD(-1);   /* kAudioDevicePropertyHogMode: nobody has it to itself */
	case 'cfsz': {                  /* the buffer size to use, for the one asked for */
		UInt32 size = qualifier_size == 4 && qualifier != NULL ? *(const UInt32 *)qualifier : LEAST_BUFFER;

		return WORD(size < LEAST_BUFFER ? LEAST_BUFFER : size > PERIOD ? PERIOD : size);
	}
	default: return common_property(DEVICE, address->mSelector);
	}
}

static struct value
stream_property(AudioObjectPropertySelector what)
{
	switch (what) {
	case kAudioStreamPropertyIsActive: return WORD(1);
	case kAudioStreamPropertyDirection: return WORD(0);     /* output */
	case kAudioStreamPropertyTerminalType: return WORD(kAudioStreamTerminalTypeSpeaker);
	case kAudioStreamPropertyStartingChannel: return WORD(1);
	case kAudioStreamPropertyLatency: return WORD(0);
	case kAudioStreamPropertyVirtualFormat:
	case kAudioStreamPropertyPhysicalFormat: return GIVE(format, format);
	case kAudioStreamPropertyAvailableVirtualFormats:
	case kAudioStreamPropertyAvailablePhysicalFormats:
		return GIVE(formats, ((AudioStreamRangedDescription) { format, { RATE, RATE } }));
	default: return common_property(STREAM, what);
	}
}

static struct value
volume_property(AudioObjectPropertySelector what)
{
	switch (what) {
	case kAudioControlPropertyScope: return WORD(kAudioObjectPropertyScopeOutput);
	case kAudioControlPropertyElement: return WORD(kAudioObjectPropertyElementMain);
	case kAudioLevelControlPropertyScalarValue: return GIVE(number, volume);
	case kAudioLevelControlPropertyDecibelValue: return GIVE(number, to_db(volume));
	case kAudioLevelControlPropertyDecibelRange: return GIVE(range, ((AudioValueRange) { LOWEST_DB, 0 }));
	case kAudioLevelControlPropertyConvertScalarToDecibels:
	case kAudioLevelControlPropertyConvertDecibelsToScalar: return GIVE(number, 0);         /* (get_data) */
	default: return common_property(VOLUME, what);
	}
}

static struct value
property(AudioObjectID object, const AudioObjectPropertyAddress *address, UInt32 qualifier_size, const void *qualifier)
{
	struct value v = { 0 };

	pthread_mutex_lock(&lock);
	switch (object) {
	case PLUGIN: v = plugin_property(address->mSelector, qualifier_size, qualifier); break;
	case DEVICE: v = device_property(address, qualifier_size, qualifier); break;
	case STREAM: v = stream_property(address->mSelector); break;
	case VOLUME: v = volume_property(address->mSelector); break;
	}
	pthread_mutex_unlock(&lock);
	return v;
}

static Boolean
has_property(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client, const AudioObjectPropertyAddress *address)
{
	(void)driver; (void)client;
	return property(object, address, 0, NULL).known;
}

static OSStatus
is_settable(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client, const AudioObjectPropertyAddress *address,
    Boolean *settable)
{
	AudioObjectPropertySelector what = address->mSelector;

	if (!has_property(driver, object, client, address)) {
		return kAudioHardwareUnknownPropertyError;
	}
	*settable = (object == VOLUME && (what == kAudioLevelControlPropertyScalarValue || what == kAudioLevelControlPropertyDecibelValue)) ||
	    (object == STREAM && (what == kAudioStreamPropertyIsActive || what == kAudioStreamPropertyVirtualFormat ||
	    what == kAudioStreamPropertyPhysicalFormat)) ||
	    (object == DEVICE && (what == kAudioDevicePropertyNominalSampleRate || what == 'oink'));
	return 0;
}

static OSStatus
get_size(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client, const AudioObjectPropertyAddress *address,
    UInt32 qualifier_size, const void *qualifier, UInt32 *size)
{
	struct value v = property(object, address, qualifier_size, qualifier);

	(void)driver; (void)client;
	*size = v.size;
	return v.known ? 0 : kAudioHardwareUnknownPropertyError;
}

static OSStatus
get_data(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client, const AudioObjectPropertyAddress *address,
    UInt32 qualifier_size, const void *qualifier, UInt32 room, UInt32 *size, void *data)
{
	struct value v = property(object, address, qualifier_size, qualifier);

	(void)driver; (void)client;
	if (!v.known) {
		return kAudioHardwareUnknownPropertyError;
	}
	if (object == VOLUME && address->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels && room >= 4) {
		v.number = to_db(*(const Float32 *)data);
	} else if (object == VOLUME && address->mSelector == kAudioLevelControlPropertyConvertDecibelsToScalar && room >= 4) {
		v.number = from_db(*(const Float32 *)data);
	}
	if (room < v.size) {
		/* fewer of a list may be asked for; not a part of anything else */
		if (address->mSelector != kAudioObjectPropertyOwnedObjects && address->mSelector != kAudioDevicePropertyStreams &&
		    address->mSelector != kAudioPlugInPropertyDeviceList) {
			return kAudioHardwareBadPropertySizeError;
		}
		v.size = room / 4 * 4;
	}
	memcpy(data, v.word, v.size);
	*size = v.size;
	return 0;
}

static OSStatus
set_volume(float wanted)
{
	const AudioObjectPropertyAddress changed[] = {
		{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
		{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
	};

	wanted = fminf(fmaxf(wanted, 0), 1);
	pthread_mutex_lock(&lock);
	volume = wanted;
	pthread_mutex_unlock(&lock);
	atomic_store(&gain, wanted <= 0 ? 0 : (int32_t)lrintf(65536 * powf(10, to_db(wanted) / 20)));
	host->PropertiesChanged(host, VOLUME, 2, changed);
	return 0;
}

static OSStatus
set_data(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client, const AudioObjectPropertyAddress *address,
    UInt32 qualifier_size, const void *qualifier, UInt32 size, const void *data)
{
	Boolean settable = false;
	OSStatus status = is_settable(driver, object, client, address, &settable);

	(void)qualifier_size; (void)qualifier;
	if (status != 0 || !settable) {
		return status != 0 ? status : kAudioHardwareIllegalOperationError;
	}
	switch (address->mSelector) {
	case kAudioLevelControlPropertyScalarValue: return size == 4 ? set_volume(*(const Float32 *)data) : kAudioHardwareBadPropertySizeError;
	case kAudioLevelControlPropertyDecibelValue: return size == 4 ? set_volume(from_db(*(const Float32 *)data)) : kAudioHardwareBadPropertySizeError;
	case kAudioDevicePropertyNominalSampleRate:
		return size == 8 && *(const Float64 *)data == RATE ? 0 : kAudioDeviceUnsupportedFormatError;
	case kAudioStreamPropertyVirtualFormat:
	case kAudioStreamPropertyPhysicalFormat: {
		const AudioStreamBasicDescription *f = data;

		return size == sizeof(*f) && f->mFormatID == format.mFormatID && f->mSampleRate == RATE && f->mChannelsPerFrame == 2 &&
		       f->mBitsPerChannel == 16 ? 0 : kAudioDeviceUnsupportedFormatError;
	}
	default: return 0;              /* active, hog mode: as you like */
	}
}

/* ---- Sound ---- */

/* The kernel's clock; the first read starts the sound. Without it, the system's clock: the server's I/O must go on. */
static struct position
now(void)
{
	struct position p;

	if (sound < 0 || read(sound, &p, sizeof(p)) != sizeof(p)) {
		p = (struct position) { .mach_time = mach_absolute_time() };
		p.frame = (uint64_t)((double)p.mach_time / ticks_per_frame);
	}
	return p;
}

static OSStatus
start_io(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt32 client)
{
	(void)driver; (void)device; (void)client;
	pthread_mutex_lock(&lock);
	if (running++ == 0) {
		struct position p = now();

		base = p.frame;
		mark = 0;
		mark_time = p.mach_time;
		seed++;
	}
	pthread_mutex_unlock(&lock);
	return 0;
}

static OSStatus
stop_io(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt32 client)
{
	(void)driver; (void)device; (void)client;
	pthread_mutex_lock(&lock);
	if (running != 0) {
		running--;              /* (the kernel plays silence from here) */
	}
	pthread_mutex_unlock(&lock);
	return 0;
}

/* Each mark is worked out once: worked out again it would move a little with the DMA's steps, and the server's clock with it. */
static OSStatus
get_clock(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt32 client, Float64 *sample_time, UInt64 *host_time, UInt64 *clock_seed)
{
	(void)driver; (void)device; (void)client;
	pthread_mutex_lock(&lock);

	struct position p = now();
	uint64_t frame = p.frame - base, whole = frame - frame % PERIOD;

	if (whole != mark) {
		mark = whole;
		mark_time = p.mach_time - (uint64_t)((double)(frame - whole) * ticks_per_frame);
	}
	*sample_time = (Float64)mark;
	*host_time = mark_time;
	*clock_seed = seed;
	pthread_mutex_unlock(&lock);
	return 0;
}

static OSStatus
will_do(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt32 client, UInt32 operation, Boolean *will, Boolean *in_place)
{
	(void)driver; (void)device; (void)client;
	*will = operation == kAudioServerPlugInIOOperationWriteMix;
	*in_place = true;
	return 0;
}

static OSStatus
do_io(AudioServerPlugInDriverRef driver, AudioObjectID device, AudioObjectID stream, UInt32 client, UInt32 operation, UInt32 frames,
    const AudioServerPlugInIOCycleInfo *cycle, void *buffer, void *second)
{
	(void)driver; (void)device; (void)stream; (void)client; (void)second;
	if (operation == kAudioServerPlugInIOOperationWriteMix && sound >= 0) {
		int32_t g = atomic_load(&gain);
		int16_t *sample = buffer;

		if (g != 65536) {
			for (UInt32 i = 0; i < 2 * frames; i++) {
				sample[i] = (int16_t)((sample[i] * (int64_t)g) >> 16);
			}
		}
		pwrite(sound, buffer, frames * 4, (off_t)(base + (uint64_t)cycle->mOutputTime.mSampleTime) * 4);
	}
	return 0;
}

static OSStatus
begin_end_io(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt32 client, UInt32 operation, UInt32 frames,
    const AudioServerPlugInIOCycleInfo *cycle)
{
	(void)driver; (void)device; (void)client; (void)operation; (void)frames; (void)cycle;
	return 0;
}

/* ---- The plug-in ---- */

static OSStatus
initialize(AudioServerPlugInDriverRef driver, AudioServerPlugInHostRef the_host)
{
	mach_timebase_info_data_t base_info;

	(void)driver;
	host = the_host;
	mach_timebase_info(&base_info);
	ticks_per_frame = 1e9 * base_info.denom / base_info.numer / RATE;
	sound = open("/dev/tvpi-audio", O_RDWR | O_CLOEXEC);
	fprintf(stderr, "tvpi-audio: /dev/tvpi-audio: %s\n", sound < 0 ? strerror(errno) : "open");
	return 0;
}

static OSStatus
no_device(AudioServerPlugInDriverRef driver, CFDictionaryRef description, const AudioServerPlugInClientInfo *client, AudioObjectID *device)
{
	(void)driver; (void)description; (void)client; (void)device;
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
no_destroy(AudioServerPlugInDriverRef driver, AudioObjectID device)
{
	(void)driver; (void)device;
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
client_changed(AudioServerPlugInDriverRef driver, AudioObjectID device, const AudioServerPlugInClientInfo *client)
{
	(void)driver; (void)device; (void)client;
	return 0;
}

static OSStatus
configuration(AudioServerPlugInDriverRef driver, AudioObjectID device, UInt64 action, void *info)
{
	(void)driver; (void)device; (void)action; (void)info;
	return 0;
}

static HRESULT
query(void *driver, REFIID wanted, LPVOID *interface)
{
	CFUUIDRef uuid = CFUUIDCreateFromUUIDBytes(NULL, wanted);
	bool ours = CFEqual(uuid, IUnknownUUID) || CFEqual(uuid, kAudioServerPlugInDriverInterfaceUUID);

	CFRelease(uuid);
	*interface = ours ? driver : NULL;
	return ours ? S_OK : E_NOINTERFACE;
}

static ULONG
always(void *driver)
{
	(void)driver;
	return 1;
}

static AudioServerPlugInDriverInterface interface = {
	.QueryInterface = query, .AddRef = always, .Release = always, .Initialize = initialize, .CreateDevice = no_device,
	.DestroyDevice = no_destroy, .AddDeviceClient = client_changed, .RemoveDeviceClient = client_changed,
	.PerformDeviceConfigurationChange = configuration, .AbortDeviceConfigurationChange = configuration,
	.HasProperty = has_property, .IsPropertySettable = is_settable, .GetPropertyDataSize = get_size, .GetPropertyData = get_data,
	.SetPropertyData = set_data, .StartIO = start_io, .StopIO = stop_io, .GetZeroTimeStamp = get_clock, .WillDoIOOperation = will_do,
	.BeginIOOperation = begin_end_io, .DoIOOperation = do_io, .EndIOOperation = begin_end_io,
};
static AudioServerPlugInDriverInterface *driver_interface = &interface;

/* named in Info.plist */
void *TvpiAudio_Create(CFAllocatorRef allocator, CFUUIDRef type);
void *
TvpiAudio_Create(CFAllocatorRef allocator, CFUUIDRef type)
{
	(void)allocator;
	return CFEqual(type, kAudioServerPlugInTypeUUID) ? &driver_interface : NULL;
}
