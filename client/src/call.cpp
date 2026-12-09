#include "ratcast/client/call.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include "file_exchange.h"
#include "ratcast/client/camera_choice.h"
#include "ratcast/session/media_service.h"

#include "librats/subsystems/dht_discovery.h"
#include "librats/subsystems/file_transfer.h"
#include "librats/subsystems/hole_punch.h"
#include "librats/subsystems/peer_exchange.h"
#include "librats/subsystems/port_mapping_service.h"
#include "librats/subsystems/reconnection.h"
#include "librats/subsystems/relay.h"
#include "librats/subsystems/rendezvous.h"
#include "librats/util/logger.h"
#include "librats/util/network_utils.h"

namespace ratcast {
namespace {

/// How often what this side needs of the watched's share is looked at, and
/// what its viewers all play at followed.
constexpr Duration kTogetherEvery = std::chrono::milliseconds(100);

/// The DHT key a discoverable call is found under: its own peer id, where it
/// and whoever looks for it meet.
std::string discovery_key(const PeerId& peer) { return "ratcast/stream/" + peer.to_hex(); }

const PeerId* dialed_peer(const CallConfig& config) {
    return config.dial ? std::get_if<PeerId>(&*config.dial) : nullptr;
}

/// The room called by its secret, if one is.
const RoomSecret* dialed_room(const CallConfig& config) {
    return config.dial ? std::get_if<RoomSecret>(&*config.dial) : nullptr;
}

/// Whether the first of what `peer` offers plays, with nothing chosen: it is
/// the peer dialed, or none was dialed by peer id.
bool first_of(const CallConfig& config, const PeerId& peer) {
    const PeerId* dialed = dialed_peer(config);
    return !dialed || peer == *dialed;
}

/// A call dialing by peer id listens, for the other side to dial back, and
/// a room's member, for those who join later.
bool listens(const CallConfig& config) {
    return config.listen || dialed_peer(config) || dialed_room(config) || config.mesh;
}

librats::NodeConfig node_config(const CallConfig& config) {
    librats::NodeConfig node;
    node.listen_port = config.port;
    node.enable_listen = listens(config);
    node.bind_address = config.bind_address;
    node.data_dir = config.data_dir;
    node.protocol = config.protocol;
    node.enable_network_monitor = config.watch_network;
    node.enable_tcp = config.tcp;
    node.enable_udp = config.udp;
    node.udp_idle_timeout =
        std::chrono::duration_cast<std::chrono::milliseconds>(config.lost_after);
    // Paths are sampled every 100 ms, as MediaService's rate control asks.
    return node;
}

/// An address the other side may reach: not loopback, not link-local (which
/// would need an interface to go with it).
bool invitable(std::string_view address) {
    return !address.starts_with("127.") && address != "::1" && !address.starts_with("169.254.") &&
           !address.starts_with("fe80:") && !address.starts_with("FE80:") &&
           address.find('%') == std::string_view::npos;
}

bool is_ipv6(std::string_view address) { return address.find(':') != std::string_view::npos; }

/// A stream as the log names it: its label, number, codec and size.
std::string described(const StreamDescription& description) {
    std::string text = (description.label.empty() ? "stream" : description.label) + " " +
                       std::to_string(description.id) + " (" + to_string(description.codec);
    if (const VideoFormat* video = description.video()) {
        text += ", " + std::to_string(video->width) + "x" + std::to_string(video->height);
    }
    return text + ")";
}

void log_ended(const PeerId& peer, const StreamDescription& description) {
    LOG_INFO("call", "stopped playing " << described(description) << " of " << peer.short_hex());
}

/// What a presence says it shows of a share, for the log: "a screen of 1080
/// lines; AV1 in software at 240 Mpx/s, H.264 in hardware".
std::string describe_shows(const Presence& presence) {
    std::string text = presence.screen_lines != 0
                           ? "a screen of " + std::to_string(presence.screen_lines) + " lines"
                           : std::string("a screen not said");
    for (size_t i = 0; i < presence.decodes.size(); ++i) {
        const VideoDecoding& decoding = presence.decodes[i];
        text += (i == 0 ? "; " : ", ");
        text += to_string(decoding.codec);
        text += decoding.hardware ? " in hardware" : " in software";
        if (decoding.mpixels != 0) text += " at " + std::to_string(decoding.mpixels) + " Mpx/s";
    }
    if (presence.decodes.empty()) text += "; no codec said";
    return text;
}

/// What this device decodes a share of as it comes, and how fast: its
/// hardware's at whatever speed, the software's as guessed until measured.
std::vector<VideoDecoding> live_decodings() {
    std::vector<VideoDecoding> decodes;
    const unsigned threads = std::thread::hardware_concurrency();
    for (const Codec codec : live_video_decoders()) {
        const bool hardware = decodes_in_hardware(codec);
        decodes.push_back({codec, hardware, hardware ? 0 : guessed_mpixels(codec, threads)});
    }
    return decodes;
}

/// What a viewer that says `own` of itself takes of a share offered in
/// `layers` (not empty), as its sender would plan it: at the largest layer's
/// shape and frame rate, and no more lines than it has.
ViewerReach reach_among(const Presence& own, std::span<const StreamDescription> layers) {
    const auto largest = std::ranges::max_element(layers, {}, &lines_of);
    const VideoFormat* format = largest->video();
    const uint32_t rate = format && format->frame_rate_num != 0
                              ? format->frame_rate_num / std::max(format->frame_rate_den, 1u)
                              : 60;
    const double aspect = format && lines_of(*largest) != 0
                              ? double(std::max(format->width, format->height)) / lines_of(*largest)
                              : 16.0 / 9;
    const Codec codecs[] = {Codec::AV1, Codec::H265, Codec::H264};
    return reach_of(own, codecs, rate, aspect, lines_of(*largest));
}

/// How often the decoder's speed is looked at as the pictures play
/// (DecoderSpeed: what is told of it, and how often).
constexpr Duration kMeasureEvery = std::chrono::seconds(5);

}  // namespace

// ── Published streams ───────────────────────────────────────────────────────

struct Call::Published {
    explicit Published(std::string label) : label(std::move(label)) {}
    virtual ~Published() = default;
    virtual void stop() = 0;
    /// Its stream's, as published under `stream`: each layer's of a share in
    /// layers.
    virtual void stats(StreamId stream, const MediaSession& session,
                       std::vector<SentStreamStats>& into) const = 0;
    /// A keyframe of `stream`, one of its own; 0, of all of them.
    virtual void request_keyframe(StreamId) {}
    virtual void set_bitrate(StreamId, uint32_t) {}
    virtual Result<void> switch_source(std::unique_ptr<VideoSource>&) {
        return fail(Errc::InvalidArgument);
    }
    virtual Result<void> set_size(uint32_t, bool) { return fail(Errc::InvalidArgument); }
    virtual Result<void> set_layers(size_t, bool) { return fail(Errc::InvalidArgument); }
    /// Whether it sends `stream` beside the one it is published under: a
    /// layer of its share.
    virtual bool owns(StreamId) const { return false; }
    /// A viewer came or said something new of itself.
    virtual void viewers_changed() {}

    const std::string label;
    /// Pictures other than a camera's: what a recording takes before those
    /// watched.
    bool screen = false;
};

namespace {

template <typename Config>
const std::string& label_of(const Config& config) {
    if constexpr (std::is_same_v<Config, SimulcastConfig>) {
        return config.video.label;
    } else {
        return config.label;
    }
}

template <typename Config>
StreamId stream_of(const Config& config) {
    if constexpr (std::is_same_v<Config, SimulcastConfig>) {
        return config.video.stream;
    } else {
        return config.stream;
    }
}

}  // namespace

/// A source and its publisher: stopped (or destroyed) before the source.
template <typename Source, typename Publisher>
struct Call::PublishedAs final : Published {
    static constexpr bool kLayered = std::is_same_v<Publisher, SimulcastPublisher>;
    static constexpr bool kVideo = std::is_same_v<Publisher, VideoPublisher> || kLayered;

