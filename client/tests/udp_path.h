#pragma once

// A path between two calls on loopback that can go dead: a UDP forwarder.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <vector>

#include <degitx/async/event_loop.hpp>
#include <degitx/net/udp.hpp>

namespace ratcast::test {

/// What comes to its port goes on to `to` from a socket of its own, and what
/// comes back there goes to whoever last sent to its port. While `dead`,
/// nothing passes either way: the network gone, with neither end told.
class UdpPath {
public:
    explicit UdpPath(uint16_t to) : to_{kLoopback, to}, thread_([this] { run(); }) {}
    ~UdpPath() {
        running_ = false;
        thread_.join();
    }
    UdpPath(const UdpPath&) = delete;
    UdpPath& operator=(const UdpPath&) = delete;

    uint16_t port() const { return front_.local_address().value().port; }

    std::atomic<bool> dead{false};

private:
    using Address = degitx::net::Address;
    using UdpSocket = degitx::net::UdpSocket;

    static constexpr degitx::net::IpAddress kLoopback =
        degitx::net::IpAddress::loopback(degitx::net::IpFamily::v4);

    UdpSocket open() { return UdpSocket::bind(*loop_, {kLoopback, 0}).value(); }

    /// The next datagram `socket` holds, in `buffer`, and who sent it.
    static std::optional<Address> receive(UdpSocket& socket, std::vector<std::byte>& buffer) {
        buffer.resize(65536);
        const auto came = socket.try_receive_from(buffer);
        if (!came || !*came) return std::nullopt;
        buffer.resize((*came)->size);
        return (*came)->from;
    }

    void run() {
        std::optional<Address> client;
        std::vector<std::byte> bytes;
        while (running_) {
            bool moved = false;
            if (const std::optional<Address> from = receive(front_, bytes)) {
                moved = true;
                client = from;
                if (!dead) static_cast<void>(back_.try_send_to(bytes, to_));
            }
            if (receive(back_, bytes)) {
                moved = true;
                if (!dead && client) static_cast<void>(front_.try_send_to(bytes, *client));
            }
            if (!moved) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    const Address to_;
    /// The sockets' own; never run, as nothing here waits on them.
    const std::unique_ptr<degitx::async::EventLoop> loop_ =
        degitx::async::EventLoop::create().value();
    UdpSocket front_ = open();
    UdpSocket back_ = open();
    std::atomic<bool> running_{true};
    std::thread thread_;
};

}  // namespace ratcast::test
