// Sound devices on Android: AAudio, which needs RECORD_AUDIO for the
// microphone; what the applications play through the screen's projection.
// AAudio lists no devices: the outputs are those a call is routed to.

#include "android/aaudio.h"
#include "android/call_route.h"
#include "android/playback_capture.h"
#include "audio/device_backend.h"

namespace ratcast::backend {

Result<std::vector<AudioDeviceInfo>> list_audio_inputs() { return std::vector<AudioDeviceInfo>{}; }

Result<std::vector<AudioDeviceInfo>> list_audio_outputs() { return android::call_outputs(); }

Result<std::unique_ptr<AudioSource>> open_audio_capture(const AudioCaptureOptions& options) {
    if (options.source == AudioCaptureSource::Applications && options.node == 0)
        return std::unique_ptr<AudioSource>(std::make_unique<android::PlaybackCapture>(options));
    return std::unique_ptr<AudioSource>(std::make_unique<aaudio::AudioCapture>(options));
}

Result<std::unique_ptr<AudioOutput>> open_audio_output(const AudioOutputOptions& options) {
    if (!options.call)
        return std::unique_ptr<AudioOutput>(std::make_unique<aaudio::AudioPlayback>(options));
    // The call goes to the device, its microphone with it, and the stream
    // follows the call: a stream sent there by itself would not have a
    // Bluetooth headset opened for a call.
    android::route_call(options.device);
    AudioOutputOptions routed = options;
    routed.device.clear();
    return std::unique_ptr<AudioOutput>(std::make_unique<aaudio::AudioPlayback>(routed));
}

}  // namespace ratcast::backend
