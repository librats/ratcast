#pragma once

/**
 * @file call_route.h
 * @brief Where a call's sound goes on Android: the outputs there are for it,
 *        and the one chosen (java/ratcast/engine/InCall.java).
 *
 * A call is routed as a whole (AudioManager.setCommunicationDevice()): what
 * plays as a call's goes to the output, and a headset's own microphone is
 * heard with it. Both need the Context `ratcast::android::attach()` was given.
 */

#include <string>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/engine/audio_device.h"

namespace ratcast::android {

/// The outputs a call's sound can go to now. Unavailable with no Context.
Result<std::vector<AudioDeviceInfo>> call_outputs();

/// The sound of the call on (enter_call()), and of those to come, to the
/// output of this id; "", or while it is not there: a headset, or else the
/// loudspeaker. Does not wait for the system.
void route_call(const std::string& id);

}  // namespace ratcast::android
