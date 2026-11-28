#pragma once

/**
 * @file system_info.h
 * @brief The machine a process runs on and what the engine has there: the
 * first lines of a log, what everything after is read against.
 */

#include <cstdint>
#include <string>
#include <vector>

namespace ratcast {

struct SystemInfo {
    /// The machine's maker and model, as the system tells them: a phone's, a
    /// Mac's, a PC's firmware's ("VMware, Inc. VMware Virtual Platform").
    /// Empty where it does not.
    std::string device;
    std::string cpu;       ///< the processor's name; empty where the system does not tell it
    unsigned threads = 0;  ///< hardware threads; 0 if not known
    uint64_t memory = 0;   ///< bytes; 0 if not known
};

/// This machine's, read each call.
SystemInfo system_info();

/// For a log: the machine ("machine: …, 8 threads, 15.6 GiB"), the engine's
/// libraries, the video encoders this build may open for each codec, best
/// first, and the codecs this device decodes a share of as it comes.
std::vector<std::string> describe_system();

}  // namespace ratcast
