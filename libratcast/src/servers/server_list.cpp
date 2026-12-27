#include "ratcast/servers/server_list.h"

#include <algorithm>
#include <charconv>
#include <utility>

#include <degitx/sys/random.hpp>

#include "monocypher.h"

namespace ratcast {
namespace {

constexpr std::string_view kHeader = "ratcast servers";
constexpr std::string_view kSignature = "signature ";
/// What a signature is of: this, then the list. No signature of the project's
/// key for anything else is one of a list.
constexpr std::string_view kSigns = "ratcast server list 1\n";
constexpr char kHexDigits[] = "0123456789abcdef";

template <size_t N>
std::string hex_of(const std::array<uint8_t, N>& bytes) {
    std::string out;
    for (const uint8_t byte : bytes) {
        out += kHexDigits[byte >> 4];
        out += kHexDigits[byte & 15];
    }
    return out;
}

template <size_t N>
std::optional<std::array<uint8_t, N>> bytes_of(std::string_view hex) {
    if (hex.size() != 2 * N) return std::nullopt;
    std::array<uint8_t, N> out{};
    for (size_t i = 0; i < N; ++i) {
        const char* at = hex.data() + 2 * i;
        const auto [end, error] = std::from_chars(at, at + 2, out[i], 16);
        if (error != std::errc{} || end != at + 2) return std::nullopt;
    }
    return out;
}

/// `text` with every line end one character.
std::string normal(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 1);
    for (const char c : text)
        if (c != '\r') out += c;
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out;
}

std::string_view next_line(std::string_view& text) {
    const size_t end = std::min(text.find('\n'), text.size());
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(std::min(end + 1, text.size()));
    return line;
}

std::string_view next_word(std::string_view& line) {
    line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
    const size_t end = std::min(line.find_first_of(" \t"), line.size());
    const std::string_view word = line.substr(0, end);
    line.remove_prefix(end);
    return word;
}

/// A list as text and what is signed of it: everything before the signature's
/// line, and the signature, "" without one.
struct Parts {
    std::string body;
    std::string signature;
};

std::optional<Parts> parts_of(std::string_view text) {
    if (text.size() > ServerList::kMostText) return std::nullopt;
    std::string all = normal(text);
    if (!all.starts_with(kHeader) || all[kHeader.size()] != '\n') return std::nullopt;
    const size_t at = all.find("\n" + std::string(kSignature));
    if (at == std::string::npos) return Parts{std::move(all), {}};
    std::string_view rest = std::string_view(all).substr(at + 1 + kSignature.size());
    const std::string signature(next_line(rest));
    // Nothing after it: it would be signed by nobody.
    if (rest.find_first_not_of(" \t\n") != std::string_view::npos) return std::nullopt;
    return Parts{all.substr(0, at + 1), signature};
}

std::optional<uint32_t> number(std::string_view text) {
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<ServerList> list_of(std::string_view body) {
    ServerList list;
    next_line(body);  // the header
    while (!body.empty()) {
        std::string_view line = next_line(body);
        line = line.substr(0, line.find('#'));
        const std::string_view kind = next_word(line);
        if (kind == "version") {
            const std::optional<uint32_t> version = number(next_word(line));
            if (!version || list.version != 0) return std::nullopt;
            list.version = *version;
        } else if (kind == "server") {
            const std::optional<librats::PeerId> id = librats::PeerId::from_hex(next_word(line));
            const std::string_view region = next_word(line);
            if (!id || region.empty() || list.servers.size() == ServerList::kMostServers ||
                std::ranges::find(list.servers, *id, &ServerList::Server::id) != list.servers.end())
                return std::nullopt;
            ServerList::Server server{*id, std::string(region), {}};
            for (std::string_view at = next_word(line); !at.empty(); at = next_word(line)) {
                std::optional<librats::HostAddress> address = parse_server_address(at);
                if (!address) return std::nullopt;
                server.at.push_back(std::move(*address));
            }
            if (server.at.empty()) return std::nullopt;
            list.servers.push_back(std::move(server));
        }
    }
    return list;
}

std::vector<uint8_t> signed_bytes(std::string_view body) {
    std::vector<uint8_t> message(kSigns.begin(), kSigns.end());
    message.insert(message.end(), body.begin(), body.end());
    return message;
}

}  // namespace

std::optional<librats::HostAddress> parse_server_address(std::string_view text) {
    if (auto endpoint = librats::HostAddress::parse(text)) return endpoint;
    // No port: a name, an IPv4 address, or an IPv6 one in brackets.
    if (text.empty() || text.find('/') != std::string_view::npos) return std::nullopt;
    if (text.front() == '[') {
        if (text.back() != ']' || text.size() < 3) return std::nullopt;
        text = text.substr(1, text.size() - 2);
    } else if (text.find(':') != std::string_view::npos) {
        return std::nullopt;
    }
    return librats::HostAddress{std::string(text), kRatcastServerPort};
}

std::string ServerListKey::to_hex() const { return hex_of(key); }

std::optional<ServerListKey> ServerListKey::from_hex(std::string_view hex) {
    const auto bytes = bytes_of<32>(hex);
    return bytes ? std::optional(ServerListKey{*bytes}) : std::nullopt;
}

ServerListSigner ServerListSigner::generate() {
    ServerListSigner signer;
    for (size_t i = 0; i < signer.seed_.size(); i += 8) {
        const uint64_t random = degitx::sys::secure_random_u64();
        for (size_t b = 0; b < 8; ++b) signer.seed_[i + b] = uint8_t(random >> (8 * b));
    }
    return signer;
}

std::optional<ServerListSigner> ServerListSigner::from_hex(std::string_view hex) {
    const auto bytes = bytes_of<32>(hex);
    if (!bytes) return std::nullopt;
    ServerListSigner signer;
    signer.seed_ = *bytes;
    return signer;
}

std::string ServerListSigner::to_hex() const { return hex_of(seed_); }

ServerListKey ServerListSigner::key() const {
    std::array<uint8_t, 32> seed = seed_;  // wiped by the call
    std::array<uint8_t, 64> secret{};
    ServerListKey key;
    crypto_eddsa_key_pair(secret.data(), key.key.data(), seed.data());
    crypto_wipe(secret.data(), secret.size());
    return key;
}

Result<std::string> ServerListSigner::sign(std::string_view text, uint32_t version) const {
    const std::optional<Parts> parts = parts_of(text);
    if (!parts) return fail(Errc::Malformed);
    // The version put in the place of the one there, or after the header.
    std::string body;
    std::string_view rest = parts->body;
    body += next_line(rest);
    body += "\nversion " + std::to_string(version) + "\n";
    while (!rest.empty()) {
        const std::string_view line = next_line(rest);
        std::string_view words = line;
        if (next_word(words) == "version") continue;
        body += line;
        body += '\n';
    }
    const std::optional<ServerList> list = list_of(body);
    if (!list) return fail(Errc::Malformed);
    if (list->servers.empty() || version == 0) return fail(Errc::InvalidArgument);

    std::array<uint8_t, 32> seed = seed_;
    std::array<uint8_t, 64> secret{};
    std::array<uint8_t, 32> key{};
    std::array<uint8_t, 64> signature{};
    crypto_eddsa_key_pair(secret.data(), key.data(), seed.data());
    const std::vector<uint8_t> message = signed_bytes(body);
    crypto_eddsa_sign(signature.data(), secret.data(), message.data(), message.size());
    crypto_wipe(secret.data(), secret.size());
    std::string out = body + std::string(kSignature) + hex_of(signature) + "\n";
    if (out.size() > ServerList::kMostText) return fail(Errc::InvalidArgument);
    return out;
}

Result<ServerList> ServerList::read(std::string_view text, std::span<const ServerListKey> keys) {
    const std::optional<Parts> parts = parts_of(text);
    if (!parts) return fail(Errc::Malformed);
    const auto signature = bytes_of<64>(parts->signature);
    if (!signature) return fail(Errc::Malformed);
    const std::vector<uint8_t> message = signed_bytes(parts->body);
    if (std::ranges::none_of(keys, [&](const ServerListKey& key) {
            return crypto_eddsa_check(signature->data(), key.key.data(), message.data(),
                                      message.size()) == 0;
        }))
        return fail(Errc::Malformed);
    std::optional<ServerList> list = list_of(parts->body);
    if (!list || list->version == 0) return fail(Errc::Malformed);
    list->text = parts->body + std::string(kSignature) + parts->signature + "\n";
    return std::move(*list);
}

Result<ServerList> ServerList::read_unsigned(std::string_view text) {
    const std::optional<Parts> parts = parts_of(text);
    std::optional<ServerList> list = parts ? list_of(parts->body) : std::nullopt;
    if (!list) return fail(Errc::Malformed);
    list->text = normal(text);
    return std::move(*list);
}

std::optional<uint32_t> ServerList::version_of(std::string_view text) {
    const Result<ServerList> list = read_unsigned(text);
    return list ? std::optional(list->version) : std::nullopt;
}

std::string ServerList::Server::name() const {
    if (at.empty()) return id.short_hex();
    const auto named = std::ranges::find_if(
        at, [](const librats::HostAddress& a) { return !librats::IpAddress::parse(a.host); });
    const librats::HostAddress& best = named != at.end() ? *named : at.front();
    return best.port == kRatcastServerPort ? best.host : best.to_string();
}

std::vector<librats::Rendezvous::Server> ServerList::network() const {
    std::vector<librats::Rendezvous::Server> out;
    for (const Server& server : servers) out.push_back({server.id, server.at});
    return out;
}

}  // namespace ratcast
