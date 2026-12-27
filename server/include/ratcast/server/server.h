#pragma once

/**
 * @file server.h
 * @brief A public node that calls behind NATs meet through and, where no path
 * between two of them can be punched, are carried by.
 *
 * The server is no member of any call. A call that knows it (CallConfig::
 * servers, or a member's peer exchange naming it) registers its room's key
 * with it (librats' Rendezvous: a hash of the key, so no link is learnt); the
 * server tells each member of the others, at the endpoints their NATs map
 * them to, all at the same moment, and their dials cross. Where those do not
 * get through, it carries the punch's rendezvous (HolePunch); where no punch
 * can (a NAT that maps the socket anew for each destination), it carries the
 * connection itself (Relay: the packets of an end-to-end encrypted
 * connection, forwarded as they come — it reads nothing). Calls that never
 * reach it work as before: it only makes more of them connect.
 *
 * And it forwards, an SFU (SessionConfig::forwarder): a sharer whose uplink
 * is short of a copy for each viewer hands it viewers before any member, and
 * sends it one copy, which it passes on to them all; so too every viewer
 * whose connection it carries anyway. It watches nothing, decodes nothing,
 * keeps no frame.
 *
 * Servers that announce themselves (ServerConfig::announce) know each other:
 * each is found in the DHT under the protocol's key of servers
 * (servers_key()) and connects to the others there, and tells each call it
 * helps of them (librats' Rendezvous, Servers) — which the call keeps, to
 * meet at any of them later.
 *
 * Threads: every method may be called from any thread.
 */

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/ratcast.h"
#include "ratcast/session/media_network.h"

#include "librats/core/address.h"

namespace librats {
class DhtDiscovery;
class HolePunch;
class Node;
class Relay;
class Rendezvous;
}  // namespace librats

namespace ratcast {

class MediaService;

struct ServerConfig {
    /// The port calls dial, UDP and TCP; 0: any.
    uint16_t port = 7700;
    /// The interface to listen on: "" for every one, IPv6 and IPv4.
    std::string bind_address = {};
    /// Where the server keeps its identity — its peer id — across runs; "": a
    /// new identity each run.
    std::string data_dir = {};
    std::string protocol = RATCAST_PROTOCOL;
    /// What one carried connection may move each way, in bits per second: a
    /// screen's share and its sound with room to spare.
    uint64_t relay_rate_bps = 20'000'000;
    /// Connections carried at once, and opened by one peer: a member behind a
    /// NAT no punch gets through needs one to each other member.
    size_t max_relayed = 64;
    size_t max_relayed_per_peer = 8;
    /// Peers connected at once: each device with the app open holds one
    /// connection for its person, and one more while in a room.
    size_t max_peers = 8192;
    /// Keys registered at once, over every peer: a room's, and some five for
    /// each person online (their links, their devices, seen online, rung).
    /// Keys watched, a friend's or a group's each a couple, eight times that.
    size_t max_keys = 65536;
    /// Be found by the other servers and find them (servers_key()): calls
    /// told of each — and so told of this one by the others — meet and are
    /// carried here though their users never named it. Off by default, as
    /// what it carries spends its owner's bandwidth.
    bool announce = false;
    /// The DHT an announcing server is found in: the internet's, or one of
    /// its own (servers on one network, tests).
    struct Dht {
        /// Where it is entered; none: the internet's well-known nodes.
        std::vector<librats::HostAddress> bootstrap = {};
        /// Ask STUN where the server is seen from — its public address, and
        /// a NAT's port — for its DHT id and what it announces; off in a DHT
        /// of its own, where the internet's view is no use.
        bool stun = true;
        /// How often the others are looked for.
        std::chrono::milliseconds search_every{30000};
    } dht = {};
};

/// The DHT key servers of `protocol` announce themselves under.
std::string servers_key(const std::string& protocol);

struct ServerStats {
    size_t peers = 0;          ///< connected now, other servers too
    size_t servers = 0;        ///< other servers connected now
    size_t registrations = 0;  ///< of keys, every peer's
    size_t keys = 0;           ///< registered now (ServerConfig::max_keys)
    size_t relayed = 0;        ///< connections carried now
    uint64_t relayed_bytes = 0;
    uint64_t punches = 0;          ///< rendezvous messages carried for punches
    size_t forwarded = 0;          ///< streams forwarded now
    size_t forwarded_to = 0;       ///< viewers they are passed on to
    uint64_t forwarded_bytes = 0;  ///< passed on so far, of the streams forwarded now

    /// What was turned down for a bound of ServerConfig's, so far: requests,
    /// each counted again as it is tried again. Any that grows says that the
    /// bound is too low — whoever is turned down is not told why.
    struct Refused {
        uint64_t peers = 0;          ///< connections (max_peers)
        uint64_t registrations = 0;  ///< of a key (max_keys, or a share): not met, not seen
        uint64_t watches = 0;        ///< of a key: a friend not seen online
        uint64_t relayed = 0;        ///< connections to carry (max_relayed, a peer's share)
        bool operator==(const Refused&) const = default;
    } refused = {};
};

class Server {
public:
    /// Fails with Unavailable when the node cannot start (the port is taken).
    static Result<std::unique_ptr<Server>> start(ServerConfig config);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    const PeerId& id() const noexcept;
    uint16_t port() const noexcept;
    /// The DHT's port, where another server may enter it; 0: not announcing.
    uint16_t dht_port() const noexcept;
    ServerStats stats() const;

private:
    explicit Server(const ServerConfig& config);

    std::unique_ptr<librats::Node> node_;
    MediaService* media_ = nullptr;  ///< the node's
    librats::Rendezvous* rendezvous_ = nullptr;
    librats::HolePunch* punch_ = nullptr;
    librats::Relay* relay_ = nullptr;
    librats::DhtDiscovery* dht_ = nullptr;  ///< announcing
};

}  // namespace ratcast
