/*
 * Added for AEmulator Plus, 2026-12-28.
 *
 * Stand-in for the parts of libmedia.so that Gecko (libxul.so, libstagefright.so, libstagefright_omx.so) imports, for a
 * Firefox OS tree whose vendor libraries were removed ("blob-free" builds, e.g. aries_blobfree: no libmedia.so,
 * no libaudioflinger.so, no mediaserver). The real libmedia would wait for AudioFlinger without end, and none exists.
 *
 * Built together with the unmodified AOSP sources IOMX.cpp, IMediaRecorderClient.cpp, IStreamSource.cpp, MediaScanner.cpp and
 * MediaProfiles.cpp (Apache-2.0, LineageOS cm-11.0, Android 4.4.x); see build.sh. This file holds the rest:
 *  - AudioSystem: every call is answered at once (no AudioFlinger to ask);
 *  - AudioTrack / AudioRecord: the object exists, initCheck() fails (mStatus = NO_INIT), so Gecko reports "no audio output"
 *    and goes on;
 *  - MediaMetadataRetriever, MediaScannerClient, IMediaPlayerService::asInterface: nothing behind them.
 * Apache License 2.0, as the AOSP code it stands in for.
 */
#include <stdint.h>
#include <sys/types.h>
#include <utils/Errors.h>
#include <utils/RefBase.h>
#include <utils/String8.h>
#include <utils/KeyedVector.h>
#include <system/audio.h>
#include <system/audio_policy.h>
#include <media/AudioSystem.h>
#include <media/mediascanner.h>
#include <media/mediametadataretriever.h>
#include <media/IMediaPlayerService.h>

extern "C" {
/* FirefoxOs.installStandIns recognises its own libraries by this string, to replace them when the app ships a newer build */
/* extern: a const array has internal linkage in C++ otherwise */
extern const char aemu_ffos_standin[] __attribute__((used, visibility("default")));
const char aemu_ffos_standin[] = "aemu-ffos-standin libmedia 4";
/* IOMX.cpp (CM11) reports a security-fix hit through this; the firmware's liblog has no such function */
__attribute__((visibility("hidden"))) int __android_log_error_write(int, const char *, int32_t, const char *, uint32_t) { return 0; }
}

