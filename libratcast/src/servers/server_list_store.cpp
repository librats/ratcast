#include "ratcast/servers/server_list_store.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#include "ratcast/log.h"
#include "servers/built_in.h"

#include "librats/node/node.h"

namespace ratcast {
namespace {

constexpr uint8_t kVersion = 1;
constexpr uint8_t kHave = 0;
constexpr uint8_t kAsk = 1;
constexpr uint8_t kList = 2;

std::vector<std::string_view> split(std::string_view text, char by) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const size_t end = std::min(text.find(by), text.size());
        if (end > 0) out.push_back(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return out;
}

librats::Bytes message(uint8_t op) { return {kVersion, op}; }

librats::Bytes have(uint32_t version) {
    librats::Bytes out = message(kHave);
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(version >> shift));
    return out;
}

librats::Bytes list_message(const std::string& text) {
    librats::Bytes out = message(kList);
    out.insert(out.end(), text.begin(), text.end());
    return out;
}

}  // namespace

// ── The store ───────────────────────────────────────────────────────────────

ServerListStore::Config ServerListStore::built_in(std::filesystem::path file) {
    Config config{.list = kBuiltInList, .file = std::move(file)};
    for (const std::string_view hex : split(kBuiltInKeys, ','))
        if (const std::optional<ServerListKey> key = ServerListKey::from_hex(hex))
            config.keys.push_back(*key);
    for (const std::string_view name : split(kBuiltInNames, ','))
        if (std::optional<librats::HostAddress> at = parse_server_address(name))
            config.names.push_back(std::move(*at));
    return config;
}

ServerListStore::ServerListStore(Config config) : config_(std::move(config)) {
    if (Result<ServerList> list = ServerList::read(config_.list, config_.keys))
        list_ = std::move(*list);
    if (config_.file.empty()) return;
    std::ifstream file(config_.file, std::ios::binary);
    if (!file) return;
    std::ostringstream text;
    text << file.rdbuf();
    // An older one than the build's is passed over, as one of another key is.
    Result<ServerList> kept = ServerList::read(text.str(), config_.keys);
    if (kept && (!list_ || kept->version > list_->version)) list_ = std::move(*kept);
}

std::optional<ServerList> ServerListStore::list() const {
    std::lock_guard lock(mutex_);
    return list_;
}

uint32_t ServerListStore::version() const {
    std::lock_guard lock(mutex_);
    return list_ ? list_->version : 0;
}

std::vector<librats::HostAddress> ServerListStore::names() const {
    std::lock_guard lock(mutex_);
    return list_ ? std::vector<librats::HostAddress>{} : config_.names;
}

int ServerListStore::listen(std::function<void(const ServerList&)> taken) {
    std::lock_guard telling(telling_);
    listeners_.emplace(++next_listener_, std::move(taken));
    return next_listener_;
}

void ServerListStore::ignore(int listener) {
    std::lock_guard telling(telling_);
    listeners_.erase(listener);
}

bool ServerListStore::offer(std::string_view text) {
    std::lock_guard telling(telling_);
    if (!keep(text)) return false;
    const std::optional<ServerList> taken = list();
    for (const auto& [number, listener] : listeners_) listener(*taken);
    return true;
}

bool ServerListStore::keep(std::string_view text) {
    // Its version first: cheap, where the signature of an old one is not.
    const std::optional<uint32_t> says = ServerList::version_of(text);
    if (!says || *says <= version()) return false;
    Result<ServerList> list = ServerList::read(text, config_.keys);
    if (!list) return false;
    std::lock_guard lock(mutex_);
    if (list_ && list->version <= list_->version) return false;
    list_ = std::move(*list);
    LOG_INFO("servers",
             "list " << list_->version << " taken: " << list_->servers.size() << " server(s)");
    if (config_.file.empty()) return true;
    // Written aside and moved over the old: a run that ends mid-write leaves
    // the old one. Unkept, the next run asks again.
    std::error_code ignored;
    if (config_.file.has_parent_path())
        std::filesystem::create_directories(config_.file.parent_path(), ignored);
    std::filesystem::path aside = config_.file;
    aside += ".new";
    {
        std::ofstream file(aside, std::ios::binary | std::ios::trunc);
        file << list_->text;
        if (!file.flush()) return true;
    }
    std::filesystem::rename(aside, config_.file, ignored);
    return true;
}

// ── The exchange ────────────────────────────────────────────────────────────

ServerListExchange::ServerListExchange(librats::Node& node, ServerListStore& store, bool serve,
                                       std::function<void(const ServerList&)> taken)
    : node_(node), store_(store), serve_(serve) {
    node_.on(kChannel, [this](const librats::Peer& from, librats::ByteView payload) {
        on_message(from, payload);
    });
    listener_ = store_.listen([this, taken = std::move(taken)](const ServerList& list) {
        if (taken) taken(list);
        if (serve_) node_.broadcast(kChannel, librats::ByteView(have(list.version)));
    });
    if (!serve_) return;
    node_.on_peer_connected([this](const librats::Peer& peer) { say_have(peer); });
    // What was said on a link that lost to another may be lost with it.
    node_.on_peer_rerouted([this](const librats::Peer& peer) { say_have(peer); });
}

ServerListExchange::~ServerListExchange() { store_.ignore(listener_); }

void ServerListExchange::say_have(const librats::Peer& to) const {
    to.send(kChannel, librats::ByteView(have(store_.version())));
}

void ServerListExchange::on_message(const librats::Peer& from, librats::ByteView message) {
    if (message.size() < 2 || message.data()[0] != kVersion) return;
    const uint8_t* body = message.data() + 2;
    const size_t size = message.size() - 2;
    switch (message.data()[1]) {
        case kHave: {
            if (size != 4) return;
            const uint32_t theirs = uint32_t(body[0]) << 24 | uint32_t(body[1]) << 16 |
                                    uint32_t(body[2]) << 8 | uint32_t(body[3]);
            const std::optional<ServerList> list = store_.list();
            const uint32_t ours = list ? list->version : 0;
            if (theirs > ours) {
                from.send(kChannel, librats::ByteView(ratcast::message(kAsk)));
            } else if (theirs < ours) {
                from.send(kChannel, librats::ByteView(list_message(list->text)));
            }
            break;
        }
        case kAsk:
            if (const std::optional<ServerList> list = store_.list())
                from.send(kChannel, librats::ByteView(list_message(list->text)));
            break;
        case kList:
            if (size > ServerList::kMostText) return;
            store_.offer(std::string_view(reinterpret_cast<const char*>(body), size));
            break;
        default: break;  // a later version's
    }
}

}  // namespace ratcast
