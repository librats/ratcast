#include "linux/xcb.h"

#include <cstring>

#include "librats/util/logger.h"

namespace ratcast::xcb {

Result<Connection> Connection::open() {
    int number = 0;
    xcb_connection_t* connection = xcb_connect(nullptr, &number);
    Connection opened(connection);  // disconnected on any return
    if (xcb_connection_has_error(connection)) {
        LOG_WARN("engine", "cannot connect to the X server");
        return fail(Errc::Unavailable);
    }
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(connection));
    for (int i = 0; i < number && screens.rem; ++i) xcb_screen_next(&screens);
    if (!screens.rem) return fail(Errc::Unavailable);
    opened.screen_ = screens.data;
    return opened;
}

bool Connection::has(xcb_extension_t* extension) const {
    const xcb_query_extension_reply_t* reply = xcb_get_extension_data(get(), extension);
    return reply && reply->present;
}

bool Connection::reads_bgrx(xcb_visualid_t visual_id, uint8_t depth) const {
    const xcb_setup_t* setup = xcb_get_setup(get());
    if (setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) return false;
    bool packed = false;
    for (xcb_format_iterator_t formats = xcb_setup_pixmap_formats_iterator(setup); formats.rem;
         xcb_format_next(&formats)) {
        if (formats.data->depth == depth) {
            packed = formats.data->bits_per_pixel == 32 && formats.data->scanline_pad == 32;
        }
    }
    if (!packed) return false;
    for (xcb_depth_iterator_t depths = xcb_screen_allowed_depths_iterator(screen_); depths.rem;
         xcb_depth_next(&depths)) {
        for (xcb_visualtype_iterator_t visuals = xcb_depth_visuals_iterator(depths.data);
             visuals.rem; xcb_visualtype_next(&visuals)) {
            const xcb_visualtype_t& visual = *visuals.data;
            if (visual.visual_id != visual_id) continue;
            return visual.red_mask == 0xff0000 && visual.green_mask == 0xff00 &&
                   visual.blue_mask == 0xff;
        }
    }
    return false;
}

std::vector<xcb_atom_t> Connection::atoms(std::initializer_list<std::string_view> names) const {
    std::vector<xcb_intern_atom_cookie_t> cookies;
    cookies.reserve(names.size());
    for (const std::string_view name : names) {
        cookies.push_back(xcb_intern_atom(get(), 0, uint16_t(name.size()), name.data()));
    }
    std::vector<xcb_atom_t> atoms;
    atoms.reserve(names.size());
    for (const xcb_intern_atom_cookie_t cookie : cookies) {
        const Reply<xcb_intern_atom_reply_t> interned = reply(get(), cookie, xcb_intern_atom_reply);
        atoms.push_back(interned ? interned->atom : xcb_atom_t{XCB_ATOM_NONE});
    }
    return atoms;
}

xcb_get_property_cookie_t ask_property(const Connection& connection, xcb_window_t window,
                                       xcb_atom_t property) {
    // Its length in 32-bit units: 64 KiB, more than any title or list here.
    return xcb_get_property(connection.get(), 0, window, property, XCB_GET_PROPERTY_TYPE_ANY, 0,
                            16 * 1024);
}

std::vector<uint32_t> Property::words() const {
    if (format != 32) return {};
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    return words;
}

std::optional<Property> take_property(const Connection& connection,
                                      xcb_get_property_cookie_t cookie) {
    const Reply<xcb_get_property_reply_t> answer =
        reply(connection.get(), cookie, xcb_get_property_reply);
    if (!answer || answer->type == XCB_ATOM_NONE) return std::nullopt;
    const auto* value = static_cast<const char*>(xcb_get_property_value(answer.get()));
    return Property{
        .bytes = std::string(value, size_t(xcb_get_property_value_length(answer.get()))),
        .type = answer->type,
        .format = answer->format,
    };
}

std::string atom_name(const Connection& connection, xcb_atom_t atom) {
    const auto name =
        reply(connection.get(), xcb_get_atom_name(connection.get(), atom), xcb_get_atom_name_reply);
    if (!name) return {};
    return {xcb_get_atom_name_name(name.get()),
            static_cast<size_t>(xcb_get_atom_name_name_length(name.get()))};
}

}  // namespace ratcast::xcb