    template <typename Config>
    PublishedAs(std::unique_ptr<Source> source, MediaSession& session, Config config)
        : Published(label_of(config)),
          source(std::move(source)),
          publisher(session, std::move(config)) {
        screen = kVideo && label != kCameraLabel;
    }

    void stop() override { publisher.stop(); }
    void stats(StreamId stream, const MediaSession& session,
               std::vector<SentStreamStats>& into) const override {
        if constexpr (kLayered) {
            std::vector<LayerStats> layers = publisher.stats();
            for (LayerStats& layer : layers) {
                // Its place among them by lines, the most first; alike, by stream.
                const auto index =
                    static_cast<size_t>(std::ranges::count_if(layers, [&](const LayerStats& other) {
                        const uint32_t lines = as_limit(other.plan.lines);
                        const uint32_t own = as_limit(layer.plan.lines);
                        return lines > own || (lines == own && other.stream < layer.stream);
                    }));
                into.push_back(
                    {layer.stream, label, layer.publisher,
                     session.outgoing_stats(layer.stream).value_or(OutgoingStreamStats{}),
                     SentLayer{index, layers.size(), layer.plan, layer.told}});
            }
        } else {
            into.push_back({stream, label, publisher.stats(),
                            session.outgoing_stats(stream).value_or(OutgoingStreamStats{})});
        }
    }
    void request_keyframe(StreamId stream) override {
        if constexpr (kLayered) {
            publisher.request_keyframe(stream);
        } else if constexpr (kVideo) {
            publisher.request_keyframe();
        }
    }
    void set_bitrate(StreamId stream, uint32_t bits_per_second) override {
        if constexpr (kLayered) {
            publisher.set_bitrate(stream, bits_per_second);
        } else if constexpr (kVideo) {
            publisher.set_bitrate(bits_per_second);
        }
    }
    /// `next` published in place of the source, which it then holds, to go
    /// with it.
    Result<void> switch_source(std::unique_ptr<VideoSource>& next) override {
        if constexpr (kVideo) {
            std::lock_guard lock(switching);
            if (Result<void> switched = publisher.switch_source(*next); !switched) return switched;
            source.swap(next);
            return {};
        } else {
            return Published::switch_source(next);
        }
    }
    Result<void> set_size(uint32_t max_lines, bool adapt) override {
        if constexpr (kVideo) {
            publisher.set_size(max_lines, adapt);
            return {};
        } else {
            return Published::set_size(max_lines, adapt);
        }
    }
    Result<void> set_layers(size_t layers, bool fit) override {
        if constexpr (kLayered) {
            publisher.set_most_layers(layers, fit);
            return {};
        } else {
            return Published::set_layers(layers, fit);
        }
    }
    bool owns(StreamId stream) const override {
        if constexpr (kLayered) {
            return publisher.owns(stream);
        } else {
            return false;
        }
    }
    void viewers_changed() override {
        if constexpr (kLayered) publisher.viewers_changed();
    }

