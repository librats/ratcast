#include "ratcast/session/media_service.h"

#include <algorithm>
#include <span>
#include <utility>
#include <vector>

#include "librats/core/types.h"
#include "librats/peer/peer.h"
#include "librats/wire/frame.h"

namespace ratcast {
namespace {

librats::ByteView view_of(const Buffer& buffer) noexcept {
    return librats::ByteView(buffer.data(), buffer.size());
}

}  // namespace

MediaService::MediaService(SessionHandlers handlers, SessionConfig config, Duration tick_interval,
                           Admission admission)
    : tick_interval_(tick_interval),
      admission_(admission),
      // The MediaNetwork base is constructed before any member, so the session
      // may hold on to it already.
      session_(static_cast<MediaNetwork&>(*this), SteadyClock::instance(), std::move(handlers),
               config) {}

MediaService::~MediaService() { stop(); }

void MediaService::attach(librats::NodeContext& ctx) {
    librats::PeerNetwork& network = ctx.network;
    network.on_with_deadline(
        librats::MessageType::Media,
        [this](const librats::Peer& peer, librats::ByteView bytes, librats::Deadline deadline) {
            if (!passes(peer.id())) return;
            std::optional<Timestamp> due;
            if (librats::is_live(deadline)) {
                due = std::chrono::time_point_cast<Duration>(deadline);
            }
            session_.on_message(peer.id(), std::span(bytes.data(), bytes.size()), due);
        });
    network.on_peer_connected([this](const librats::Peer& peer) {
        if (admission_ == Admission::Everyone) {
            session_.on_peer_connected(peer.id());
            return;
        }
        const std::lock_guard order(membership_);
        bool tell = false;
        {
            std::lock_guard lock(gate_);
            connected_.insert(peer.id());
            tell = admitted_.contains(peer.id()) && in_session_.insert(peer.id()).second;
        }
        if (tell) session_.on_peer_connected(peer.id());
    });
    network.on_peer_rerouted([this](const librats::Peer& peer) {
        if (admission_ == Admission::Everyone) {
            session_.on_peer_rerouted(peer.id());
            return;
        }
        // In order with admit() and dismiss(), as a connection is: a peer
        // dismissed meanwhile is told nothing of the session again.
        const std::lock_guard order(membership_);
        if (passes(peer.id())) session_.on_peer_rerouted(peer.id());
    });
    network.on_peer_disconnected([this](const librats::PeerId& peer, librats::CloseReason) {
        if (admission_ == Admission::Everyone) {
            session_.on_peer_disconnected(peer);
            return;
        }
        const std::lock_guard order(membership_);
        bool tell = false;
        {
            std::lock_guard lock(gate_);
            connected_.erase(peer);
            tell = in_session_.erase(peer) > 0;
        }
        if (tell) session_.on_peer_disconnected(peer);
    });
    network.on_peer_writable([this](const librats::Peer& peer) {
        if (passes(peer.id())) session_.on_peer_writable(peer.id());
    });
    // Turns path sampling on, every NodeConfig::path_sample_ms (100 ms if 0).
    network.on_peer_path([this](const librats::Peer& peer, const librats::PathStats& sample) {
        if (passes(peer.id())) session_.on_peer_path(peer.id(), sample);
    });
    network.on_live_outcome(librats::MessageType::Media,
                            [this](const librats::Peer& peer, uint64_t tag, bool delivered) {
                                if (passes(peer.id()))
                                    session_.on_live_outcome(peer.id(), tag, delivered);
                            });
    network_.store(&network, std::memory_order_release);
}

void MediaService::admit(const PeerId& peer) {
    if (admission_ == Admission::Everyone) return;
    const std::lock_guard order(membership_);
    bool tell = false;
    {
        std::lock_guard lock(gate_);
        admitted_.insert(peer);
        tell = connected_.contains(peer) && in_session_.insert(peer).second;
    }
    if (tell) session_.on_peer_connected(peer);
}

void MediaService::dismiss(const PeerId& peer) {
    if (admission_ == Admission::Everyone) return;
    const std::lock_guard order(membership_);
    bool tell = false;
    {
        std::lock_guard lock(gate_);
        admitted_.erase(peer);
        tell = in_session_.erase(peer) > 0;
    }
    if (tell) session_.on_peer_disconnected(peer);
}

bool MediaService::admitted(const PeerId& peer) const {
    if (admission_ == Admission::Everyone) return true;
    std::lock_guard lock(gate_);
    return admitted_.contains(peer);
}

bool MediaService::passes(const PeerId& peer) const {
    if (admission_ == Admission::Everyone) return true;
    std::lock_guard lock(gate_);
    return in_session_.contains(peer);
}

librats::Status MediaService::start() {
    if (!running_.exchange(true)) thread_ = std::thread(&MediaService::run, this);
    return {};
}

void MediaService::stop() {
    if (!running_.exchange(false)) return;
    {
        // Under the lock, so the notification cannot fall between run()'s check
        // of running_ and its wait.
        std::lock_guard lock(wait_mutex_);
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void MediaService::run() {
    std::unique_lock lock(wait_mutex_);
    while (running_.load()) {
        wake_.wait_for(lock, tick_interval_, [this] { return !running_.load(); });
        if (!running_.load()) break;
        lock.unlock();
        session_.tick();
        lock.lock();
    }
}

void MediaService::send_reliable(const PeerId& peer, const Buffer& message) {
    if (librats::PeerNetwork* network = network_.load(std::memory_order_acquire)) {
        network->send(peer, librats::MessageType::Media, view_of(message));
    }
}

bool MediaService::send_live(const PeerId& peer, const Buffer& message, Duration lifetime,
                             uint64_t tag, LiveRank rank) {
    // librats counts lifetimes in milliseconds; round up so a frame never gets
    // less time than its stream allows.
    librats::SendOptions options;
    options.lifetime = std::max(std::chrono::ceil<std::chrono::milliseconds>(lifetime),
                                std::chrono::milliseconds(1));
    options.tag = tag;
    options.rank = static_cast<uint8_t>(rank);
    librats::PeerNetwork* network = network_.load(std::memory_order_acquire);
    return network && network->send(peer, librats::MessageType::Media, view_of(message), options);
}

bool MediaService::writable(const PeerId& peer) const {
    const librats::PeerNetwork* network = network_.load(std::memory_order_acquire);
    return network && network->peer_writable(peer);
}

size_t MediaService::max_live_message() const { return librats::SendOptions::kMaxLivePayload; }

PeerId MediaService::local_id() const {
    const librats::PeerNetwork* network = network_.load(std::memory_order_acquire);
    return network ? network->local_id() : PeerId{};
}

void MediaService::set_send_ceiling(const PeerId& peer, uint64_t bits_per_second) {
    if (librats::PeerNetwork* network = network_.load(std::memory_order_acquire)) {
        network->set_send_ceiling(peer, bits_per_second);
    }
}

bool MediaService::relayed(const PeerId& peer) const {
    const librats::PeerNetwork* network = network_.load(std::memory_order_acquire);
    if (!network) return false;
    const std::vector<librats::PeerInfo> peers = network->peers();
    const auto info = std::ranges::find(peers, peer, &librats::PeerInfo::id);
    return info != peers.end() && info->transport == librats::TransportKind::Relay;
}

}  // namespace ratcast