namespace android {

/* ---- AudioSystem ---- */

static int32_t gSessionId = 1;
static audio_error_callback gErrCb = 0;

status_t AudioSystem::muteMicrophone(bool) { return NO_ERROR; }
status_t AudioSystem::isMicrophoneMuted(bool *state) { if (state) *state = false; return NO_ERROR; }
status_t AudioSystem::setMasterVolume(float) { return NO_ERROR; }
status_t AudioSystem::setParameters(audio_io_handle_t, const String8&) { return NO_ERROR; }
void AudioSystem::setErrorCallback(audio_error_callback cb) { gErrCb = cb; }
status_t AudioSystem::getInputBufferSize(uint32_t, audio_format_t, audio_channel_mask_t, size_t *) { return NO_INIT; }
int AudioSystem::newAudioSessionId() { return __sync_fetch_and_add(&gSessionId, 1); }
void AudioSystem::acquireAudioSessionId(int) {}
void AudioSystem::releaseAudioSessionId(int) {}
status_t AudioSystem::setDeviceConnectionState(audio_devices_t, audio_policy_dev_state_t, const char *) { return NO_ERROR; }
status_t AudioSystem::setPhoneState(audio_mode_t) { return NO_ERROR; }
status_t AudioSystem::setForceUse(audio_policy_force_use_t, audio_policy_forced_cfg_t) { return NO_ERROR; }
audio_policy_forced_cfg_t AudioSystem::getForceUse(audio_policy_force_use_t) { return AUDIO_POLICY_FORCE_NONE; }
status_t AudioSystem::initStreamVolume(audio_stream_type_t, int, int) { return NO_ERROR; }
status_t AudioSystem::setStreamVolumeIndex(audio_stream_type_t, int, audio_devices_t) { return NO_ERROR; }
/* Gecko's AudioManager picks one device out of this and MOZ_RELEASE_ASSERTs audio_is_output_device() on it (AudioManager.cpp:1267), so
 * "none" is fatal; a device with nothing plugged in reports the speaker */
audio_devices_t AudioSystem::getDevicesForStream(audio_stream_type_t) { return AUDIO_DEVICE_OUT_SPEAKER; }
bool AudioSystem::isOffloadSupported(const audio_offload_info_t&) { return false; }

/*
 * AudioTrack and AudioRecord are declared here and not taken from media/AudioTrack.h: Gecko allocates them with the size of its
 * own headers (the firmware's AOSP, not CM11) and then reads initCheck() (an inline: mStatus at a fixed offset) itself, so only
 * the first words of the object are ours to touch. The constructor writes NO_INIT over a window around where mStatus is in the
 * CM11 layout (AudioTrack 76 of 212 bytes, AudioRecord 68 of 160) wide enough for a few fields more or fewer before it, and stays
 * inside the smallest size the class has in any 4.4 build. The object is then useless, which is the intent.
 */
static inline void poison(void *obj, unsigned from, unsigned to)
{
    volatile int32_t *w = (volatile int32_t *)obj;
    for (unsigned i = from / 4; i < to / 4; i++) w[i] = (int32_t)NO_INIT;
}

class AudioTrack : public RefBase {
public:
    enum transfer_type { TRANSFER_DEFAULT, TRANSFER_CALLBACK, TRANSFER_OBTAIN, TRANSFER_SYNC, TRANSFER_SHARED };
    typedef void (*callback_t)(int event, void *user, void *info);
    AudioTrack(audio_stream_type_t, uint32_t, audio_format_t, audio_channel_mask_t, int, audio_output_flags_t,
               callback_t, void *, int, int, transfer_type, const audio_offload_info_t *, int);
    virtual ~AudioTrack();
    status_t start();
    void stop();
    void flush();
    void pause();
    status_t setVolume(float left, float right);
    status_t setVolume(float volume);
    status_t setSampleRate(uint32_t rate);
    status_t getPosition(uint32_t *position) const;
    status_t setParameters(const String8 &keyValuePairs);
    ssize_t write(const void *buffer, size_t size);
};

AudioTrack::AudioTrack(audio_stream_type_t, uint32_t, audio_format_t, audio_channel_mask_t, int, audio_output_flags_t,
                       callback_t, void *, int, int, transfer_type, const audio_offload_info_t *, int)
{
    poison(this, 56, 100);
}
AudioTrack::~AudioTrack() {}
status_t AudioTrack::start() { return NO_INIT; }
void AudioTrack::stop() {}
void AudioTrack::flush() {}
void AudioTrack::pause() {}
status_t AudioTrack::setVolume(float, float) { return NO_INIT; }
status_t AudioTrack::setVolume(float) { return NO_INIT; }
status_t AudioTrack::setSampleRate(uint32_t) { return NO_INIT; }
status_t AudioTrack::getPosition(uint32_t *position) const { if (position) *position = 0; return NO_INIT; }
status_t AudioTrack::setParameters(const String8&) { return NO_INIT; }
ssize_t AudioTrack::write(const void *, size_t) { return NO_INIT; }

class AudioRecord : public RefBase {
public:
    enum transfer_type { TRANSFER_DEFAULT, TRANSFER_CALLBACK, TRANSFER_OBTAIN, TRANSFER_SYNC };
    typedef void (*callback_t)(int event, void *user, void *info);
    AudioRecord(audio_source_t, uint32_t, audio_format_t, audio_channel_mask_t, int, callback_t, void *, int, int,
                transfer_type, audio_input_flags_t);
    virtual ~AudioRecord();
    static status_t getMinFrameCount(size_t *frameCount, uint32_t sampleRate, audio_format_t format, audio_channel_mask_t channelMask);
    status_t start(AudioSystem::sync_event_t event, int triggerSession);
    void stop();
    ssize_t read(void *buffer, size_t size);
    unsigned int getInputFramesLost() const;
};

AudioRecord::AudioRecord(audio_source_t, uint32_t, audio_format_t, audio_channel_mask_t, int, callback_t, void *, int, int,
                         transfer_type, audio_input_flags_t)
{
    poison(this, 48, 96);
}
AudioRecord::~AudioRecord() {}
status_t AudioRecord::getMinFrameCount(size_t *frameCount, uint32_t, audio_format_t, audio_channel_mask_t) { if (frameCount) *frameCount = 0; return NO_INIT; }
status_t AudioRecord::start(AudioSystem::sync_event_t, int) { return NO_INIT; }
void AudioRecord::stop() {}
ssize_t AudioRecord::read(void *, size_t) { return NO_INIT; }
unsigned int AudioRecord::getInputFramesLost() const { return 0; }

/* ---- the media player service and the retriever: nothing behind them ---- */

sp<IMediaPlayerService> IMediaPlayerService::asInterface(const sp<IBinder>&) { return NULL; }

MediaMetadataRetriever::MediaMetadataRetriever() {}
MediaMetadataRetriever::~MediaMetadataRetriever() {}
void MediaMetadataRetriever::disconnect() {}
status_t MediaMetadataRetriever::setDataSource(const char *, const KeyedVector<String8, String8> *) { return NO_INIT; }
status_t MediaMetadataRetriever::setDataSource(int, int64_t, int64_t) { return NO_INIT; }
sp<IMemory> MediaMetadataRetriever::getFrameAtTime(int64_t, int) { return NULL; }
sp<IMemory> MediaMetadataRetriever::extractAlbumArt() { return NULL; }
const char *MediaMetadataRetriever::extractMetadata(int) { return NULL; }
const sp<IMediaPlayerService> MediaMetadataRetriever::getService() { return NULL; }

/* MediaScannerClient.cpp needs ICU (ucnv); the scanner is not used by Gecko, tags are passed on unconverted */
void MediaScannerClient::setLocale(const char *) {}
void MediaScannerClient::beginFile() {}
status_t MediaScannerClient::addStringTag(const char *name, const char *value) { return handleStringTag(name, value); }
void MediaScannerClient::endFile() {}

}  // namespace android
