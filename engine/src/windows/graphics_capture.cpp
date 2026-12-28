// Windows.Graphics.Capture through C++/WinRT. Its exceptions stop here: every
// entry point catches winrt::hresult_error and answers with an Errc.
//
// Everything is made and used in COM's multithreaded apartment, whatever the
// thread that asks is in (a UI's is single-threaded): on Windows 10 an item
// the picker hands out answers in no other (RPC_E_WRONG_THREAD).
//
// The frame pool is free-threaded: it tells of a frame on a thread of its own,
// on Windows 10 with the Direct3D device it draws on locked all the while. A
// handler that waited there for anything held by a thread using that device —
// one stopping the capture, letting its textures go — would wait for ever,
// and that thread with it. So the handlers set events and do nothing else: a
// Stream takes its frames on a thread of its own, which close() waits for.

#include "windows/graphics_capture.h"

#include "windows/desktop_duplication.h"

#include <d3d11_4.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <shobjidl_core.h>
#include <tlhelp32.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winver.h>

#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "capture/frame_pacer.h"
#include "ratcast/log.h"
#include "windows/com.h"
#include "windows/d3d11.h"
#include "windows/qpc.h"
#include "windows/texture_reader.h"

namespace ratcast::wgc {
namespace {

namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;
using win::ComPtr;
using win::utf8;

constexpr std::string_view kMonitor = "monitor:";
constexpr std::string_view kWindow = "window:";
constexpr auto kPixels = directx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
/// Frames the pool holds: one being read while the next is drawn.
constexpr int32_t kFrames = 2;
/// How often a window captured is looked at, to tell when it closes.
constexpr DWORD kWatchPeriodMs = 200;
/// What a preview is made of: lines at most, and pictures a second.
constexpr uint32_t kPreviewLines = 360;
constexpr uint32_t kPreviewFrameRate = 10;

std::wstring window_text(HWND window) {
    std::wstring text(size_t(GetWindowTextLengthW(window)) + 1, L'\0');
    text.resize(size_t(GetWindowTextW(window, text.data(), int(text.size()))));
    return text;
}

/// A window the picker would offer: a top-level one, shown and not cloaked
/// (another virtual desktop's, a suspended app's).
bool shown(HWND window) {
    if (!IsWindowVisible(window) || GetAncestor(window, GA_ROOT) != window) return false;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    return cloaked == 0;
}

/// `visit(window)` for each window shown, topmost first, until it says true.
template <typename Visit>
HWND find_shown(Visit visit) {
    struct Search {
        Visit& visit;
        HWND found = nullptr;
    } search{visit};
    EnumWindows(
        [](HWND window, LPARAM param) -> BOOL {
            auto& search = *reinterpret_cast<Search*>(param);
            if (!shown(window) || !search.visit(window)) return TRUE;
            search.found = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

template <typename Visit>
HMONITOR find_monitor_where(Visit visit) {
    struct Search {
        Visit& visit;
        HMONITOR found = nullptr;
    } search{visit};
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
            auto& search = *reinterpret_cast<Search*>(param);
            if (!search.visit(monitor)) return TRUE;
            search.found = monitor;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

/// The program of the process `id`, by its path; empty when it cannot be read.
std::wstring program_path(DWORD id) {
    const win::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id));
    if (!process) return {};
    wchar_t path[MAX_PATH * 4];
    DWORD length = DWORD(std::size(path));
    if (!QueryFullProcessImageNameW(process.get(), 0, path, &length)) return {};
    return {path, length};
}

DWORD process_of(HWND window) {
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    return id;
}

/// The window of the application `window` shows: a Store app's own, which the
/// system's window holds; else `window`.
HWND application_window(HWND window) {
    const HWND app = FindWindowExW(window, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
    return app ? app : window;
}

/// Whether the process `id` is `ancestor`, or was started by it or by one that
/// was, as far as those between are still there.
bool descends_from(DWORD id, DWORD ancestor) {
    const win::Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    std::map<DWORD, DWORD> parents;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    if (snapshot && Process32FirstW(snapshot.get(), &entry)) {
        do {
            parents[entry.th32ProcessID] = entry.th32ParentProcessID;
        } while (Process32NextW(snapshot.get(), &entry));
    }
    // Each left out once passed: ids are used again, and may lead in a circle.
    while (id != ancestor) {
        const auto parent = parents.extract(id);
        if (!parent) return false;
        id = parent.mapped();
    }
    return true;
}

/// What the program at `path` calls itself in its version resource ("Google
/// Chrome"), else its file's name without the extension.
std::wstring program_name(const std::wstring& path) {
    if (path.empty()) return {};
    DWORD unused = 0;
    std::vector<std::byte> version(GetFileVersionInfoSizeW(path.c_str(), &unused));
    if (!version.empty() &&
        GetFileVersionInfoW(path.c_str(), 0, DWORD(version.size()), version.data())) {
        struct Translation {
            WORD language;
            WORD code_page;
        };
        Translation* translation = nullptr;
        UINT size = 0;
        if (VerQueryValueW(version.data(), L"\\VarFileInfo\\Translation",
                           reinterpret_cast<void**>(&translation), &size) &&
            size >= sizeof(Translation)) {
            wchar_t key[64];
            swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", translation->language,
                       translation->code_page);
            wchar_t* text = nullptr;
            if (VerQueryValueW(version.data(), key, reinterpret_cast<void**>(&text), &size) &&
                size > 1) {
                return {text, wcsnlen(text, size)};
            }
        }
    }
    std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
    if (const size_t dot = name.rfind(L'.'); dot != std::wstring::npos) name.resize(dot);
    return name;
}

/// The model of the screen on the display device `device`, as the screen says
/// it; empty when it says none (a laptop's own, often).
std::wstring model_of(const wchar_t* device) {
    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) !=
        ERROR_SUCCESS) {
        return {};
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
                           modes.data(), nullptr) != ERROR_SUCCESS) {
        return {};
    }
    paths.resize(path_count);
    for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source,
                         path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            wcscmp(source.viewGdiDeviceName, device) != 0) {
            continue;
        }
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof target,
                         path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS)
            return target.monitorFriendlyDeviceName;
    }
    return {};
}

