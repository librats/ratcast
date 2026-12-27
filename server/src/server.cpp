#include "ratcast/server/server.h"

#include "ratcast/session/media_service.h"

#include <algorithm>
#include <filesystem>
#include <utility>

#include "librats/node/node.h"
#include "librats/subsystems/hole_punch.h"
#include "librats/subsystems/relay.h"
#include "librats/subsystems/rendezvous.h"

namespace ratcast {
namespace {

/// The keys of a device's home node, at least: its person's links, devices,
/// presence and ring are more, and a room's node has the room's alone.
constexpr size_t kDeviceKeys = 2;

librats::NodeConfig node_config(const ServerConfig& config) {
    librats::NodeConfig node;
    node.listen_port = config.port;
    node.bind_address = config.bind_address;
    node.data_dir = config.data_dir;
    node.protocol = config.protocol;
    node.max_peers = config.max_peers;
    return node;
}

ServerListStore::Config list_config(const ServerConfig& config) {
    ServerListStore::Config list = config.list;
    if (list.file.empty() && !config.data_dir.empty())
        list.file = std::filesystem::path(config.data_dir) / ServerListStore::kFile;
    return list;
}

/// The servers `id` is one of, by `list`; none where it is not in it: a server
/// of one's own, built with the project's list, keeps to itself — it neither
/// dials the project's servers nor tells them who is registered with it.
std::vector<librats::Rendezvous::Server> network_of(const ServerList& list, const PeerId& id) {
    const bool listed =
        std::ranges::find(list.servers, id, &ServerList::Server::id) != list.servers.end();
    return listed ? list.network() : std::vector<librats::Rendezvous::Server>{};
}

}  // namespace

Result<std::unique_ptr<Server>> Server::start(ServerConfig config) {
    std::unique_ptr<Server> server(new Server(config));
    if (!server->node_->start()) return fail(Errc::Unavailable);
    // A node finds another port near one taken; calls dial this one.
    if (config.port != 0 && server->port() != config.port) return fail(Errc::Unavailable);
    return server;
}

Server::Server(const ServerConfig& config)
    : list_(list_config(config)),
      carry_rate_bps_(config.carry_rate_bps),
      node_(std::make_unique<librats::Node>(node_config(config))) {
    media_ = node_->add_subsystem(
        std::make_unique<MediaService>(SessionHandlers{}, SessionConfig{.forwarder = true}));
    librats::Rendezvous::Config meeting;
    meeting.serve = true;
    meeting.max_keys = config.max_keys;
    meeting.max_watches = config.max_keys * 8;
    meeting.max_shared = config.max_keys;
    if (const std::optional<ServerList> list = list_.list())
        meeting.network = network_of(*list, id());
    rendezvous_ = node_->add_subsystem(std::make_unique<librats::Rendezvous>(meeting));
    // It carries punches for others (on by default) and punches nobody itself.
    punch_ = node_->add_subsystem(std::make_unique<librats::HolePunch>());
    librats::Relay::Config relay;
    relay.enable_client = false;
    relay.accept_inbound = false;
    relay.serve = true;
    relay.max_circuits = config.max_relayed;
    relay.max_circuits_per_peer = config.max_relayed_per_peer;
    relay.max_circuit_rate_bps = config.relay_rate_bps;
    // A call lasts as long as it lasts: a carried one is not cut after an hour.
    relay.max_circuit_duration = std::chrono::seconds(0);
    relay.max_carried_rate_bps = config.carry_rate_bps;
    // What is forwarded counts with what is relayed; and what they come to is
    // told to the senders, whose viewers are half of it.
    relay.also_carried = [this] {
        MediaSession& session = media_->session();
        if (carry_rate_bps_ != 0) {
            const uint64_t rate = relay_->carried_rate_bps();
            if (rate >= carry_rate_bps_) {
                session.hold_uplink(carry_rate_bps_);
            } else if (rate < carry_rate_bps_ - carry_rate_bps_ / 4) {
                session.hold_uplink(std::nullopt);
            }
        }
        return session.passed_on_bytes();
    };
    relay_ = node_->add_subsystem(std::make_unique<librats::Relay>(relay));
    exchange_ = std::make_unique<ServerListExchange>(
        *node_, list_, /*serve=*/true,
        [this](const ServerList& list) { rendezvous_->set_network(network_of(list, id())); });
}

Server::~Server() {
    node_->stop();
    exchange_.reset();
}

const PeerId& Server::id() const noexcept { return node_->local_id(); }

uint16_t Server::port() const noexcept { return node_->listen_port(); }

bool Server::offer_list(std::string_view text) { return list_.offer(text); }

bool Server::listed() const {
    const std::optional<ServerList> list = list_.list();
    return list && !network_of(*list, id()).empty();
}

uint32_t Server::list_version() const { return list_.version(); }

std::vector<Neighbour> Server::neighbours() const {
    const std::optional<ServerList> list = list_.list();
    if (!list) return {};
    const std::vector<librats::Rendezvous::ServerState> states = rendezvous_->network();
    std::vector<Neighbour> out;
    for (const ServerList::Server& server : list->servers) {
        const auto state =
            std::ranges::find(states, server.id, &librats::Rendezvous::ServerState::id);
        if (server.id == id() || state == states.end()) continue;
        out.push_back({server.id, server.name(), server.region, state->connected});
    }
    return out;
}

ServerStats Server::stats() const {
    const librats::Rendezvous::Refused refused = rendezvous_->refused();
    const librats::Rendezvous::Peers devices = rendezvous_->registered_peers(kDeviceKeys);
    ServerStats stats{
        .peers = node_->peer_count(),
        .servers = static_cast<size_t>(std::ranges::count_if(
            rendezvous_->network(), &librats::Rendezvous::ServerState::connected)),
        .shared = rendezvous_->shared(),
        .devices = devices.here,
        .devices_in_network = devices.anywhere,
        .list = list_.version(),
        .registrations = rendezvous_->registrations(),
        .keys = rendezvous_->registered_keys(),
        .relayed = relay_->carried_circuits(),
        .relayed_bytes = relay_->carried_bytes(),
        .carried_bps = relay_->carried_rate_bps(),
        .punches = punch_->relayed(),
        .refused = {.peers = node_->refused_peers(),
                    .registrations = refused.registrations,
                    .watches = refused.watches,
                    .shared = refused.shared,
                    .relayed = relay_->refused_circuits()},
    };
    const MediaSession& session = media_->session();
    for (const OfferedStream& offered : session.offered()) {
        const std::optional<IncomingStreamStats> stream =
            session.incoming_stats(offered.peer, offered.description.id);
        if (!stream || !stream->subscribed) continue;
        stats.forwarded += 1;
        stats.forwarded_to += stream->relaying_to;
        stats.forwarded_bytes += stream->relayed_bytes;
    }
    return stats;
}

}  // namespace ratcast
