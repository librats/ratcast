#include "ratcast/client/log_file.h"

#include <utility>

#include <degitx/log/sinks.hpp>
#include <degitx/sys/file.hpp>
#include <degitx/sys/paths.hpp>

#include "ratcast/log.h"

namespace ratcast {

LogFile::LogFile(const LogFileConfig& config) {
    const std::string_view folder = degitx::sys::parent_path(config.path);
    // Not checked by itself: opening the file says what is wrong.
    if (!folder.empty()) static_cast<void>(degitx::sys::create_directories(folder));
    auto sink = degitx::log::file_sink(
        config.path,
        {.max_size = config.max_size, .max_files = config.kept, .rotate_on_open = true});
    if (!sink) {
        LOG_WARN("client", "no log file " << config.path << ": " << sink.error().message());
        return;
    }
    sink_ = *std::move(sink);
    degitx::log::add_sink(sink_);
}

LogFile::~LogFile() {
    if (sink_) degitx::log::remove_sink(*sink_);
}

}  // namespace ratcast