/// Whether Alt+Tab goes through `window`, a shown one: not a tool's, nor one
/// that belongs to another (a dialog's, a palette's) or takes no input, unless
/// it asks to be on the taskbar.
bool switched_to(HWND window) {
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (style & WS_EX_APPWINDOW) return true;
    return !(style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) && !GetWindow(window, GW_OWNER);
}

/// Where `window` is on the desktop, as it is seen; minimised, where it will be
/// once it is back.
RECT bounds_of(HWND window) {
    RECT bounds{};
    if (IsIconic(window)) {
        WINDOWPLACEMENT placement{};
        placement.length = sizeof placement;
        if (GetWindowPlacement(window, &placement)) {
            MONITORINFO info{};
            info.cbSize = sizeof info;
            if ((placement.flags & WPF_RESTORETOMAXIMIZED) &&
                GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) {
                return info.rcWork;
            }
            return placement.rcNormalPosition;
        }
    }
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof bounds)))
        GetWindowRect(window, &bounds);
    return bounds;
}

void place(ScreenChoice& choice, const RECT& bounds) {
    choice.x = bounds.left;
    choice.y = bounds.top;
    choice.width = uint32_t(std::max(bounds.right - bounds.left, 0L));
    choice.height = uint32_t(std::max(bounds.bottom - bounds.top, 0L));
}

/// The one of `offered` the user chooses, one alone unasked.
template <typename Handle>
Result<Handle> ask(const std::vector<Handle>& offered, const ScreenCaptureOptions& options,
                   const std::stop_token& stop) {
    if (offered.empty()) return fail(Errc::Unavailable);
    if (offered.size() == 1) return offered.front();
    std::vector<ScreenChoice> choices;
    for (const Handle handle : offered) choices.push_back(describe(handle));
    const std::optional<size_t> index = options.choose(choices, stop);
    if (stop.stop_requested() || !index) return fail(Errc::Cancelled);
    if (*index >= offered.size()) return fail(Errc::InvalidArgument);
    return offered[*index];
}

