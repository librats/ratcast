#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/server/server.h"
#include "ratcast/session/media_service.h"

#include "librats/node/node.h"
#include "librats/subsystems/hole_punch.h"
#include "librats/subsystems/relay.h"
#include "librats/subsystems/rendezvous.h"

namespace ratcast {
namespace {

using namespace std::chrono_literals;

constexpr const char* kProtocol = "ratcast-test/server";

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds timeout = 15s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

ServerConfig server_config() {
    ServerConfig config;
    config.port = 0;
    config.bind_address = "127.0.0.1";
    config.protocol = kProtocol;
    return config;
}

std::unique_ptr<Server> start_server(const ServerConfig& config = server_config()) {
    auto server = Server::start(config);
    return server ? std::move(*server) : nullptr;
}

/// A node as far as the server is concerned: met under `keys` through the
/// server at `port` (none: not met), punching and relayed as a call is.
std::unique_ptr<librats::Node> call_node(const std::vector<std::string>& keys, uint16_t port) {
    librats::NodeConfig config;
    config.bind_address = "127.0.0.1";
    config.protocol = kProtocol;
    auto node = std::make_unique<librats::Node>(config);
    if (!keys.empty()) {
        librats::Rendezvous::Config meeting;
        meeting.keys = keys;
        meeting.servers = {librats::HostAddress{"127.0.0.1", port}};
        node->add_subsystem(std::make_unique<librats::Rendezvous>(meeting));
    }
    node->add_subsystem(std::make_unique<librats::HolePunch>());
    node->add_subsystem(std::make_unique<librats::Relay>());
    return node;
}

std::unique_ptr<librats::Node> call_node(const std::string& key, uint16_t port) {
    return call_node(key.empty() ? std::vector<std::string>{} : std::vector{key}, port);
}

std::optional<librats::TransportKind> transport_to(librats::Node& node, const PeerId& peer) {
    for (const librats::PeerInfo& info : node.peers())
        if (info.id == peer) return info.transport;
    return std::nullopt;
}

TEST(Server, CallsOfOneRoomMeetThroughIt) {
    const auto server = start_server();
    ASSERT_TRUE(server);
    auto a = call_node("ratcast/stream/room", server->port());
    auto b = call_node("ratcast/stream/room", server->port());
    ASSERT_TRUE(a->start() && b->start());

    EXPECT_TRUE(wait_for([&] { return a->peer(b->local_id()) && b->peer(a->local_id()); }));
    EXPECT_EQ(transport_to(*a, b->local_id()), librats::TransportKind::Udp) << "not direct";
    EXPECT_TRUE(wait_for([&] {
        const ServerStats stats = server->stats();
        return stats.peers == 2 && stats.registrations == 2;
    }));
    EXPECT_EQ(server->stats().relayed, 0u);
    b->stop();
    a->stop();
}

// Two it holds that cannot reach each other otherwise are carried, the
// connection end to end.
TEST(Server, CarriesAConnectionBetweenTwoItHolds) {
    const auto server = start_server();
    ASSERT_TRUE(server);
    auto a = call_node("", 0);
    auto b = call_node("", 0);
    ASSERT_TRUE(a->start() && b->start());
    a->connect("127.0.0.1", server->port());
    b->connect("127.0.0.1", server->port());
    ASSERT_TRUE(wait_for([&] { return server->stats().peers == 2; }));

    auto* relay = a->services().get<librats::RelayService>();
    ASSERT_NE(relay, nullptr);
    ASSERT_TRUE(wait_for([&] { return relay->serves(server->id()); }));
    ASSERT_TRUE(relay->connect_via_relay(b->local_id()));
    EXPECT_TRUE(wait_for([&] { return a->peer(b->local_id()).has_value(); }));
    // Carried at first: a punch over the circuit may replace it since.
    EXPECT_TRUE(wait_for([&] { return server->stats().relayed_bytes > 0; }));
    b->stop();
    a->stop();
}

/// A call's node with a media session, relayed by the server where asked.
struct MediaNode {
    explicit MediaNode(SessionHandlers handlers = {}) {
        librats::NodeConfig config;
        config.bind_address = "127.0.0.1";
        config.protocol = kProtocol;
        node = std::make_unique<librats::Node>(config);
        media = node->add_subsystem(std::make_unique<MediaService>(std::move(handlers)));
        // No HolePunch: a connection the server carries stays so.
        relay = node->add_subsystem(std::make_unique<librats::Relay>());
    }
    ~MediaNode() { node->stop(); }

