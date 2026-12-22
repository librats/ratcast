#pragma once

/**
 * @file log_file.h
 * @brief What the process logs, kept in a file as well.
 */

#include <cstddef>
#include <memory>
#include <string>

#include <degitx/log/sink.hpp>

namespace ratcast {

struct LogFileConfig {
    std::string path;
    /// A file grows to this, then the next one is started.
    std::size_t max_size = 5 * 1024 * 1024;
    /// Earlier files kept beside it, `path.1` the newest of them.
    unsigned kept = 4;
};

/// Everything logged (ratcast/log.h) — librats', libratcast's, the client's,
/// the application's — written to a file too while this lives, whatever else
/// it is written to left as it was. Each run starts a file of its own, the
/// previous one moved aside. A file that cannot be written is only told of in
/// the log.
class LogFile {
public:
    explicit LogFile(const LogFileConfig& config);
    /// The file closed.
    ~LogFile();

    LogFile(const LogFile&) = delete;
    LogFile& operator=(const LogFile&) = delete;

private:
    std::shared_ptr<degitx::log::Sink> sink_;
};

}  // namespace ratcast
