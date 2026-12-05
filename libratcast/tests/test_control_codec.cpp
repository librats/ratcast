#include "wire/control_codec.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "wire/message.h"

using namespace ratcast;
using namespace ratcast::wire;
using namespace std::chrono_literals;

namespace {

StreamDescription screen() {
    StreamDescription d;
    d.id = 7;
    d.codec = Codec::AV1;
    d.format = VideoFormat{2560, 1440, 60, 1};
    d.lifetime = 150ms;
    d.label = "screen";
    const std::array<uint8_t, 4> av1c = {0x81, 0x08, 0x0C, 0x00};
    d.codec_config = Buffer::copy_of(av1c);
    return d;
}

StreamDescription microphone() {
    StreamDescription d;
    d.id = 70000;
    d.codec = Codec::Opus;
    d.format = AudioFormat{48000, 2};
    d.lifetime = 100ms;
    d.label = "mic";
    return d;
}

StreamDescription feed() {
    StreamDescription d;
    d.id = 2;
    d.codec = Codec::MpegTs;
    d.format = DataFormat{};
    d.lifetime = 1s;
    d.label = "contribution";
    return d;
}

std::vector<uint8_t> bytes_of(const Buffer& buffer) {
    return {buffer.data(), buffer.data() + buffer.size()};
}

Errc decode_error(const std::vector<uint8_t>& bytes) {
    const Result<ControlMessage> message = decode_control(bytes);
    EXPECT_FALSE(message);
    return message ? Errc{} : message.error();
}

template <typename Message>
Message round_trip(const Message& message) {
    const Buffer encoded = encode_control(message);
    Result<ControlMessage> decoded = decode_control(encoded.bytes());
    EXPECT_TRUE(decoded) << to_string(decoded.error());
    EXPECT_TRUE(std::holds_alternative<Message>(*decoded));
    return std::get<Message>(*decoded);
}

}  // namespace

TEST(ControlCodec, RoundTripsAnnouncements) {
    for (const StreamDescription& d : {screen(), microphone(), feed()}) {
        EXPECT_EQ(round_trip(Announce{d}).description, d);
    }
}

TEST(ControlCodec, RoundTripsALayerOfAShare) {
    StreamDescription layer = screen();
    layer.id = 263;
    layer.simulcast = 7;
    EXPECT_EQ(round_trip(Announce{layer}).description, layer);
}

TEST(ControlCodec, AnEarlierBuildsAnnouncementIsAStreamOfItsOwn) {
    StreamDescription layer = screen();
    layer.simulcast = 7;
    const auto bytes = bytes_of(encode_control(Announce{layer}));
    // What an earlier build wrote ends before the share's id, one byte here.
    const Result<ControlMessage> earlier = decode_control({bytes.begin(), bytes.end() - 1});
    ASSERT_TRUE(earlier);
    EXPECT_EQ(std::get<Announce>(*earlier).description, screen());
}

TEST(ControlCodec, RefusesASoundStreamAsALayer) {
    StreamDescription sound = microphone();
    auto bytes = bytes_of(encode_control(Announce{sound}));
    bytes.back() = 7;  // the share's id, a layer of share 7
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
}

TEST(ControlCodec, RoundTripsALayerSuggested) { EXPECT_EQ(round_trip(Layer{263}).stream, 263u); }

TEST(ControlCodec, RoundTripsStreamMessages) {
    EXPECT_EQ(round_trip(Withdraw{3}).stream, 3u);
    EXPECT_EQ(round_trip(Subscribe{0}).stream, 0u);
    EXPECT_EQ(round_trip(Unsubscribe{UINT32_MAX}).stream, UINT32_MAX);
    EXPECT_EQ(round_trip(KeyframeRequest{12345}).stream, 12345u);
}

TEST(ControlCodec, CarriesCodecsItDoesNotKnow) {
    StreamDescription d = screen();
    d.codec = static_cast<Codec>(200);
    EXPECT_EQ(round_trip(Announce{d}).description.codec, static_cast<Codec>(200));
}