    std::unique_ptr<librats::Node> node;
    MediaService* media = nullptr;
    librats::Relay* relay = nullptr;
};

// Viewers whose connections the server carries get the share through its
// forwarder: one copy from the sender for all of them.
TEST(Server, ForwardsAShareToTheViewersItCarries) {
    const auto server = start_server();
    ASSERT_TRUE(server);
    std::atomic<int> pictures{0};
    MediaNode sender;
    MediaNode a({.frame_received = [&](const PeerId&, EncodedFrame) { ++pictures; }});
    MediaNode b({.frame_received = [&](const PeerId&, EncodedFrame) { ++pictures; }});
    for (MediaNode* n : {&sender, &a, &b}) {
        ASSERT_TRUE(n->node->start());
        n->node->connect("127.0.0.1", server->port());
    }
    ASSERT_TRUE(wait_for([&] { return server->stats().peers == 3; }));
    const PeerId& from = sender.node->local_id();
    for (MediaNode* viewer : {&a, &b}) {
        ASSERT_TRUE(wait_for([&] { return viewer->relay->serves(server->id()); }));
        ASSERT_TRUE(viewer->relay->connect_via_relay(from));
        ASSERT_TRUE(wait_for([&] { return transport_to(*viewer->node, from).has_value(); }));
        ASSERT_EQ(transport_to(*viewer->node, from), librats::TransportKind::Relay);
    }

    StreamDescription screen;
    screen.id = 1;
    screen.codec = Codec::AV1;
    screen.format = VideoFormat{640, 360, 30, 1};
    screen.lifetime = std::chrono::milliseconds(200);
    screen.label = "screen";
    MediaSession& sending = sender.media->session();
    ASSERT_TRUE(sending.add_stream(screen, BitrateLimits{250'000, 1'000'000, 2'000'000}));
    for (MediaNode* viewer : {&a, &b}) {
        MediaSession& session = viewer->media->session();
        ASSERT_TRUE(wait_for([&] { return !session.offered().empty(); }));
        ASSERT_TRUE(session.subscribe(from, 1));
    }
    ASSERT_TRUE(wait_for([&] { return sending.outgoing_stats(1)->relayed == 2; }));

    for (FrameNumber n = 0; pictures < 20 && n < 300; ++n) {
        FrameInfo info;
        info.number = n;
        info.keyframe = n % 30 == 0;
        if (!info.keyframe) info.references = {n - 1};
        info.capture_time = SteadyClock::instance().now();
        MutableBuffer payload = allocate_frame_payload(2000);
        payload.append(2000);
        ASSERT_TRUE(sending.send_frame(1, info, std::move(payload)));
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    EXPECT_GE(pictures.load(), 20);
    // Sealed end to end: the viewers opened what the server could not.
    for (MediaNode* viewer : {&a, &b}) {
        const auto stream = viewer->media->session().incoming_stats(from, 1);
        EXPECT_GT(stream->opened, 0u);
        EXPECT_EQ(stream->unopened, 0u);
    }
    const OutgoingStreamStats sent = *sending.outgoing_stats(1);
    EXPECT_EQ(sent.subscribers, 2u);
    // One copy a frame, to the server.
    EXPECT_LE(sent.messages, sent.frames);
    const ServerStats stats = server->stats();
    EXPECT_EQ(stats.forwarded, 1u);
    EXPECT_EQ(stats.forwarded_to, 2u);
    EXPECT_GT(stats.forwarded_bytes, 0u);
}

namespace {

/// The key of a network of the tests' own.
const ServerListSigner& network_key() {
    static const ServerListSigner signer = ServerListSigner::generate();
    return signer;
}

std::string server_line(const Server& server) {
    return "server " + server.id().to_hex() + " here 127.0.0.1:" + std::to_string(server.port()) +
           "\n";
}

std::string signed_list(const std::vector<const Server*>& servers, uint32_t version) {
    std::string text = "ratcast servers\n";
    for (const Server* server : servers) text += server_line(*server);
    return *network_key().sign(text, version);
}

ServerConfig network_config() {
    ServerConfig config = server_config();
    config.list = {.keys = {network_key().key()}};
    return config;
}

}  // namespace

// A list put on one server makes a network of those it names: the others are
// told of it as it reaches them, each knows what is registered with any, and
// two calls that reach a server each meet.
TEST(Server, ServersOfOneListAreOneNetwork) {
    const auto first = start_server(network_config());
    const auto second = start_server(network_config());
    const auto third = start_server(network_config());
    ASSERT_TRUE(first && second && third);
    EXPECT_FALSE(first->listed());

    // Each of the first two is given the list by hand; the third has it from
    // them, as they find it.
    const std::string list = signed_list({first.get(), second.get(), third.get()}, 1);
    EXPECT_TRUE(first->offer_list(list));
    EXPECT_FALSE(first->offer_list(list)) << "no newer than it has";
    EXPECT_TRUE(wait_for([&] {
        return first->stats().servers == 2 && second->stats().servers == 2 &&
               third->stats().servers == 2;
    }));
    EXPECT_TRUE(third->listed());
    EXPECT_EQ(third->stats().list, 1u);
    EXPECT_EQ(third->list_version(), 1u);
    const std::vector<Neighbour> others = third->neighbours();
    ASSERT_EQ(others.size(), 2u) << "itself is none";
    EXPECT_EQ(others[0].id, first->id());
    EXPECT_EQ(others[0].name, "127.0.0.1:" + std::to_string(first->port()));
    EXPECT_EQ(others[0].region, "here");
    EXPECT_TRUE(others[0].connected && others[1].connected);

    auto a = call_node("ratcast/stream/room", first->port());
    auto b = call_node("ratcast/stream/room", second->port());
    ASSERT_TRUE(a->start() && b->start());
    EXPECT_TRUE(wait_for([&] { return a->peer(b->local_id()) && b->peer(a->local_id()); }));
    EXPECT_TRUE(wait_for([&] { return third->stats().shared == 2 && first->stats().shared == 1; }));
    b->stop();
    a->stop();

    // One taken out is let go of by the rest.
    EXPECT_TRUE(second->offer_list(signed_list({first.get(), second.get()}, 2)));
    EXPECT_TRUE(wait_for([&] {
        return first->stats().list == 2 && first->stats().servers == 1 &&
               second->stats().servers == 1;
    }));
}

// A device with the app open is counted once in the network, wherever it is, and
// a room's node not at all; and which server is gone is said by name.
TEST(Server, CountsDevicesAndSaysWhichServerIsGone) {
    const auto first = start_server(network_config());
    auto second = start_server(network_config());
    ASSERT_TRUE(first && second);
    const std::string list = signed_list({first.get(), second.get()}, 1);
    ASSERT_TRUE(first->offer_list(list));
    ASSERT_TRUE(
        wait_for([&] { return first->stats().servers == 1 && second->stats().servers == 1; }));

    auto device = call_node(std::vector<std::string>{"link", "presence"}, second->port());
    auto room = call_node("room", second->port());
    ASSERT_TRUE(device->start() && room->start());
    EXPECT_TRUE(wait_for([&] { return first->stats().shared == 3; }));
    EXPECT_EQ(first->stats().devices, 0u);
    EXPECT_EQ(first->stats().devices_in_network, 1u);
    EXPECT_EQ(second->stats().devices, 1u);
    EXPECT_EQ(second->stats().devices_in_network, 1u);
    room->stop();
    device->stop();

    const PeerId gone = second->id();
    second.reset();
    EXPECT_TRUE(wait_for([&] {
        const std::vector<Neighbour> others = first->neighbours();
        return others.size() == 1 && others[0].id == gone && !others[0].connected;
    }));
}

// One that is not in its list — of one's own, from the project's sources — keeps
// to itself: it goes to none of those servers, and tells them of nobody.
TEST(Server, AServerNotInItsListKeepsToItself) {
    const auto listed = start_server(network_config());
    ASSERT_TRUE(listed);
    const std::string list = signed_list({listed.get()}, 1);
    ASSERT_TRUE(listed->offer_list(list));
    ServerConfig config = network_config();
    config.list.list = list;  // the build's
    const auto own = start_server(config);
    ASSERT_TRUE(own);
    EXPECT_EQ(own->stats().list, 1u);
    EXPECT_FALSE(own->listed());

    auto a = call_node("room", own->port());
    ASSERT_TRUE(a->start());
    ASSERT_TRUE(wait_for([&] { return own->stats().registrations == 1; }));
    std::this_thread::sleep_for(500ms);
    EXPECT_EQ(own->stats().peers, 1u) << "the call alone";
    EXPECT_EQ(listed->stats().peers, 0u);
    EXPECT_EQ(listed->stats().shared, 0u);
    a->stop();
}

// A list of another key, or an older one, changes nothing.
TEST(Server, OnlyANewerListOfItsKeyIsTaken) {
    const auto server = start_server(network_config());
    ASSERT_TRUE(server);
    const std::string text = "ratcast servers\n" + server_line(*server);
    EXPECT_FALSE(server->offer_list(*ServerListSigner::generate().sign(text, 9)));
    EXPECT_FALSE(server->offer_list(text)) << "signed by nobody";
    EXPECT_TRUE(server->offer_list(signed_list({server.get()}, 5)));
    EXPECT_FALSE(server->offer_list(signed_list({server.get()}, 4)));
    EXPECT_EQ(server->stats().list, 5u);
}

// Held to its limits, it says what it turned down for each: a server that is
// full is otherwise a friend who looks offline.
TEST(Server, CountsWhatItsLimitsTurnDown) {
    ServerConfig config = server_config();
    config.max_keys = 1;
    config.max_peers = 2;
    const auto server = start_server(config);
    ASSERT_TRUE(server);
    auto a = call_node("room", server->port());
    ASSERT_TRUE(a->start());
    ASSERT_TRUE(wait_for([&] { return server->stats().registrations == 1; }));
    EXPECT_EQ(server->stats().refused, ServerStats::Refused{});

    auto b = call_node("another room", server->port());
    ASSERT_TRUE(b->start());
    EXPECT_TRUE(wait_for([&] { return server->stats().refused.registrations > 0; }));
    EXPECT_EQ(server->stats().keys, 1u);
    EXPECT_EQ(server->stats().refused.peers, 0u);

    auto c = call_node("room", server->port());
    ASSERT_TRUE(c->start());
    EXPECT_TRUE(wait_for([&] { return server->stats().refused.peers > 0; }));
    EXPECT_EQ(server->stats().peers, 2u);
    c->stop();
    b->stop();
    a->stop();
}

TEST(Server, APortTakenIsUnavailable) {
    const auto first = start_server();
    ASSERT_TRUE(first);
    ServerConfig config;
    config.port = first->port();
    config.bind_address = "127.0.0.1";
    config.protocol = kProtocol;
    const auto second = Server::start(config);
    ASSERT_FALSE(second);
    EXPECT_EQ(second.error(), Errc::Unavailable);
}

}  // namespace
}  // namespace ratcast
