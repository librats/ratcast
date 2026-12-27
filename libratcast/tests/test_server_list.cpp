#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/servers/server_list.h"
#include "ratcast/servers/server_list_store.h"

#include "librats/node/node.h"

namespace ratcast {
namespace {

using namespace std::chrono_literals;
using librats::HostAddress;

const std::string kIdOne(64, 'a');
const std::string kIdTwo(64, 'b');
const std::string kPlain =
    "ratcast servers\n"
    "# ours\n"
    "server " +
    kIdOne +
    " eu s1.example.org 203.0.113.5 [2001:db8::5]:7800  # the first\n"
    "note something a later version says\n"
    "server " +
    kIdTwo + " us 198.51.100.7:7701\n";

const ServerListSigner& signer() {
    static const ServerListSigner one = ServerListSigner::generate();
    return one;
}
std::string signed_as(uint32_t version) { return *signer().sign(kPlain, version); }
std::vector<ServerListKey> keys() { return {signer().key()}; }

TEST(ServerList, SaysWhichServersThereAreAndWhere) {
    const Result<ServerList> list = ServerList::read(signed_as(3), keys());
    ASSERT_TRUE(list);
    EXPECT_EQ(list->version, 3u);
    ASSERT_EQ(list->servers.size(), 2u);
    EXPECT_EQ(list->servers[0].id.to_hex(), kIdOne);
    EXPECT_EQ(list->servers[0].region, "eu");
    EXPECT_EQ(list->servers[0].at,
              (std::vector<HostAddress>{
                  {"s1.example.org", 7700}, {"203.0.113.5", 7700}, {"2001:db8::5", 7800}}));
    EXPECT_EQ(list->servers[1].at, (std::vector<HostAddress>{{"198.51.100.7", 7701}}));
    EXPECT_EQ(list->network().size(), 2u);
    // What it keeps to tell others reads the same again.
    EXPECT_EQ(ServerList::read(list->text, keys())->servers, list->servers);
}

TEST(ServerList, OnlyWhatOneOfTheKeysSignedIsRead) {
    const std::string text = signed_as(3);
    const ServerListKey other = ServerListSigner::generate().key();
    EXPECT_FALSE(ServerList::read(text, std::vector{other}));
    EXPECT_FALSE(ServerList::read(text, {}));
    EXPECT_TRUE(ServerList::read(text, std::vector{other, signer().key()})) << "the reserve key's";
    EXPECT_FALSE(ServerList::read(kPlain, keys())) << "not signed";
    for (const size_t at :
         {text.find("203"), text.find("version 3") + 8, text.find("signature") + 12}) {
        std::string altered = text;
        altered[at] = altered[at] == '1' ? '2' : '1';
        EXPECT_FALSE(ServerList::read(altered, keys())) << "altered at " << at;
    }
    EXPECT_FALSE(ServerList::read(text + "server " + kIdOne + " eu evil.example.org\n", keys()))
        << "a line after the signature";
}

// A checkout on Windows ends lines in two characters: the same list.
TEST(ServerList, LineEndsAreNotPartOfWhatIsSigned) {
    std::string text;
    for (const char c : signed_as(3)) text += c == '\n' ? std::string("\r\n") : std::string(1, c);
    EXPECT_TRUE(ServerList::read(text, keys()));
    EXPECT_TRUE(signer().sign(text, 4)) << "signed again there";
}

TEST(ServerList, SignedAgainItIsTheNextVersion) {
    const std::string first = signed_as(1);
    const Result<std::string> second = signer().sign(first, 2);
    ASSERT_TRUE(second);
    EXPECT_EQ(ServerList::read(*second, keys())->version, 2u);
    EXPECT_NE(second->find("# ours"), std::string::npos) << "what is for people was lost";
}

TEST(ServerList, WhatIsNoListIsNotSigned) {
    const std::string server = "server " + kIdOne + " eu s1.example.org\n";
    for (const std::string& bad : std::vector<std::string>{
             "", "ratcast servers", server, "something else\n" + server,
             "ratcast servers\nserver nonsense eu host\n",
             "ratcast servers\nserver " + kIdOne + " eu\n",
             "ratcast servers\nserver " + kIdOne + " eu ho/st\n",
             "ratcast servers\n" + server + server, "ratcast servers\n" + std::string(20'000, '#')})
        EXPECT_FALSE(signer().sign(bad, 1)) << bad.substr(0, 60);
}

TEST(ServerList, KeysAreWrittenAndReadBack) {
    const auto again = ServerListSigner::from_hex(signer().to_hex());
    ASSERT_TRUE(again);
    EXPECT_EQ(again->key(), signer().key());
    EXPECT_EQ(ServerListKey::from_hex(signer().key().to_hex()), signer().key());
    EXPECT_FALSE(ServerListKey::from_hex("12"));
    EXPECT_FALSE(ServerListKey::from_hex(std::string(64, 'x')));
}

class StoreTest : public ::testing::Test {
protected:
    void SetUp() override {
        folder_ = std::filesystem::temp_directory_path() /
                  ("ratcast_list_" +
                   std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
        std::filesystem::remove_all(folder_);
    }
    void TearDown() override { std::filesystem::remove_all(folder_); }
    ServerListStore::Config config(std::string list = {}) const {
        return {.keys = keys(),
                .list = std::move(list),
                .names = {{"old.example.org", 7700}},
                .file = folder_ / ServerListStore::kFile};
    }
    std::filesystem::path folder_;
};

TEST_F(StoreTest, ANewerListTakesThePlaceOfTheNamesAndIsKept) {
    {
        ServerListStore store(config());
        EXPECT_FALSE(store.list());
        EXPECT_EQ(store.names().size(), 1u);
        EXPECT_FALSE(store.offer(kPlain));
        EXPECT_FALSE(store.offer(*ServerListSigner::generate().sign(kPlain, 7)));
        EXPECT_TRUE(store.offer(signed_as(2)));
        EXPECT_FALSE(store.offer(signed_as(2)));
        EXPECT_FALSE(store.offer(signed_as(1)));
        EXPECT_EQ(store.version(), 2u);
        EXPECT_TRUE(store.names().empty());
    }
    EXPECT_EQ(ServerListStore(config()).version(), 2u) << "not kept";
    // The build's, newer than what was kept, is the one.
    EXPECT_EQ(ServerListStore(config(signed_as(5))).version(), 5u);
    EXPECT_EQ(ServerListStore(config(signed_as(1))).version(), 2u);
}

TEST_F(StoreTest, AFileThatIsNoListOfItsKeyIsPassedOver) {
    std::filesystem::create_directories(folder_);
    std::ofstream(folder_ / ServerListStore::kFile) << kPlain;
    EXPECT_EQ(ServerListStore(config(signed_as(1))).version(), 1u);
}

/// A node with a store and its exchange.
struct Exchanging {
    explicit Exchanging(bool serve, std::string list = {})
        : store({.keys = keys(), .list = std::move(list), .names = {}, .file = {}}) {
        librats::NodeConfig config;
        config.bind_address = "127.0.0.1";
        config.protocol = "ratcast-test/list";
        node = std::make_unique<librats::Node>(config);
        exchange = std::make_unique<ServerListExchange>(*node, store, serve,
                                                        [this](const ServerList& list) {
                                                            std::lock_guard lock(mutex);
                                                            taken.push_back(list.version);
                                                        });
    }
    ~Exchanging() {
        node->stop();
        exchange.reset();
    }
    std::vector<uint32_t> versions() {
        std::lock_guard lock(mutex);
        return taken;
    }
    ServerListStore store;
    std::mutex mutex;
    std::vector<uint32_t> taken;
    std::unique_ptr<librats::Node> node;
    std::unique_ptr<ServerListExchange> exchange;
};

template <typename Pred>
bool wait_for(Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

// Whoever has the older one gets the newer, server or client, as they connect
// and as it changes.
TEST(ServerListExchange, TheNewerListReachesEveryone) {
    Exchanging server(true, signed_as(1));
    Exchanging other(true);
    Exchanging client(false);
    ASSERT_TRUE(server.node->start() && other.node->start() && client.node->start());
    other.node->connect("127.0.0.1", server.node->listen_port());
    client.node->connect("127.0.0.1", other.node->listen_port());
    EXPECT_TRUE(
        wait_for([&] { return other.store.version() == 1 && client.store.version() == 1; }));

    // A client that was given a newer one elsewhere brings it.
    Exchanging newer(false, signed_as(2));
    ASSERT_TRUE(newer.node->start());
    newer.node->connect("127.0.0.1", other.node->listen_port());
    EXPECT_TRUE(wait_for([&] {
        return server.store.version() == 2 && other.store.version() == 2 &&
               client.store.version() == 2;
    }));
    EXPECT_TRUE(wait_for([&] { return client.versions() == std::vector<uint32_t>{1, 2}; }));
    EXPECT_TRUE(newer.versions().empty());

    EXPECT_TRUE(server.store.offer(signed_as(3)));
    EXPECT_TRUE(
        wait_for([&] { return client.store.version() == 3 && newer.store.version() == 3; }));
}

}  // namespace
}  // namespace ratcast