capture::GraphicsCaptureItem item_for(HMONITOR monitor) {
    const auto interop =
        winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    capture::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(interop->CreateForMonitor(
        monitor, winrt::guid_of<capture::GraphicsCaptureItem>(), winrt::put_abi(item)));
    return item;
}

capture::GraphicsCaptureItem item_for(HWND window) {
    const auto interop =
        winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    capture::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(interop->CreateForWindow(
        window, winrt::guid_of<capture::GraphicsCaptureItem>(), winrt::put_abi(item)));
    return item;
}

/// What the picker handed out, which says only its name and size: the screen
/// whose own item says the same, or else the topmost window of that title.
struct Chosen {
    std::string token;
    HWND window = nullptr;  ///< for a window
};

Chosen chosen(const capture::GraphicsCaptureItem& item) {
    const std::wstring name(item.DisplayName());
    const winrt::Windows::Graphics::SizeInt32 size = item.Size();
    const HMONITOR monitor = find_monitor_where([&](HMONITOR candidate) {
        try {
            const capture::GraphicsCaptureItem other = item_for(candidate);
            const winrt::Windows::Graphics::SizeInt32 other_size = other.Size();
            return other.DisplayName() == name && other_size.Width == size.Width &&
                   other_size.Height == size.Height;
        } catch (const winrt::hresult_error&) {
            return false;
        }
    });
    if (monitor) return {restore_token(monitor)};
    const HWND window = find_shown([&](HWND candidate) { return window_text(candidate) == name; });
    if (!window) return {};
    return {restore_token(window), window};
}

/// A device to receive frames on, and the WinRT face of it the pool takes.
struct Device {
    std::shared_ptr<d3d11::Device> d3d;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrt{nullptr};
};

Device make_device() {
    Device device;
    Result<std::shared_ptr<d3d11::Device>> d3d = d3d11::Device::create();
    if (!d3d) winrt::throw_hresult(E_FAIL);
    device.d3d = std::move(*d3d);
    ComPtr<IDXGIDevice> dxgi;
    winrt::check_hresult(device.d3d->get()->QueryInterface(IID_PPV_ARGS(&dxgi)));
    winrt::com_ptr<::IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()));
    device.winrt = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
    return device;
}

Errc errc_of(const winrt::hresult_error& error) {
    LOG_WARN("engine", "screen capture failed: " << utf8(error.message()));
    return win::errc_of(error.code());
}

/// One capture, from start() to stop(): open() and close() from one thread at
/// a time, everything between on the stream's own.
class Stream final {
public:
    using Sink = VideoSource::Sink;
    using EndHandler = VideoSource::EndHandler;

    Stream(capture::GraphicsCaptureItem item, HWND window, const ScreenCaptureOptions& options,
           bool one_picture, Clock& clock, std::shared_ptr<const std::atomic<uint32_t>> lines,
           Sink sink, EndHandler ended)
        : item_(std::move(item)),
          window_(window),
          options_(options),
          one_picture_(one_picture),
          clock_(clock),
          lines_(std::move(lines)),
          sink_(std::move(sink)),
          ended_(std::move(ended)),
          pacer_(options.max_frame_rate) {}

    Result<void> open() {
        if (!stop_ || !*arrived_ || !*closed_) return fail(Errc::Internal);
        try {
            device_ = make_device();
            reader_.emplace(device_.d3d, options_.format, options_.color_space, options_.gpu);
            size_ = pool_size();
            pool_ = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(device_.winrt, kPixels,
                                                                            kFrames, size_);
            session_ = pool_.CreateCaptureSession(item_);
            configure();
            // The events theirs too: one may be running yet as it is revoked.
            on_arrived_ = pool_.FrameArrived(
                winrt::auto_revoke,
                [arrived = arrived_](auto&&, auto&&) { SetEvent(arrived->get()); });
            on_closed_ = item_.Closed(winrt::auto_revoke, [closed = closed_](auto&&, auto&&) {
                SetEvent(closed->get());
            });
            session_.StartCapture();
        } catch (const winrt::hresult_error& error) {
            return fail(errc_of(error));
        }
        thread_ = std::thread([this] { run(); });
        return {};
    }

