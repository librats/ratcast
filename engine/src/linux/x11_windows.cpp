#include "linux/x11_windows.h"

#include <unistd.h>

#include <algorithm>
#include <optional>
#include <string_view>

namespace ratcast::x11 {
namespace {

/// The atoms read here, interned at once.
enum Atom : size_t {
    kClientListStacking,
    kClientList,
    kNetWmName,
    kUtf8String,
    kWindowType,
    kPid,
    kGtkFrameExtents,
    // Window types left out: none a user would share.
    kTypeDesktop,
    kTypeDock,
    kTypeToolbar,
    kTypeMenu,
    kTypeSplash,
    kTypeDropdownMenu,
    kTypePopupMenu,
    kTypeTooltip,
    kTypeNotification,
    kTypeCombo,
    kTypeDnd,
    kAtoms,
};

std::vector<xcb_atom_t> intern(const xcb::Connection& connection) {
    return connection.atoms({
        "_NET_CLIENT_LIST_STACKING",
        "_NET_CLIENT_LIST",
        "_NET_WM_NAME",
        "UTF8_STRING",
        "_NET_WM_WINDOW_TYPE",
        "_NET_WM_PID",
        "_GTK_FRAME_EXTENTS",
        "_NET_WM_WINDOW_TYPE_DESKTOP",
        "_NET_WM_WINDOW_TYPE_DOCK",
        "_NET_WM_WINDOW_TYPE_TOOLBAR",
        "_NET_WM_WINDOW_TYPE_MENU",
        "_NET_WM_WINDOW_TYPE_SPLASH",
        "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
        "_NET_WM_WINDOW_TYPE_POPUP_MENU",
        "_NET_WM_WINDOW_TYPE_TOOLTIP",
        "_NET_WM_WINDOW_TYPE_NOTIFICATION",
        "_NET_WM_WINDOW_TYPE_COMBO",
        "_NET_WM_WINDOW_TYPE_DND",
    });
}

/// ISO 8859-1, as WM_NAME of type STRING is, in UTF-8.
std::string utf8_from_latin1(std::string_view text) {
    std::string utf8;
    utf8.reserve(text.size());
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x80) {
            utf8 += c;
        } else {
            utf8 += char(0xc0 | (byte >> 6));
            utf8 += char(0x80 | (byte & 0x3f));
        }
    }
    return utf8;
}

/// A window's title: _NET_WM_NAME in UTF-8, else WM_NAME (Latin-1 unless it
/// says UTF-8); its trailing NULs left out.
std::string title_of(const std::optional<xcb::Property>& net_name,
                     const std::optional<xcb::Property>& name, xcb_atom_t utf8) {
    std::string title;
    if (net_name && net_name->format == 8 && !net_name->bytes.empty()) {
        title = net_name->bytes;
    } else if (name && name->format == 8) {
        title = name->type == utf8 ? name->bytes : utf8_from_latin1(name->bytes);
    }
    while (!title.empty() && title.back() == '\0') title.pop_back();
    return title;
}

/// WM_CLASS's class, its second string: "Firefox" of "Navigator\0Firefox\0".
std::string program_of(const std::optional<xcb::Property>& wm_class) {
    if (!wm_class || wm_class->format != 8) return {};
    const std::string_view both = wm_class->bytes;
    const size_t end_of_instance = both.find('\0');
    if (end_of_instance == std::string_view::npos) return {};
    std::string_view program = both.substr(end_of_instance + 1);
    if (const size_t end = program.find('\0'); end != std::string_view::npos) {
        program = program.substr(0, end);
    }
    return std::string(program);
}

FrameExtents extents_of(const std::optional<xcb::Property>& property) {
    if (!property) return {};
    const std::vector<uint32_t> words = property->words();
    if (words.size() < 4) return {};
    return {.left = words[0], .right = words[1], .top = words[2], .bottom = words[3]};
}

/// The root's mapped children, the top one first: the windows there are
/// where no window manager lists them.
std::vector<xcb_window_t> mapped_children_of_root(const xcb::Connection& connection) {
    std::vector<xcb_window_t> mapped;
    const auto tree =
        xcb::reply(connection.get(), xcb_query_tree(connection.get(), connection.root()),
                   xcb_query_tree_reply);
    if (!tree) return mapped;
    const xcb_window_t* children = xcb_query_tree_children(tree.get());
    const int count = xcb_query_tree_children_length(tree.get());
    std::vector<xcb_get_window_attributes_cookie_t> asked;
    asked.reserve(size_t(count));
    for (int i = 0; i < count; ++i) {
        asked.push_back(xcb_get_window_attributes(connection.get(), children[i]));
    }
    for (int i = count - 1; i >= 0; --i) {  // bottom to top, as the tree lists them
        const auto attributes =
            xcb::reply(connection.get(), asked[size_t(i)], xcb_get_window_attributes_reply);
        if (attributes && attributes->map_state == XCB_MAP_STATE_VIEWABLE &&
            !attributes->override_redirect) {
            mapped.push_back(children[i]);
        }
    }
    return mapped;
}

}  // namespace