TEST(ControlCodec, IgnoresFieldsAppendedByALaterVersion) {
    auto bytes = bytes_of(encode_control(Announce{screen()}));
    bytes.insert(bytes.end(), {0xDE, 0xAD});
    const Result<ControlMessage> message = decode_control(bytes);
    ASSERT_TRUE(message);
    EXPECT_EQ(std::get<Announce>(*message).description, screen());

    auto subscribe = bytes_of(encode_control(Subscribe{9}));
    subscribe.push_back(0x01);
    EXPECT_TRUE(decode_control(subscribe));
}

TEST(ControlCodec, EveryCutOfAnAnnouncementIsTruncated) {
    const auto bytes = bytes_of(encode_control(Announce{screen()}));
    // But for the cut where an earlier build's ends (above).
    for (size_t cut = 0; cut + 1 < bytes.size(); ++cut) {
        EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                  Errc::Truncated)
            << "cut at " << cut;
    }
}

TEST(ControlCodec, RefusesAnUnknownMediaKind) {
    auto bytes = bytes_of(encode_control(Announce{screen()}));
    bytes[3] = 9;  // prefix, stream, codec, then the media kind
    EXPECT_EQ(decode_error(bytes), Errc::Unsupported);
}

TEST(ControlCodec, RefusesAnInvalidDescription) {
    // A video codec announced as audio.
    auto bytes = bytes_of(encode_control(Announce{microphone()}));
    bytes[4] = static_cast<uint8_t>(Codec::H264);  // the stream id takes three bytes here
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
}

TEST(ControlCodec, RefusesOversizedFields) {
    std::vector<uint8_t> bytes = {message_prefix(MessageKind::Announce), 1,
                                  static_cast<uint8_t>(Codec::Opus),
                                  static_cast<uint8_t>(MediaKind::Audio), 100};
    bytes.push_back(StreamDescription::kMaxLabelSize + 1);  // label length
    bytes.resize(bytes.size() + StreamDescription::kMaxLabelSize + 1, 'x');
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
}

TEST(ControlCodec, RoundTripsPresence) {
    for (const Presence& p : {Presence{"Анна", false, false}, Presence{"", true, false},
                              Presence{"李明 🎮", false, true}, Presence{"bob", true, true}}) {
        EXPECT_EQ(round_trip(PresenceUpdate{p}).presence, p) << p.name;
    }
    const Presence recording{.name = "Ann", .muted = true, .recording = true};
    EXPECT_EQ(round_trip(PresenceUpdate{recording}).presence, recording);
}

TEST(ControlCodec, RoundTripsWhatAPresenceDecodes) {
    const Presence phone{"Ann", false, false, {{Codec::H265}, {Codec::H264}}};
    EXPECT_EQ(round_trip(PresenceUpdate{phone}).presence, phone);
}

TEST(ControlCodec, RoundTripsWhatAPresenceShows) {
    Presence laptop{.name = "Vasya",
                    .decodes = {{Codec::AV1, false, 310},
                                {Codec::H265, true, 0},
                                {Codec::H264, true, 1'000'000}},
                    .screen_lines = 1080};
    laptop.identity = {1, 2, 3};
    EXPECT_EQ(round_trip(PresenceUpdate{laptop}).presence, laptop);
    laptop.identity.clear();
    EXPECT_EQ(round_trip(PresenceUpdate{laptop}).presence, laptop);
}

TEST(ControlCodec, APresenceOfAnEarlierBuildSaysNeitherScreenNorSpeed) {
    const Presence laptop{.name = "Vasya",
                          .decodes = {{Codec::AV1, true, 310}, {Codec::H264, true, 90}},
                          .screen_lines = 1080,
                          .identity = {9, 9}};
    const auto bytes = bytes_of(encode_control(PresenceUpdate{laptop}));
    // The screen's lines (two bytes), then each codec's hardware and speed: 3 and 2.
    const size_t extension = 7;
    const Result<ControlMessage> earlier =
        decode_control({bytes.begin(), bytes.end() - static_cast<ptrdiff_t>(extension)});
    ASSERT_TRUE(earlier);
    const Presence& said = std::get<PresenceUpdate>(*earlier).presence;
    EXPECT_EQ(said.decodes, (std::vector<VideoDecoding>{{Codec::AV1}, {Codec::H264}}));
    EXPECT_EQ(said.screen_lines, 0u);
    EXPECT_EQ(said.identity, laptop.identity);
    for (size_t cut = bytes.size() - extension + 1; cut < bytes.size(); ++cut) {
        EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                  Errc::Truncated)
            << "cut at " << cut;
    }
}

