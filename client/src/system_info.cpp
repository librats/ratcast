#include "ratcast/client/system_info.h"

#include <cstdio>
#include <fstream>
#include <thread>

#include "ratcast/engine/libraries.h"
#include "ratcast/engine/video_codec.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#else
#include <unistd.h>
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#endif

namespace ratcast {
namespace {

std::string trimmed(std::string text) {
    const char* space = " \t\r\n";
    const size_t first = text.find_first_not_of(space);
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

/// "a b", "a", "b" or "": two names, either of which may be missing.
std::string joined(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return a.empty() ? b : a;
    return a + " " + b;
}

#if defined(_WIN32)

std::string registry(const char* key, const char* value) {
    char text[256] = {};
    DWORD size = sizeof text;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, text, &size) !=
        ERROR_SUCCESS) {
        return {};
    }
    return trimmed(text);
}

#elif defined(__APPLE__)

std::string sysctl_text(const char* name) {
    char text[256] = {};
    size_t size = sizeof text - 1;
    if (sysctlbyname(name, text, &size, nullptr, 0) != 0) return {};
    return trimmed(text);
}

#else

/// The first line of `path`.
std::string first_line(const char* path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return trimmed(line);
}

/// The value of the first "`key` : value" line of /proc/cpuinfo.
std::string cpuinfo(const std::string& key) {
    std::ifstream file("/proc/cpuinfo");
    for (std::string line; std::getline(file, line);) {
        const size_t colon = line.find(':');
        if (colon != std::string::npos && trimmed(line.substr(0, colon)) == key) {
            return trimmed(line.substr(colon + 1));
        }
    }
    return {};
}

#if defined(__ANDROID__)
std::string property(const char* name) {
    char text[PROP_VALUE_MAX] = {};
    __system_property_get(name, text);
    return trimmed(text);
}
#endif

#endif

}  // namespace

SystemInfo system_info() {
    SystemInfo info;
    info.threads = std::thread::hardware_concurrency();
#if defined(_WIN32)
    info.device = joined(registry("HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemManufacturer"),
                         registry("HARDWARE\\DESCRIPTION\\System\\BIOS", "SystemProductName"));
    info.cpu =
        registry("HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString");
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    if (GlobalMemoryStatusEx(&memory)) info.memory = memory.ullTotalPhys;
#elif defined(__APPLE__)
    info.device = sysctl_text("hw.model");
    info.cpu = sysctl_text("machdep.cpu.brand_string");
    uint64_t memory = 0;
    size_t size = sizeof memory;
    if (sysctlbyname("hw.memsize", &memory, &size, nullptr, 0) == 0) info.memory = memory;
#else
#if defined(__ANDROID__)
    info.device = joined(property("ro.product.manufacturer"), property("ro.product.model"));
    // The chip by name from Android 12 on; its board's before.
    info.cpu = joined(property("ro.soc.manufacturer"), property("ro.soc.model"));
    if (info.cpu.empty()) info.cpu = property("ro.board.platform");
#else
    info.device = joined(first_line("/sys/devices/virtual/dmi/id/sys_vendor"),
                         first_line("/sys/devices/virtual/dmi/id/product_name"));
    info.cpu = cpuinfo("model name");
    if (info.cpu.empty()) info.cpu = cpuinfo("Hardware");  // ARM's, where it says
#endif
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) info.memory = uint64_t(pages) * uint64_t(page_size);
#endif
    return info;
}

std::vector<std::string> describe_system() {
    std::vector<std::string> lines;

    const SystemInfo info = system_info();
    std::string machine = "machine: ";
    if (!info.device.empty()) machine += info.device + ", ";
    machine += info.cpu.empty() ? std::string("a processor not named") : info.cpu;
    if (info.threads > 0) machine += ", " + std::to_string(info.threads) + " threads";
    if (info.memory > 0) {
        char memory[32];
        std::snprintf(memory, sizeof memory, ", %.1f GiB", double(info.memory) / (1u << 30));
        machine += memory;
    }
    lines.push_back(std::move(machine));

    std::string libraries = "libraries:";
    const char* separator = " ";
    for (const std::string& library : engine_libraries()) {
        libraries += separator + library;
        separator = ", ";
    }
    lines.push_back(std::move(libraries));

    std::string encoders = "video encoders:";
    separator = " ";
    for (const Codec codec : {Codec::AV1, Codec::H265, Codec::H264}) {
        encoders += separator + std::string(to_string(codec));
        const std::vector<std::string> names = video_encoder_candidates(codec);
        if (names.empty()) encoders += " none";
        for (const std::string& name : names) encoders += " " + name;
        separator = "; ";
    }
    lines.push_back(std::move(encoders));

    std::string decoders = "decodes as it comes:";
    separator = " ";
    for (const Codec codec : live_video_decoders()) {
        decoders += separator + std::string(to_string(codec));
        separator = ", ";
    }
    if (decoders.back() == ':') decoders += " nothing";
    lines.push_back(std::move(decoders));
    return lines;
}

}  // namespace ratcast
