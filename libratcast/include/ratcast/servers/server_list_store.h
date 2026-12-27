#pragma once

/**
 * @file server_list_store.h
 * @brief The newest server list this process has: the build's, or one heard of
 *        since and kept from one run to the next; and its spreading.
 *
 * ServerListStore keeps it, in a file if it is given one. A list takes the place
 * of the one there only if it is signed by one of the keys and its version is
 * greater, so that what is offered may come from anyone: a server, or a file.
 *
 * ServerListExchange spreads it between nodes, on a channel of its own
 * (kChannel): a server says to each peer that connects which version it has;
 * whoever has an older one asks for it, whoever has a newer one gives it. So a
 * list put on one server is at the others in moments, and at each client as it
 * next speaks to any. Each time a newer one is taken, the node's Rendezvous is
 * given its servers.
 *
 *     [u8 ver=1][u8 op]
 *       op=0 Have [u32 version]          op=1 Ask —          op=2 List [text]
 *
 * Before there is a signed list there are names: servers named to the build
 * with nothing to say they are who they were, each met at on its own
 * (RATCAST_SERVERS). With a list they are not used.
 *
 * Threads: every method may be called from any thread.
 */

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/export.h"
#include "ratcast/servers/server_list.h"

#include "librats/core/types.h"

namespace librats {
class Node;
class Peer;
}  // namespace librats

namespace ratcast {

class RATCAST_EXPORT ServerListStore {
public:
    struct Config {
        std::vector<ServerListKey> keys = {};          ///< those a list may be signed by
        std::string list = {};                         ///< the one to start from; "": none
        std::vector<librats::HostAddress> names = {};  ///< servers known before there is a list
        std::filesystem::path file = {};               ///< where a newer one is kept; "": nowhere
    };
    /// The file's name in a data directory.
    static constexpr std::string_view kFile = "servers.list";
    /// The build's keys, list and names (RATCAST_SERVER_KEYS, RATCAST_SERVER_LIST,
    /// RATCAST_SERVERS), a newer list kept in `file`.
    static Config built_in(std::filesystem::path file = {});

    explicit ServerListStore(Config config);

    /// The newest list; nullopt: none yet.
    std::optional<ServerList> list() const;
    /// Its version; 0: none.
    uint32_t version() const;
    /// The names, where there is no list; none where there is.
    std::vector<librats::HostAddress> names() const;
    /// `text`, kept if it is a newer list of one of the keys: whether it was.
    /// Whoever listens is told before it returns.
    bool offer(std::string_view text);

    /// Tell `taken` of each newer list, on the thread that offered it, until
    /// ignore() with the number returned: once that returns, no more.
    int listen(std::function<void(const ServerList&)> taken);
    void ignore(int listener);

private:
    bool keep(std::string_view text);

    const Config config_;
    /// Held while they are told, taken before mutex_.
    std::mutex telling_;
    std::map<int, std::function<void(const ServerList&)>> listeners_;
    int next_listener_ = 0;
    mutable std::mutex mutex_;
    std::optional<ServerList> list_;
};

/// One node's part in spreading the list of a store, which outlives it. Made
/// before the node starts, and gone after it stopped.
class RATCAST_EXPORT ServerListExchange {
public:
    static constexpr std::string_view kChannel = "ratcast/server-list";

    /// `serve`: say which version there is to each peer that connects, and as
    /// it changes. `taken` is told of each newer list the store takes, from
    /// this node's peers or from elsewhere (ServerListStore::listen()).
    ServerListExchange(librats::Node& node, ServerListStore& store, bool serve,
                       std::function<void(const ServerList&)> taken);
    ~ServerListExchange();
    ServerListExchange(const ServerListExchange&) = delete;
    ServerListExchange& operator=(const ServerListExchange&) = delete;

private:
    void on_message(const librats::Peer& from, librats::ByteView message);
    void say_have(const librats::Peer& to) const;

    librats::Node& node_;
    ServerListStore& store_;
    const bool serve_;
    int listener_ = 0;
};

}  // namespace ratcast