    void close() {
        SetEvent(stop_.get());
        if (thread_.joinable()) thread_.join();
        on_arrived_.revoke();
        on_closed_.revoke();
        try {
            if (session_) session_.Close();
            if (pool_) pool_.Close();
        } catch (const winrt::hresult_error&) {}
        session_ = nullptr;
        pool_ = nullptr;
        reader_.reset();
    }

private:
    /// The frames the pool makes: for a window, as large as its screen, so
    /// that it grows up to that with no pool made again. Made again, the pool
    /// has a picture at the new size only when the window draws itself once
    /// more, which a still window may never do in a way that is captured.
    winrt::Windows::Graphics::SizeInt32 pool_size() const {
        winrt::Windows::Graphics::SizeInt32 size = item_.Size();
        if (!window_) return size;
        MONITORINFO info{};
        info.cbSize = sizeof info;
        if (GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &info)) {
            size.Width = std::max(size.Width, int32_t(info.rcMonitor.right - info.rcMonitor.left));
            size.Height =
                std::max(size.Height, int32_t(info.rcMonitor.bottom - info.rcMonitor.top));
        }
        return size;
    }

    /// The pointer, the yellow border, how often: as far as this Windows goes.
    void configure() {
        try {
            session_.IsCursorCaptureEnabled(options_.cursor);  // Windows 10 2004
        } catch (const winrt::hresult_error&) {}
        try {
            session_.IsBorderRequired(false);  // Windows 11
        } catch (const winrt::hresult_error&) {}
        if (options_.max_frame_rate > 0) {
            try {  // Windows 11 24H2: no more pictures drawn than are taken
                session_.MinUpdateInterval(
                    std::chrono::duration_cast<winrt::Windows::Foundation::TimeSpan>(
                        std::chrono::microseconds(1'000'000 / options_.max_frame_rate)));
            } catch (const winrt::hresult_error&) {}
        }
    }

    /// The stream's thread, until close() or the capture's end.
    void run() {
        const HANDLE events[] = {stop_.get(), closed_->get(), arrived_->get()};
        constexpr DWORD kStopped = WAIT_OBJECT_0;
        constexpr DWORD kClosed = WAIT_OBJECT_0 + 1;
        constexpr DWORD kArrived = WAIT_OBJECT_0 + 2;
        for (;;) {
            const DWORD woken = WaitForMultipleObjects(DWORD(std::size(events)), events, FALSE,
                                                       window_ ? kWatchPeriodMs : INFINITE);
            if (woken == kStopped) return;
            // The item says when another process's window closes, but not
            // this one's: the window is looked at a few times a second.
            if (woken == kClosed || (window_ && !IsWindow(window_))) return end({});
            if (woken == kArrived && !take_frame()) return;
        }
    }

    /// The next frame, if there is one, to the sink; false once the capture
    /// has ended.
    bool take_frame() {
        std::optional<VideoFrame> picture;
        try {
            const capture::Direct3D11CaptureFrame frame = pool_.TryGetNextFrame();
            if (!frame) return true;
            // Another may have come before this one was taken, both told of
            // once: looked for again, unless stopped.
            SetEvent(arrived_->get());
            const winrt::Windows::Graphics::SizeInt32 content = frame.ContentSize();
            if (content.Width > size_.Width || content.Height > size_.Height) {
                // Grown past the frames the pool makes (past its screen),
                // which cut this one short: larger ones from now on, and the
                // window asked to draw itself again into them. Smaller
                // content fits as it is.
                size_ = {std::max(content.Width, size_.Width),
                         std::max(content.Height, size_.Height)};
                pool_.Recreate(device_.winrt, kPixels, kFrames, size_);
                if (window_) RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
            }
            if (!pacer_.admit(clock_.now())) return true;
            // Stamped with when it is to be shown, which may be the coming
            // refresh: never later than now.
            const Timestamp captured =
                std::min(win::at_qpc(frame.SystemRelativeTime().count(), clock_), clock_.now());
            const auto access =
                frame.Surface()
                    .as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> texture;
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&texture)));
            Result<std::optional<VideoFrame>> read =
                reader_->read(*texture.Get(), uint32_t(std::max(content.Width, 0)),
                              uint32_t(std::max(content.Height, 0)), captured,
                              lines_->load(std::memory_order_relaxed));
            if (!read) winrt::throw_hresult(E_FAIL);
            picture = std::move(*read);
        } catch (const winrt::hresult_error& error) {
            // The GPU went (a driver update, the device removed).
            end(fail(errc_of(error)));
            return false;
        }
        if (!picture) return true;
        sink_(std::move(*picture));
        if (!one_picture_) return true;
        end({});
        return false;
    }

    void end(const Result<void>& outcome) {
        if (ended_) ended_(outcome);
    }

    const capture::GraphicsCaptureItem item_;
    const HWND window_;  ///< the window captured; none for a screen
    const ScreenCaptureOptions options_;
    const bool one_picture_;  ///< ending after the first
    Clock& clock_;
    const std::shared_ptr<const std::atomic<uint32_t>> lines_;  ///< GraphicsCapture's limit
    const Sink sink_;
    const EndHandler ended_;

    FramePacer pacer_;
    Device device_;
    winrt::Windows::Graphics::SizeInt32 size_{};  ///< of the frames the pool makes
    capture::Direct3D11CaptureFramePool pool_{nullptr};
    capture::GraphicsCaptureSession session_{nullptr};
    std::optional<d3d11::TextureReader> reader_;  ///< the frames as pictures

    const win::Handle stop_ = win::make_event(true);
    const std::shared_ptr<const win::Handle> arrived_ =
        std::make_shared<win::Handle>(win::make_event());  ///< a frame, or several
    const std::shared_ptr<const win::Handle> closed_ =
        std::make_shared<win::Handle>(win::make_event());  ///< what is captured
    capture::Direct3D11CaptureFramePool::FrameArrived_revoker on_arrived_;
    capture::GraphicsCaptureItem::Closed_revoker on_closed_;
    std::thread thread_;
};

