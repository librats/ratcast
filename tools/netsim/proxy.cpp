#include "netsim/proxy.h"

#include <algorithm>
#include <utility>

#include "ratcast/engine/real_time.h"

#ifdef _WIN32
#include <windows.h>  // before timeapi.h, which needs it

#include <timeapi.h>
#endif

namespace ratcast::netsim {
namespace {

/// How long the thread waits at most, so that stop() is seen.
constexpr Duration kLongestWait = std::chrono::milliseconds(50);

/// Enough not to drop a burst at the rates scenarios run.
constexpr int kSocketBuffer = 4 << 20;

/// The largest datagram there is.
constexpr size_t kLargest = 64 * 1024;

}  // namespace

std::unique_ptr<Proxy> Proxy::open(ProxyConfig config, std::string* error) {
    const auto fail = [&](std::string why) -> std::unique_ptr<Proxy> {
        if (error) *error = std::move(why);
        return nullptr;
    };
    if (!librats::is_dialable(config.target)) return fail("no target to send to");
    std::unique_ptr<Proxy> proxy(new Proxy(std::move(config)));
    auto loop = degitx::async::EventLoop::create();
    if (!loop) return fail(loop.error().message());
    proxy->loop_ = *std::move(loop);
    const std::string listen = proxy->config_.listen.to_string();
    auto socket = proxy->open_socket(proxy->config_.listen);
    if (!socket) return fail("cannot listen on " + listen + ": " + socket.error().message());
    proxy->listen_ = *std::move(socket);
    const degitx::Result<librats::Address> bound = proxy->listen_.local_address();
    const degitx::Status watched = proxy->listen_.watch(
        degitx::async::Interest::read, [p = proxy.get()](auto) { p->read_dialers(); });
    if (!bound || !watched) return fail("cannot poll " + listen);
    proxy->port_ = bound->port;
    return proxy;
}

degitx::Result<degitx::net::UdpSocket> Proxy::open_socket(const librats::Address& at) {
    auto socket = degitx::net::UdpSocket::bind(*loop_, at);
    if (socket) {
        // As much as the system gives: less only drops a burst sooner.
        static_cast<void>(socket->set_receive_buffer_size(kSocketBuffer));
        static_cast<void>(socket->set_send_buffer_size(kSocketBuffer));
    }
    return socket;
}

Proxy::Proxy(ProxyConfig config)
    : config_(std::move(config)),
      buffer_(kLargest),
      forward_(config_.forward, config_.seed),
      backward_(config_.backward, config_.seed * 2 + 1) {}

Proxy::~Proxy() = default;

Proxy::Stats Proxy::stats() const {
    std::lock_guard lock(mutex_);
    Stats stats = stats_;
    stats.forward = forward_.stats();
    stats.backward = backward_.stats();
    return stats;
}

void Proxy::run() {
#ifdef _WIN32
    // Waits end on the system timer's tick, 15.6 ms by default: a path's delays
    // would come that coarse. 1 ms while the proxy runs.
    timeBeginPeriod(1);
#endif
    // On macOS a background process's waits (a CI runner's) end up to 70 ms
    // late: the path's delays with them.
    keep_time_on_this_thread();
    while (!stopping_.load()) {
        const Timestamp now = SteadyClock::instance().now();
        apply_changes(now);
        send_due(now);

        Duration wait = kLongestWait;
        if (!departures_.empty()) {
            wait = std::clamp(departures_.top().at - now, Duration::zero(), kLongestWait);
        }
        // Rounded up: woken early, the thread would only spin until it is due.
        // What came is read by the sockets' watches as it waits.
        if (!loop_->run_once(std::chrono::ceil<std::chrono::milliseconds>(wait))) break;
    }
#ifdef _WIN32
    timeEndPeriod(1);
#endif
}

template <typename Take>
void Proxy::read(degitx::net::UdpSocket& socket, const Take& take) {
    for (;;) {
        const auto came = socket.try_receive_from(std::as_writable_bytes(std::span(buffer_)));
        // Nothing more, or an error the next datagram may not have.
        if (!came || !*came) return;
        take(std::span<const uint8_t>(buffer_).first((*came)->size), (*came)->from);
    }
}

void Proxy::read_dialers() {
    const Timestamp now = SteadyClock::instance().now();
    read(listen_, [&](std::span<const uint8_t> bytes, const librats::Address& from) {
        if (!first_) first_ = now;
        if (degitx::net::UdpSocket* const up = upstream(from))
            schedule(backward_, false, *up, config_.target, bytes, now);
    });
}

void Proxy::read_target(degitx::net::UdpSocket& socket, const librats::Address& dialer) {
    const Timestamp now = SteadyClock::instance().now();
    read(socket, [&](std::span<const uint8_t> bytes, const librats::Address& from) {
        if (from == config_.target) schedule(forward_, true, listen_, dialer, bytes, now);
    });
}

degitx::net::UdpSocket* Proxy::upstream(const librats::Address& dialer) {
    if (const auto it = upstream_.find(dialer); it != upstream_.end()) return &it->second;
    auto opened = open_socket({librats::IpAddress::any(config_.target.ip.family()), 0});
    if (!opened) return nullptr;
    // Where it stays: its watch and the departures hold on to it.
    const auto it = upstream_.emplace(dialer, *std::move(opened)).first;
    const degitx::Status watched = it->second.watch(
        degitx::async::Interest::read,
        [this, up = &it->second, from = &it->first](auto) { read_target(*up, *from); });
    if (!watched) {
        upstream_.erase(it);
        return nullptr;
    }
    std::lock_guard lock(mutex_);
    stats_.dialers = upstream_.size();
    return &it->second;
}

void Proxy::schedule(Link& link, bool forward, degitx::net::UdpSocket& socket,
                     const librats::Address& to, std::span<const uint8_t> bytes, Timestamp now) {
    std::optional<Timestamp> leaves;
    {
        std::lock_guard lock(mutex_);
        leaves = link.enter(bytes.size(), now);
    }
    if (!leaves) return;
    departures_.push({*leaves, order_++, &socket, to, {bytes.begin(), bytes.end()}, forward});
}

void Proxy::send_due(Timestamp now) {
    while (!departures_.empty() && departures_.top().at <= now) {
        const Departure& departure = departures_.top();
        const auto sent =
            departure.socket->try_send_to(std::as_bytes(std::span(departure.bytes)), departure.to);
        {
            std::lock_guard lock(mutex_);
            if (!sent || sent->would_block) {
                ++stats_.send_failures;
            } else if (departure.forward) {
                ++stats_.forward_delivered;
                stats_.forward_bytes += departure.bytes.size();
            } else {
                ++stats_.backward_delivered;
                stats_.backward_bytes += departure.bytes.size();
            }
        }
        departures_.pop();
    }
}

void Proxy::apply_changes(Timestamp now) {
    while (first_ && changes_done_ < config_.changes.size() &&
           now - *first_ >= config_.changes[changes_done_].at) {
        std::lock_guard lock(mutex_);
        forward_.reconfigure(config_.changes[changes_done_++].forward);
    }
}

}  // namespace ratcast::netsim
