#pragma once

/**
 * @file server_list.h
 * @brief The servers of one network, in a list its key signs.
 *
 * The project's ratcast-servers are one network (librats' Rendezvous: a peer
 * registered with any of them is met by those at any other). Which they are is
 * for whoever runs them to say, and only for them: a server sees the addresses
 * of all who use the network, and what it says is told by every other. So they
 * are named in a list, each by its peer id — which its handshake proves,
 * whatever address it answers at — and the list is signed by a key that is on
 * none of them. Every build carries the public key and the list as it was; a
 * newer one reaches it from any server it speaks to (ServerListExchange), so a
 * server is added, moved or taken out with no release.
 *
 * It is a text, to be read, written by hand and kept in a repository:
 *
 *     ratcast servers
 *     version 4
 *     # anything after a # is for people
 *     server 5b1f…(64 hex digits) eu s1.ratcast.app 203.0.113.5 [2001:db8::5]:7700
 *     server 90ac… us s3.ratcast.app 198.51.100.7
 *     signature 7d02…(128 hex digits)
 *
 * — a server a line: its peer id, its region, a word for people, and where it
 * may answer, HOST or HOST:PORT (7700 without), tried in turn: an address first
 * spares the wait for its name, and holds where names do not resolve. A line of
 * another kind is passed over, so that a later version may say more. The
 * signature is of everything before its line, line ends counted as one
 * character, whatever a checkout made of them.
 */

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/export.h"

#include "librats/core/address.h"
#include "librats/peer/peer_id.h"
#include "librats/subsystems/rendezvous.h"

namespace ratcast {

/// The port a ratcast-server listens on unless it is told another.
inline constexpr uint16_t kRatcastServerPort = 7700;

/// The public key a list is signed under.
struct RATCAST_EXPORT ServerListKey {
    std::array<uint8_t, 32> key{};
    std::string to_hex() const;
    static std::optional<ServerListKey> from_hex(std::string_view hex);
    bool operator==(const ServerListKey&) const = default;
};

/// The secret half: whoever has it says which servers there are.
class RATCAST_EXPORT ServerListSigner {
public:
    static ServerListSigner generate();
    /// 64 hex digits, as to_hex() writes them.
    static std::optional<ServerListSigner> from_hex(std::string_view hex);
    std::string to_hex() const;
    ServerListKey key() const;

    /// `text` — a list, signed or not — as version `version`, signed. Malformed
    /// if it is no list; InvalidArgument if it names no server.
    Result<std::string> sign(std::string_view text, uint32_t version) const;

private:
    ServerListSigner() = default;
    std::array<uint8_t, 32> seed_{};
};

struct RATCAST_EXPORT ServerList {
    struct Server {
        librats::PeerId id;
        std::string region;
        std::vector<librats::HostAddress> at;
        /// What to call it to a reader: a name of it, or an address where it
        /// has none, the port with it unless it is the usual one.
        std::string name() const;
        bool operator==(const Server&) const = default;
    };
    uint32_t version = 0;
    std::vector<Server> servers;
    std::string text;  ///< as it was read: what is told to others

    /// The longest list read, and the most servers in one.
    static constexpr size_t kMostText = 16 * 1024;
    static constexpr size_t kMostServers = 64;

    /// `text` if one of `keys` signed it. Malformed: no list, or not signed by
    /// any of them.
    static Result<ServerList> read(std::string_view text, std::span<const ServerListKey> keys);
    /// `text` read with no look at who signed it: for whoever is to sign it.
    static Result<ServerList> read_unsigned(std::string_view text);
    /// The version `text` says it is, unproven; nullopt: it is no list.
    static std::optional<uint32_t> version_of(std::string_view text);

    /// As librats' Rendezvous takes them.
    std::vector<librats::Rendezvous::Server> network() const;
};

/// HOST or HOST:PORT, a ratcast-server's port without one; nullopt: neither.
RATCAST_EXPORT std::optional<librats::HostAddress> parse_server_address(std::string_view text);

}  // namespace ratcast
