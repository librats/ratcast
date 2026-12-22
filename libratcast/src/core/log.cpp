#include "ratcast/log.h"

#include <memory>
#include <utility>

#include <degitx/log/sinks.hpp>

namespace ratcast {
namespace {

std::shared_ptr<degitx::log::Sink> console() {
#ifdef __ANDROID__
    if (auto logcat = degitx::log::logcat_sink("ratcast")) return *std::move(logcat);
#endif
    return degitx::log::console_sink();
}

}  // namespace

void log_to_console(degitx::log::Level level) {
    // A level by itself is always a specification.
    static_cast<void>(degitx::log::set_levels(degitx::log::to_string(level)));
    static const std::shared_ptr<degitx::log::Sink> sink = console();
    degitx::log::add_sink(sink);  // once: one already there is not added again
}

}  // namespace ratcast
