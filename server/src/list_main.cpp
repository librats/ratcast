// ratcast-server-list: the signed list of a network's servers
// (ratcast/servers/server_list.h), made and signed on the machine of whoever
// runs them — the key belongs on none of the servers.
//
//   ratcast-server-list keygen KEYFILE
//   ratcast-server-list sign KEYFILE LISTFILE
//   ratcast-server-list check LISTFILE [KEY...]

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/servers/server_list.h"

namespace {

constexpr const char* kUsage =
    "usage: ratcast-server-list keygen KEYFILE\n"
    "       ratcast-server-list sign KEYFILE LISTFILE\n"
    "       ratcast-server-list check LISTFILE [KEY...]\n"
    "  keygen  a new key into KEYFILE, never over one that is there; its public half\n"
    "          is printed, for the build (-DRATCAST_SERVER_KEYS=KEY;RESERVE). Keep\n"
    "          KEYFILE to yourself, off the servers, with a copy somewhere safe\n"
    "  sign    LISTFILE as it is now, signed in place as the next version. Write it by\n"
    "          hand first:\n"
    "              ratcast servers\n"
    "              server ID REGION ADDRESS...\n"
    "          a server a line: the id ratcast-server prints as it starts, a word for\n"
    "          where it is, and its addresses and names, HOST or HOST:PORT\n"
    "  check   what LISTFILE says, and whether one of the KEYs signed it\n"
    "Give the signed list to one server (ratcast-server --list LISTFILE): the others\n"
    "and the apps take it from there. Keep it in the build too (libratcast/servers.list).\n";

std::optional<std::string> read(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

/// Written aside and moved in: neither a list nor a key is left half written.
bool write(const std::string& path, const std::string& text) {
    const std::string aside = path + ".new";
    {
        std::ofstream file(aside, std::ios::binary | std::ios::trunc);
        file << text;
        if (!file.flush()) return false;
    }
    std::error_code error;
    std::filesystem::rename(aside, path, error);
    return !error;
}

int complain(const std::string& what) {
    std::fprintf(stderr, "ratcast-server-list: %s\n", what.c_str());
    return 1;
}

void print(const ratcast::ServerList& list) {
    std::printf("version %u, %zu server(s)\n", unsigned{list.version}, list.servers.size());
    for (const ratcast::ServerList::Server& server : list.servers) {
        std::printf("  %s %s", server.id.short_hex().c_str(), server.region.c_str());
        for (const librats::HostAddress& at : server.at) std::printf(" %s", at.to_string().c_str());
        std::printf("\n");
    }
}

int keygen(const std::string& path) {
    std::error_code error;
    if (std::filesystem::exists(path, error)) return complain(path + " is there already");
    const ratcast::ServerListSigner signer = ratcast::ServerListSigner::generate();
    if (!write(path, signer.to_hex() + "\n")) return complain("cannot write " + path);
    std::filesystem::permissions(
        path, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, error);
    std::printf("%s\n", signer.key().to_hex().c_str());
    return 0;
}

int sign(const std::string& key_path, const std::string& list_path) {
    std::optional<std::string> key = read(key_path);
    if (!key) return complain("cannot read " + key_path);
    while (!key->empty() && (key->back() == '\n' || key->back() == '\r')) key->pop_back();
    const auto signer = ratcast::ServerListSigner::from_hex(*key);
    if (!signer) return complain(key_path + " is no key of ratcast-server-list keygen");
    const std::optional<std::string> text = read(list_path);
    if (!text) return complain("cannot read " + list_path);
    const std::optional<uint32_t> version = ratcast::ServerList::version_of(*text);
    if (!version) return complain(list_path + " is no server list (--help)");
    const ratcast::Result<std::string> done = signer->sign(*text, *version + 1);
    if (!done) return complain(list_path + " names no server, or too many");
    if (!write(list_path, *done)) return complain("cannot write " + list_path);
    print(*ratcast::ServerList::read_unsigned(*done));
    return 0;
}

int check(const std::string& path, const std::vector<ratcast::ServerListKey>& keys) {
    const std::optional<std::string> text = read(path);
    if (!text) return complain("cannot read " + path);
    const ratcast::Result<ratcast::ServerList> list = ratcast::ServerList::read_unsigned(*text);
    if (!list) return complain(path + " is no server list");
    print(*list);
    if (keys.empty()) return 0;
    if (!ratcast::ServerList::read(*text, keys)) return complain("not signed by the key(s) given");
    std::printf("signed\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.size() == 2 && args[0] == "keygen") return keygen(args[1]);
    if (args.size() == 3 && args[0] == "sign") return sign(args[1], args[2]);
    if (args.size() >= 2 && args[0] == "check") {
        std::vector<ratcast::ServerListKey> keys;
        for (size_t i = 2; i < args.size(); ++i) {
            const auto key = ratcast::ServerListKey::from_hex(args[i]);
            if (!key) return complain(args[i] + " is no public key");
            keys.push_back(*key);
        }
        return check(args[1], keys);
    }
    const bool asked = args.size() == 1 && (args[0] == "--help" || args[0] == "-h");
    std::fputs(kUsage, asked ? stdout : stderr);
    return asked ? 0 : 2;
}