class GraphicsCapture final : public ScreenCapture {
public:
    GraphicsCapture(capture::GraphicsCaptureItem item, HWND window,
                    const ScreenCaptureOptions& options, std::string token, Clock& clock,
                    bool one_picture = false)
        : item_(std::move(item)),
          window_(window),
          options_(options),
          token_(std::move(token)),
          one_picture_(one_picture),
          clock_(clock) {}
    ~GraphicsCapture() override { stop(); }

    Result<void> start(Sink sink, EndHandler ended) override {
        std::lock_guard lock(mutex_);
        if (stream_) return fail(Errc::InvalidArgument);
        auto stream = std::make_unique<Stream>(item_, window_, options_, one_picture_, clock_,
                                               lines_, std::move(sink), std::move(ended));
        Result<void> opened = win::in_multithreaded_apartment([&] {
            Result<void> made = stream->open();
            if (!made) stream->close();
            return made;
        });
        if (opened) stream_ = std::move(stream);
        return opened;
    }

    void stop() override {
        std::lock_guard lock(mutex_);
        if (!stream_) return;
        win::in_multithreaded_apartment([&] { stream_->close(); });
        stream_.reset();
    }

    const std::string& restore_token() const noexcept override { return token_; }

    uint32_t sound_process() const override { return window_ ? wgc::sound_process(window_) : 0; }

    // Made smaller by the GPU's video processor as it turns them into NV12.
    void limit_size(uint32_t lines) override { lines_->store(lines, std::memory_order_relaxed); }

private:
    const capture::GraphicsCaptureItem item_;
    const HWND window_;
    const ScreenCaptureOptions options_;
    const std::string token_;
    const bool one_picture_;
    Clock& clock_;
    std::mutex mutex_;  ///< serialises start() and stop()
    std::unique_ptr<Stream> stream_;
    const std::shared_ptr<std::atomic<uint32_t>> lines_ =
        std::make_shared<std::atomic<uint32_t>>(0);
};