TEST(ControlCodec, RefusesAPresenceOfTooManyCodecs) {
    std::vector<uint8_t> bytes = {message_prefix(MessageKind::Presence), 0, 0,
                                  static_cast<uint8_t>(Presence::kMaxDecodes + 1)};
    bytes.resize(bytes.size() + Presence::kMaxDecodes + 1, static_cast<uint8_t>(Codec::AV1));
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
}

TEST(ControlCodec, RoundTripsAPresencesIdentity) {
    Presence ann{"Ann", false, false, {{Codec::H264}}};
    ann.identity = {1, 2, 3, 250};
    EXPECT_EQ(round_trip(PresenceUpdate{ann}).presence, ann);
    ann.identity.assign(Presence::kMaxIdentitySize, 7);
    EXPECT_EQ(round_trip(PresenceUpdate{ann}).presence, ann);

    // Cut inside it: truncated; before it, an earlier build's presence. After
    // it: the screen's lines, the codec's hardware and its speed.
    ann.identity = {1, 2, 3, 250};
    const auto bytes = bytes_of(encode_control(PresenceUpdate{ann}));
    const size_t after = bytes.size() - 3;
    const size_t before = after - ann.identity.size() - 1;
    const Result<ControlMessage> earlier =
        decode_control({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(before)});
    ASSERT_TRUE(earlier);
    EXPECT_TRUE(std::get<PresenceUpdate>(*earlier).presence.identity.empty());
    for (size_t cut = before + 1; cut < after; ++cut) {
        EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                  Errc::Truncated)
            << "cut at " << cut;
    }

    // Past its most: malformed.
    std::vector<uint8_t> big = {message_prefix(MessageKind::Presence), 0, 0, 0};
    big.push_back(0x81);  // 513 as a varint
    big.push_back(0x04);
    big.resize(big.size() + Presence::kMaxIdentitySize + 1, 7);
    EXPECT_EQ(decode_error(big), Errc::Malformed);
}

TEST(ControlCodec, LeavesOutACodecAPresenceDecodesThatItDoesNotKnow) {
    std::vector<uint8_t> bytes = {
        message_prefix(MessageKind::Presence), 0, 0, 3, static_cast<uint8_t>(Codec::AV1), 99,
        static_cast<uint8_t>(Codec::H264)};
    const Result<ControlMessage> decoded = decode_control(bytes);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(std::get<PresenceUpdate>(*decoded).presence.decodes,
              (std::vector<VideoDecoding>{{Codec::AV1}, {Codec::H264}}));

    // With what it says of each, the one it does not know's left out too.
    bytes.push_back(0);     // no identity
    bytes.push_back(0x40);  // 64 lines
    for (const uint8_t speed : {uint8_t{10}, uint8_t{20}, uint8_t{30}}) {
        bytes.push_back(1);  // hardware
        bytes.push_back(speed);
    }
    const Result<ControlMessage> told = decode_control(bytes);
    ASSERT_TRUE(told);
    EXPECT_EQ(std::get<PresenceUpdate>(*told).presence.decodes,
              (std::vector<VideoDecoding>{{Codec::AV1, true, 10}, {Codec::H264, true, 30}}));
}

TEST(ControlCodec, EveryCutOfAPresenceIsTruncated) {
    const auto bytes =
        bytes_of(encode_control(PresenceUpdate{{"Анна", true, false, {{Codec::H264}}}}));
    // An earlier build's ends before the identity, or after it (an empty
    // one, one byte): the screen's lines, the codec's hardware and speed after.
    const size_t identity = bytes.size() - 4;
    for (size_t cut = 0; cut < bytes.size(); ++cut) {
        if (cut == identity || cut == identity + 1) continue;
        EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                  Errc::Truncated)
            << "cut at " << cut;
    }
}

