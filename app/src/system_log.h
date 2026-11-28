#pragma once

/**
 * @file system_log.h
 * @brief The machine and the window the app runs in, told to the log as it
 * starts: what anything it says later is read against.
 */

class QQuickWindow;

namespace ratcast::app {

/// The system (its kernel), the machine and the engine's libraries and
/// encoders (describe_system()), the window system the app draws through —
/// on Linux, the session's kind and desktop — and each screen.
void log_system();

/// The graphics API `window` draws with and on which GPU, as its scene
/// graph starts (and again, should it start over).
void log_graphics(QQuickWindow& window);

}  // namespace ratcast::app