std::vector<WindowInfo> list_windows(const xcb::Connection& connection) {
    const std::vector<xcb_atom_t> atoms = intern(connection);
    xcb_connection_t* c = connection.get();

    // The window manager's list, bottom to top; or, with none, the root's.
    const xcb_get_property_cookie_t stacking_asked =
        xcb::ask_property(connection, connection.root(), atoms[kClientListStacking]);
    const xcb_get_property_cookie_t list_asked =
        xcb::ask_property(connection, connection.root(), atoms[kClientList]);
    const std::optional<xcb::Property> stacking = xcb::take_property(connection, stacking_asked);
    const std::optional<xcb::Property> list = xcb::take_property(connection, list_asked);
    std::vector<xcb_window_t> windows;
    bool managed = true;
    if (stacking && !stacking->words().empty()) {
        windows = stacking->words();
        std::ranges::reverse(windows);
    } else if (list && !list->words().empty()) {
        windows = list->words();  // in the order they were mapped: the newest first
        std::ranges::reverse(windows);
    } else {
        windows = mapped_children_of_root(connection);
        managed = false;
    }

    // All of every window's asked at once.
    struct Asked {
        xcb_get_property_cookie_t net_name, name, wm_class, type, pid, extents;
        xcb_get_geometry_cookie_t geometry;
        xcb_translate_coordinates_cookie_t position;
    };
    std::vector<Asked> asked;
    asked.reserve(windows.size());
    for (const xcb_window_t window : windows) {
        asked.push_back({
            .net_name = xcb::ask_property(connection, window, atoms[kNetWmName]),
            .name = xcb::ask_property(connection, window, XCB_ATOM_WM_NAME),
            .wm_class = xcb::ask_property(connection, window, XCB_ATOM_WM_CLASS),
            .type = xcb::ask_property(connection, window, atoms[kWindowType]),
            .pid = xcb::ask_property(connection, window, atoms[kPid]),
            .extents = xcb::ask_property(connection, window, atoms[kGtkFrameExtents]),
            .geometry = xcb_get_geometry(c, window),
            .position = xcb_translate_coordinates(c, window, connection.root(), 0, 0),
        });
    }

    const auto left_out = [&](xcb_atom_t type) {
        return std::find(atoms.begin() + kTypeDesktop, atoms.begin() + kAtoms, type) !=
               atoms.begin() + kAtoms;
    };
    std::vector<WindowInfo> listed;
    for (size_t i = 0; i < windows.size(); ++i) {
        const Asked& a = asked[i];
        const std::optional<xcb::Property> net_name = xcb::take_property(connection, a.net_name);
        const std::optional<xcb::Property> name = xcb::take_property(connection, a.name);
        const std::optional<xcb::Property> wm_class = xcb::take_property(connection, a.wm_class);
        const std::optional<xcb::Property> type = xcb::take_property(connection, a.type);
        const std::optional<xcb::Property> pid = xcb::take_property(connection, a.pid);
        const std::optional<xcb::Property> extents = xcb::take_property(connection, a.extents);
        const auto geometry = xcb::reply(c, a.geometry, xcb_get_geometry_reply);
        const auto position = xcb::reply(c, a.position, xcb_translate_coordinates_reply);
        if (!geometry || !position) continue;  // gone meanwhile

        // Its first type is the one it is taken for.
        if (type && !type->words().empty() && left_out(type->words().front())) continue;
        if (pid && !pid->words().empty() && pid->words().front() == uint32_t(getpid())) continue;

        WindowInfo info;
        info.window = windows[i];
        info.title = title_of(net_name, name, atoms[kUtf8String]);
        info.program = program_of(wm_class);
        if (!managed && info.title.empty() && info.program.empty()) continue;

        const FrameExtents shadow = extents_of(extents);
        if (shadow.left + shadow.right >= geometry->width ||
            shadow.top + shadow.bottom >= geometry->height) {
            continue;
        }
        info.x = position->dst_x + int32_t(shadow.left);
        info.y = position->dst_y + int32_t(shadow.top);
        info.width = geometry->width - shadow.left - shadow.right;
        info.height = geometry->height - shadow.top - shadow.bottom;
        listed.push_back(std::move(info));
    }
    return listed;
}

xcb_window_t toplevel_of(const xcb::Connection& connection, xcb_window_t window) {
    // A frame of a frame at most, in practice; a bound all the same.
    for (int depth = 0; depth < 16; ++depth) {
        const auto tree = xcb::reply(connection.get(), xcb_query_tree(connection.get(), window),
                                     xcb_query_tree_reply);
        if (!tree || tree->parent == connection.root() || tree->parent == XCB_WINDOW_NONE) {
            return window;
        }
        window = tree->parent;
    }
    return window;
}

FrameExtents frame_extents(const xcb::Connection& connection, xcb_window_t window) {
    const std::vector<xcb_atom_t> atoms = connection.atoms({"_GTK_FRAME_EXTENTS"});
    return extents_of(
        xcb::take_property(connection, xcb::ask_property(connection, window, atoms.front())));
}

}  // namespace ratcast::x11