    std::mutex switching;  ///< over `source`, for switch_source()
    std::unique_ptr<Source> source;
    Publisher publisher;
};

// ── The call ────────────────────────────────────────────────────────────────

template <typename Handler, typename... Args>
void Call::notify(const Handler& handler, const Args&... args) const {
    if (handler && !closing_) handler(args...);
}

Result<std::unique_ptr<Call>> Call::start(CallConfig config, CallHandlers handlers) {
    std::unique_ptr<Call> call(new Call(std::move(config), std::move(handlers)));
    if (!call->node_.start()) {
        LOG_WARN("call", "the node did not start");
        return fail(Errc::Unavailable);
    }
    const CallConfig& made = call->config_;
    std::ostringstream servers;
    for (const librats::HostEndpoint& server : made.servers) servers << " " << server.to_string();
    LOG_INFO("call", (made.mesh ? "room" : "call")
                         << " started as " << call->id().short_hex() << ", port " << call->port()
                         << (made.dht ? "" : ", no DHT")
                         << (made.servers.empty() ? "" : ", servers") << servers.str());
    if (const PeerId* dialed = dialed_peer(made)) {
        LOG_INFO("call", "looking for " << dialed->short_hex());
    } else if (dialed_room(made)) {
        LOG_INFO("call", "meeting the room's members");
    } else if (made.dial) {
        LOG_INFO("call", "dialing " << std::get<librats::HostEndpoint>(*made.dial).to_string());
    }
    if (call->config_.dial) {
        if (const auto* endpoint = std::get_if<librats::HostEndpoint>(&*call->config_.dial)) {
            call->node_.connect(endpoint->host, endpoint->port);
        }
    }
    const CallPlayback& playback = call->config_.playback;
    if (playback.cameras && playback.most_cameras != 0) {
        call->speakers_ = std::jthread([raw = call.get()](std::stop_token stop) {
            std::unique_lock lock(raw->speakers_mutex_);
            while (!raw->speakers_wake_.wait_for(lock, stop, std::chrono::milliseconds(200),
                                                 [&] { return stop.stop_requested(); })) {
                lock.unlock();
                raw->follow_speakers();
                lock.lock();
            }
        });
    }
    return call;
}

Call::Call(CallConfig config, CallHandlers handlers)
    : config_(std::move(config)),
      handlers_(std::move(handlers)),
      node_(node_config(config_)),
      known_servers_(!config_.known_servers_file.empty() || config_.data_dir.empty()
                         ? config_.known_servers_file
                         : (std::filesystem::path(config_.data_dir) / KnownServers::kFile).string(),
                     config_.built_in_servers),
      sync_(SteadyClock::instance(), config_.playback.sync) {
    if (config_.playback.sound) mixer_.emplace(*config_.playback.sound);
    // What it sends is sealed end to end, its key given to members alone: a
    // server that carries or forwards it reads nothing.
    media_ = node_.add_subsystem(std::make_unique<MediaService>(
        session_handlers(),
        SessionConfig{.capture_clock = config_.capture_clock,
                      .relays = config_.relays,
                      .entitled = [this](const PeerId& peer) { return !is_server(peer); }}));
    // What this side decodes, and how fast, and the lines it shows: for
    // senders to code their pictures to it in, and at the size it takes.
    if (config_.playback.pictures || config_.playback.cameras) {
        decodes_ = config_.playback.decodes ? *config_.playback.decodes : live_decodings();
        screen_lines_ = config_.playback.screen_lines;
        LOG_INFO("call", "this side shows " << describe_shows(
                             Presence{.decodes = decodes_, .screen_lines = screen_lines_}));
    }
    // The files of what is said: each sent on a lane of its own, below every
    // other — a file never holds up what is played.
    if (!config_.files_dir.empty()) {
        const std::string folder = config_.files_dir;
        librats::FileTransfer::Config files;
        files.temp_directory = folder + "/.partial";
        files.offer_timeout_secs = 30;
        auto* transfer = node_.add_subsystem(std::make_unique<librats::FileTransfer>(files));
        files_ = std::make_unique<FileExchange>(
            *transfer, session(), folder, [this] { return peers(); },
            FileExchange::Handlers{
                .progress =
                    [this](const FileId& id, uint64_t received, uint64_t size) {
                        notify(handlers_.file_progress, id, received, size);
                    },
                .fetched =
                    [this](const FileId& id, Result<std::string> path) {
                        notify(handlers_.file_fetched, id, path);
                    },
            });
    }
    if (config_.identity) identity_ = encode(config_.identity(node_.local_id()));
    if (!decodes_.empty() || !identity_.empty()) (void)tell_presence();
    // One key to meet under: the room's, the peer dialed, or this call's
    // own — in the DHT, where whoever is met dials the port the router forwards, if it
    // does (a NAT then needs no punch), and at servers, which tell each side
    // where the other's NAT maps it and carry what no punch gets through.
    // A room's member joined by address meets nobody so, but knows a server
    // its peers name for one.
    const PeerId* dialed = dialed_peer(config_);
    const RoomSecret* room = dialed_room(config_);
    const bool meets = dialed || room || config_.discoverable;
    librats::Rendezvous::Config meeting;
    if (meets) {
        const std::string key =
            room ? room_key(*room) : discovery_key(dialed ? *dialed : node_.local_id());
        if (config_.dht) {
            node_.add_subsystem(std::make_unique<librats::PortMappingService>());
            librats::DhtDiscovery::Config discovery;
            discovery.discovery_key = key;
            discovery.data_dir = config_.data_dir;
            discovery.seed_dir = config_.dht_seed_dir;
            discovery.search_interval = std::chrono::seconds(10);
            node_.add_subsystem(std::make_unique<librats::DhtDiscovery>(std::move(discovery)));
        }
        meeting.keys = {key};
        // And the servers of the key: the same at every member that knows
        // much the same ones.
        if (config_.chosen_servers > 0) {
            meeting.candidates = known_servers_.all();
            meeting.choose = config_.chosen_servers;
        }
    }
    if (meets || config_.mesh) {
        // A room's members met by address are carried by a server they all
        // reach too, where no punch gets through.
        meeting.servers = config_.servers;
        rendezvous_ = node_.add_subsystem(std::make_unique<librats::Rendezvous>(meeting));
        // A server learnt of from a member was taken for a member as it came.
        rendezvous_->on_server_found([this](const PeerId& peer) { notify(handlers_.left, peer); });
        rendezvous_->on_servers(
            [this](const PeerId& server, const std::vector<librats::Address>& told) {
                LOG_DEBUG("call", "server " << server.short_hex() << " told of " << told.size()
                                            << " other server(s)");
                std::vector<librats::HostEndpoint> servers;
                for (const librats::Address& at : told)
                    servers.emplace_back(at.ip.to_string(), at.port);
                known_servers_.told(servers);
            });
        node_.add_subsystem(std::make_unique<librats::HolePunch>());
        // And by each other: two members no punch joins, and whose server will
        // not carry them (a network that blocks it), meet through a member both
        // reach — the circuit end to end, sealed, the member reading nothing.
        // Members only: a server carries its own.
        librats::Relay::Config relay;
        relay.serve = true;
        relay.may_carry = [this](const PeerId& from, const PeerId& to) {
            return !is_server(from) && !is_server(to);
        };
        // A call lasts as long as it lasts, as at a server: two members no punch
        // joins have no other way, and would lose each other at the hour. Nothing
        // is forgotten here — the room's node, and what it carries, goes as its
        // member leaves.
        relay.max_circuit_duration = std::chrono::seconds(0);
        node_.add_subsystem(std::make_unique<librats::Relay>(std::move(relay)));
    }
    if (config_.mesh) {
        librats::PeerExchange::Config exchange;
        exchange.introduce_requesters = true;
        node_.add_subsystem(std::make_unique<librats::PeerExchange>(exchange));
    }
    // A peer lost is dialed again where it was, as it dials this side: a
    // member whose network went for longer than a link keeps quiet for
    // (lost_after) comes back by itself.
    const bool redials = config_.redial_for > Duration::zero();
    if (redials) {
        librats::ReconnectionService::Config redial;
        redial.persist_discovered = false;  // only the lost
        redial.startup_targets = 0;
        redial.max_backoff = std::chrono::seconds(8);
        redial.lost_for = std::chrono::duration_cast<std::chrono::milliseconds>(config_.redial_for);
        auto* reconnect =
            node_.add_subsystem(std::make_unique<librats::ReconnectionService>(redial));
        reconnect->on_given_up([this](const PeerId& peer) {
            bool was_away = false;
            {
                std::lock_guard lock(members_mutex_);
                was_away = away_.erase(peer) > 0;
                if (was_away) said_.erase(peer);
            }
            if (was_away) {
                LOG_INFO("call", peer.short_hex() << " did not come back");
                notify(handlers_.left, peer);
            }
        });
    }
    node_.on_peer_connected([this](const librats::Peer& peer) {
        if (is_server(peer.id())) return;
        bool back = false;
        {
            std::lock_guard lock(members_mutex_);
            back = away_.erase(peer.id()) > 0;
        }
        LOG_INFO("call", peer.id().short_hex() << (back ? " is back" : " joined"));
        notify(handlers_.joined, peer.id());
    });
    node_.on_peer_disconnected([this, redials](const PeerId& peer, librats::CloseReason reason) {
        if (is_server(peer)) return;
        const bool lost = redials && librats::ReconnectionService::lost(reason);
        {
            std::lock_guard lock(members_mutex_);
            if (lost) {
                away_.insert(peer);
            } else {
                said_.erase(peer);
            }
        }
        LOG_INFO("call", peer.short_hex()
                             << (lost ? " lost (" : " left (") << librats::to_string(reason) << ")"
                             << (lost ? "; dialed again" : ""));
        if (files_) files_->left(peer);
        notify(lost ? handlers_.lost : handlers_.left, peer);
    });
}

Call::~Call() {
    closing_ = true;
    (void)stop_recording();
    speakers_.request_stop();
    if (speakers_.joinable()) speakers_.join();
    std::map<StreamId, std::shared_ptr<Published>> published;
    {
        std::lock_guard lock(publishing_);
        published.swap(published_);
    }
    for (auto& [stream, publisher] : published) publisher->stop();
    published.clear();
    {
        // Players stop outside the lock: their threads may be in a handler
        // that asks for stats.
        Playing<VideoPlayer> video;
        Playing<AudioPlayer> sound;
        std::map<PeerId, Member> members;
        Playing<DataPlayer> feed;
        std::unique_ptr<DataPlayer> ended_feed;
        std::lock_guard lock(playing_);
        video = std::move(video_);
        sound = std::move(sound_);
        members = std::move(members_);
        feed = std::move(feed_);
        ended_feed = std::move(ended_feed_);
    }
    node_.stop();
    // Nothing of the node calls it now.
    files_.reset();
}

const PeerId& Call::id() const noexcept { return node_.local_id(); }

uint16_t Call::port() const noexcept { return listens(config_) ? node_.listen_port() : 0; }

std::vector<std::string> Call::invites() const {
    std::vector<std::string> links;
    // A room is found by its secret, or one joined by peer id under that id:
    // its members announce themselves there too. With the servers it meets
    // at named, for whoever does not know them.
    if (const RoomSecret* room = dialed_room(config_)) {
        links.push_back(to_string(RatsLink{*room, config_.servers}));
    } else if (const PeerId* dialed = dialed_peer(config_); dialed && config_.mesh) {
        links.push_back(to_string(RatsLink{*dialed, config_.servers}));
    } else if (config_.discoverable && !dialed) {
        links.push_back(to_string(RatsLink{id(), config_.servers}));
    }
    const uint16_t listening = port();
    if (listening == 0) return links;

    const std::string& bound = config_.bind_address;
    std::vector<std::string> hosts;
    if (!bound.empty() && bound != "::" && bound != "0.0.0.0") {
        hosts.push_back(bound);
    } else {
        for (std::string& address : librats::network_utils::get_local_interface_addresses()) {
            if (!invitable(address) || (bound == "0.0.0.0" && is_ipv6(address)) ||
                std::ranges::find(hosts, address) != hosts.end()) {
                continue;
            }
            hosts.push_back(std::move(address));
        }
        std::ranges::stable_partition(hosts, [](const std::string& h) { return !is_ipv6(h); });
    }
    for (std::string& host : hosts) {
        links.push_back(to_string(RatsUrl{librats::HostEndpoint{std::move(host), listening}}));
    }
    return links;
}

std::vector<PeerId> Call::peers() const {
    std::vector<PeerId> peers = node_.connected_peers();
    std::erase_if(peers, [this](const PeerId& peer) { return is_server(peer); });
    return peers;
}

std::vector<PeerId> Call::away() const {
    std::lock_guard lock(members_mutex_);
    return {away_.begin(), away_.end()};
}

bool Call::interrupted(const PeerId& peer, Duration after) const {
    {
        std::lock_guard lock(members_mutex_);
        if (away_.contains(peer)) return true;
    }
    const std::optional<librats::PathStats> path = node_.path_stats(peer);
    if (!path || path->unanswered_since == std::chrono::steady_clock::time_point{}) return false;
    return std::chrono::steady_clock::now() - path->unanswered_since >= after;
}

std::vector<PeerId> Call::servers() const {
    return rendezvous_ ? rendezvous_->servers() : std::vector<PeerId>{};
}

std::vector<librats::HostEndpoint> Call::known_servers() const { return known_servers_.all(); }

bool Call::is_server(const PeerId& peer) const {
    return rendezvous_ && rendezvous_->is_server(peer);
}

Result<void> Call::set_presence(const Presence& presence) {
    if (!is_valid(presence)) return fail(Errc::InvalidArgument);
    {
        std::lock_guard lock(presence_mutex_);
        presence_ = presence;
    }
    return tell_presence();
}

Result<void> Call::tell_presence() {
    std::lock_guard lock(presence_mutex_);
    Presence told = presence_;
    told.decodes = decodes_;
    told.screen_lines = screen_lines_;
    told.identity = identity_;
    told.recording = recorder() != nullptr;
    return session().set_presence(told);
}

Presence Call::own_presence() const {
    std::lock_guard lock(presence_mutex_);
    Presence own = presence_;
    own.decodes = decodes_;
    own.screen_lines = screen_lines_;
    return own;
}

void Call::set_screen_lines(uint32_t lines) {
    lines = std::min(lines, Presence::kMaxScreenLines);
    {
        std::lock_guard lock(presence_mutex_);
        if (lines == screen_lines_ || decodes_.empty()) return;
        screen_lines_ = lines;
    }
    LOG_INFO("call", "the pictures shown on a screen of " << lines << " lines");
    (void)tell_presence();
    std::lock_guard lock(playing_);
    follow_layer();
}

std::optional<IdentityCard> Call::identity(const PeerId& peer) const {
    const std::optional<Presence> said = presence(peer);
    if (!said) return std::nullopt;
    std::lock_guard lock(members_mutex_);
    CheckedCard& checked = cards_[peer];
    if (checked.encoded != said->identity) {
        // A signature checked: some 0.1 ms, a phone's little core longer.
        checked.card = identity_of(said->identity, peer);
        checked.encoded = said->identity;
    }
    return checked.card;
}

std::optional<Presence> Call::presence(const PeerId& peer) const {
    if (std::optional<Presence> said = media_->session().presence(peer)) return said;
    std::lock_guard lock(members_mutex_);
    const auto said = said_.find(peer);
    return said != said_.end() ? std::optional(said->second) : std::nullopt;
}

std::optional<librats::PathStats> Call::path(const PeerId& peer) const {
    return node_.path_stats(peer);
}

bool Call::relayed(const PeerId& peer) const {
    const std::vector<librats::PeerInfo> peers = node_.peers();
    const auto info = std::ranges::find(peers, peer, &librats::PeerInfo::id);
    return info != peers.end() && info->transport == librats::TransportKind::Relay;
}

// ── What is said ────────────────────────────────────────────────────────────

Result<ChatMessage> Call::say(std::string text) { return say(std::move(text), {}); }

Result<ChatMessage> Call::say(std::string text, std::vector<SharedFile> files) {
    if (!files.empty() && !files_) return fail(Errc::Unavailable);
    // Kept before they are told of: a member may ask as the message comes.
    std::vector<ChatAttachment> attachments;
    attachments.reserve(files.size());
    for (SharedFile& file : files) {
        files_->keep(file.attachment.id, std::move(file.path));
        attachments.push_back(std::move(file.attachment));
    }
    const auto now = std::chrono::floor<WallTime::duration>(std::chrono::system_clock::now());
    return session().say(std::move(text), now, std::move(attachments));
}

std::vector<ChatMessage> Call::chat() const { return media_->session().chat(); }

Result<void> Call::fetch_file(const ChatAttachment& file, const PeerId& first) {
    if (!files_) return fail(Errc::Unavailable);
    files_->fetch(file, first);
    return {};
}

void Call::stop_fetching(const FileId& id) {
    if (files_) files_->stop(id);
}

void Call::keep_file(const FileId& id, std::string path) {
    if (files_) files_->keep(id, std::move(path));
}

std::optional<std::string> Call::file(const FileId& id) const {
    return files_ ? files_->path(id) : std::nullopt;
}

MediaSession& Call::session() noexcept { return media_->session(); }

SessionHandlers Call::session_handlers() {
    return SessionHandlers{
        .stream_announced = [this](const PeerId& peer,
                                   const StreamDescription& d) { announced(peer, d); },
        .stream_withdrawn = [this](const PeerId& peer, StreamId s) { withdrawn(peer, s); },
        .frame_received = [this](const PeerId& peer,
                                 EncodedFrame frame) { received(peer, std::move(frame)); },
        .keyframe_needed =
            [this](StreamId stream) {
                std::lock_guard lock(publishing_);
                if (const std::shared_ptr<Published> published = published_of(stream))
                    published->request_keyframe(stream);
            },
        .bitrate_changed =
            [this](StreamId stream, uint32_t bits_per_second) {
                std::lock_guard lock(publishing_);
                if (const std::shared_ptr<Published> published = published_of(stream))
                    published->set_bitrate(stream, bits_per_second);
            },
        .presence_changed =
            [this](const PeerId& peer, const Presence& presence) {
                bool renamed = false;
                bool shows = false;  ///< what it shows of a share changed
                {
                    std::lock_guard lock(members_mutex_);
                    Presence& was = said_[peer];
                    renamed = was.name != presence.name;
                    shows = was.decodes != presence.decodes ||
                            was.screen_lines != presence.screen_lines;
                    was = presence;
                }
                // The name alone: muting and deafening come and go too often.
                if (renamed)
                    LOG_INFO("call", peer.short_hex() << " is \"" << presence.name << "\"");
                if (shows) {
                    LOG_INFO("call", peer.short_hex() << " shows " << describe_shows(presence));
                    std::lock_guard lock(publishing_);
                    for (const auto& [stream, published] : published_) published->viewers_changed();
                }
                notify(handlers_.presence, peer, presence);
            },
        .said = [this](const ChatMessage& message) { notify(handlers_.said, message); },
        .file_asked =
            [this](const PeerId& peer, const FileId& id) {
                if (files_) {
                    files_->asked(peer, id);
                } else {
                    session().no_file(peer, id);
                }
            },
        .no_file =
            [this](const PeerId& peer, const FileId& id) {
                if (files_) files_->none(peer, id);
            },
        .layer_suggested = [this](const PeerId& peer,
                                  StreamId layer) { layer_suggested(peer, layer); },
    };
}

std::shared_ptr<Call::Published> Call::published_of(StreamId stream) const {
    if (const auto it = published_.find(stream); it != published_.end()) return it->second;
    for (const auto& [id, published] : published_) {
        if (published->owns(stream)) return published;
    }
    return nullptr;
}

// ── What this side sends ────────────────────────────────────────────────────

Result<VideoPublisher*> Call::publish(std::unique_ptr<VideoSource> source,
                                      VideoPublisherConfig config) {
    return add<VideoSource, VideoPublisher>(std::move(source), std::move(config));
}

Result<SimulcastPublisher*> Call::publish(std::unique_ptr<VideoSource> source,
                                          SimulcastConfig config) {
    return add<VideoSource, SimulcastPublisher>(std::move(source), std::move(config));
}

Result<AudioPublisher*> Call::publish(std::unique_ptr<AudioSource> source,
                                      AudioPublisherConfig config) {
    return add<AudioSource, AudioPublisher>(std::move(source), std::move(config));
}

Result<DataPublisher*> Call::publish(std::unique_ptr<TsInput> input, DataPublisherConfig config) {
    return add<TsInput, DataPublisher>(std::move(input), std::move(config));
}

template <typename Source, typename Publisher, typename Config>
Result<Publisher*> Call::add(std::unique_ptr<Source> source, Config config) {
    if (!source) return fail(Errc::InvalidArgument);
    const StreamId stream = stream_of(config);
    // What this side sends, for a recording too.
    const auto recorded = [this](auto before) {
        return [this, before = std::move(before)](const StreamDescription& description,
                                                  const FrameInfo& info,
                                                  std::span<const uint8_t> payload) {
            if (before) before(description, info, payload);
            sent(description, info, payload);
        };
    };
    if constexpr (std::is_same_v<Config, SimulcastConfig>) {
        config.video.sent = recorded(std::move(config.video.sent));
    } else if constexpr (requires { config.sent; }) {
        config.sent = recorded(std::move(config.sent));
    }
    auto published = std::make_shared<PublishedAs<Source, Publisher>>(std::move(source), session(),
                                                                      std::move(config));
    const std::string label = published->label;
    const bool screen = published->screen;
    Publisher& publisher = published->publisher;
    Source& input = *published->source;
    {
        std::lock_guard lock(publishing_);
        if (published_of(stream) || !published_.try_emplace(stream, std::move(published)).second) {
            return fail(Errc::InvalidArgument);
        }
    }
    if (screen) ++screens_;
    const Result<void> started = publisher.start(input, [this, stream,
                                                         label](Result<void> outcome) {
        if (outcome) {
            LOG_INFO("call", label << " " << stream << " ended");
        } else {
            LOG_WARN("call", label << " " << stream << " failed: " << to_string(outcome.error()));
        }
        notify(handlers_.source_ended, stream, outcome);
    });
    if (!started) {
        LOG_WARN("call",
                 "cannot send " << label << " " << stream << ": " << to_string(started.error()));
        unpublish(stream);
        return fail(started.error());
    }
    LOG_INFO("call", "sending " << label << " " << stream);
    return &publisher;
}

Result<void> Call::switch_source(StreamId stream, std::unique_ptr<VideoSource> source) {
    if (!source) return fail(Errc::InvalidArgument);
    std::shared_ptr<Published> published;
    {
        std::lock_guard lock(publishing_);
        const auto it = published_.find(stream);
        if (it == published_.end()) return fail(Errc::InvalidArgument);
        published = it->second;
    }
    // Starting a source takes a moment: not under the lock the network's
    // keyframe requests and bitrates take.
    if (Result<void> switched = published->switch_source(source); !switched) {
        LOG_WARN("call", "cannot switch " << published->label << " " << stream << ": "
                                          << to_string(switched.error()));
        return switched;
    }
    LOG_INFO("call", "sending " << published->label << " " << stream << " from another source");
    return {};  // the one before goes with `source`, stopped
}

Result<void> Call::set_video_size(StreamId stream, uint32_t max_lines, bool adapt) {
    std::shared_ptr<Published> published;
    {
        std::lock_guard lock(publishing_);
        const auto it = published_.find(stream);
        if (it == published_.end()) return fail(Errc::InvalidArgument);
        published = it->second;
    }
    return published->set_size(max_lines, adapt);
}

Result<void> Call::set_video_layers(StreamId stream, size_t layers, bool fit) {
    std::shared_ptr<Published> published;
    {
        std::lock_guard lock(publishing_);
        const auto it = published_.find(stream);
        if (it == published_.end()) return fail(Errc::InvalidArgument);
        published = it->second;
    }
    return published->set_layers(layers, fit);
}

void Call::unpublish(StreamId stream) {
    std::shared_ptr<Published> published;
    {
        std::lock_guard lock(publishing_);
        const auto it = published_.find(stream);
        if (it == published_.end()) return;
        published = std::move(it->second);
        published_.erase(it);
    }
    LOG_INFO("call", "no longer sending " << published->label << " " << stream);
    if (published->screen) --screens_;
    published->stop();
}

std::vector<SentStreamStats> Call::sent_stats() const {
    std::vector<SentStreamStats> sent;
    std::lock_guard lock(publishing_);
    sent.reserve(published_.size());
    for (const auto& [stream, published] : published_) {
        published->stats(stream, media_->session(), sent);
    }
    return sent;
}

// ── Recording ───────────────────────────────────────────────────────────────

Result<void> Call::record(RecorderConfig config) {
    std::lock_guard lifecycle(recording_lifecycle_);
    if (recorder()) return fail(Errc::InvalidArgument);
    config.keyframe_needed = [this](const PeerId& peer, StreamId stream) {
        ask_keyframe(peer, stream);
    };
    Result<std::unique_ptr<Recorder>> started = Recorder::start(std::move(config));
    if (!started) {
        LOG_WARN("call", "cannot record: " << to_string(started.error()));
        return fail(started.error());
    }
    std::shared_ptr<Recorder> recording = std::move(*started);
    {
        std::lock_guard lock(recording_);
        recorder_ = recording;
    }
    if (mixer_) {
        mixer_->set_tap([recording, format = config_.playback.sound->format()](
                            std::span<const float> out, Timestamp play_time) {
            recording->heard(out, format, play_time);
        });
    }
    // The pictures begin with a keyframe: asked for now, not as they come.
    {
        std::lock_guard lock(publishing_);
        for (const auto& [stream, published] : published_) {
            if (published->screen) published->request_keyframe(0);
        }
    }
    {
        std::lock_guard lock(playing_);
        if (video_) session().request_keyframe(video_.player->peer(), video_.player->stream());
    }
    (void)tell_presence();
    return {};
}

Result<void> Call::stop_recording() {
    std::lock_guard lifecycle(recording_lifecycle_);
    std::shared_ptr<Recorder> recording;
    {
        std::lock_guard lock(recording_);
        recording = std::move(recorder_);
    }
    if (!recording) return {};
    if (mixer_) mixer_->set_tap({});
    (void)tell_presence();
    return recording->stop();
}

std::optional<RecorderStats> Call::recording() const {
    const std::shared_ptr<Recorder> recording = recorder();
    if (!recording) return std::nullopt;
    return recording->stats();
}

std::shared_ptr<Recorder> Call::recorder() const {
    std::lock_guard lock(recording_);
    return recorder_;
}

void Call::sent(const StreamDescription& description, const FrameInfo& info,
                std::span<const uint8_t> payload) {
    const std::shared_ptr<Recorder> recording = recorder();
    if (!recording) return;
    if (description.kind() == MediaKind::Video && description.label != kCameraLabel) {
        recording->picture(id(), description, info, Buffer::copy_of(payload), info.capture_time);
    } else if (description.kind() == MediaKind::Audio) {
        recording->sound(description, info, Buffer::copy_of(payload));
    }
}

void Call::ask_keyframe(const PeerId& peer, StreamId stream) {
    if (peer == id()) {
        std::lock_guard lock(publishing_);
        if (const std::shared_ptr<Published> published = published_of(stream))
            published->request_keyframe(stream);
    } else {
        session().request_keyframe(peer, stream);
    }
}

// ── What plays ──────────────────────────────────────────────────────────────

template <typename Player>
bool Call::plays(const Playing<Player>& slot, const PeerId& peer, StreamId stream) {
    if (!slot || slot.player->peer() != peer) return false;
    // Of a share in layers, the layer played and the one switched to.
    if constexpr (std::is_same_v<Player, VideoPlayer>) {
        return slot.player->takes(stream);
    } else {
        return slot.description.id == stream;
    }
}

template <typename Player>
void Call::play(Playing<Player>& slot, const PeerId& peer, const StreamDescription& description,
                std::vector<std::function<void()>>& events) {
    const CallPlayback& playback = config_.playback;
    MediaSession& media = session();
    std::unique_ptr<AudioMixer::Input> output;
    std::unique_ptr<Player> player;
    if constexpr (std::is_same_v<Player, VideoPlayer>) {
        // A camera keeps its own time; the other pictures go with the sound.
        const bool camera = description.label == kCameraLabel;
        VideoPlayer::Sink sink = camera ? playback.cameras(peer) : playback.pictures;
        if (!sink) return;
        VideoPlayerConfig video = playback.video;
        video.sync = camera ? nullptr : &sync_;
        player = std::make_unique<VideoPlayer>(media, peer, description, std::move(sink), video);
    } else if constexpr (std::is_same_v<Player, AudioPlayer>) {
        // A voice keeps its own time; the other sound goes with the pictures.
        const bool voice = description.label == kVoiceLabel;
        AudioPlayer::Observer observer;
        if (playback.heard) {
            observer = [&heard = playback.heard, peer](Timestamp capture_time,
                                                       Timestamp play_time) {
                heard(peer, capture_time, play_time);
            };
        }
        output = mixer_->input();
        if (!voice) {
            output->set_volume(share_volume_);
        } else if (const auto set = volumes_.find(peer); set != volumes_.end()) {
            output->set_volume(set->second);
        }
        player = std::make_unique<AudioPlayer>(media, peer, description, *output,
                                               AudioPlayerConfig{.sync = voice ? nullptr : &sync_},
                                               std::move(observer));
    } else {
        player = std::make_unique<DataPlayer>(media, peer, description, *playback.feed,
                                              playback.feed_config);
    }
    Result<void> started = player->start();
    if (started) {
        LOG_INFO("call", "playing " << described(description) << " of " << peer.short_hex());
        slot = {std::move(output), std::move(player), description};
        if constexpr (std::is_same_v<Player, VideoPlayer>) {
            if (&slot == &video_) ++video_players_;
        }
    } else {
        LOG_WARN("call", "cannot play " << described(description) << " of " << peer.short_hex()
                                        << ": " << to_string(started.error()));
    }
    events.push_back([this, peer, description, started] {
        notify(handlers_.playing, peer, description, started);
    });
}

void Call::announced(const PeerId& peer, const StreamDescription& description) {
    std::vector<std::function<void()>> events;
    {
        std::lock_guard lock(playing_);
        if (closing_) return;
        // A change to pictures that play: the player follows it.
        const auto member = members_.find(peer);
        for (Playing<VideoPlayer>* slot :
             {&video_, member != members_.end() ? &member->second.camera : nullptr}) {
            if (!slot || !plays(*slot, peer, description.id)) continue;
            slot->player->update(description);
            if (slot->player->stream() == description.id) slot->description = description;
            // A layer of the share played now in a codec this side does not
            // decode: another in its place, of those it does.
            if (slot == &video_ && description.simulcast != 0) {
                const Presence own = own_presence();
                if (!own.decodes.empty() && !own.decoding(description.codec)) follow_layer();
            }
            return;
        }
        // Another layer of the share played: maybe the one to play now.
        if (video_ && description.simulcast != 0 && video_.player->peer() == peer &&
            video_.description.simulcast == description.simulcast) {
            follow_layer();
            return;
        }
        offer(peer, description, events);
    }
    for (const auto& event : events) event();
}

void Call::offer(const PeerId& peer, const StreamDescription& description,
                 std::vector<std::function<void()>>& events) {
    const CallPlayback& playback = config_.playback;
    switch (description.kind()) {
        case MediaKind::Video:
            if (description.label == kCameraLabel) {
                if (!playback.cameras) return;
                // Past the most, follow_speakers() decides.
                const size_t most = playback.most_cameras;
                if (most != 0 && std::ranges::count_if(members_, [](const auto& member) {
                                     return bool(member.second.camera);
                                 }) >= ptrdiff_t(most)) {
                    return;
                }
                Member& member = members_[peer];
                if (!member.camera) play(member.camera, peer, description, events);
                if (member.empty()) members_.erase(peer);
            } else if (playback.pictures && !video_ && watches(peer)) {
                if (description.simulcast == 0) {
                    play(video_, peer, description, events);
                } else if (const std::optional<StreamDescription> layer =
                               pick_layer(peer, description.simulcast)) {
                    // A share in layers: the one this side is to play, of
                    // those offered so far.
                    play(video_, peer, *layer, events);
                }
            }
            return;
        case MediaKind::Audio:
            if (!playback.sound) return;
            if (description.label == kVoiceLabel) {
                Member& member = members_[peer];
                if (!member.voice) play(member.voice, peer, description, events);
                if (member.empty()) members_.erase(peer);
            } else if (!sound_ && watches(peer)) {
                play(sound_, peer, description, events);
            }
            return;
        case MediaKind::Data:
            if (playback.feed && !feed_ && first_of(config_, peer)) {
                play(feed_, peer, description, events);
            }
            return;
    }
}

bool Call::watches(const PeerId& peer) const {
    if (chosen_) return watched_ == peer;
    // The first offered: the pictures and the sound of one peer.
    if (video_) return video_.player->peer() == peer;
    if (sound_) return sound_.player->peer() == peer;
    return first_of(config_, peer);
}

void Call::watch(std::optional<PeerId> peer) {
    // Stopped outside the lock, as in the destructor.
    Playing<VideoPlayer> video;
    Playing<AudioPlayer> sound;
    std::vector<std::pair<PeerId, StreamDescription>> ended;
    {
        std::lock_guard lock(playing_);
        if (closing_) return;
        chosen_ = true;
        watched_ = std::move(peer);
        LOG_INFO("call", "watching " << (watched_ ? watched_->short_hex() : std::string("nobody")));
        if (video_ && !watches(video_.player->peer())) {
            ended.emplace_back(video_.player->peer(), video_.description);
            video = std::move(video_);
        }
        if (sound_ && !watches(sound_.player->peer())) {
            ended.emplace_back(sound_.player->peer(), sound_.description);
            sound = std::move(sound_);
        }
    }
    video.reset();
    sound.reset();
    for (const auto& [from, description] : ended) {
        log_ended(from, description);
        notify(handlers_.ended, from, description);
        leave_together(from);
    }
    if (!ended.empty()) sync_.forget();
    play_watched();
}

void Call::play_watched() {
    std::vector<std::function<void()>> events;
    {
        std::lock_guard lock(playing_);
        if (closing_) return;
        for (const OfferedStream& offered : session().offered()) {
            const StreamDescription& description = offered.description;
            // Voices, cameras and a feed play whoever is watched.
            if (description.kind() == MediaKind::Data || description.label == kVoiceLabel ||
                description.label == kCameraLabel) {
                continue;
            }
            offer(offered.peer, description, events);
        }
    }
    for (const auto& event : events) event();
}

void Call::follow_speakers() {
    // Stopped outside the lock, as in the destructor.
    std::vector<Playing<VideoPlayer>> stopped;
    std::vector<std::pair<PeerId, StreamDescription>> ended;
    std::vector<std::function<void()>> events;
    {
        std::lock_guard lock(playing_);
        if (closing_) return;
        std::vector<OfferedStream> cameras = session().offered();
        std::erase_if(cameras, [](const OfferedStream& offered) {
            return offered.description.kind() != MediaKind::Video ||
                   offered.description.label != kCameraLabel;
        });
        std::sort(cameras.begin(), cameras.end(),
                  [](const OfferedStream& a, const OfferedStream& b) { return a.peer < b.peer; });
        std::vector<CameraOffer> offers;
        offers.reserve(cameras.size());
        for (const OfferedStream& offered : cameras) {
            CameraOffer& offer = offers.emplace_back(CameraOffer{.peer = offered.peer});
            const auto member = members_.find(offered.peer);
            if (member == members_.end()) continue;
            offer.shown = bool(member->second.camera);
            if (member->second.voice) offer.spoke = member->second.voice.player->stats().heard;
        }
        const std::vector<PeerId> chosen = choose_cameras(offers, config_.playback.most_cameras);
        const auto is_chosen = [&](const PeerId& peer) {
            return std::ranges::find(chosen, peer) != chosen.end();
        };
        for (auto it = members_.begin(); it != members_.end();) {
            Playing<VideoPlayer>& camera = it->second.camera;
            if (camera && !is_chosen(it->first)) {
                ended.emplace_back(it->first, camera.description);
                stopped.push_back(std::move(camera));
            }
            it = it->second.empty() ? members_.erase(it) : std::next(it);
        }
        for (const OfferedStream& offered : cameras) {
            if (!is_chosen(offered.peer)) continue;
            Member& member = members_[offered.peer];
            if (!member.camera) play(member.camera, offered.peer, offered.description, events);
            if (member.empty()) members_.erase(offered.peer);
        }
    }
    for (Playing<VideoPlayer>& camera : stopped) camera.reset();
    for (const auto& [peer, description] : ended) {
        log_ended(peer, description);
        notify(handlers_.ended, peer, description);
    }
    for (const auto& event : events) event();
}

void Call::withdrawn(const PeerId& peer, StreamId stream) {
    // Stopped outside the lock, as in the destructor.
    Playing<VideoPlayer> video;
    Playing<AudioPlayer> sound;
    std::unique_ptr<DataPlayer> replaced;  ///< the feed that ended before, done or not
    std::optional<StreamDescription> ended;
    bool watched = false;  ///< what ended was the watched pictures or sound
    {
        std::lock_guard lock(playing_);
        // What it said to play goes with that layer — as its share ends, or
        // it leaves: a share later of the same ids is another.
        if (const auto said = suggested_.find(peer);
            said != suggested_.end() && said->second == stream)
            suggested_.erase(said);
        if (plays(video_, peer, stream) && video_.description.simulcast != 0) {
            // A layer of the share played, or the one switched to: of those
            // it offers still, the one to play — from its first keyframe, or
            // the one played playing on. None left: the share ended.
            if (const std::optional<StreamDescription> layer =
                    pick_layer(peer, video_.description.simulcast, stream)) {
                const std::optional<StreamId> next = video_.player->switching_to();
                if (layer->id != next.value_or(video_.player->stream())) {
                    LOG_INFO("call", "layer " << stream << " of " << peer.short_hex()
                                              << " withdrawn: " << described(*layer)
                                              << " in its place");
                }
                video_.player->switch_to(*layer);
                return;
            }
        }
        if (plays(video_, peer, stream)) {
            ended = video_.description;
            video = std::move(video_);
            watched = true;
        } else if (plays(sound_, peer, stream)) {
            ended = sound_.description;
            sound = std::move(sound_);
            watched = true;
        } else if (plays(feed_, peer, stream)) {
            ended = feed_.description;
            // What it holds is still to be written out, each at its time.
            feed_.player->finish();
            replaced = std::exchange(ended_feed_, std::move(feed_.player));
        } else if (const auto it = members_.find(peer); it != members_.end()) {
            Member& member = it->second;
            if (plays(member.camera, peer, stream)) {
                ended = member.camera.description;
                video = std::move(member.camera);
            } else if (plays(member.voice, peer, stream)) {
                ended = member.voice.description;
                sound = std::move(member.voice);
            }
            if (member.empty()) members_.erase(it);
        }
    }
    video.reset();
    sound.reset();
    replaced.reset();
    if (ended) {
        log_ended(peer, *ended);
        notify(handlers_.ended, peer, *ended);
    }
    if (watched) {
        leave_together(peer);
        sync_.forget();  // for whoever's next
        play_watched();
    }
}

void Call::received(const PeerId& peer, EncodedFrame frame) {
    std::unique_lock lock(playing_);
    const StreamId stream = frame.info.stream;
    if (plays(video_, peer, stream)) {
        const FrameInfo info = frame.info;
        const Buffer payload = frame.payload;
        video_.player->push(std::move(frame));
        // Of a share in layers, the one played: this frame's, if it was the
        // first of the one switched to.
        if (video_.player->stream() != stream) return;  // the one switched to, still to come
        if (video_.description.id != stream) video_.description = video_.player->description();
        // Recorded where this side shares nothing, as they will be shown:
        // when the sound captured with them is heard.
        if (const std::shared_ptr<Recorder> recording = recorder(); recording && screens_ == 0) {
            const std::optional<Duration> shown = sync_.shown_after();
            recording->picture(peer, video_.description, info, payload,
                               shown ? info.capture_time + *shown : SteadyClock::instance().now());
        }
        keep_together(peer);
        // Now and then, how fast the decoder is.
        const Timestamp now = SteadyClock::instance().now();
        if (now - measured_at_.load() >= kMeasureEvery) {
            measured_at_ = now;
            const VideoPlayerStats stats = video_.player->stats();
            const StreamDescription layer = video_.description;
            const uint64_t player = video_players_;
            lock.unlock();
            measure_decoder(stats, layer, player, now);
        }
    } else if (plays(sound_, peer, stream)) {
        sound_.player->push(std::move(frame));
        keep_together(peer);
    } else if (plays(feed_, peer, stream)) {
        feed_.player->push(std::move(frame));
    } else if (const auto it = members_.find(peer); it != members_.end()) {
        Member& member = it->second;
        if (plays(member.voice, peer, stream)) {
            member.voice.player->push(std::move(frame));
        } else if (plays(member.camera, peer, stream)) {
            member.camera.player->push(std::move(frame));
        }
    }
}

void Call::keep_together(const PeerId& peer) {
    if (!config_.playback.together) return;
    const Timestamp now = SteadyClock::instance().now();
    if (now - together_at_ < kTogetherEvery) return;
    together_at_ = now;
    MediaSession& media = session();
    if (const std::optional<Duration> need = sync_.need()) media.set_playout_need(peer, *need);
    sync_.play_together(media.common_playout(peer));
}

void Call::leave_together(const PeerId& peer) {
    if (config_.playback.together) session().set_playout_need(peer, std::nullopt);
}

std::optional<StreamDescription> Call::pick_layer(const PeerId& peer, StreamId share,
                                                  std::optional<StreamId> without) {
    std::vector<StreamDescription> layers;
    for (OfferedStream& offered : session().offered()) {
        const StreamDescription& d = offered.description;
        if (offered.peer == peer && d.simulcast == share && d.kind() == MediaKind::Video &&
            d.id != without)
            layers.push_back(std::move(offered.description));
    }
    if (layers.empty()) return std::nullopt;
    const Presence own = own_presence();
    // The one it said, if this side decodes it.
    if (const auto said = suggested_.find(peer); said != suggested_.end()) {
        const auto layer = std::ranges::find(layers, said->second, &StreamDescription::id);
        if (layer != layers.end() && (own.decodes.empty() || own.decoding(layer->codec)))
            return *layer;
    }
    // What this side takes, as the sender would plan it.
    const ViewerReach reach = reach_among(own, layers);
    const std::optional<size_t> chosen = choose_layer(reach, own, layers);
    return layers[chosen.value_or(0)];
}

void Call::follow_layer(std::optional<StreamId> without) {
    if (!video_ || video_.description.simulcast == 0) return;
    const PeerId peer = video_.player->peer();
    const std::optional<StreamDescription> layer =
        pick_layer(peer, video_.description.simulcast, without);
    if (!layer) return;
    const std::optional<StreamId> next = video_.player->switching_to();
    if (layer->id == next.value_or(video_.player->stream())) return;
    const auto said = suggested_.find(peer);
    LOG_INFO("call", "playing " << described(*layer) << " of " << peer.short_hex()
                                << " in place of layer " << video_.player->stream()
                                << (said != suggested_.end() && said->second == layer->id
                                        ? ", as it said"
                                        : ", as this side takes"));
    video_.player->switch_to(*layer);
}

void Call::layer_suggested(const PeerId& peer, StreamId layer) {
    std::lock_guard lock(playing_);
    if (closing_) return;
    suggested_[peer] = layer;
    if (video_ && video_.player->peer() == peer) follow_layer();
}

void Call::measure_decoder(const VideoPlayerStats& stats, const StreamDescription& layer,
                           uint64_t player, Timestamp now) {
    std::unique_lock measuring(measuring_);
    const Duration over = now - std::exchange(looked_at_, now);
    // Counts of other pictures — another player's, another layer's, in
    // another codec or at another size — are no start for these: their first
    // look. Mixed, they would judge these by what the others took.
    const MeasuredPictures these{.player = player,
                                 .layer = stats.layer,
                                 .codec = layer.codec,
                                 .width = stats.width,
                                 .height = stats.height};
    const bool same_pictures = std::exchange(measured_pictures_, these) == these;
    const uint64_t pictures = stats.pictures - std::exchange(measured_frames_, stats.pictures);
    const Duration decoding =
        stats.decode_time - std::exchange(measured_decoding_, stats.decode_time);
    const bool fell_behind =
        stats.fell_behind != std::exchange(measured_fell_behind_, stats.fell_behind);
    if (!same_pictures || over <= Duration::zero() || over > 4 * kMeasureEvery) {
        return;  // the first look at these pictures, or after a pause
    }
    const DecoderSpeed::Look look{.width = stats.width,
                                  .height = stats.height,
                                  .over = over,
                                  .pictures = pictures,
                                  .decoding = decoding,
                                  .slow = stats.slow_decode_time,
                                  .fell_behind = fell_behind};
    uint32_t said = 0;
    uint32_t told = 0;
    {
        std::lock_guard lock(presence_mutex_);
        const auto decoder = std::ranges::find(decodes_, layer.codec, &VideoDecoding::codec);
        if (decoder == decodes_.end() || decoder->hardware) return;
        said = decoder->mpixels;
        const std::optional<uint32_t> speed = speeds_[layer.codec].look(look, said, now);
        if (!speed) return;
        told = *speed;
        decoder->mpixels = told;
        if (std::ranges::find(measured_, layer.codec) == measured_.end())
            measured_.push_back(layer.codec);
    }
    measuring.unlock();
    const double seconds = std::chrono::duration<double>(over).count();
    LOG_INFO(
        "call",
        "decoding " << to_string(layer.codec) << " at " << told << " Mpx/s, told (" << stats.decoder
                    << ", " << stats.width << "x" << stats.height << " at "
                    << std::lround(double(pictures) / seconds) << "/s, busy "
                    << std::lround(100 * std::chrono::duration<double>(decoding).count() / seconds)
                    << "% of the time, 9 in 10 in "
                    << std::chrono::duration_cast<std::chrono::microseconds>(stats.slow_decode_time)
                               .count() /
                           1000.0
                    << " ms or less" << (fell_behind ? ", fell behind" : "") << "; said " << said
                    << ")");
    (void)tell_presence();
}

std::optional<ReceivedVideoStats> Call::video_stats() const {
    std::lock_guard lock(playing_);
    std::optional<ReceivedVideoStats> stats = stats_of(video_);
    if (stats) stats->layer = played_layer();
    return stats;
}

std::optional<PlayedLayer> Call::played_layer() const {
    if (!video_ || video_.description.simulcast == 0) return std::nullopt;
    const PeerId peer = video_.player->peer();
    const StreamId played = video_.player->stream();
    std::vector<StreamDescription> layers;
    for (OfferedStream& offered : media_->session().offered()) {
        if (offered.peer == peer && offered.description.simulcast == video_.description.simulcast &&
            offered.description.kind() == MediaKind::Video)
            layers.push_back(std::move(offered.description));
    }
    if (std::ranges::find(layers, played, &StreamDescription::id) == layers.end())
        return std::nullopt;
    std::ranges::stable_sort(layers, std::ranges::greater{}, &lines_of);

    PlayedLayer layer;
    for (size_t i = 0; i < layers.size(); ++i) {
        layer.offered.push_back({layers[i].codec, lines_of(layers[i])});
        if (layers[i].id == played) layer.played = i;
    }
    const auto said = suggested_.find(peer);
    layer.said = said != suggested_.end() && said->second == played;
    const Presence own = own_presence();
    layer.takes = reach_among(own, layers);
    layer.screen_lines = own.screen_lines;
    const Codec codec = layers[layer.played].codec;
    if (const VideoDecoding* decoding = own.decoding(codec)) layer.decoding = *decoding;
    std::lock_guard lock(presence_mutex_);
    layer.measured = std::ranges::find(measured_, codec) != measured_.end();
    return layer;
}

std::map<PeerId, ReceivedVideoStats> Call::camera_stats() const {
    std::map<PeerId, ReceivedVideoStats> cameras;
    std::lock_guard lock(playing_);
    for (const auto& [peer, member] : members_) {
        if (std::optional<ReceivedVideoStats> camera = stats_of(member.camera)) {
            cameras.emplace(peer, std::move(*camera));
        }
    }
    return cameras;
}

std::optional<ReceivedVideoStats> Call::stats_of(const Playing<VideoPlayer>& slot) const {
    if (!slot) return std::nullopt;
    // The stream's counts of the layer the player's say: switched between
    // the two, they would be of two layers. Counted from when it took it.
    VideoPlayerStats player = slot.player->stats();
    const std::optional<IncomingStreamStats> stream = slot.player->stream_stats(player.layer);
    if (!stream) return std::nullopt;
    return ReceivedVideoStats{slot.player->peer(), std::move(player), *stream};
}

std::optional<AudioPlayerStats> Call::sound_stats() const {
    std::lock_guard lock(playing_);
    if (!sound_) return std::nullopt;
    return sound_.player->stats();
}

void Call::set_volume(const PeerId& peer, float volume) {
    volume = volume > 0.0f ? volume : 0.0f;  // as the mixer takes it, NaN 0
    std::lock_guard lock(playing_);
    if (volume == 1.0f) {
        volumes_.erase(peer);
    } else {
        volumes_[peer] = volume;
    }
    const auto member = members_.find(peer);
    if (member != members_.end() && member->second.voice) {
        member->second.voice.output->set_volume(volume);
    }
}

float Call::volume(const PeerId& peer) const {
    std::lock_guard lock(playing_);
    const auto set = volumes_.find(peer);
    return set != volumes_.end() ? set->second : 1.0f;
}

void Call::set_share_volume(float volume) {
    volume = volume > 0.0f ? volume : 0.0f;  // as the mixer takes it, NaN 0
    std::lock_guard lock(playing_);
    share_volume_ = volume;
    if (sound_) sound_.output->set_volume(volume);
}

float Call::share_volume() const {
    std::lock_guard lock(playing_);
    return share_volume_;
}

std::vector<PeerId> Call::speaking(Duration hold) const {
    const Timestamp now = SteadyClock::instance().now();
    std::vector<PeerId> speaking;
    std::lock_guard lock(playing_);
    for (const auto& [peer, member] : members_) {
        if (!member.voice) continue;
        const std::optional<Timestamp> heard = member.voice.player->stats().heard;
        if (heard && now - *heard < hold) speaking.push_back(peer);
    }
    return speaking;
}

std::vector<PeerId> Call::cameras() const {
    std::vector<PeerId> peers;
    std::lock_guard lock(playing_);
    for (const auto& [peer, member] : members_) {
        if (member.camera) peers.push_back(peer);
    }
    return peers;
}

std::map<PeerId, AudioPlayerStats> Call::voice_stats() const {
    std::map<PeerId, AudioPlayerStats> voices;
    std::lock_guard lock(playing_);
    for (const auto& [peer, member] : members_) {
        if (member.voice) voices.emplace(peer, member.voice.player->stats());
    }
    return voices;
}

std::optional<DataPlayerStats> Call::feed_stats() const {
    std::lock_guard lock(playing_);
    const DataPlayer* feed = feed_ ? feed_.player.get() : ended_feed_.get();
    if (!feed) return std::nullopt;
    return feed->stats();
}

PlayoutClockStats Call::sync_stats() const { return sync_.stats(); }

}  // namespace ratcast