/// A preview of `subject`, a screen or a window (`window`, then): one picture
/// where a border would stand around it for as long as it goes.
template <typename Handle>
Result<std::unique_ptr<VideoSource>> open_preview(Handle subject, HWND window) {
    return win::in_multithreaded_apartment([&]() -> Result<std::unique_ptr<VideoSource>> {
        try {
            const ScreenCaptureOptions options{
                .cursor = false, .gpu = true, .max_frame_rate = kPreviewFrameRate};
            auto preview =
                std::make_unique<GraphicsCapture>(item_for(subject), window, options, std::string(),
                                                  SteadyClock::instance(), !borderless());
            preview->limit_size(kPreviewLines);
            return std::unique_ptr<VideoSource>(std::move(preview));
        } catch (const winrt::hresult_error& error) {
            return fail(errc_of(error));
        }
    });
}

Result<std::unique_ptr<ScreenCapture>> pick_here(const ScreenCaptureOptions& options,
                                                 const std::stop_token& stop, Clock& clock) {
    try {
        capture::GraphicsCapturePicker picker;
        // Shown over whatever window asked for it: the app's, or the console's.
        HWND owner = GetForegroundWindow();
        if (!owner) owner = GetConsoleWindow();
        winrt::check_hresult(picker.as<IInitializeWithWindow>()->Initialize(owner));
        const auto choosing = picker.PickSingleItemAsync();
        const std::stop_callback cancel(stop, [&choosing] { choosing.Cancel(); });
        capture::GraphicsCaptureItem item = choosing.get();
        if (!item || stop.stop_requested()) return fail(Errc::Cancelled);
        Chosen what = chosen(item);
        LOG_INFO("engine", "capturing " << utf8(item.DisplayName()));
        return std::unique_ptr<ScreenCapture>(std::make_unique<GraphicsCapture>(
            std::move(item), what.window, options, std::move(what.token), clock));
    } catch (const winrt::hresult_canceled&) {
        return fail(Errc::Cancelled);
    } catch (const winrt::hresult_error& error) {
        return fail(errc_of(error));
    }
}

}  // namespace

bool supported() {
    win::keep_multithreaded_apartment();
    try {
        return capture::GraphicsCaptureSession::IsSupported();
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

bool borderless() {
    return win::in_multithreaded_apartment([] {
        try {
            return winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired");
        } catch (const winrt::hresult_error&) {
            return false;
        }
    });
}

std::string restore_token(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(monitor, &info)) return {};
    return std::string(kMonitor) + utf8(info.szDevice);
}

std::string restore_token(HWND window) {
    const std::wstring path = program_path(process_of(window));
    if (path.empty()) return {};
    wchar_t name[256];
    const int name_length = GetClassNameW(window, name, int(std::size(name)));
    return std::string(kWindow) + utf8(path) + "|" + utf8({name, size_t(std::max(name_length, 0))});
}

HMONITOR find_monitor(std::string_view token) {
    if (!token.starts_with(kMonitor)) return nullptr;
    return find_monitor_where(
        [token](HMONITOR monitor) { return restore_token(monitor) == token; });
}

HWND find_window(std::string_view token) {
    if (!token.starts_with(kWindow)) return nullptr;
    return find_shown([token](HWND window) { return restore_token(window) == token; });
}

std::vector<HMONITOR> list_monitors() {
    std::vector<HMONITOR> monitors;
    find_monitor_where([&](HMONITOR monitor) {
        monitors.push_back(monitor);
        return false;
    });
    return monitors;
}

std::vector<HWND> list_windows(DWORD except) {
    std::vector<HWND> windows;
    find_shown([&](HWND window) {
        if (process_of(window) != except && window != GetShellWindow() && switched_to(window) &&
            GetWindowTextLengthW(window) > 0) {
            windows.push_back(window);
        }
        return false;
    });
    return windows;
}

DWORD sound_process(HWND window, DWORD listener) {
    const DWORD process = process_of(application_window(window));
    return process != 0 && !descends_from(listener, process) ? process : 0;
}

ScreenChoice describe(HMONITOR monitor) {
    ScreenChoice choice{.token = restore_token(monitor)};
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(monitor, &info)) return choice;
    choice.name = utf8(model_of(info.szDevice));
    if (choice.name.empty()) {
        const std::wstring_view device(info.szDevice);  // "\\.\DISPLAY1"
        choice.name = utf8(device.substr(device.find_last_of(L'\\') + 1));
    }
    place(choice, info.rcMonitor);
    choice.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    choice.preview = [monitor] { return open_preview(monitor, nullptr); };
    return choice;
}

