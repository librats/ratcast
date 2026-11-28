#include "ratcast/engine/libraries.h"

#include "about/libraries_backend.h"

namespace ratcast {

std::vector<std::string> engine_libraries() {
    std::vector<std::string> libraries;
    for (std::string library : {backend::codec_library(), backend::audio_codec_library(),
                                backend::audio_processing_library(), backend::platform_library()}) {
        if (!library.empty()) libraries.push_back(std::move(library));
    }
    return libraries;
}

}  // namespace ratcast
