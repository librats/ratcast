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
 * Servers of one network (ServerConfig::list, a list its key signs:
 * libratcast's servers/server_list.h) are one to the calls: a peer registered
 * with any of them is met by those at any other, so a member blocked from one,
 * or far from it, meets the rest all the same. A server is of the network if
 * its own peer id is in the list; it finds the others there, and takes a newer
 * list from whoever has one. One that is in none stands alone.
 *
 * Threads: every method may be called from any thread.
 */

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/ratcast.h"
#include "ratcast/servers/server_list_store.h"
#include "ratcast/session/media_network.h"

namespace librats {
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
    /// Bits per second it carries for others in all, relayed and forwarded: at
    /// it no more is taken, and forwarding is handed back to the senders; near
    /// it, calls take another server first. 0: no bound.
    uint64_t carry_rate_bps = 0;
    /// The servers of its network, and who may change them: the build's. Kept
    /// in the data directory.
    ServerListStore::Config list = ServerListStore::built_in();
};

struct ServerStats {
    size_t peers = 0;    ///< connected now, other servers too
    size_t servers = 0;  ///< others of its network connected now
    size_t shared = 0;   ///< registrations they told it of
    /// Devices with the app open, registered here; and at any server of the
    /// network, one at several of them once. Told by their keys: a device's home
    /// node has several, a room's node the room's alone.
    size_t devices = 0;
    size_t devices_in_network = 0;
    uint32_t list = 0;         ///< the version of its server list; 0: none
    size_t registrations = 0;  ///< of keys, every peer's
    size_t keys = 0;           ///< registered now (ServerConfig::max_keys)
    size_t relayed = 0;        ///< connections carried now
    uint64_t relayed_bytes = 0;
    uint64_t carried_bps = 0;      ///< relayed and forwarded lately, bits per second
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
        uint64_t shared = 0;         ///< told by another server (max_keys of each): not met here
        uint64_t relayed = 0;        ///< connections to carry (max_relayed, a peer's share)
        bool operator==(const Refused&) const = default;
    } refused = {};
};

/// Another server of its network.
struct Neighbour {
    PeerId id;
    std::string name;  ///< ServerList::Server::name()
    std::string region;
    bool connected = false;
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
    /// Counted over every registration: for a report now and then.
    ServerStats stats() const;
    /// The others of its network, in its list's order; none where it is in none.
    std::vector<Neighbour> neighbours() const;
    /// The version of its server list; 0: none.
    uint32_t list_version() const;
    /// A newer list of its network, as text: whether it was taken — and so
    /// passed on to the other servers and to every peer.
    bool offer_list(std::string_view text);
    /// Whether its own peer id is in its list.
    bool listed() const;

private:
    explicit Server(const ServerConfig& config);

    ServerListStore list_;
    uint64_t carry_rate_bps_ = 0;
    std::unique_ptr<librats::Node> node_;
    std::unique_ptr<ServerListExchange> exchange_;
    MediaService* media_ = nullptr;  ///< the node's
    librats::Rendezvous* rendezvous_ = nullptr;
    librats::HolePunch* punch_ = nullptr;
    librats::Relay* relay_ = nullptr;
};

}  // namespace ratcast