ScreenChoice describe(HWND window) {
    ScreenChoice choice{
        .token = restore_token(window), .name = utf8(window_text(window)), .window = true};
    choice.program = utf8(program_name(program_path(process_of(application_window(window)))));
    place(choice, bounds_of(window));
    choice.preview = [window]() -> Result<std::unique_ptr<VideoSource>> {
        if (!IsWindow(window)) return fail(Errc::Unavailable);
        return open_preview(window, window);
    };
    return choice;
}

Result<std::unique_ptr<ScreenCapture>> capture_monitor(HMONITOR monitor,
                                                       const ScreenCaptureOptions& options,
                                                       Clock& clock) {
    return win::in_multithreaded_apartment([&]() -> Result<std::unique_ptr<ScreenCapture>> {
        try {
            return std::unique_ptr<ScreenCapture>(std::make_unique<GraphicsCapture>(
                item_for(monitor), nullptr, options, restore_token(monitor), clock));
        } catch (const winrt::hresult_error& error) {
            return fail(errc_of(error));
        }
    });
}

Result<std::unique_ptr<ScreenCapture>> capture_window(HWND window,
                                                      const ScreenCaptureOptions& options,
                                                      Clock& clock) {
    return win::in_multithreaded_apartment([&]() -> Result<std::unique_ptr<ScreenCapture>> {
        try {
            return std::unique_ptr<ScreenCapture>(std::make_unique<GraphicsCapture>(
                item_for(window), window, options, restore_token(window), clock));
        } catch (const winrt::hresult_error& error) {
            return fail(errc_of(error));
        }
    });
}

Result<std::unique_ptr<ScreenCapture>> choose(const ScreenCaptureOptions& options,
                                              std::stop_token stop, Clock& clock) {
    if (stop.stop_requested()) return fail(Errc::Cancelled);
    if (options.monitors) {
        const Result<HMONITOR> monitor = ask(list_monitors(), options, stop);
        if (!monitor) return fail(monitor.error());
        MONITORINFO info{};
        info.cbSize = sizeof info;
        if (!GetMonitorInfoW(*monitor, &info)) return fail(Errc::Unavailable);  // unplugged
        LOG_INFO("engine", "the screen " << restore_token(*monitor) << " chosen");
        if (options.desktop_duplication)
            return dxgi::duplicate_monitor(restore_token(*monitor), options, clock);
        return capture_monitor(*monitor, options, clock);
    }
    const Result<HWND> window = ask(list_windows(), options, stop);
    if (!window) return fail(window.error());
    if (!IsWindow(*window)) return fail(Errc::Unavailable);  // closed meanwhile
    // The title stays out of the log: it may say what the user would not.
    LOG_INFO("engine", "a window of " << describe(*window).program << " chosen");
    return capture_window(*window, options, clock);
}

Result<std::unique_ptr<ScreenCapture>> pick(const ScreenCaptureOptions& options,
                                            std::stop_token stop, Clock& clock) {
    if (stop.stop_requested()) return fail(Errc::Cancelled);
    return win::in_multithreaded_apartment([&] { return pick_here(options, stop, clock); });
}

}  // namespace ratcast::wgc