TEST(ControlCodec, RefusesANameThatIsNoName) {
    const auto with_name = [](std::vector<uint8_t> name) {
        std::vector<uint8_t> bytes = {message_prefix(MessageKind::Presence),
                                      static_cast<uint8_t>(name.size())};
        bytes.insert(bytes.end(), name.begin(), name.end());
        bytes.push_back(0);  // flags
        bytes.push_back(0);  // no codecs
        return bytes;
    };
    EXPECT_EQ(decode_error(with_name({'a', 0xFF, 'b'})), Errc::Malformed);  // not UTF-8
    EXPECT_EQ(decode_error(with_name({'a', '\n', 'b'})), Errc::Malformed);  // a control
    EXPECT_EQ(decode_error(with_name(std::vector<uint8_t>(Presence::kMaxNameSize + 1, 'x'))),
              Errc::Malformed);
}

TEST(ControlCodec, RoundTripsClocks) {
    const ClockProbe probe = round_trip(ClockProbe{Timestamp{1'234'567'890'123us}});
    EXPECT_EQ(probe.sent, Timestamp{1'234'567'890'123us});
    // A clock before its epoch: the bits come back as they went.
    const ClockEcho echo = round_trip(ClockEcho{Timestamp{-5s}, Timestamp{1'700'000'000s}});
    EXPECT_EQ(echo.sent, Timestamp{-5s});
    EXPECT_EQ(echo.at, Timestamp{1'700'000'000s});
}

TEST(ControlCodec, RoundTripsPlayout) {
    EXPECT_EQ(round_trip(PlayoutNeed{180ms}).latency, 180ms);
    EXPECT_EQ(round_trip(PlayoutNeed{}).latency, std::nullopt);
    EXPECT_EQ(round_trip(PlayoutDelay{kMaxPlayout}).delay, kMaxPlayout);
    EXPECT_EQ(round_trip(PlayoutDelay{0us}).delay, 0us);
    EXPECT_EQ(round_trip(PlayoutDelay{}).delay, std::nullopt);
}

TEST(ControlCodec, EveryCutOfAClockOrAPlayoutIsTruncated) {
    for (const ControlMessage& message :
         {ControlMessage{ClockEcho{Timestamp{100s}, Timestamp{200s}}},
          ControlMessage{PlayoutNeed{180ms}}, ControlMessage{PlayoutDelay{2s}}}) {
        const auto bytes = bytes_of(encode_control(message));
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                      Errc::Truncated)
                << "kind " << int(bytes[0]) << ", cut at " << cut;
        }
    }
}

TEST(ControlCodec, RefusesAPlayoutPastItsMost) {
    auto bytes = bytes_of(encode_control(PlayoutDelay{kMaxPlayout}));
    ++bytes.back();  // the varint's highest seven bits, last
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
    EXPECT_EQ(decode_error({message_prefix(MessageKind::PlayoutNeed), 2, 0}), Errc::Malformed);
}

TEST(ControlCodec, AFrameIsNotAControlMessage) {
    EXPECT_EQ(decode_error({message_prefix(MessageKind::Frame), 0, 0, 0, 0}), Errc::UnknownKind);
    EXPECT_EQ(decode_error({message_prefix(MessageKind::RelayedFrame), 0}), Errc::UnknownKind);
}

PeerId peer(uint8_t seed) {
    std::array<uint8_t, 32> key{};
    key.fill(seed);
    return PeerId::from_public_key(key.data(), key.size());
}

TEST(ControlCodec, RoundTripsForward) {
    const Forward forward = round_trip(Forward{70000, 8'000'000, {peer(1), peer(2)}});
    EXPECT_EQ(forward.stream, 70000u);
    EXPECT_EQ(forward.most, 8'000'000u);
    EXPECT_EQ(forward.viewers, (std::vector{peer(1), peer(2)}));
    EXPECT_TRUE(round_trip(Forward{7, 0, {}}).viewers.empty()) << "to nobody";
}

TEST(ControlCodec, RoundTripsRelayedPath) {
    RelayedPath path{7, peer(3), {}, true};
    path.signal.expired = true;
    path.signal.queue_delay = 12ms;
    path.signal.rtt = 48ms;
    path.signal.queue_rise = 9ms;
    path.signal.capacity = 3'000'000;
    RelayedPath got = round_trip(path);
    EXPECT_EQ(got.stream, 7u);
    EXPECT_EQ(got.viewer, peer(3));
    EXPECT_TRUE(got.backpressured);
    EXPECT_FALSE(got.signal.starting);
    EXPECT_TRUE(got.signal.expired);
    EXPECT_EQ(got.signal.queue_delay, 12ms);
    EXPECT_EQ(got.signal.rtt, 48ms);
    EXPECT_EQ(got.signal.queue_rise, 9ms);
    EXPECT_EQ(got.signal.capacity, 3'000'000u);
    EXPECT_EQ(got.signal.delivered, std::nullopt);
    EXPECT_EQ(got.signal.carried, std::nullopt);

    path = RelayedPath{7, peer(3), {}, false};
    path.signal.starting = true;
    path.signal.delivered = 900'000;
    path.signal.carried = 1'100'000;
    got = round_trip(path);
    EXPECT_TRUE(got.signal.starting);
    EXPECT_FALSE(got.backpressured);
    EXPECT_EQ(got.signal.capacity, std::nullopt);
    EXPECT_EQ(got.signal.delivered, 900'000u);
    EXPECT_EQ(got.signal.carried, 1'100'000u);
}

TEST(ControlCodec, RoundTripsCannotReach) {
    const CannotReach cannot = round_trip(CannotReach{7, peer(4)});
    EXPECT_EQ(cannot.stream, 7u);
    EXPECT_EQ(cannot.viewer, peer(4));
}

TEST(ControlCodec, RoundTripsUplink) {
    EXPECT_EQ(round_trip(Uplink{6'000'000}).capacity, 6'000'000u);
    EXPECT_EQ(round_trip(Uplink{}).capacity, std::nullopt);
    EXPECT_EQ(decode_error({message_prefix(MessageKind::Uplink), 2}), Errc::Malformed);
}

TEST(ControlCodec, RoundTripsForwarder) {
    const auto bytes = bytes_of(encode_control(Forwarder{}));
    EXPECT_EQ(bytes, std::vector<uint8_t>{message_prefix(MessageKind::Forwarder)});
    const Result<ControlMessage> decoded = decode_control(bytes);
    ASSERT_TRUE(decoded);
    EXPECT_TRUE(std::holds_alternative<Forwarder>(*decoded));
}

TEST(ControlCodec, RoundTripsFrameKey) {
    FrameKey key{300, {}};
    for (size_t i = 0; i < key.key.size(); ++i) key.key[i] = static_cast<uint8_t>(i * 7);
    const FrameKey got = round_trip(key);
    EXPECT_EQ(got.kid, 300u);
    EXPECT_EQ(got.key, key.key);
    const auto bytes = bytes_of(encode_control(key));
    for (size_t cut = 0; cut < bytes.size(); ++cut) {
        EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                  Errc::Truncated);
    }
}

TEST(ControlCodec, EveryCutOfARelayMessageIsTruncated) {
    RelayedPath path{7, peer(3), {}, false};
    path.signal.capacity = 3'000'000;
    path.signal.delivered = 2'000'000;
    path.signal.carried = 2'500'000;
    for (const ControlMessage& message :
         {ControlMessage{Forward{7, 8'000'000, {peer(1), peer(2)}}}, ControlMessage{path},
          ControlMessage{Uplink{6'000'000}}, ControlMessage{CannotReach{7, peer(4)}}}) {
        const auto bytes = bytes_of(encode_control(message));
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                      Errc::Truncated)
                << "kind " << int(bytes[0]) << ", cut at " << cut;
        }
    }
}

TEST(ControlCodec, RefusesAForwardToTooManyOrAPathWithFlagsItDoesNotKnow) {
    EXPECT_EQ(decode_error({message_prefix(MessageKind::Forward), 7, 0, kMaxForwarded + 1}),
              Errc::Malformed);
    auto bytes = bytes_of(encode_control(RelayedPath{7, peer(3), {}, false}));
    bytes[2 + PeerId::kSize] = 64;  // the flags, past the last known
    EXPECT_EQ(decode_error(bytes), Errc::Malformed);
}

TEST(ControlCodec, RoundTripsChat) {
    const WallTime noon{std::chrono::hours(482'000)};
    const Chat chat = round_trip(Chat{noon, "Привет 👋\nhttps://example.com"});
    EXPECT_EQ(chat.sent, noon);
    EXPECT_EQ(chat.text, "Привет 👋\nhttps://example.com");
    EXPECT_TRUE(
        std::holds_alternative<ChatAsk>(*decode_control(encode_control(ChatAsk{}).bytes())));
    const ChatMessage message{peer(5), "Анна", noon, std::string(ChatMessage::kMaxTextSize, 'x')};
    EXPECT_EQ(round_trip(ChatTold{message}).message, message);
}

TEST(ControlCodec, EveryCutOfAChatIsTruncated) {
    const WallTime noon{std::chrono::hours(482'000)};
    for (const ControlMessage& message :
         {ControlMessage{Chat{noon, "hello"}},
          ControlMessage{ChatTold{ChatMessage{peer(5), "Анна", noon, "hi"}}}}) {
        const auto bytes = bytes_of(encode_control(message));
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            EXPECT_EQ(decode_error({bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)}),
                      Errc::Truncated)
                << "kind " << int(bytes[0]) << ", cut at " << cut;
        }
    }
}

TEST(ControlCodec, RefusesAChatThatIsNoMessage) {
    const auto chat = [](std::vector<uint8_t> text) {
        std::vector<uint8_t> bytes = {message_prefix(MessageKind::Chat), 1};  // sent
        const size_t size = text.size();
        bytes.push_back(static_cast<uint8_t>(size < 0x80 ? size : (size & 0x7F) | 0x80));
        if (size >= 0x80) bytes.push_back(static_cast<uint8_t>(size >> 7));
        bytes.insert(bytes.end(), text.begin(), text.end());
        return bytes;
    };
    EXPECT_TRUE(decode_control(chat({'o', 'k'})));
    EXPECT_EQ(decode_error(chat({})), Errc::Malformed);                // nothing said
    EXPECT_EQ(decode_error(chat({'a', 0xFF})), Errc::Malformed);       // not UTF-8
    EXPECT_EQ(decode_error(chat({'a', 0x1B, '['})), Errc::Malformed);  // a control
    EXPECT_EQ(decode_error(chat(std::vector<uint8_t>(ChatMessage::kMaxTextSize + 1, 'x'))),
              Errc::Malformed);
    // Sent past what a wall time holds.
    std::vector<uint8_t> late = {message_prefix(MessageKind::Chat)};
    for (int i = 0; i < 9; ++i) late.push_back(0xFF);
    late.insert(late.end(), {0x01, 2, 'o', 'k'});
    EXPECT_EQ(decode_error(late), Errc::Malformed);

    auto told = bytes_of(encode_control(ChatTold{ChatMessage{peer(5), "Анна", {}, "hi"}}));
    told[1 + PeerId::kSize + 1 + 1] = '\n';  // the name's first byte
    EXPECT_EQ(decode_error(told), Errc::Malformed);
}

namespace {

ChatAttachment attachment(uint8_t seed, std::string name, uint32_t width = 0, uint32_t height = 0) {
    ChatAttachment file{.name = std::move(name), .size = 1'234'567'890'123ull * seed};
    file.id.fill(seed);
    file.width = width;
    file.height = height;
    if (width != 0) file.preview.assign(ChatAttachment::kMaxPreviewSize, seed);
    return file;
}

}  // namespace

TEST(ControlCodec, RoundTripsAChatOfFiles) {
    const WallTime noon{std::chrono::hours(482'000)};
    const std::vector<ChatAttachment> files = {attachment(1, "кот.jpg", 4032, 3024),
                                               attachment(2, "notes.tar.gz")};
    const Chat chat = round_trip(Chat{noon, "look", files});
    EXPECT_EQ(chat.text, "look");
    EXPECT_EQ(chat.attachments, files);
    // Files alone, with nothing said: told as they were.
    const ChatMessage message{peer(5), "Анна", noon, "", files};
    EXPECT_EQ(round_trip(ChatTold{message}).message, message);
}

TEST(ControlCodec, AChatWithoutFilesIsAsABuildBeforeFilesWroteIt) {
    const WallTime noon{std::chrono::hours(482'000)};
    const auto plain = bytes_of(encode_control(Chat{noon, "hello"}));
    auto with = bytes_of(encode_control(Chat{noon, "hello", {attachment(1, "a.txt")}}));
    ASSERT_GT(with.size(), plain.size());
    EXPECT_TRUE(std::equal(plain.begin(), plain.end(), with.begin()));
    // And read so by this one: what ends at its text has none.
    EXPECT_TRUE(round_trip(Chat{noon, "hello"}).attachments.empty());
}

TEST(ControlCodec, EveryCutOfAChatsFilesIsTruncated) {
    const WallTime noon{std::chrono::hours(482'000)};
    const std::vector<ChatAttachment> files = {attachment(1, "a.png", 640, 480),
                                               attachment(2, "b.txt")};
    for (const ControlMessage& message :
         {ControlMessage{Chat{noon, "hi", files}},
          ControlMessage{ChatTold{ChatMessage{peer(5), "Анна", noon, "hi", files}}}}) {
        const auto bytes = bytes_of(encode_control(message));
        // Cut where its files start, it is a message without them.
        const size_t plain = [&] {
            ControlMessage without = message;
            if (auto* chat = std::get_if<Chat>(&without)) chat->attachments.clear();
            if (auto* told = std::get_if<ChatTold>(&without)) told->message.attachments.clear();
            return bytes_of(encode_control(without)).size();
        }();
        for (size_t cut = 0; cut < bytes.size(); ++cut) {
            const std::vector<uint8_t> part(bytes.begin(),
                                            bytes.begin() + static_cast<ptrdiff_t>(cut));
            if (cut == plain) {
                EXPECT_TRUE(decode_control(part));
                continue;
            }
            EXPECT_EQ(decode_error(part), Errc::Truncated)
                << "kind " << int(bytes[0]) << ", cut at " << cut;
        }
    }
}

TEST(ControlCodec, RefusesFilesThatAreNoFiles) {
    const WallTime noon{std::chrono::hours(482'000)};
    const auto refused = [&](ChatAttachment file) {
        // Written as is, past what encode_control() would allow.
        auto bytes = bytes_of(encode_control(Chat{noon, "hi", {attachment(9, "x")}}));
        bytes.resize(bytes_of(encode_control(Chat{noon, "hi"})).size());
        bytes.push_back(1);
        bytes.insert(bytes.end(), file.id.begin(), file.id.end());
        bytes.push_back(static_cast<uint8_t>(file.name.size()));
        bytes.insert(bytes.end(), file.name.begin(), file.name.end());
        bytes.insert(bytes.end(),
                     {0, static_cast<uint8_t>(file.width), static_cast<uint8_t>(file.height), 0});
        return decode_error(bytes);
    };
    EXPECT_EQ(refused(attachment(1, "")), Errc::Malformed);
    EXPECT_EQ(refused(attachment(1, "..")), Errc::Malformed);
    EXPECT_EQ(refused(attachment(1, "a/b")), Errc::Malformed);
    EXPECT_EQ(refused(attachment(1, "a\\b")), Errc::Malformed);
    EXPECT_EQ(refused(attachment(1, "a\nb")), Errc::Malformed);
    ChatAttachment half = attachment(1, "half.png");
    half.width = 10;
    EXPECT_EQ(refused(half), Errc::Malformed) << "a width and no height";

    // Too many, or one twice.
    std::vector<ChatAttachment> many;
    for (uint8_t i = 0; i <= ChatMessage::kMaxAttachments; ++i)
        many.push_back(attachment(i, "f" + std::to_string(i)));
    ChatMessage message{peer(5), "Анна", noon, "hi", many};
    EXPECT_FALSE(is_valid(message));
    message.attachments = {attachment(1, "a"), attachment(1, "b")};
    EXPECT_FALSE(is_valid(message));
    message.attachments.pop_back();
    EXPECT_TRUE(is_valid(message));
}

TEST(ControlCodec, RoundTripsAskingForAFile) {
    FileId id{};
    for (size_t i = 0; i < id.size(); ++i) id[i] = static_cast<uint8_t>(i * 7);
    EXPECT_EQ(round_trip(FileAsk{id}).id, id);
    EXPECT_EQ(round_trip(FileNone{id}).id, id);
    const auto bytes = bytes_of(encode_control(FileAsk{id}));
    EXPECT_EQ(bytes.size(), 1 + id.size());
    EXPECT_EQ(decode_error({bytes.begin(), bytes.end() - 1}), Errc::Truncated);
}
