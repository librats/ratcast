#pragma once

/**
 * @file log.h
 * @brief What ratcast logs, through the logger librats logs through
 * (degitx::log): one set of outputs and of levels for the process.
 *
 *     LOG_INFO("call", "started on port " << port);
 *
 * The first argument is the category, a literal of letters, digits and
 * "_-."; the second is streamed, and only when the category's level lets it
 * through. Nothing is written anywhere until the program says where:
 * log_to_console(), a LogFile (client), or a sink of its own
 * (degitx::log::add_sink()).
 */

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <string_view>

#include <degitx/log/category.hpp>
#include <degitx/log/logger.hpp>

#include "ratcast/export.h"

namespace ratcast {

/// Everything logged at `level` and above — librats' too — written to stderr,
/// or on Android to logcat, where a program's stderr goes nowhere. Called
/// again it changes the level alone. Any thread.
RATCAST_EXPORT void log_to_console(degitx::log::Level level);

namespace detail {

/// A category's name as a template's argument.
template <std::size_t N>
struct LogName {
    // NOLINTNEXTLINE(google-explicit-constructor): made of the literal itself
    consteval LogName(const char (&name)[N]) { std::copy_n(name, N, text); }
    constexpr std::string_view view() const { return {text, N - 1}; }

    char text[N]{};
};

/// The category of that name; told to the logger, whose levels it then
/// follows, as it is first used.
template <LogName Name>
const degitx::log::Category& log_category() {
    static constinit const degitx::log::Category category{Name.view()};
    static const degitx::log::detail::CategoryRegistration registration{category};
    return category;
}

}  // namespace detail
}  // namespace ratcast

#define RATCAST_LOG_AT(level, name, message)                                                     \
    do {                                                                                         \
        const ::degitx::log::Category& ratcast_log_to = ::ratcast::detail::log_category<name>(); \
        if (ratcast_log_to.enabled(level)) {                                                     \
            std::ostringstream ratcast_log_text;                                                 \
            ratcast_log_text << message;                                                         \
            DEGITX_LOG(ratcast_log_to, level, "{}", ratcast_log_text.view());                    \
        }                                                                                        \
    } while (false)

#define LOG_DEBUG(name, message) RATCAST_LOG_AT(::degitx::log::Level::debug, name, message)
#define LOG_INFO(name, message) RATCAST_LOG_AT(::degitx::log::Level::info, name, message)
#define LOG_WARN(name, message) RATCAST_LOG_AT(::degitx::log::Level::warn, name, message)
#define LOG_ERROR(name, message) RATCAST_LOG_AT(::degitx::log::Level::error, name, message)
