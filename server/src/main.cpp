// ratcast-server: a public node calls behind NATs meet through and are
// carried by where nothing else gets through (ratcast/server/server.h).
//
//   ratcast-server [--port 7700] [--bind ADDRESS] [--data-dir DIR]
//                  [--relay-mbps 20] [--max-relayed 64] [--max-peers 8192]
//                  [--max-keys 65536] [--carry-mbps 0] [--list FILE] [--list-key HEX]
//                  [--protocol ratcast/0] [--stats-every 10] [--verbose]

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>

#include "ratcast/log.h"
#include "ratcast/server/server.h"

namespace {

constexpr const char* kUsage =
    "usage: ratcast-server [options]\n"
    "  --port N          the port calls dial, UDP and TCP (7700)\n"
    "  --bind ADDRESS    the interface to listen on (every one)\n"
    "  --data-dir DIR    where the server keeps its identity across runs\n"
    "  --relay-mbps N    what one carried connection may move each way (20)\n"
    "  --max-relayed N   connections carried at once (64)\n"
    "  --max-peers N     connected at once, some two for each person (8192)\n"
    "  --max-keys N      keys registered at once: a room's, and some five for each\n"
    "                    person online (65536)\n"
    "  --carry-mbps N    what it carries for others in all, relayed and forwarded, 0:\n"
    "                    as much as comes (0)\n"
    "  --list FILE       the signed list of the servers of its network, read again as\n"
    "                    it changes; put on one of them, a newer one reaches all\n"
    "  --list-key HEX    the public key that list is signed by, for a network of one's\n"
    "                    own; again for another (this build's)\n"
    "  --protocol NAME   the protocol its nodes speak (" RATCAST_PROTOCOL
    "): another\n"
    "                    application's on librats, as ratvnc/1, beside ratcast's\n"
    "  --stats-every S   print what it does every S seconds, 0: never (10); what it\n"
    "                    turned down for its limits since the last, if anything\n"
    "  --verbose         librats' logs, all of them\n"
    "Calls reach it as rats://HOST:PORT (CallConfig::servers, the app's settings,\n"
    "the tools' --server).\n";

std::atomic<bool> g_interrupted{false};

extern "C" void on_interrupt(int) { g_interrupted.store(true); }

std::optional<uint32_t> number(std::string_view text, uint32_t max) {
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value > max)
        return std::nullopt;
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    ratcast::ServerConfig config;
    uint32_t stats_every = 10;
    bool verbose = false;
    bool own_network = false;
    std::string list_file;
    for (int i = 1; i < argc; ++i) {
        const std::string_view name = argv[i];
        if (name == "--help" || name == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        if (name == "--verbose") {
            verbose = true;
            continue;
        }
        if (i + 1 == argc) {
            std::fprintf(stderr, "ratcast-server: %s: what? (--help)\n", argv[i]);
            return 2;
        }
        const std::string_view value = argv[++i];
        std::optional<uint32_t> n;
        if (name == "--bind") {
            config.bind_address = value;
        } else if (name == "--data-dir") {
            config.data_dir = value;
        } else if (name == "--protocol" && !value.empty()) {
            config.protocol = value;
        } else if (name == "--port" && (n = number(value, 65535))) {
            config.port = static_cast<uint16_t>(*n);
        } else if (name == "--relay-mbps" && (n = number(value, 10000)) && *n > 0) {
            config.relay_rate_bps = uint64_t{*n} * 1'000'000;
        } else if (name == "--max-relayed" && (n = number(value, 100000))) {
            config.max_relayed = *n;
        } else if (name == "--max-peers" && (n = number(value, 1000000)) && *n > 0) {
            config.max_peers = *n;
        } else if (name == "--max-keys" && (n = number(value, 10000000)) && *n > 0) {
            config.max_keys = *n;
        } else if (name == "--carry-mbps" && (n = number(value, 1000000))) {
            config.carry_rate_bps = uint64_t{*n} * 1'000'000;
        } else if (name == "--list") {
            list_file = value;
        } else if (const auto key = ratcast::ServerListKey::from_hex(value);
                   name == "--list-key" && key) {
            // A network of one's own: the build's keys and list are another's.
            if (!own_network) config.list = {};
            own_network = true;
            config.list.keys.push_back(*key);
        } else if (name == "--stats-every" && (n = number(value, 86400))) {
            stats_every = *n;
        } else {
            std::fprintf(stderr, "ratcast-server: %s %s: what? (--help)\n", argv[i - 1], argv[i]);
            return 2;
        }
    }

    ratcast::log_to_console(verbose ? degitx::log::Level::debug : degitx::log::Level::warn);
    std::signal(SIGINT, on_interrupt);
    std::signal(SIGTERM, on_interrupt);
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif

    auto started = ratcast::Server::start(config);
    if (!started) {
        std::fprintf(stderr, "ratcast-server: cannot listen on port %u (%s)\n",
                     unsigned{config.port}, ratcast::to_string(started.error()));
        return 1;
    }
    const std::unique_ptr<ratcast::Server>& server = *started;
    // The list: read now, and again as the file is another.
    std::string list_text;
    const auto read_list = [&] {
        if (list_file.empty()) return;
        std::ifstream file(list_file, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        if (!file || text.str() == list_text) return;
        list_text = text.str();
        const uint32_t before = server->stats().list;
        if (server->offer_list(list_text)) {
            std::printf("server list %u taken from %s\n", unsigned{server->stats().list},
                        list_file.c_str());
        } else if (ratcast::ServerList::version_of(list_text).value_or(0) != before) {
            std::fprintf(stderr,
                         "ratcast-server: %s: no newer list than %u signed by a key it knows\n",
                         list_file.c_str(), unsigned{before});
        }
    };
    read_list();
    const std::string protocol =
        config.protocol == RATCAST_PROTOCOL ? std::string() : ", protocol " + config.protocol;
    std::printf("ratcast-server %s on port %u%s%s\n", server->id().to_hex().c_str(),
                unsigned{server->port()}, server->listed() ? ", of the network" : ", on its own",
                protocol.c_str());
    std::fflush(stdout);

    ratcast::ServerStats::Refused told;
    auto next = std::chrono::steady_clock::now();
    auto next_list = next;
    uint32_t said_list = server->stats().list;
    while (!g_interrupted.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (std::chrono::steady_clock::now() >= next_list) {
            next_list += std::chrono::seconds(5);
            read_list();
            // By hand or from another server: the log says what it is now.
            if (const uint32_t list = server->stats().list; list != said_list) {
                said_list = list;
                std::printf("server list %u: %s\n", unsigned{list},
                            server->listed() ? "this server is of the network"
                                             : "this server is not in it");
            }
        }
        if (stats_every == 0 || std::chrono::steady_clock::now() < next) continue;
        next += std::chrono::seconds(stats_every);
        const ratcast::ServerStats stats = server->stats();
        std::printf(
            "peers %zu (servers %zu), registered %zu (keys %zu, at others %zu), "
            "relaying %zu (%.1f MB so far), punches %llu, forwarding %zu to %zu (%.1f MB), "
            "%.1f Mbit/s\n",
            stats.peers, stats.servers, stats.registrations, stats.keys, stats.shared,
            stats.relayed, static_cast<double>(stats.relayed_bytes) / 1e6,
            static_cast<unsigned long long>(stats.punches), stats.forwarded, stats.forwarded_to,
            static_cast<double>(stats.forwarded_bytes) / 1e6,
            static_cast<double>(stats.carried_bps) / 1e6);
        if (stats.refused != told) {
            const auto since = [](uint64_t now, uint64_t before) {
                return static_cast<unsigned long long>(now - before);
            };
            std::printf(
                "AT ITS LIMITS: turned down since the last: connections %llu (--max-peers), "
                "registrations %llu and watches %llu (--max-keys, if keys come near it), "
                "relaying %llu (--max-relayed, --carry-mbps)\n",
                since(stats.refused.peers, told.peers),
                since(stats.refused.registrations, told.registrations),
                since(stats.refused.watches, told.watches),
                since(stats.refused.relayed, told.relayed));
            told = stats.refused;
        }
        std::fflush(stdout);
    }
    return 0;
}
