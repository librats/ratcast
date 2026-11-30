// Screen capture on Linux: the portal grants a PipeWire node, which
// pipewire::Capture then reads. The cast lives as long as the capture does.
// Under X11 a screen is read from the X server instead — most desktops there
// have no portal that casts — and a window is the portal's where one casts
// them.

#include "ratcast/engine/screen_capture.h"

#include "linux/pipewire_capture.h"
#include "linux/portal.h"
#include "linux/x11_capture.h"

#include "librats/util/logger.h"

namespace ratcast {
namespace {

class LinuxScreenCapture final : public ScreenCapture {
public:
    LinuxScreenCapture(std::unique_ptr<portal::ScreenCast> cast,
                       const ScreenCaptureOptions& options)
        : cast_(std::move(cast)), capture_(config(*cast_, options)) {}

    Result<void> start(Sink sink, EndHandler ended) override {
        return capture_.start(std::move(sink), std::move(ended));
    }
    void stop() override { capture_.stop(); }
    const std::string& restore_token() const noexcept override { return cast_->restore_token(); }

private:
    static pipewire::CaptureConfig config(const portal::ScreenCast& cast,
                                          const ScreenCaptureOptions& options) {
        pipewire::CaptureConfig config;
        config.fd = cast.pipewire_fd();
        config.node = cast.node();
        config.format = options.format;
        config.color_space = options.color_space;
        config.max_frame_rate = options.max_frame_rate;
        return config;
    }

    // Declared in this order so that the capture stops before the cast ends.
    std::unique_ptr<portal::ScreenCast> cast_;
    pipewire::Capture capture_;
};

}  // namespace

Result<std::unique_ptr<ScreenCapture>> open_screen_capture(const ScreenCaptureOptions& options,
                                                           std::stop_token stop) {
    if (!options.monitors && !options.windows) return fail(Errc::InvalidArgument);
    if (x11::session()) {
        if (options.monitors) return x11::open_monitor(options, std::move(stop));
        if (!portal::screen_cast_sources().windows) {
            LOG_WARN("engine", "a window cannot be captured under X11 with no portal that casts");
            return fail(Errc::Unsupported);
        }
    }
    portal::ScreenCastRequest request;
    request.monitors = options.monitors;
    request.windows = options.windows;
    request.cursor = options.cursor;
    request.restore_token = options.restore_token;
    Result<std::unique_ptr<portal::ScreenCast>> cast =
        portal::start_screen_cast(request, std::move(stop));
    if (!cast) return fail(cast.error());
    return std::unique_ptr<ScreenCapture>(
        std::make_unique<LinuxScreenCapture>(std::move(*cast), options));
}

}  // namespace ratcast
