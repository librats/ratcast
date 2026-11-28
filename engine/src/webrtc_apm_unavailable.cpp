// What WebRTC's AudioProcessing provides, in a build without it: nothing to open.

#include "ratcast/engine/audio_processing.h"

#include "about/libraries_backend.h"

namespace ratcast {

Result<std::unique_ptr<AudioProcessor>> open_audio_processor(const AudioProcessingConfig&, Clock&) {
    return fail(Errc::Unavailable);
}

}  // namespace ratcast

namespace ratcast::backend {

std::string audio_processing_library() { return "no WebRTC AudioProcessing"; }

}  // namespace ratcast::backend
