#pragma once

/**
 * @file graphics_capture.h
 * @brief Screens and windows through Windows.Graphics.Capture.
 *
 * The user chooses among the screens or the windows listed here, where the
 * application asks them itself (ScreenCaptureOptions::choose), else in the
 * system's own picker, which offers screens and windows alike: what it offers
 * cannot be narrowed to one kind. What was
 * chosen is kept as a restore token that names it in words that outlast the
 * process — a screen by its display device ("monitor:\\.\DISPLAY1"), a window
 * by its program and window class ("window:C:\...\app.exe|ClassName") — so
 * the next capture finds the same screen, or that program's window, unasked.
 *
 * Pictures arrive as BGRA textures in GPU memory, at most two at a time. Each
 * that the frame pacer lets through is, if GPU pictures were asked for, turned
 * into NV12 by the GPU and handed on where it is (d3d11::Nv12Converter);
 * otherwise, or where the GPU cannot, it is copied into memory the CPU reads
 * and converted from there into the format asked for. The size follows the screen
 * or window as it changes. The capture ends, with success, when the window
 * closes or the screen goes.
 */

#include <windows.h>

#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/screen_capture.h"

namespace ratcast::wgc {

/// Whether this system can capture screens and windows (Windows 10 1903 on).
bool supported();

/// Whether a capture goes without the yellow border (Windows 11).
bool borderless();

/// What a restore token says of `monitor` or `window`; empty when it cannot be
/// said (a window whose program cannot be read).
std::string restore_token(HMONITOR monitor);
std::string restore_token(HWND window);

/// What `token` names, if it is still there: a screen of that device, or the
/// topmost visible window of that program and class.
HMONITOR find_monitor(std::string_view token);
HWND find_window(std::string_view token);

/// The screens of the desktop.
std::vector<HMONITOR> list_monitors();

/// The windows a user would choose among, the topmost first: those Alt+Tab
/// goes through that have a title, minimised ones too (they send nothing until
/// they are back), less those of the process `except` — this one's own: a
/// share of the window it is seen in.
std::vector<HWND> list_windows(DWORD except = GetCurrentProcessId());

/// The process whose sound, with its children's, is that of `window`'s
/// application (ScreenCapture::sound_process()); 0 where the window is gone,
/// or `listener` — this process, which plays a call's voices — is the process
/// or descends from it.
DWORD sound_process(HWND window, DWORD listener = GetCurrentProcessId());

/// `monitor` or `window` as the user chooses among them: a screen by its
/// model ("DELL U2720Q"), or its display device where it says none
/// ("DISPLAY1"); a window by its title and what its program calls itself
/// ("Google Chrome"). Either with a preview: a capture
/// made small.
ScreenChoice describe(HMONITOR monitor);
ScreenChoice describe(HWND window);

/// A capture of `monitor` or `window`, ready to start.
Result<std::unique_ptr<ScreenCapture>> capture_monitor(HMONITOR monitor,
                                                       const ScreenCaptureOptions& options,
                                                       Clock& clock = SteadyClock::instance());
Result<std::unique_ptr<ScreenCapture>> capture_window(HWND window,
                                                      const ScreenCaptureOptions& options,
                                                      Clock& clock = SteadyClock::instance());

/// Ask the user through `options.choose` — among the screens, or the windows
/// where `options.monitors` is false; one alone is taken unasked. Fails with
/// Cancelled when the user declined or `stop` was requested, Unavailable when
/// there is nothing to choose, or what was chosen is gone.
Result<std::unique_ptr<ScreenCapture>> choose(const ScreenCaptureOptions& options,
                                              std::stop_token stop,
                                              Clock& clock = SteadyClock::instance());

/// Ask the user in the system's picker. Fails with Cancelled when the user
/// closes it or `stop` is requested, Unavailable where there is no picker.
Result<std::unique_ptr<ScreenCapture>> pick(const ScreenCaptureOptions& options,
                                            std::stop_token stop,
                                            Clock& clock = SteadyClock::instance());

}  // namespace ratcast::wgc
