#pragma once

/**
 * @file xcb.h
 * @brief What reading the X server takes, over XCB: a connection, replies
 * whose errors are let go, atoms and properties.
 *
 * Each reply is waited for with its error asked for and freed, never left to
 * the event queue, which nothing here reads. Requests that can go together
 * are sent first and their replies taken after: one round trip for them all.
 */

#include <xcb/xcb.h>

#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ratcast/core/result.h"

namespace ratcast::xcb {

/// A reply XCB allocated, freed with free() as it asks.
struct FreeDeleter {
    void operator()(void* reply) const noexcept { std::free(reply); }
};
template <typename T>
using Reply = std::unique_ptr<T, FreeDeleter>;

/// The reply to the request of `cookie`, through XCB's `get`; none where the
/// server answered with an error, whose code goes to `error` if asked.
template <typename T, typename Cookie>
Reply<T> reply(xcb_connection_t* connection, Cookie cookie,
               T* (*get)(xcb_connection_t*, Cookie, xcb_generic_error_t**),
               uint8_t* error = nullptr) {
    xcb_generic_error_t* failed = nullptr;
    Reply<T> answer(get(connection, cookie, &failed));
    if (error) *error = failed ? failed->error_code : 0;
    std::free(failed);
    return answer;
}

/// A connection to the display named by DISPLAY, and its screen.
class Connection {
public:
    /// Fails with Unavailable when the display cannot be reached.
    static Result<Connection> open();

    xcb_connection_t* get() const noexcept { return connection_.get(); }
    const xcb_screen_t& screen() const noexcept { return *screen_; }
    xcb_window_t root() const noexcept { return screen_->root; }
    bool broken() const noexcept { return xcb_connection_has_error(get()) != 0; }

    /// Whether the extension is there, as the server said when asked.
    bool has(xcb_extension_t* extension) const;

    /// Whether pixels of `depth` in `visual` read as BGRx: 32 bits each,
    /// little endian, red, green and blue in the low three bytes from the
    /// top (and alpha above them at depth 32).
    bool reads_bgrx(xcb_visualid_t visual, uint8_t depth) const;
    /// Whether the screen's own pixels do.
    bool reads_bgrx() const { return reads_bgrx(screen_->root_visual, screen_->root_depth); }

    /// The atoms of `names`, interned at once; XCB_ATOM_NONE for any the
    /// server would not intern.
    std::vector<xcb_atom_t> atoms(std::initializer_list<std::string_view> names) const;

private:
    struct Disconnect {
        void operator()(xcb_connection_t* connection) const noexcept { xcb_disconnect(connection); }
    };

    explicit Connection(xcb_connection_t* connection) : connection_(connection) {}

    std::unique_ptr<xcb_connection_t, Disconnect> connection_;
    const xcb_screen_t* screen_ = nullptr;
};

/// A property asked for, to be taken with take_property() after others are
/// asked: up to 64 KiB of it, of any type.
xcb_get_property_cookie_t ask_property(const Connection& connection, xcb_window_t window,
                                       xcb_atom_t property);

/// What was asked for by `cookie`: its bytes and type; none if the window
/// has no such property (or is gone).
struct Property {
    std::string bytes;
    xcb_atom_t type = XCB_ATOM_NONE;
    uint8_t format = 0;  ///< 8, 16 or 32 bits an item

    /// Its items of 32 bits: atoms, windows, cardinals.
    std::vector<uint32_t> words() const;
};
std::optional<Property> take_property(const Connection& connection,
                                      xcb_get_property_cookie_t cookie);

/// The name of `atom`; empty if the server says none.
std::string atom_name(const Connection& connection, xcb_atom_t atom);

}  // namespace ratcast::xcb
