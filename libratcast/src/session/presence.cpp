#include "ratcast/session/presence.h"

#include <algorithm>

#include "session/plain_text.h"

namespace ratcast {

bool is_valid(const Presence& presence) noexcept {
    if (presence.decodes.size() > Presence::kMaxDecodes) return false;
    for (auto it = presence.decodes.begin(); it != presence.decodes.end(); ++it) {
        if (media_kind_of(it->codec) != MediaKind::Video ||
            std::find_if(presence.decodes.begin(), it, [&](const VideoDecoding& before) {
                return before.codec == it->codec;
            }) != it)
            return false;
    }
    return presence.name.size() <= Presence::kMaxNameSize && is_plain_text(presence.name) &&
           presence.screen_lines <= Presence::kMaxScreenLines &&
           presence.identity.size() <= Presence::kMaxIdentitySize;
}

}  // namespace ratcast
