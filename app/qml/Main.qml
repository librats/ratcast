import QtCore
import QtQuick
// Qt makes every ToolTip from this module, in the style main() names: imported
// so that it is deployed with the app (windeployqt brings what is imported).
import QtQuick.Controls
import QtQuick.Controls.Material
// IconImage: an icon of icons/ outside a button, in the colour of its text.
import QtQuick.Controls.impl
import QtQuick.Dialogs
import QtQuick.Layouts
import Qt.labs.platform as Platform
import Ratcast.Call
import Ratcast.Update
import Ratcast.Video

// One window, three faces: the start (the rat, alive — RatLogo — a name, a
// room to make or a link to join), joining, and the room. CallController says which. In the room, the
// members down the side, each by their avatar — glowing green while heard, who
// is muted or deafened, whose camera and share are on — the share watched in the middle with the cameras beside
// it, what is said in a pane on the right (on a button that counts what is
// unread), and the controls along the bottom: microphone, sound, camera,
// sharing (and, while sharing, another screen or window shown in its place),
// chat, how the call goes (a panel on a button or Ctrl+I, its quality a dot),
// the groups and friends (a drawer over the room, who asks counted), leave — round buttons of icons (icons/: Lucide's), named on hovering, red
// while they keep this side unheard or unhearing. What this side shares it sees small in a corner of the stage, which
// it drags to another or hides; while another window is in use only that small
// picture rests, saying the share goes on, unless the settings keep it playing.
// A share watched may go full screen (F, a double click): only the share, on
// black, its controls and the cursor there while the mouse moves.
// The start also says what the updater does: a new version on its way, or in
// place and to restart into (UpdatePanel). The start and the panel open the
// folder the log is kept in. The app's menu, in the start's corner and among
// the room's controls: the settings (SettingsDialog), a check for updates, a
// problem or a feature told on GitHub, and About (AboutDialog). The
// window goes to the tray, if the settings say so, as it is minimized or closed —
// the room going on — and comes back from its icon.
// Narrow — a phone held upright — the room is one column: the stage on top,
// the members under it, chat and stats over both, and the controls that do
// not fit along the bottom in a menu. On Android, Back steps out of what is
// open, and in a room leaves the app to the background, the room going on.
ApplicationWindow {
    id: root

    required property string ratcastVersion
    required property string libratsVersion
    /// From the command line: join it at once.
    required property string link
    /// From the command line: print how a call goes every so many seconds.
    required property int statsEvery
    /// Where the app keeps its identities and its log.
    required property url dataFolder
    /// Qt's version, the system and its processor: for the About dialog and
    /// a report.
    required property string systemInfo

    readonly property bool inRoom: call.state === CallController.InRoom
    readonly property bool watching: call.watching.length > 0
    /// Cameras shown: this side's, if on, and the others'.
    readonly property int cameraTiles: (call.camera ? 1 : 0) + call.cameras
    /// One column: a phone held upright, or a window as narrow.
    readonly property bool compact: root.width < 720
    /// Android's: the whole screen to share, never a window of it; no tray,
    /// no folder to open.
    readonly property bool mobile: Qt.platform.os === "android"

    /// This side's own share seen in a corner while it shares: which one
    /// (left 0, right 1; top 0, bottom 2), and whether it is shown or hidden.
    property int ownShareCorner: 2
    property bool ownShareShown: true
    /// That picture is kept going: the window in use, or, if the settings say
    /// so, at least in sight (minimized or in the tray nothing draws it).
    readonly property bool ownShareLive: root.active
        || (settingsDialog.keepSharePreview
            && root.visibility !== Window.Minimized && root.visibility !== Window.Hidden)

    /// The share watched on the whole screen, or a camera, nothing else drawn.
    property bool fullScreen: false
    /// Whose share went full screen — another's, or none, ends it — and
    /// their name, to say so.
    property string fullScreenOf: ""
    property string fullScreenName: ""
    /// Whose camera is full screen in the share's place: a member's peer id,
    /// "self" for this side's own; "" for the share.
    property string fullScreenCamera: ""
    readonly property bool cameraFullScreen: fullScreen && fullScreenCamera.length > 0
    /// The picture full screen, on a phone, turned on its side as a film is
    /// watched (main.cpp): a share, or a camera's that is wider than high.
    readonly property bool onItsSide: fullScreen
        && (!cameraFullScreen || fullCamera.pictureWide)
    /// How the window was before, to go back to.
    property int windowedVisibility: Window.Windowed
    /// Said over the stage a few seconds: a share that ended full screen.
    property string stageNotice: ""
    /// How the window was shown last, to come back so from the tray.
    property int shownVisibility: Window.Windowed
    /// The tray has said once this run that the window went to it.
    property bool trayTold: false
    /// Qt quits (the tray's Quit, Back with nothing open, Android's activity
    /// gone; main.cpp sets it): the window closes for good.
    property bool quitting: false

    width: 1100
    height: 680
    visible: true
    title: "ratcast"
    color: root.fullScreen ? "black" : "#1e1f22"
    Material.theme: Material.Dark
    Material.accent: Material.Teal
    // A language written from right to left (Arabic) turns the layout round,
    // the dialogs' and menus' too (Language sets the direction).
    LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    // The people one knows: up for as long as the app is.
    PeopleController {
        id: people
    }

    CallController {
        id: call
        people: people
        video: picture
        preview: ownCamera
        // Hidden, or the window not the one in use — a game played over it —
        // nothing is made for it, nor drawn: the last picture stays.
        sharePreview: ownShare.visible && root.ownShareShown && root.ownShareLive ? ownShareView : null
        // In steps, so that a window being resized does not have every
        // picture made another size.
        sharePreviewSize: {
            const pixels = length => Math.ceil(length * ownShare.Screen.devicePixelRatio / 8) * 8
            return Qt.size(pixels(ownShare.across), pixels(ownShare.down))
        }
        sharePreviewFrameRate: settingsDialog.limitSharePreview ? 15 : 0
        statsEvery: root.statsEvery
    }

    // Nothing downloaded while a call needs the line.
    Updater {
        id: updater
        quiet: call.state !== CallController.Idle
    }

    Component.onCompleted: if (root.link.length > 0) call.join(root.link)

    /// A link the system opened the app with (links.h), or one given; "" when
    /// the app was only started again: a person's asked to be a friend, a
    /// device's asked to become them first, a room's joined as one given at
    /// the start is — with a room on, its own nothing to do, another's on
    /// asking; whether it was taken.
    function openLink(link) {
        if (!root.visible)
            root.fromTray()
        if (link.length === 0)
            return true
        if (people.isDeviceLink(link)) {
            joinAsDevice.link = link
            joinAsDevice.open()
            return true
        }
        if (people.isPersonLink(link)) {
            people.add(link)
            root.showFriends()
            return true
        }
        if (call.state !== CallController.Idle) {
            if (!call.isRoomLink(link))
                return false
            if (!call.isThisRoom(link)) {
                leaveForLink.link = link
                leaveForLink.open()
            }
            return true
        }
        call.join(link)
        return true
    }

    /// The friends shown: beside the start, or, narrow, in their drawer.
    function showFriends() {
        if (root.compact && call.state === CallController.Idle)
            friendsDrawer.open()
    }

    /// The name of the member watched, as the members' list shows it.
    function watchedName() {
        return root.memberName(call.watched.name ?? "", call.watched.peer ?? "")
    }

    /// Into full screen with the share watched, or out of it, back to the
    /// window as it was.
    function setFullScreen(on) {
        if (on === root.fullScreen || (on && !root.watching))
            return
        if (on) {
            root.windowedVisibility = root.visibility
            root.fullScreenOf = call.watching
            root.fullScreenName = root.watchedName()
            root.fullScreenCamera = ""
            root.fullScreen = true
            root.showFullScreen()
            chrome.wake()
        } else {
            root.fullScreen = false
            root.fullScreenCamera = ""
            root.visibility = root.windowedVisibility
        }
    }

    /// A camera on the whole screen: a member's (`id` its peer id), or this
    /// side's own ("self"); `name` whose it is.
    function setCameraFullScreen(id, name) {
        if (root.fullScreen)
            root.setFullScreen(false)
        root.windowedVisibility = root.visibility
        root.fullScreenOf = ""
        root.fullScreenName = name
        root.fullScreenCamera = id
        root.fullScreen = true
        root.showFullScreen()
        chrome.wake()
    }

    /// The camera full screen gone (turned off, or its member left): out.
    function cameraGone(id) {
        if (root.cameraFullScreen && root.fullScreenCamera === id)
            root.setFullScreen(false)
    }

    // The share full screen ended, or another plays in its place: out, and why.
    Connections {
        target: call
        function onWatchedChanged() {
            if (root.fullScreen && call.watched.peerId === root.fullScreenOf)
                root.fullScreenName = root.watchedName()
        }
        function onWatchingChanged() {
            if (!root.fullScreen || root.cameraFullScreen || call.watching === root.fullScreenOf)
                return
            root.setFullScreen(false)
            root.stageNotice = qsTr("%1 stopped sharing").arg(root.fullScreenName)
            stageNoticeTimer.restart()
        }
    }

    // The desktop may take the window out of full screen itself. Minimized,
    // it may go to the tray (a desktop that tells: Wayland's do not).
    onVisibilityChanged: {
        if (root.fullScreen && root.visibility !== Window.FullScreen
                && root.visibility !== Window.Minimized && root.visibility !== Window.Hidden)
            root.fullScreen = false
        if (root.visibility === Window.Windowed || root.visibility === Window.Maximized
                || root.visibility === Window.FullScreen)
            root.shownVisibility = root.visibility
        if (root.visibility === Window.Minimized && settingsDialog.minimizeToTray && tray.available)
            Qt.callLater(root.toTray)
    }

    onClosing: close => {
        if (root.mobile && !root.quitting && root.stepBack()) {
            close.accepted = false
            return
        }
        if (settingsDialog.closeToTray && tray.available && !root.quitting) {
            close.accepted = false
            root.toTray()
        }
    }

    /// The app sent to the background (main.cpp: Android's activity behind).
    signal toBackground()

    /// Android's Back: out of the groups and friends, a room's link being
    /// typed on the start, full screen, the chat
    /// or the stats, if open; in a room, the app to the background, the room
    /// going on. False when there is nothing to step out of: the app goes.
    function stepBack() {
        if (friendsDrawer.opened)
            friendsDrawer.close()
        else if (startColumn.linkOpen && call.state === CallController.Idle)
            startColumn.linkOpen = false
        else if (root.fullScreen)
            root.setFullScreen(false)
        else if (chatPane.shown)
            chatPane.shown = false
        else if (stats.shown)
            stats.shown = false
        else if (call.state !== CallController.Idle)
            root.toBackground()
        else
            return false
        return true
    }

    Shortcut {
        sequence: "Back"
        enabled: root.mobile
        onActivated: if (!root.stepBack()) Qt.quit()
    }

    /// The window hidden, its icon in the tray: the room goes on.
    function toTray() {
        root.hide()
        if (root.trayTold)
            return
        root.trayTold = true
        tray.showMessage("ratcast", root.inRoom ? qsTr("Still in the room, here in the tray.")
                                                : qsTr("Still here, in the tray."))
    }

    /// Back from the tray, as it was shown.
    function fromTray() {
        root.visibility = root.shownVisibility
        root.raise()
        root.requestActivate()
    }

    Platform.SystemTrayIcon {
        id: tray
        visible: available && (settingsDialog.minimizeToTray || settingsDialog.closeToTray)
        icon.source: "qrc:/ratcast/ratcast.png"
        tooltip: root.inRoom ? qsTr("ratcast: in a room") : "ratcast"
        onActivated: reason => {
            if (reason !== Platform.SystemTrayIcon.Context)
                root.fromTray()
        }

        menu: Platform.Menu {
            Platform.MenuItem {
                text: qsTr("Show ratcast")
                onTriggered: root.fromTray()
            }
            Platform.MenuItem {
                text: call.muted ? qsTr("Unmute") : qsTr("Mute")
                visible: root.inRoom
                onTriggered: call.muted = !call.muted
            }
            Platform.MenuItem {
                text: qsTr("Leave the room")
                visible: root.inRoom
                onTriggered: call.leave()
            }
            Platform.MenuSeparator {}
            Platform.MenuItem {
                text: qsTr("Quit")
                onTriggered: Qt.quit()
            }
        }
    }

    SettingsDialog {
        id: settingsDialog
        call: call
        people: people
        trayAvailable: tray.available
        // Wayland does not tell a window it was minimized.
        minimizedKnown: Qt.platform.pluginName !== "wayland"
    }

    AboutDialog {
        id: aboutDialog
        updater: updater
        call: call
        ratcastVersion: root.ratcastVersion
        libratsVersion: root.libratsVersion
        systemInfo: root.systemInfo
        onWhatsNew: whatsNewDialog.open()
    }

    WhatsNewDialog {
        id: whatsNewDialog
        updater: updater
    }

    /// The About dialog, a check for a newer version under way in it.
    function checkForUpdates() {
        aboutDialog.open()
        if (updater.supported && updater.state === Updater.Idle)
            updater.check()
    }

    /// A new issue on GitHub, in the browser: a problem told (`feature`
    /// false) or a feature asked for, what to say laid out and the versions
    /// under it.
    function reportIssue(feature) {
        let body = feature
            ? qsTr("**What would you like ratcast to do?**\n\n\n**What would it help you with?**\n\n")
            : qsTr("**What happened?**\n\n\n**What did you expect to happen?**\n\n\n**How can it be made to happen again?**\n1. \n\n")
        if (!feature && !root.mobile)
            body += qsTr("**The log**, if you are willing to share it: drag ratcast.log here, from the folder the menu's \"Open log folder\" opens.\n\n")
        body += "---\n" + aboutDialog.versions + "\n"
        Qt.openUrlExternally(updater.repository + "/issues/new?labels="
                             + (feature ? "enhancement" : "bug") + "&body=" + encodeURIComponent(body))
    }

    // The app's own menu, from the start and from the room: the settings, a
    // newer version, what each changed, a problem told or a feature asked for
    // on GitHub, and what this ratcast is.
    FittedMenu {
        id: appMenu

        // An item hidden takes no room.
        component AppMenuItem: MenuItem {
            height: visible ? implicitHeight : 0
        }

        AppMenuItem {
            text: qsTr("Settings")
            icon.source: "icons/settings.svg"
            onTriggered: settingsDialog.open()
        }
        AppMenuItem {
            text: updater.state === Updater.Installed
                  ? qsTr("Version %1 is ready").arg(updater.version) : qsTr("Check for updates")
            icon.source: "icons/refresh-cw.svg"
            onTriggered: root.checkForUpdates()
        }
        AppMenuItem {
            text: qsTr("What's new")
            icon.source: "icons/history.svg"
            onTriggered: whatsNewDialog.open()
        }
        AppMenuItem {
            text: qsTr("Open log folder")
            icon.source: "icons/folder-open.svg"
            visible: !root.mobile
            onTriggered: Qt.openUrlExternally(root.dataFolder)
        }
        MenuSeparator {}
        AppMenuItem {
            text: qsTr("Report a problem")
            icon.source: "icons/bug.svg"
            onTriggered: root.reportIssue(false)
        }
        AppMenuItem {
            text: qsTr("Suggest a feature")
            icon.source: "icons/lightbulb.svg"
            onTriggered: root.reportIssue(true)
        }
        MenuSeparator {}
        AppMenuItem {
            text: qsTr("About ratcast")
            icon.source: "icons/info.svg"
            onTriggered: aboutDialog.open()
        }
    }

    // Another device opened this person's device link: it may become them.
    Dialog {
        id: deviceAsks

        title: qsTr("A device asks to become you")
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(root.width - 48, 420)
        visible: people.deviceAsking.length > 0
        closePolicy: Popup.NoAutoClose

        Label {
            width: parent.width
            text: qsTr("“%1” opened your device link. Allowed, it gets your key and your friends, and is you from then on.")
                      .arg(people.deviceAsking)
            wrapMode: Text.Wrap
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Allow")
                icon.source: "icons/check.svg"
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Refuse")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
        onAccepted: people.allowDevice(true)
        onRejected: people.allowDevice(false)
    }

    // A friend rings: answered, their room joined (this one left); the first
    // of several, the others after.
    Dialog {
        id: ringDialog

        readonly property var ring: people.rings.length > 0 ? people.rings[0] : null

        title: qsTr("%1 is calling").arg(ring && ring.name.length > 0 ? ring.name : qsTr("Someone"))
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(root.width - 48, 420)
        visible: ring !== null
        closePolicy: Popup.NoAutoClose
        onVisibleChanged: if (visible) root.alert(0)

        Label {
            width: parent.width
            // To a group's room: a member of the group from then on.
            text: ringDialog.ring === null ? ""
                : ringDialog.ring.group.length > 0
                    ? (call.state === CallController.Idle
                        ? qsTr("Answer to join the group %1 and its room.")
                        : qsTr("Answer to leave this room and join the group %1 in its room."))
                          .arg(ringDialog.ring.group)
                : call.state === CallController.Idle
                    ? qsTr("Answer to join their room.")
                    : qsTr("Answer to leave this room and join theirs.")
            wrapMode: Text.Wrap
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Answer")
                icon.source: "icons/phone.svg"
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Decline")
                icon.source: "icons/phone-off.svg"
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
        onAccepted: if (ring) call.acceptRing(ring.id)
        onRejected: if (ring) people.answerRing(ring.id, false)
    }

    // An image of the chat, seen whole.
    ImageViewer {
        id: imageViewer
        call: call
    }

    // Files dropped anywhere on the room go with the next message: the chat
    // opened on them.
    DropArea {
        id: fileDrop
        anchors.fill: parent
        z: 100
        enabled: root.inRoom
        onEntered: drag => drag.accepted = drag.hasUrls
        onDropped: drop => {
            if (!drop.hasUrls)
                return
            call.attachFiles(drop.urls)
            chatPane.shown = true
            drop.accept(Qt.CopyAction)
        }

        Rectangle {
            anchors.fill: parent
            visible: fileDrop.containsDrag
            color: Qt.rgba(0, 0, 0, 0.6)
            border.width: 3
            border.color: Material.accent

            ColumnLayout {
                anchors.centerIn: parent
                spacing: 12

                Glyph {
                    Layout.alignment: Qt.AlignHCenter
                    glyph: "paperclip"
                    sourceSize: Qt.size(48, 48)
                    color: Material.accent
                    opacity: 1
                }
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Drop to send in the chat")
                    font.pixelSize: 20
                    font.bold: true
                }
            }
        }
    }

    // Someone sharing in a group's room this device is not in: told for a
    // while at the top, the window's icon flashing, and from the tray when
    // the window is in it; joined from here when in no room.
    Popup {
        id: shareNotice

        property string group
        property string text

        parent: Overlay.overlay
        x: (parent.width - width) / 2
        y: 12
        width: Math.min(root.width - 32, 420)
        padding: 12
        closePolicy: Popup.CloseOnEscape

        Timer {
            id: shareNoticeFor
            interval: 15000
            onTriggered: shareNotice.close()
        }

        RowLayout {
            width: parent.width
            spacing: 8

            Glyph {
                glyph: "screen-share"
                color: Material.accent
            }
            Label {
                Layout.fillWidth: true
                text: shareNotice.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            Button {
                text: qsTr("Join")
                icon.source: "icons/log-in.svg"
                highlighted: true
                visible: call.state === CallController.Idle
                onClicked: {
                    shareNotice.close()
                    if (!root.visible)
                        root.fromTray()
                    call.enter(shareNotice.group)
                }
            }
            ToolButton {
                display: AbstractButton.IconOnly
                icon.source: "icons/x.svg"
                onClicked: shareNotice.close()
            }
        }
    }

    // A recording kept: where, told at the top for a while, its folder
    // opened from here.
    Popup {
        id: recordedNotice

        parent: Overlay.overlay
        x: (parent.width - width) / 2
        y: 12 + (shareNotice.visible ? shareNotice.height + 8 : 0)
           + (friendNotice.visible ? friendNotice.height + 8 : 0)
        width: Math.min(root.width - 32, 420)
        padding: 12
        closePolicy: Popup.CloseOnEscape

        Timer {
            id: recordedNoticeFor
            interval: 10000
            onTriggered: recordedNotice.close()
        }
        Connections {
            target: call
            function onRecordedChanged() {
                recordedNotice.open()
                recordedNoticeFor.restart()
            }
        }

        RowLayout {
            width: parent.width
            spacing: 8

            Glyph {
                glyph: "save"
                color: Material.accent
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("The recording is saved: %1").arg(call.recorded.split(/[\\/]/).pop())
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            Button {
                text: qsTr("Show")
                icon.source: "icons/folder-open.svg"
                visible: !root.mobile
                onClicked: {
                    recordedNotice.close()
                    call.showRecorded()
                }
            }
            ToolButton {
                display: AbstractButton.IconOnly
                icon.source: "icons/x.svg"
                onClicked: recordedNotice.close()
            }
        }
    }

    // What came of being friends, told at the top over anything, a room or
    // full screen; one who asks answered from here too.
    Popup {
        id: friendNotice

        /// Who asks, their key in hex; "" when only told.
        property string asking
        property string text

        parent: Overlay.overlay
        x: (parent.width - width) / 2
        y: 12 + (shareNotice.visible ? shareNotice.height + 8 : 0)
        width: Math.min(root.width - 32, 420)
        padding: 12
        closePolicy: Popup.CloseOnEscape

        Timer {
            id: friendNoticeFor
            interval: friendNotice.asking.length > 0 ? 20000 : 6000
            onTriggered: friendNotice.close()
        }

        RowLayout {
            width: parent.width
            spacing: 8

            Glyph {
                glyph: "user-plus"
                color: Material.accent
            }
            Label {
                Layout.fillWidth: true
                text: friendNotice.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            ToolButton {
                display: AbstractButton.IconOnly
                icon.source: "icons/check.svg"
                icon.color: Material.color(Material.Green)
                visible: friendNotice.asking.length > 0
                onClicked: {
                    people.accept(friendNotice.asking)
                    friendNotice.close()
                }
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Accept")
            }
            // One who asks: declined. Only told: closed. An answer put off
            // is the timer's or Escape's, the request still in the list.
            ToolButton {
                display: AbstractButton.IconOnly
                icon.source: "icons/x.svg"
                onClicked: {
                    if (friendNotice.asking.length > 0)
                        people.decline(friendNotice.asking)
                    friendNotice.close()
                }
                ToolTip.visible: hovered && friendNotice.asking.length > 0
                ToolTip.text: qsTr("Decline")
            }
        }
    }

    Connections {
        target: people
        function onFriendNews(notice, asking) {
            friendNotice.asking = asking
            friendNotice.text = notice
            friendNotice.open()
            friendNoticeFor.restart()
            root.alert(0)
            if (tray.visible && !root.visible)
                tray.showMessage("ratcast", notice)
        }
        function onShares(group, groupName, name) {
            shareNotice.group = group
            shareNotice.text = qsTr("%1 is sharing in %2")
                .arg(name.length > 0 ? name : qsTr("Someone"))
                .arg(groupName.length > 0 ? groupName : qsTr("a group"))
            shareNotice.open()
            shareNoticeFor.restart()
            root.alert(0)
            if (tray.visible && !root.visible)
                tray.showMessage("ratcast", shareNotice.text)
        }
    }

    // A link to another room opened while in one: only on asking is this one
    // left for it, a share going on here perhaps.
    Dialog {
        id: leaveForLink

        property string link

        title: qsTr("Leave this room?")
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(root.width - 48, 420)

        Label {
            width: parent.width
            text: qsTr("The link leads to another room. Leave this one and join it?")
            wrapMode: Text.Wrap
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Leave and join")
                icon.source: "icons/log-in.svg"
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Stay")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
        onAccepted: call.joinInstead(link)
    }

    // A device link opened here: this device becomes its person, if they say yes.
    Dialog {
        id: joinAsDevice

        property string link

        title: qsTr("Become this person on this device?")
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(root.width - 48, 420)

        Label {
            width: parent.width
            text: qsTr("This device asks the one that made the link. Once it says yes, this device has that person's key and friends in place of its own.")
            wrapMode: Text.Wrap
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Ask")
                icon.source: "icons/smartphone.svg"
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Cancel")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
        onAccepted: if (people.joinAsDevice(link)) root.showFriends()
    }

    // The screens or the windows to share among, where the desktop has no
    // dialog of its own (X11) and on Windows: screens laid out as they stand
    // on the desktop, the main one chosen until another is; windows listed by
    // title, the top one first and chosen. Each with what it shows, as it
    // moves, where the system gives that (Windows), the windows then as tiles.
    // A double click shares at once. Closed, the share is off.
    Dialog {
        id: screenChooser

        readonly property var screens: call.screenChoices
        readonly property bool windows: screens.length > 0 && screens[0].window
        readonly property bool tiles: windows && screens[0].pictured
        property int chosen: 0
        // The desktop the screens make up, and how small it is drawn.
        readonly property real left: Math.min(...screens.map(s => s.x))
        readonly property real top: Math.min(...screens.map(s => s.y))
        readonly property real extentWidth: Math.max(1, Math.max(...screens.map(s => s.x + s.width)) - left)
        readonly property real extentHeight: Math.max(1, Math.max(...screens.map(s => s.y + s.height)) - top)

        /// `color` as seen through, at `alpha`.
        function tint(color, alpha) {
            return Qt.rgba(color.r, color.g, color.b, alpha)
        }

        title: windows ? qsTr("Share which window?") : qsTr("Share which screen?")
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(root.width - 48, tiles ? 760 : 560)
        closePolicy: Popup.CloseOnEscape
        onScreensChanged: {
            if (screens.length === 0) {
                close()
                return
            }
            chosen = windows ? 0 : Math.max(0, screens.findIndex(s => s.primary))
            open()
        }
        onAccepted: call.chooseScreen(chosen)
        // Closed any other way (Escape, Cancel): nothing shared. Answered
        // already, the screens are gone and this is not asked.
        onClosed: if (call.screenChoices.length > 0) call.chooseScreen(-1)

        ColumnLayout {
            width: parent.width

            Item {
                id: desktop

                readonly property real zoom: Math.min(width / screenChooser.extentWidth,
                                                       height / screenChooser.extentHeight)
                Layout.fillWidth: true
                implicitHeight: Math.min(240, width * screenChooser.extentHeight / screenChooser.extentWidth)
                visible: !screenChooser.windows

                Repeater {
                    model: screenChooser.windows ? [] : screenChooser.screens

                    AbstractButton {
                        id: screen

                        required property var modelData
                        required property int index
                        readonly property bool chosen: index === screenChooser.chosen
                        readonly property bool seen: shown.pictureSize.width > 0

                        // Centred, a little gap between screens side by side.
                        x: (desktop.width - screenChooser.extentWidth * desktop.zoom) / 2
                           + (modelData.x - screenChooser.left) * desktop.zoom + 3
                        y: (desktop.height - screenChooser.extentHeight * desktop.zoom) / 2
                           + (modelData.y - screenChooser.top) * desktop.zoom + 3
                        width: modelData.width * desktop.zoom - 6
                        height: modelData.height * desktop.zoom - 6
                        focus: chosen
                        hoverEnabled: true
                        bottomPadding: seen ? 6 : 0
                        Accessible.name: modelData.name
                        onClicked: screenChooser.chosen = index
                        onDoubleClicked: {
                            screenChooser.chosen = index
                            screenChooser.accept()
                        }
                        Keys.onReturnPressed: screenChooser.accept()

                        background: Rectangle {
                            radius: 6
                            color: screen.chosen ? screenChooser.tint(Material.accent, 0.22)
                                                 : screenChooser.tint(Material.foreground,
                                                                      screen.hovered ? 0.12 : 0.06)

                            // What is on it, its name on a band over that.
                            VideoView {
                                id: shown
                                anchors.fill: parent
                                anchors.margins: 2
                                opacity: screen.chosen || screen.hovered ? 1 : 0.75
                                Component.onCompleted: call.showChoice(screen.index, shown)
                                Component.onDestruction: call.showChoice(screen.index, null)
                            }
                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.margins: 2
                                height: Math.min(parent.height - 4, caption.implicitHeight + 8)
                                visible: screen.seen
                                color: Qt.rgba(0, 0, 0, 0.7)
                            }
                            Rectangle {
                                anchors.fill: parent
                                radius: 6
                                color: "transparent"
                                border.width: screen.chosen ? 2 : 1
                                border.color: screen.chosen ? Material.accent
                                                            : screenChooser.tint(Material.foreground, 0.3)
                            }
                        }
                        contentItem: ColumnLayout {
                            spacing: 2

                            Item { Layout.fillHeight: true }
                            Glyph {
                                Layout.alignment: Qt.AlignHCenter
                                glyph: "monitor"
                                color: screen.chosen ? Material.accent : Material.foreground
                                visible: screen.height > 72 && !screen.seen
                            }
                            ColumnLayout {
                                id: caption
                                Layout.fillWidth: true
                                spacing: 2

                                Label {
                                    Layout.fillWidth: true
                                    text: screen.modelData.name
                                    textFormat: Text.PlainText
                                    horizontalAlignment: Text.AlignHCenter
                                    elide: Text.ElideRight
                                    font.bold: screen.chosen
                                    color: screen.seen ? "white" : Material.foreground
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: screen.modelData.primary
                                          ? qsTr("%1 × %2, main").arg(screen.modelData.width).arg(screen.modelData.height)
                                          : qsTr("%1 × %2").arg(screen.modelData.width).arg(screen.modelData.height)
                                    horizontalAlignment: Text.AlignHCenter
                                    elide: Text.ElideRight
                                    font.pixelSize: 11
                                    opacity: 0.7
                                    visible: screen.height > 40
                                    color: screen.seen ? "white" : Material.foreground
                                }
                            }
                            Item {
                                Layout.fillHeight: true
                                visible: !screen.seen
                            }
                        }
                    }
                }
            }

            GridView {
                id: windowTiles

                readonly property int columns: Math.max(2, Math.floor(width / 200))
                Layout.fillWidth: true
                implicitHeight: Math.min(contentHeight, root.height - 240, 460)
                visible: screenChooser.tiles
                model: screenChooser.tiles ? screenChooser.screens : []
                cellWidth: Math.floor(width / columns)
                cellHeight: Math.round((cellWidth - 24) * 9 / 16) + 64
                cacheBuffer: 0  // a tile out of sight is a capture for nothing
                clip: true
                focus: visible
                currentIndex: screenChooser.chosen
                onCurrentIndexChanged: if (currentIndex >= 0) screenChooser.chosen = currentIndex
                Keys.onReturnPressed: screenChooser.accept()
                ScrollBar.vertical: ScrollBar {}

                delegate: Item {
                    id: tile

                    required property var modelData
                    required property int index
                    readonly property bool chosen: index === screenChooser.chosen
                    readonly property string name: modelData.name.length > 0 ? modelData.name
                                                                             : modelData.program

                    width: GridView.view.cellWidth
                    height: GridView.view.cellHeight

                    AbstractButton {
                        anchors.fill: parent
                        anchors.margins: 4
                        padding: 8
                        focusPolicy: Qt.NoFocus
                        hoverEnabled: true
                        Accessible.name: tile.name
                        onClicked: screenChooser.chosen = tile.index
                        onDoubleClicked: {
                            screenChooser.chosen = tile.index
                            screenChooser.accept()
                        }
                        ToolTip.visible: hovered && title.truncated
                        ToolTip.delay: 600
                        ToolTip.text: tile.name

                        background: Rectangle {
                            radius: 6
                            color: tile.chosen ? screenChooser.tint(Material.accent, 0.22)
                                 : parent.hovered ? screenChooser.tint(Material.foreground, 0.08)
                                 : "transparent"
                            border.width: tile.chosen ? 2 : 0
                            border.color: Material.accent
                        }
                        contentItem: ColumnLayout {
                            spacing: 2

                            // What it shows; until that is there, or with
                            // nothing to see (minimised), a window's sign.
                            Rectangle {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                Layout.bottomMargin: 4
                                radius: 4
                                color: screenChooser.tint(Material.foreground, 0.06)

                                Glyph {
                                    anchors.centerIn: parent
                                    glyph: "app-window"
                                    color: tile.chosen ? Material.accent : Material.foreground
                                    visible: picture.pictureSize.width <= 0
                                }
                                VideoView {
                                    id: picture
                                    anchors.fill: parent
                                    Component.onCompleted: call.showChoice(tile.index, picture)
                                    Component.onDestruction: call.showChoice(tile.index, null)
                                }
                            }
                            Label {
                                id: title
                                Layout.fillWidth: true
                                text: tile.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.bold: tile.chosen
                            }
                            Label {
                                Layout.fillWidth: true
                                text: tile.modelData.program
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pixelSize: 11
                                opacity: 0.7
                            }
                        }
                    }
                }
            }

            ListView {
                id: windowList

                Layout.fillWidth: true
                implicitHeight: Math.min(contentHeight, 320)
                visible: screenChooser.windows && !screenChooser.tiles
                model: visible ? screenChooser.screens : []
                clip: true
                focus: visible
                currentIndex: screenChooser.chosen
                // None, with nothing in it: the choice is not its own then.
                onCurrentIndexChanged: if (currentIndex >= 0) screenChooser.chosen = currentIndex
                Keys.onReturnPressed: screenChooser.accept()
                ScrollBar.vertical: ScrollBar {}

                delegate: ItemDelegate {
                    id: entry

                    required property var modelData
                    required property int index

                    width: ListView.view.width
                    highlighted: index === screenChooser.chosen
                    Accessible.name: modelData.name
                    onClicked: screenChooser.chosen = index
                    onDoubleClicked: {
                        screenChooser.chosen = index
                        screenChooser.accept()
                    }

                    // Chosen as a screen is: in the accent, apart from where
                    // the mouse is.
                    background: Rectangle {
                        radius: 6
                        color: entry.highlighted ? screenChooser.tint(Material.accent, 0.22)
                             : entry.hovered ? screenChooser.tint(Material.foreground, 0.08)
                             : "transparent"
                        border.width: entry.highlighted ? 2 : 0
                        border.color: Material.accent
                    }
                    contentItem: RowLayout {
                        spacing: 12

                        Glyph {
                            glyph: "app-window"
                            color: entry.highlighted ? Material.accent : Material.foreground
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0

                            Label {
                                Layout.fillWidth: true
                                text: entry.modelData.name.length > 0 ? entry.modelData.name
                                                                        : entry.modelData.program
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.bold: entry.highlighted
                            }
                            Label {
                                Layout.fillWidth: true
                                text: entry.modelData.program.length > 0
                                      ? qsTr("%1, %2 × %3").arg(entry.modelData.program)
                                            .arg(entry.modelData.width).arg(entry.modelData.height)
                                      : qsTr("%1 × %2").arg(entry.modelData.width).arg(entry.modelData.height)
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pixelSize: 11
                                opacity: 0.7
                            }
                        }
                    }
                }
            }
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Share")
                icon.source: "icons/screen-share.svg"
                highlighted: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("Cancel")
                flat: true
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
    }

    /// The name of the group of `id` (hex), or, until a member says it, its tag.
    function groupName(id) {
        const group = people.groups.find(g => g.id === id)
        if (!group)
            return qsTr("Room")
        return group.name.length > 0 ? group.name : qsTr("A group %1").arg(group.tag)
    }

    // The groups and the friends in a drawer of their own: narrow, over the
    // start; in a room, over its side, what is watched going on undimmed.
    // Whichever room is entered or left, it is out of the way.
    Drawer {
        id: friendsDrawer

        edge: Qt.RightEdge
        width: root.compact ? root.width : 360
        height: root.height
        interactive: root.compact && call.state === CallController.Idle
        dim: !root.inRoom

        Connections {
            target: call
            function onStateChanged() {
                friendsDrawer.close()
            }
        }

        ScrollView {
            anchors.fill: parent
            anchors.margins: 16
            contentWidth: availableWidth

            PeoplePanel {
                width: parent.width
                people: people
                call: call
            }
        }
        ToolButton {
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.margins: 8
            display: AbstractButton.IconOnly
            icon.source: "icons/x.svg"
            onClicked: friendsDrawer.close()
        }
    }

    Timer {
        id: stageNoticeTimer
        interval: 5000
        onTriggered: root.stageNotice = ""
    }

    // What is kept from one run to the next; the devices, by the controller.
    Settings {
        property alias name: call.name
        property alias server: call.server
        property alias shareVolume: call.shareVolume
        property alias ownShareCorner: root.ownShareCorner
        property alias ownShareShown: root.ownShareShown
    }
    Settings {
        category: "window"
        property alias minimizeToTray: settingsDialog.minimizeToTray
        property alias closeToTray: settingsDialog.closeToTray
        property alias keepSharePreview: settingsDialog.keepSharePreview
        property alias limitSharePreview: settingsDialog.limitSharePreview
    }

    /// What a member is called: its own name, or, until it says one, a
    /// stranger with its short id.
    function memberName(name, peer) {
        return name.length > 0 ? name : qsTr("Someone %1").arg(peer)
    }

    /// Who was in a room left, as recentRooms keeps them: three names at most.
    function recentNames(names) {
        if (names.length === 0)
            return qsTr("Someone without a name")
        const shown = names.slice(0, 3).join(", ")
        return names.length > 3 ? qsTr("%1 and %2 more").arg(shown).arg(names.length - 3) : shown
    }

    /// When a room was left: today's and yesterday's by the time alone.
    function leftWhen(left) {
        const day = date => new Date(date.getFullYear(), date.getMonth(), date.getDate()).getTime()
        const days = Math.round((day(new Date()) - day(left)) / 86400000)
        const time = left.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
        if (days === 0)
            return qsTr("left today at %1").arg(time)
        if (days === 1)
            return qsTr("left yesterday at %1").arg(time)
        return qsTr("left %1").arg(left.toLocaleString(Qt.locale(), Locale.ShortFormat))
    }

    /// A quality as a colour: "good", "fair", "poor", or none yet.
    /// `seconds` as a clock reads them: "4:07", "1:02:09".
    function clockTime(seconds) {
        const h = Math.floor(seconds / 3600)
        const m = Math.floor(seconds / 60) % 60
        const s = seconds % 60
        const two = n => (n < 10 ? "0" : "") + n
        return h > 0 ? h + ":" + two(m) + ":" + two(s) : m + ":" + two(s)
    }

    function qualityColor(quality) {
        switch (quality) {
        case "good": return Material.color(Material.Green)
        case "fair": return Material.color(Material.Amber)
        case "poor": return Material.color(Material.Red)
        default: return "#4e5058"
        }
    }

    /// A menu as wide as its widest item shown, within the window: Material's
    /// is of a fixed width, eliding the longer ones (a phone's Russian).
    component FittedMenu: Menu {
        width: {
            let widest = implicitWidth
            for (let i = 0; i < count; ++i) {
                const item = itemAt(i)
                if (item && item.visible)
                    widest = Math.max(widest, item.implicitWidth + leftPadding + rightPadding)
            }
            return Math.min(widest, root.width - 16)
        }
    }

    component Dot: Rectangle {
        implicitWidth: 10
        implicitHeight: 10
        radius: 5
    }

    // A name others chose: always plain text, never markup.
    component PlainLabel: Label {
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }

    /// How loud the share watched plays, beside the voices.
    component ShareVolume: RowLayout {
        spacing: 4

        Label {
            text: qsTr("Sound")
        }
        Slider {
            id: slider
            Layout.fillWidth: true
            Layout.preferredWidth: 140
            from: 0
            to: call.maxVolume
            stepSize: 0.05
            value: call.shareVolume
            onMoved: call.shareVolume = value
        }
        Label {
            Layout.preferredWidth: 40
            text: qsTr("%1%").arg(Math.round(slider.value * 100))
        }
    }

    component Badge: Label {
        font.pixelSize: 11
        opacity: 0.7
    }

    /// An icon of icons/ by its name, in the colour of the text beside it.
    /// A rounded backing on the start, its content one column inside.
    component StartCard: Rectangle {
        default property alias content: cardColumn.data
        property alias spacing: cardColumn.spacing
        property real padding: 16

        Layout.fillWidth: true
        implicitHeight: cardColumn.implicitHeight + 2 * padding
        radius: 12
        color: Qt.rgba(Material.foreground.r, Material.foreground.g, Material.foreground.b, 0.05)

        ColumnLayout {
            id: cardColumn
            anchors.fill: parent
            anchors.margins: parent.padding
            spacing: 8
        }
    }

    component Glyph: IconImage {
        /// Its name in icons/ (IconImage's own name is a theme's).
        property string glyph
        source: glyph.length > 0 ? "icons/" + glyph + ".svg" : ""
        sourceSize: Qt.size(16, 16)
        color: Material.foreground
        opacity: 0.8
    }

    /// A red dot beside a member recording the room, `tip` on hovering.
    component RecordingMark: Glyph {
        property string tip: qsTr("Recording the room")
        glyph: "circle-dot"
        color: Material.color(Material.Red)
        opacity: 1
        HoverHandler {
            id: markHover
        }
        ToolTip.visible: markHover.hovered
        ToolTip.text: tip
    }

    /// A button of the call's: round, its icon alone, its name (or `tip`) on
    /// hovering. `alarm` paints it red: this side unheard or unhearing.
    component CallButton: RoundButton {
        id: callButton
        property string iconName
        property string tip: text
        property bool alarm: false
        /// A number in its corner: messages unread.
        property int count: 0
        /// A dot in its corner, in this colour: the call's quality.
        property color dot: "transparent"

        Layout.preferredWidth: 52
        Layout.preferredHeight: 52
        topInset: 2
        bottomInset: 2
        leftInset: 2
        rightInset: 2
        display: AbstractButton.IconOnly
        icon.source: "icons/" + iconName + ".svg"
        icon.width: 22
        icon.height: 22
        Material.background: alarm ? Material.color(Material.Red, Material.Shade700) : undefined
        ToolTip.visible: hovered && tip.length > 0
        ToolTip.text: tip
        ToolTip.delay: 300

        Rectangle {
            anchors.right: parent.right
            anchors.top: parent.top
            visible: callButton.count > 0
            width: Math.max(height, unreadLabel.implicitWidth + 8)
            height: 18
            radius: height / 2
            color: Material.color(Material.Red)

            Label {
                id: unreadLabel
                anchors.centerIn: parent
                text: callButton.count > 99 ? "99+" : callButton.count
                font.pixelSize: 11
                font.bold: true
                color: "white"
            }
        }
        Dot {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 3
            visible: callButton.dot.a > 0
            color: callButton.dot
            border.color: root.color
            border.width: 2
            implicitWidth: 14
            implicitHeight: 14
            radius: 7
        }
    }

    // ── The start ───────────────────────────────────────────────────────────

    // The app's menu, in the corner; a dot for a newer version in place.
    RoundButton {
        id: startMenuButton

        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 8
        z: 1  // over the start, which scrolls under it
        visible: call.state === CallController.Idle
        flat: true
        icon.source: "icons/menu.svg"
        icon.width: 22
        icon.height: 22
        ToolTip.visible: hovered
        ToolTip.text: qsTr("Menu")
        ToolTip.delay: 300
        onClicked: appMenu.popup(startMenuButton, 0, startMenuButton.height)

        Dot {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 6
            visible: updater.state === Updater.Installed
            color: Material.accent
        }
    }

    // Narrow, the groups and the friends a drawer away, from the other corner;
    // a dot while someone asks to be a friend.
    RoundButton {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 8
        z: 1  // over the start, which scrolls under it
        visible: call.state === CallController.Idle && root.compact
        flat: true
        icon.source: "icons/users.svg"
        icon.width: 22
        icon.height: 22
        ToolTip.visible: hovered
        ToolTip.text: people.asking > 0 ? qsTr("Groups and friends (%1 asking)").arg(people.asking)
                                        : qsTr("Groups and friends")
        ToolTip.delay: 300
        onClicked: friendsDrawer.open()

        Dot {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 6
            visible: people.asking > 0
            color: Material.accent
        }
    }

    // Wide, the friends beside the start.
    Pane {
        id: friendsPane

        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 320
        visible: call.state === CallController.Idle && !root.compact
        Material.elevation: 2

        ScrollView {
            anchors.fill: parent
            contentWidth: availableWidth

            PeoplePanel {
                width: parent.width
                people: people
                call: call
            }
        }
    }

    // Scrolled where the window is too low for it all (a phone on its side);
    // in the middle of what the friends leave where it is not.
    Flickable {
        id: startScroll
        anchors.fill: parent
        anchors.rightMargin: friendsPane.visible ? friendsPane.width : 0
        contentHeight: Math.max(height, startColumn.implicitHeight + 32)
        boundsBehavior: Flickable.StopAtBounds
        visible: call.state === CallController.Idle
        ScrollBar.vertical: ScrollBar {}
        // Back from a room, the start as it first is.
        onVisibleChanged: if (!visible) startColumn.linkOpen = false

        ColumnLayout {
            id: startColumn
            /// The field for a room's link shown, under the two ways in.
            property bool linkOpen: false
            /// The name being changed: its field in place of it.
            property bool nameOpen: false
            /// Its field shown: while it changes, while it has the focus, and
            /// while there is no name.
            readonly property bool nameShown: nameOpen || nameField.activeFocus
                                              || people.name.length === 0

            x: (startScroll.width - width) / 2
            y: Math.max(16, (startScroll.height - implicitHeight) / 2)
            width: Math.min(startScroll.width - 32, 420)
            spacing: 16

            // As large as the rest leaves room for; none where that is less
            // than its least (a phone on its side).
            RatLogo {
                /// The height the rest leaves it: the title over it a little.
                readonly property real room: startScroll.height - 32 - startTitle.implicitHeight
                                             - startRest.implicitHeight - 2 * startColumn.spacing + 8

                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: Math.min(startColumn.width, 440,
                                                room * implicitWidth / implicitHeight)
                Layout.preferredHeight: Layout.preferredWidth * implicitHeight / implicitWidth
                visible: room >= 140 * implicitHeight / implicitWidth
                running: visible && startScroll.visible && root.visibility !== Window.Minimized
                         && root.visibility !== Window.Hidden
            }

            // The name and which ratcast this is, the About dialog a click away.
            ColumnLayout {
                id: startTitle
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: -8
                spacing: 0

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "ratcast"
                    font.pixelSize: 32
                    font.bold: true
                }
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: "v" + root.ratcastVersion + "  ·  librats " + root.libratsVersion
                    font.pixelSize: 12
                    opacity: versionHover.hovered ? 0.9 : 0.5

                    HoverHandler {
                        id: versionHover
                        cursorShape: Qt.PointingHandCursor
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                    }
                    TapHandler {
                        onTapped: aboutDialog.open()
                    }
                    ToolTip.visible: versionHover.hovered
                    ToolTip.text: qsTr("About ratcast")
                    ToolTip.delay: 300
                }
            }

            ColumnLayout {
                id: startRest
                Layout.fillWidth: true
                spacing: 16

                // A new version on its way or in place, only while there is
                // one: checking and updating by itself are the About dialog's.
                StartCard {
                    visible: startUpdate.news

                    UpdatePanel {
                        id: startUpdate
                        Layout.fillWidth: true
                        updater: updater
                        controls: false
                        onWhatsNew: whatsNewDialog.open()
                    }
                }

                // Who this is, and the two ways into a room.
                StartCard {
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        visible: !startColumn.nameShown

                        Avatar {
                            name: people.name
                            tag: people.tag
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0

                            Label {
                                Layout.fillWidth: true
                                text: people.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pixelSize: 16
                            }
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Your name, as the others see it")
                                elide: Text.ElideRight
                                font.pixelSize: 11
                                opacity: 0.6
                            }
                        }
                        ToolButton {
                            display: AbstractButton.IconOnly
                            icon.source: "icons/pencil.svg"
                            onClicked: {
                                startColumn.nameOpen = true
                                nameField.forceActiveFocus()
                                nameField.selectAll()
                            }
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Change your name")
                            ToolTip.delay: 300
                        }
                    }
                    // In its place while it changes, and while there is none.
                    RowLayout {
                        Layout.fillWidth: true
                        visible: startColumn.nameShown

                        TextField {
                            id: nameField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Your name, as the others see it")
                            text: people.name
                            maximumLength: 32
                            onTextEdited: people.name = text
                            onEditingFinished: startColumn.nameOpen = false
                            Keys.onEscapePressed: startColumn.forceActiveFocus()
                        }
                        ToolButton {
                            display: AbstractButton.IconOnly
                            icon.source: "icons/check.svg"
                            highlighted: true
                            visible: people.name.length > 0
                            onClicked: startColumn.forceActiveFocus()
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Material.foreground
                        opacity: 0.08
                    }

                    // Side by side where both fit whole; narrower, one under another.
                    GridLayout {
                        Layout.fillWidth: true
                        columns: width >= 2 * Math.max(makeRoom.implicitWidth, joinByLink.implicitWidth)
                                 + columnSpacing ? 2 : 1
                        columnSpacing: 8
                        rowSpacing: 0

                        Button {
                            id: makeRoom
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1  // columns alike
                            text: qsTr("Make a room")
                            icon.source: "icons/plus.svg"
                            highlighted: true
                            onClicked: call.create()
                        }
                        Button {
                            id: joinByLink
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            text: qsTr("Join by link")
                            icon.source: "icons/log-in.svg"
                            checkable: true
                            checked: startColumn.linkOpen
                            onClicked: {
                                startColumn.linkOpen = !startColumn.linkOpen
                                if (startColumn.linkOpen)
                                    linkField.forceActiveFocus()
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: startColumn.linkOpen

                        TextField {
                            id: linkField
                            Layout.fillWidth: true
                            placeholderText: qsTr("A room's link")
                            onAccepted: if (text.trim().length > 0) root.openLink(text.trim())
                            Keys.onEscapePressed: startColumn.linkOpen = false
                        }
                        ToolButton {
                            display: AbstractButton.IconOnly
                            icon.source: "icons/log-in.svg"
                            highlighted: true
                            enabled: linkField.text.trim().length > 0
                            onClicked: root.openLink(linkField.text.trim())
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Join")
                            ToolTip.delay: 300
                        }
                        ToolButton {
                            display: AbstractButton.IconOnly
                            icon.source: "icons/x.svg"
                            onClicked: startColumn.linkOpen = false
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Cancel")
                            ToolTip.delay: 300
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: call.notice
                        color: Material.color(Material.Orange)
                        visible: text.length > 0
                    }
                }

                // The rooms last left, a way back without their link: whoever
                // is still there is met again.
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    visible: call.recentRooms.length > 0

                    Label {
                        Layout.leftMargin: 4
                        text: qsTr("Recent rooms")
                        font.pixelSize: 12
                        opacity: 0.6
                    }
                    StartCard {
                        padding: 4
                        spacing: 0

                        Repeater {
                            model: call.recentRooms

                            ItemDelegate {
                                id: recent
                                required property var modelData
                                Layout.fillWidth: true
                                leftPadding: 12
                                rightPadding: 4
                                topPadding: 4
                                bottomPadding: 4
                                onClicked: root.openLink(modelData.link)

                                contentItem: RowLayout {
                                    spacing: 12

                                    Glyph {
                                        glyph: "history"
                                    }
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 0

                                        Label {
                                            Layout.fillWidth: true
                                            text: root.recentNames(recent.modelData.names)
                                            textFormat: Text.PlainText
                                            elide: Text.ElideRight
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            text: root.leftWhen(recent.modelData.left)
                                            elide: Text.ElideRight
                                            font.pixelSize: 11
                                            opacity: 0.6
                                        }
                                    }
                                    ToolButton {
                                        display: AbstractButton.IconOnly
                                        icon.source: "icons/log-in.svg"
                                        highlighted: true
                                        onClicked: root.openLink(recent.modelData.link)
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Join")
                                    }
                                    ToolButton {
                                        display: AbstractButton.IconOnly
                                        icon.source: "icons/x.svg"
                                        onClicked: call.forgetRoom(recent.modelData.link)
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Forget")
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // ── Joining ─────────────────────────────────────────────────────────────

    // The rat sending its signal while the room is looked for.
    ColumnLayout {
        anchors.centerIn: parent
        spacing: 12
        visible: call.state === CallController.Joining

        RatLogo {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: Math.min(root.width - 48, 260)
            Layout.preferredHeight: Layout.preferredWidth * implicitHeight / implicitWidth
            running: parent.visible
        }
        Label {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Joining the room…")
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Cancel")
            icon.source: "icons/x.svg"
            flat: true
            onClicked: call.leave()
        }
    }

    // ── The room ────────────────────────────────────────────────────────────

    // Who is in it, and how to bring others; narrow, under the stage, the
    // first invite only until the others are asked for.
    Pane {
        id: side

        // Sizes bound, not anchors let go: an anchor taken away leaves the
        // size it gave, which a binding that did not change does not undo.
        anchors.left: parent.left
        anchors.top: root.compact ? stage.bottom : parent.top
        anchors.bottom: controls.top
        width: root.compact ? parent.width : 280
        visible: root.inRoom && !root.fullScreen
        Material.elevation: 2

        // Scrolled as one when it does not fit (a phone on its side, a share
        // above it): the members always within reach.
        Flickable {
            id: sideScroll
            anchors.fill: parent
            contentHeight: sideColumn.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            ColumnLayout {
                id: sideColumn
                width: sideScroll.width
                spacing: 8

                PlainLabel {
                    Layout.fillWidth: true
                    text: call.group.length > 0 ? root.groupName(call.group) : qsTr("Room")
                    font.pixelSize: 20
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    text: call.group.length > 0 ? qsTr("Send the group's link to whoever is to join:")
                                                : qsTr("Send the link to whoever is to join:")
                    wrapMode: Text.Wrap
                    opacity: 0.7
                    font.pixelSize: 12
                }

                // The one link that works anywhere, the first invite; the others,
                // this device's addresses, a menu away.
                Rectangle {
                    id: invite

                    readonly property string link: call.invites.length > 0 ? call.invites[0] : ""
                    property bool copied: false

                    Layout.fillWidth: true
                    implicitHeight: inviteColumn.implicitHeight + 16
                    radius: 8
                    color: Qt.rgba(Material.foreground.r, Material.foreground.g, Material.foreground.b,
                                   0.06)

                    Timer {
                        id: copiedShown
                        interval: 1500
                        onTriggered: invite.copied = false
                    }

                    ColumnLayout {
                        id: inviteColumn
                        anchors.fill: parent
                        anchors.margins: 8
                        anchors.leftMargin: 12
                        anchors.topMargin: 2
                        spacing: 0

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 0

                            Label {
                                Layout.fillWidth: true
                                text: invite.link.replace(/^https:\/\//, "")
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pixelSize: 12
                                opacity: 0.8
                            }
                            ToolButton {
                                display: AbstractButton.IconOnly
                                icon.source: "icons/qr-code.svg"
                                onClicked: inviteQr.open()
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Show it as a QR code")
                            }
                            ToolButton {
                                display: AbstractButton.IconOnly
                                icon.source: "icons/ellipsis.svg"
                                visible: call.invites.length > 1
                                onClicked: otherInvites.open()
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Links for the same network")
                            }
                        }
                        Button {
                            Layout.fillWidth: true
                            text: invite.copied ? qsTr("Copied") : qsTr("Copy the link")
                            icon.source: invite.copied ? "icons/check.svg" : "icons/copy.svg"
                            highlighted: true
                            onClicked: {
                                call.copy(invite.link)
                                invite.copied = true
                                copiedShown.restart()
                            }
                        }
                    }
                }

                Popup {
                    id: inviteQr

                    parent: Overlay.overlay
                    anchors.centerIn: parent
                    modal: true
                    padding: 16

                    ColumnLayout {
                        spacing: 8

                        QrCode {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: 240
                            Layout.preferredHeight: 240
                            text: invite.link
                        }
                        Label {
                            Layout.maximumWidth: 240
                            text: qsTr("Point a phone's camera at it to join the room there.")
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                            opacity: 0.7
                        }
                    }
                }

                // This device's addresses: straight to it, for someone on the
                // same network — no internet needed, nor a server.
                Dialog {
                    id: otherInvites

                    parent: Overlay.overlay
                    anchors.centerIn: parent
                    width: Math.min(root.width - 32, 480)
                    modal: true
                    title: qsTr("Links for the same network")
                    standardButtons: Dialog.Close

                    ColumnLayout {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            text: qsTr("These lead straight to this device, by its address on each network it is on: for someone on the same Wi-Fi or network, even with no internet. Anywhere else, send the main link.")
                            wrapMode: Text.Wrap
                            opacity: 0.7
                        }
                        Repeater {
                            model: call.invites.slice(1)

                            RowLayout {
                                required property string modelData
                                Layout.fillWidth: true

                                TextField {
                                    Layout.fillWidth: true
                                    readOnly: true
                                    text: modelData
                                    selectByMouse: true
                                    font.pixelSize: 12
                                }
                                ToolButton {
                                    display: AbstractButton.IconOnly
                                    icon.source: "icons/copy.svg"
                                    onClicked: call.copy(modelData)
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Copy the link")
                                }
                            }
                        }
                    }
                }

                Label {
                    Layout.topMargin: 8
                    text: qsTr("In the room")
                    font.bold: true
                }

                // This side first.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Avatar {
                        Layout.margins: 6
                        name: call.name
                        tag: people.tag
                        speaking: call.speaking && !call.muted && !call.deafened
                    }
                    PlainLabel {
                        Layout.fillWidth: true
                        text: qsTr("%1 (you)").arg(root.memberName(call.name, ""))
                    }
                    RecordingMark {
                        visible: call.recording.length > 0
                        tip: qsTr("You are recording the room")
                    }
                    Glyph {
                        glyph: "screen-share"
                        visible: call.sharing
                    }
                    Glyph {
                        glyph: call.deafened ? "headphone-off" : "mic-off"
                        visible: call.deafened || call.muted
                    }
                }

                ListView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: contentHeight
                    interactive: false
                    model: call.members

                    delegate: Item {
                        id: member
                        required property string peerId
                        required property string peer
                        required property string name
                        required property bool muted
                        required property bool deafened
                        required property bool recording
                        required property bool speaking
                        required property bool sharing
                        required property bool reconnecting
                        required property real volume
                        required property bool mutedHere
                        required property string person
                        required property string tag
                        required property bool isFriend
                        required property bool befriendable
                        width: ListView.view.width
                        height: memberRow.implicitHeight

                        // A click anywhere along it: how loud they are heard here.
                        Rectangle {
                            anchors.fill: parent
                            radius: 6
                            color: Material.foreground
                            opacity: memberHover.hovered ? 0.07 : 0
                            Behavior on opacity {
                                NumberAnimation {
                                    duration: 100
                                }
                            }
                        }
                        HoverHandler {
                            id: memberHover
                            cursorShape: Qt.PointingHandCursor
                            // A touch hovers nothing: no tip or highlight left behind.
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                        }
                        TapHandler {
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            onTapped: hearing.open()
                        }

                        RowLayout {
                            id: memberRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 8

                            Avatar {
                                Layout.margins: 6
                                name: member.name
                                // One with no card yet still a colour of their own.
                                tag: member.tag.length > 0 ? member.tag : member.peer
                                speaking: member.speaking
                                reconnecting: member.reconnecting
                            }
                            PlainLabel {
                                Layout.fillWidth: true
                                text: root.memberName(member.name, member.peer)
                                opacity: member.speaking ? 1 : 0.85
                            }
                            // Whose: four characters that tell two of a name apart.
                            Badge {
                                text: member.tag
                                opacity: 0.45
                                visible: text.length > 0
                            }
                            Glyph {
                                glyph: "user"
                                visible: member.isFriend
                            }
                            RecordingMark {
                                visible: member.recording
                            }
                            Badge {
                                text: member.mutedHere ? qsTr("off for you")
                                                       : member.volume !== 1
                                                         ? qsTr("%1%").arg(Math.round(member.volume * 100))
                                                         : ""
                            }
                            Badge {
                                text: member.reconnecting ? qsTr("reconnecting…") : ""
                                color: Material.color(Material.Orange)
                            }
                            Glyph {
                                glyph: member.deafened ? "headphone-off" : "mic-off"
                                visible: !member.reconnecting && (member.deafened || member.muted)
                            }
                            Button {
                                visible: member.sharing
                                flat: true
                                font.pixelSize: 11
                                icon.source: call.watching === member.peerId ? "icons/eye.svg"
                                                                             : "icons/tv-minimal-play.svg"
                                icon.width: 16
                                icon.height: 16
                                text: call.watching === member.peerId ? qsTr("Watching") : qsTr("Watch")
                                enabled: call.watching !== member.peerId
                                onClicked: call.watch(member.peerId)
                            }
                        }

                        Popup {
                            id: hearing
                            y: member.height
                            width: member.width
                            padding: 12
                            background: Rectangle {
                                color: "#111214"
                                radius: 6
                                border.color: "#4e5058"
                            }

                            ColumnLayout {
                                anchors.fill: parent
                                spacing: 4

                                PlainLabel {
                                    Layout.fillWidth: true
                                    text: qsTr("%1, for you").arg(root.memberName(member.name, member.peer))
                                    font.bold: true
                                }
                                // Whose the member is, and being friends.
                                RowLayout {
                                    Layout.fillWidth: true
                                    visible: member.person.length > 0

                                    Label {
                                        Layout.fillWidth: true
                                        wrapMode: Text.Wrap
                                        font.pixelSize: 12
                                        opacity: 0.7
                                        text: member.person === people.person
                                              ? qsTr("You, on another device")
                                              : member.isFriend ? qsTr("Your friend")
                                              : member.befriendable ? ""
                                              : qsTr("Asked to be your friend")
                                        visible: text.length > 0
                                    }
                                    Button {
                                        text: qsTr("Add friend")
                                        icon.source: "icons/user-plus.svg"
                                        flat: true
                                        visible: member.befriendable
                                        onClicked: call.addFriend(member.peerId)
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    enabled: !member.mutedHere

                                    Slider {
                                        id: volume
                                        Layout.fillWidth: true
                                        from: 0
                                        to: call.maxVolume
                                        stepSize: 0.05
                                        value: member.volume
                                        onMoved: call.setVolume(member.peerId, value)
                                    }
                                    Label {
                                        Layout.preferredWidth: 40
                                        horizontalAlignment: Text.AlignRight
                                        text: qsTr("%1%").arg(Math.round(volume.value * 100))
                                    }
                                }
                                RowLayout {
                                    CheckBox {
                                        text: qsTr("Mute for me")
                                        checked: member.mutedHere
                                        onToggled: call.setMutedHere(member.peerId, checked)
                                    }
                                    Item {
                                        Layout.fillWidth: true
                                    }
                                    Button {
                                        text: qsTr("Reset")
                                        icon.source: "icons/rotate-ccw.svg"
                                        flat: true
                                        visible: member.volume !== 1
                                        onClicked: {
                                            call.setVolume(member.peerId, 1)
                                            volume.value = 1
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // A friend rung to this room, until they answer.
                RowLayout {
                    Layout.fillWidth: true
                    visible: people.ringing.name !== undefined
                    spacing: 8

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Calling %1…").arg(people.ringing.name ? people.ringing.name : qsTr("Someone"))
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                    }
                    ToolButton {
                        display: AbstractButton.IconOnly
                        icon.source: "icons/phone-off.svg"
                        onClicked: people.hangUp()
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Stop calling")
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: call.notice
                    color: Material.color(Material.Orange)
                    visible: text.length > 0
                }
            }
        }
    }

    // The share watched, and the cameras: beside it, or alone in the middle;
    // full screen, the share alone on the whole of it. Narrow, across the top:
    // the share as wide as it is, its buttons and the cameras under it.
    Item {
        id: stage
        readonly property bool camerasBeside: root.watching && root.cameraTiles > 0
                                              && !root.fullScreen && !root.compact
        /// Narrow, the top of one column.
        readonly property bool column: root.compact && !root.fullScreen
        anchors.left: root.fullScreen || root.compact ? parent.left : side.right
        anchors.right: chatPane.visible && !root.compact ? chatPane.left : parent.right
        anchors.top: parent.top
        anchors.margins: root.fullScreen ? 0 : 12
        // Bound, not anchored at the bottom: see the members' pane.
        height: root.fullScreen ? parent.height
              : !stage.column ? controls.y - 24
              : root.watching ? cameras.y + (cameras.visible ? cameras.height : 0)
              : Math.max(120, (controls.y - 24) * 0.45)
        visible: root.inRoom

        VideoView {
            id: picture
            anchors.left: parent.left
            anchors.top: parent.top
            height: stage.column ? stage.width * 9 / 16 : stage.height
            anchors.right: stage.camerasBeside ? cameras.left : parent.right
            anchors.rightMargin: stage.camerasBeside ? 12 : 0
            visible: root.watching && !root.cameraFullScreen
        }

        // A double click on the share takes it full screen and back; full
        // screen, the mouse moving brings the controls and the cursor.
        MouseArea {
            anchors.fill: picture
            enabled: root.watching
            hoverEnabled: root.fullScreen
            cursorShape: root.fullScreen && !chrome.shown ? Qt.BlankCursor : Qt.ArrowCursor
            onDoubleClicked: root.setFullScreen(!root.fullScreen)
            // A touch brings them as the mouse does.
            onPressed: if (root.fullScreen) chrome.wake()
            onPositionChanged: if (root.fullScreen) chrome.wake()
        }

        // A camera full screen: its tile's view moved here (Tile's `place`),
        // and back as it ends.
        Item {
            id: fullCamera

            /// The view in it wider than high (or none yet: as a share).
            readonly property bool pictureWide: children.length === 0
                || children[0].pictureSize.width >= children[0].pictureSize.height

            anchors.fill: parent
            visible: root.cameraFullScreen
        }
        MouseArea {
            anchors.fill: fullCamera
            enabled: root.cameraFullScreen
            hoverEnabled: true
            cursorShape: chrome.shown ? Qt.ArrowCursor : Qt.BlankCursor
            onDoubleClicked: root.setFullScreen(false)
            onPressed: chrome.wake()
            onPositionChanged: chrome.wake()
        }

        // Under the buttons over the share, to read them by whatever it shows.
        Rectangle {
            anchors.fill: shareRow
            anchors.margins: -4
            radius: 12
            color: "#99000000"
            visible: shareRow.visible && !stage.column
        }

        // Over the share; narrow, under it. On a phone or narrow, the buttons
        // their icons alone (their names on hovering), the sound beside them:
        // their names do not fit.
        RowLayout {
            id: shareRow
            readonly property bool iconsOnly: root.mobile || stage.column
            anchors.top: stage.column ? picture.bottom : parent.top
            anchors.topMargin: stage.column ? 8 : 0
            anchors.horizontalCenter: picture.horizontalCenter
            width: stage.column ? stage.width : Math.min(implicitWidth, picture.width)
            visible: root.watching && !root.fullScreen

            Button {
                text: qsTr("Stop watching")
                icon.source: "icons/eye-off.svg"
                display: shareRow.iconsOnly ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                onClicked: call.watch("")
                ToolTip.visible: hovered && shareRow.iconsOnly
                ToolTip.text: text
            }
            Button {
                text: qsTr("Full screen")
                icon.source: "icons/maximize.svg"
                display: shareRow.iconsOnly ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                onClicked: root.setFullScreen(true)
                ToolTip.visible: hovered
                ToolTip.text: shareRow.iconsOnly
                              ? text + "\n" + qsTr("F, or a double click on the share; Esc to leave")
                              : qsTr("F, or a double click on the share; Esc to leave")
            }
            ShareVolume {
                Layout.fillWidth: shareRow.iconsOnly
                Layout.leftMargin: 8
            }
        }

        Label {
            anchors.top: parent.top
            anchors.topMargin: 56
            anchors.horizontalCenter: parent.horizontalCenter
            z: 1  // over the cameras
            padding: 8
            text: root.stageNotice
            textFormat: Text.PlainText
            visible: text.length > 0 && !root.watching
            background: Rectangle {
                color: "#e6111214"
                radius: 6
            }
        }

        Label {
            anchors.centerIn: parent
            width: Math.min(parent.width - 48, 420)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            opacity: 0.6
            text: qsTr("Everyone here hears everyone. Share a screen or turn a camera on, " +
                       "and the others see it.")
            visible: !root.watching && memberTiles.count === 0 && !call.camera && !call.sharing
        }

        // A member's place on the stage: its camera, or its name until there
        // is one to show; ringed while it speaks.
        component Tile: Rectangle {
            id: tile
            default property alias content: holder.data
            /// Where its view is, but full screen.
            readonly property Item place: holder
            /// Whose camera it shows, as setCameraFullScreen() takes it.
            property string cameraId
            property string caption
            /// Whose first letter stands for the pictures not shown.
            property string named: caption
            /// Its member speaking.
            property bool ringed
            /// Its pictures shown.
            property bool showing
            /// A word in its corner.
            property string note
            color: "#111214"
            radius: 6
            border.color: ringed ? Material.color(Material.Green) : "#4e5058"
            border.width: ringed ? 3 : 1
            clip: true

            Rectangle {
                anchors.centerIn: parent
                width: Math.min(parent.width, parent.height) * 0.4
                height: width
                radius: width / 2
                color: "#2b2d31"
                visible: !tile.showing

                Label {
                    anchors.centerIn: parent
                    text: tile.named.length > 0 ? tile.named[0].toUpperCase() : "?"
                    textFormat: Text.PlainText
                    font.pixelSize: parent.width * 0.45
                }
            }
            Item {
                id: holder
                anchors.fill: parent
                anchors.margins: 3
                visible: tile.showing
            }
            HoverHandler {
                id: tileHover
            }
            // A double click or tap on the camera takes it full screen.
            TapHandler {
                enabled: tile.showing
                onDoubleTapped: root.setCameraFullScreen(tile.cameraId, tile.named)
            }
            // The same, for whoever does not know to: on hovering, and
            // always on a phone.
            Rectangle {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 6
                width: 28
                height: 28
                radius: 14
                color: maximizeHover.hovered ? "#cc000000" : "#99000000"
                visible: tile.showing && (tileHover.hovered || root.mobile)

                Glyph {
                    anchors.centerIn: parent
                    glyph: "maximize"
                    color: "white"
                    opacity: 1
                }
                HoverHandler {
                    id: maximizeHover
                    cursorShape: Qt.PointingHandCursor
                    // A touch hovers nothing: no tip or highlight left behind.
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                }
                TapHandler {
                    onTapped: root.setCameraFullScreen(tile.cameraId, tile.named)
                }
                ToolTip.visible: maximizeHover.hovered
                ToolTip.text: qsTr("Full screen")
            }
            Label {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: 6
                text: tile.caption
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.pixelSize: 11
                style: Text.Outline
                styleColor: "#000000"
            }
            Label {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 6
                text: tile.note
                visible: text.length > 0
                opacity: 0.7
                font.pixelSize: 11
            }
        }

        // Beside the share a column of the cameras shown; without one, a grid
        // of everyone, each as large as the stage lets them all be.
        Flow {
            id: cameras

            readonly property int tiles: memberTiles.count + 1
            /// The grid's columns: those that make the tiles largest.
            readonly property int columns: {
                let best = 1
                let widest = 0
                for (let c = 1; c <= tiles; ++c) {
                    const rows = Math.ceil(tiles / c)
                    const across = (stage.width - (c - 1) * spacing) / c
                    const down = (stage.height - (rows - 1) * spacing) / rows * 4 / 3
                    if (Math.min(across, down) > widest) {
                        widest = Math.min(across, down)
                        best = c
                    }
                }
                return best
            }
            readonly property real tileWidth: root.watching
                ? (stage.column ? 120 : Math.min(240, stage.width * 0.3))
                : Math.min((stage.width - (columns - 1) * spacing) / columns,
                           (stage.height - (Math.ceil(tiles / columns) - 1) * spacing)
                           / Math.ceil(tiles / columns) * 4 / 3)

            // Placed, not anchored: anchors swapped by bindings meet for a
            // moment (right and horizontalCenter), which stretches the column
            // over the whole stage and leaves the share no room.
            x: !root.watching ? (stage.width - width) / 2 : stage.column ? 0 : stage.width - width
            y: !root.watching ? (stage.height - height) / 2
             : stage.column ? shareRow.y + shareRow.height + 8 : 0
            width: !root.watching ? columns * tileWidth + (columns - 1) * spacing
                 : stage.column ? stage.width : tileWidth
            spacing: 8
            visible: !root.fullScreen && (root.watching ? root.cameraTiles > 0
                                                        : memberTiles.count > 0 || call.camera)

            // A tile a member: the view stays as long as the member does.
            Repeater {
                id: memberTiles
                model: call.members

                Tile {
                    id: tile
                    required property string peerId
                    required property string peer
                    required property string name
                    required property bool camera
                    required property bool cameraShown
                    required property bool speaking
                    width: cameras.tileWidth
                    height: width * 3 / 4
                    visible: !root.watching || cameraShown
                    caption: root.memberName(name, peer)
                    cameraId: peerId
                    ringed: tile.speaking
                    showing: cameraShown
                    // On, but not among the last to speak.
                    note: camera && !cameraShown ? qsTr("camera hidden") : ""
                    onShowingChanged: if (!showing) root.cameraGone(peerId)

                    VideoView {
                        id: theirCamera
                        parent: root.fullScreenCamera === tile.peerId ? fullCamera : tile.place
                        anchors.fill: parent
                    }
                    Component.onCompleted: call.setCameraView(tile.peerId, theirCamera)
                    Component.onDestruction: {
                        root.cameraGone(tile.peerId)
                        call.setCameraView(tile.peerId, null)
                    }
                }
            }

            Tile {
                width: cameras.tileWidth
                height: width * 3 / 4
                visible: !root.watching || call.camera
                id: ownTile
                caption: qsTr("You")
                named: call.name
                cameraId: "self"
                ringed: call.speaking
                showing: call.camera
                onShowingChanged: if (!showing) root.cameraGone("self")

                // As a mirror shows one: what is left of the user is on the
                // left. A phone's back camera as it sees, as the others do.
                VideoView {
                    id: ownCamera
                    parent: root.fullScreenCamera === "self" ? fullCamera : ownTile.place
                    anchors.fill: parent
                    transform: Scale {
                        origin.x: ownCamera.width / 2
                        xScale: call.cameraMirrored ? -1 : 1
                    }
                }
            }
        }

        // What this side shares, as the others see it: small, in a corner of
        // the stage, dragged to another; hidden on asking, a button in its
        // place. Not on a phone: it shares the screen it would be shown on.
        Rectangle {
            id: ownShare

            readonly property real margin: 8
            /// The most it takes of the stage either way; its shape the
            /// picture's, a window's upright one too.
            readonly property real across: Math.min(root.compact ? 200 : 320, stage.width * 0.4)
            readonly property real down: Math.min(across, stage.height * 0.5)
            readonly property size shownSize: ownShareView.pictureSize
            /// The picture's scale into that; 0 before the first.
            readonly property real fit: shownSize.width > 0
                ? Math.min(across / shownSize.width, down / shownSize.height) : 0

            /// Back to its corner, bound to it again: after a drag.
            function place() {
                ownShare.x = Qt.binding(() => (root.ownShareCorner & 1)
                                              ? stage.width - ownShare.width - ownShare.margin
                                              : ownShare.margin)
                ownShare.y = Qt.binding(() => (root.ownShareCorner & 2)
                                              ? stage.height - ownShare.height - ownShare.margin
                                              : ownShare.margin)
            }

            Component.onCompleted: place()
            z: 2  // over the share and the cameras
            visible: call.sharing && !root.fullScreen && !root.mobile
            // The picture's border round it.
            width: !root.ownShareShown ? showOwnShare.implicitWidth
                 : fit > 0 ? shownSize.width * fit + 2 : across
            height: !root.ownShareShown ? showOwnShare.implicitHeight
                  : fit > 0 ? shownSize.height * fit + 2 : across * 9 / 16
            color: root.ownShareShown ? "#111214" : "transparent"
            radius: 6
            border.color: !root.ownShareShown ? "transparent"
                        : root.ownShareLive ? "#4e5058" : "#2fd573"
            clip: true

            VideoView {
                id: ownShareView
                anchors.fill: parent
                anchors.margins: 1
                visible: root.ownShareShown
            }
            // A share ended: no picture of it left for the next.
            Connections {
                target: call
                function onSharingChanged() {
                    if (!call.sharing)
                        ownShareView.clear()
                }
            }
            // Only this picture rests: the share goes on, and it says so, so
            // that nobody takes it for over. Still, on purpose: anything
            // moving here would have the window drawn over a game.
            Rectangle {
                anchors.fill: parent
                anchors.margins: 1
                radius: 5
                color: "#b4111214"
                opacity: root.ownShareShown && !root.ownShareLive ? 1 : 0
                visible: opacity > 0
                Behavior on opacity {
                    NumberAnimation {
                        duration: 180
                    }
                }

                ColumnLayout {
                    id: ownShareResting
                    anchors.centerIn: parent
                    width: parent.width - 24
                    spacing: 4

                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: 8

                        Rectangle {
                            implicitWidth: 10
                            implicitHeight: 10
                            radius: width / 2
                            color: "#2fd573"

                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: -4
                                radius: width / 2
                                color: "transparent"
                                border.width: 2
                                border.color: "#2fd573"
                                opacity: 0.35
                            }
                        }
                        Label {
                            // The dot and its gap beside it.
                            Layout.maximumWidth: ownShareResting.width - 18
                            text: qsTr("Still sharing")
                            font.bold: true
                            font.pixelSize: 14
                            wrapMode: Text.Wrap
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        // No room for it under a picture this low.
                        visible: ownShare.height >= 90
                        text: qsTr("Only this preview is paused. The others still see your share.")
                        font.pixelSize: 11
                        opacity: 0.9
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                }
            }
            Label {
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.margins: 6
                text: qsTr("Your share")
                visible: root.ownShareShown && root.ownShareLive
                font.pixelSize: 11
                style: Text.Outline
                styleColor: "#000000"
            }
            // Dark under it, to be seen over any picture.
            ToolButton {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 4
                width: 26
                height: 26
                visible: root.ownShareShown
                display: AbstractButton.IconOnly
                icon.source: "icons/eye-off.svg"
                icon.width: 14
                icon.height: 14
                padding: 0
                background: Rectangle {
                    radius: width / 2
                    color: parent.hovered ? "#e6111214" : "#99111214"
                }
                onClicked: root.ownShareShown = false
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Hide your share")
            }
            Button {
                id: showOwnShare
                visible: !root.ownShareShown
                text: qsTr("Your share")
                icon.source: "icons/eye.svg"
                onClicked: root.ownShareShown = true
                ToolTip.visible: hovered
                ToolTip.text: qsTr("See what the others see")
            }

            DragHandler {
                target: ownShare
                enabled: root.ownShareShown
                // Let go: into the corner nearest.
                onActiveChanged: {
                    if (active)
                        return
                    const right = ownShare.x + ownShare.width / 2 > stage.width / 2
                    const bottom = ownShare.y + ownShare.height / 2 > stage.height / 2
                    root.ownShareCorner = (right ? 1 : 0) | (bottom ? 2 : 0)
                    ownShare.place()
                }
            }
            HoverHandler {
                id: ownShareHover
                enabled: root.ownShareShown
            }
            ToolTip.visible: ownShareHover.hovered && root.ownShareShown
            ToolTip.delay: 800
            ToolTip.text: settingsDialog.keepSharePreview
                          ? qsTr("What the others see. Drag it to another corner.")
                          : qsTr("What the others see. It pauses here while you are in another " +
                                 "window; your share goes on. Drag it to another corner.")
        }
    }

    // How the call goes: a section a part, each with its quality and what was
    // measured.
    Rectangle {
        id: stats

        property bool shown: false

        anchors.left: root.compact ? parent.left : stage.left
        anchors.top: root.compact ? parent.top : stage.top
        anchors.margins: 8
        width: root.compact ? parent.width - 16 : Math.min(420, stage.width - 16)
        height: Math.min(statsColumn.implicitHeight + 24,
                         (root.compact ? controls.y : stage.height) - 16)
        visible: root.inRoom && shown
        color: "#e6111214"
        radius: 6
        border.color: "#4e5058"

        ScrollView {
            anchors.fill: parent
            anchors.margins: 12
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                id: statsColumn
                width: parent.width
                spacing: 10

                Label {
                    text: qsTr("Measuring…")
                    opacity: 0.7
                    visible: call.stats.length === 0
                }

                Repeater {
                    model: call.stats

                    ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 2

                        RowLayout {
                            spacing: 6
                            Dot {
                                color: root.qualityColor(modelData.quality)
                            }
                            Label {
                                text: modelData.title
                                font.bold: true
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: modelData.reason
                            wrapMode: Text.Wrap
                            color: root.qualityColor(modelData.quality)
                            visible: text.length > 0
                        }
                        Repeater {
                            model: modelData.rows

                            RowLayout {
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 12

                                Label {
                                    Layout.preferredWidth: 140
                                    text: modelData.label
                                    opacity: 0.7
                                    font.pixelSize: 12
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: modelData.value
                                    font.family: "monospace"
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                            }
                        }
                    }
                }

                Button {
                    text: qsTr("Open log folder")
                    icon.source: "icons/folder-open.svg"
                    flat: true
                    visible: !root.mobile
                    onClicked: Qt.openUrlExternally(root.dataFolder)
                }
            }
        }
    }

    // What is said: the messages down a pane, the newest at the bottom, a box
    // to write in under them (Enter sends, Shift+Enter breaks the line). A
    // text shows as it was written, its web links opening in the browser.
    Pane {
        id: chatPane

        property bool shown: false

        // Narrow, over all of the room but its controls.
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: controls.top
        width: root.compact ? parent.width : 320
        padding: 0
        visible: root.inRoom && !root.fullScreen && shown
        Material.elevation: 2

        // A phone's keyboard would cover what was said: written in when touched.
        onShownChanged: if (shown) {
            if (!root.mobile)
                draft.forceActiveFocus()
            messages.following = true
            messages.positionViewAtEnd()
        }

        // Read while shown in a window in front.
        Binding {
            target: call.chat
            property: "reading"
            value: chatPane.visible && root.active
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 12
                Layout.topMargin: 8

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Chat")
                    font.pixelSize: 20
                    font.bold: true
                }
                ToolButton {
                    text: qsTr("Close")
                    display: AbstractButton.IconOnly
                    icon.source: "icons/x.svg"
                    onClicked: chatPane.shown = false
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Label {
                    anchors.centerIn: parent
                    text: qsTr("Nothing said yet")
                    opacity: 0.5
                    visible: messages.count === 0
                }

                ListView {
                    id: messages

                    // At the newest: a message coming is followed; scrolled
                    // up to read, the view stays. Only the user's own scrolling
                    // decides which — a flick, a drag, the wheel, the bar: the
                    // view's own moves (its messages measured as they come,
                    // their pictures loaded, positionViewAtEnd() on estimates)
                    // pass through places short of the end, and would stop it.
                    property bool following: true
                    // For the delegates, whose own `call` would hide the id.
                    readonly property CallController room: call

                    function atEnd() {
                        return originY + contentHeight + bottomMargin - contentY - height < 24
                    }
                    function follow() {
                        if (following && !moving && !messagesBar.pressed)
                            positionViewAtEnd()
                    }

                    anchors.fill: parent
                    clip: true
                    model: call.chat
                    bottomMargin: 8
                    onMovementEnded: following = atEnd()
                    onContentYChanged: if (messagesBar.pressed) following = atEnd()
                    onCountChanged: Qt.callLater(follow)
                    onContentHeightChanged: Qt.callLater(follow)
                    onHeightChanged: Qt.callLater(follow)
                    ScrollBar.vertical: ScrollBar { id: messagesBar }

                    delegate: MessageView {
                        required property string name
                        width: ListView.view.width
                        call: messages.room
                        shownName: mine ? (messages.room.name.length > 0 ? messages.room.name
                                                                         : qsTr("You"))
                                        : root.memberName(name, peer)
                        onOpened: file => imageViewer.show(file)
                    }
                }
            }

            // The files to go with the next message: each with its picture or
            // a file's icon, its name and size, taken off by its cross; one
            // still being read through turning.
            Flow {
                Layout.fillWidth: true
                Layout.leftMargin: 8
                Layout.rightMargin: 8
                Layout.topMargin: 6
                spacing: 6
                visible: call.draftFiles.length > 0

                Repeater {
                    model: call.draftFiles

                    Rectangle {
                        id: chip
                        required property var modelData
                        width: chipRow.implicitWidth + 12
                        height: 44
                        radius: 6
                        color: Qt.rgba(1, 1, 1, 0.07)

                        RowLayout {
                            id: chipRow
                            anchors.verticalCenter: parent.verticalCenter
                            x: 6
                            spacing: 6

                            Item {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 32

                                Image {
                                    anchors.fill: parent
                                    source: chip.modelData.url
                                    sourceSize: Qt.size(64, 64)
                                    fillMode: Image.PreserveAspectCrop
                                    asynchronous: true
                                    visible: chip.modelData.image
                                }
                                Glyph {
                                    anchors.centerIn: parent
                                    glyph: "file"
                                    sourceSize: Qt.size(22, 22)
                                    visible: chip.modelData.ready && !chip.modelData.image
                                }
                                BusyIndicator {
                                    anchors.fill: parent
                                    running: !chip.modelData.ready
                                }
                            }
                            ColumnLayout {
                                spacing: 0
                                PlainLabel {
                                    Layout.maximumWidth: 150
                                    text: chip.modelData.name
                                    font.pixelSize: 13
                                }
                                Label {
                                    text: chip.modelData.ready ? chip.modelData.size
                                                               : qsTr("Getting it ready…")
                                    font.pixelSize: 11
                                    opacity: 0.6
                                }
                            }
                            ToolButton {
                                Layout.preferredWidth: 32
                                Layout.preferredHeight: 32
                                padding: 4
                                display: AbstractButton.IconOnly
                                icon.source: "icons/x.svg"
                                icon.width: 14
                                icon.height: 14
                                onClicked: call.removeDraftFile(chip.modelData.key)
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Remove")
                            }
                        }
                    }
                }
            }

            // The box, a clip to attach files by, and a button that sends it
            // as Enter does.
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 8
                spacing: 4

                ToolButton {
                    Layout.alignment: Qt.AlignBottom
                    text: qsTr("Attach files")
                    display: AbstractButton.IconOnly
                    icon.source: "icons/paperclip.svg"
                    onClicked: attachDialog.open()
                    ToolTip.visible: hovered
                    ToolTip.text: root.mobile ? text : qsTr("Attach files (or drop them here, or paste)")
                }
                FileDialog {
                    id: attachDialog
                    title: qsTr("Attach files")
                    fileMode: FileDialog.OpenFiles
                    onAccepted: {
                        call.attachFiles(selectedFiles)
                        if (!root.mobile)
                            draft.forceActiveFocus()
                    }
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.maximumHeight: 120

                    TextArea {
                        id: draft
                        placeholderText: qsTr("Say something")
                        wrapMode: TextArea.Wrap

                        function send() {
                            // One's own message is seen sent, wherever one read.
                            if (call.say(text)) {
                                clear()
                                messages.following = true
                                Qt.callLater(messages.follow)
                            }
                        }
                        function sendOn(event) {
                            if (event.modifiers & Qt.ShiftModifier) {
                                event.accepted = false
                                return
                            }
                            send()
                        }
                        Keys.onReturnPressed: event => sendOn(event)
                        Keys.onEnterPressed: event => sendOn(event)
                        // A file or an image on the clipboard goes with the
                        // message; words are pasted as words.
                        Keys.onPressed: event => {
                            if (event.matches(StandardKey.Paste) && call.attachClipboard())
                                event.accepted = true
                        }
                    }
                }
                ToolButton {
                    readonly property bool ready: (draft.text.trim().length > 0
                                                   || call.draftFiles.length > 0) && call.draftReady
                    Layout.alignment: Qt.AlignBottom
                    text: qsTr("Send")
                    display: AbstractButton.IconOnly
                    icon.source: "icons/send.svg"
                    icon.color: ready ? Material.accent : Material.hintTextColor
                    enabled: ready
                    onClicked: draft.send()
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Send (Enter)")
                }
            }
        }
    }

    Shortcut {
        sequence: "Ctrl+I"
        enabled: root.inRoom
        onActivated: stats.shown = !stats.shown
    }
    Shortcut {
        sequence: "F"
        enabled: root.inRoom && (root.watching || root.fullScreen)
        onActivated: root.setFullScreen(!root.fullScreen)
    }
    Shortcut {
        sequence: "Escape"
        enabled: root.fullScreen
        onActivated: root.setFullScreen(false)
    }

    // ── The controls ────────────────────────────────────────────────────────

    Pane {
        id: controls
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        visible: root.inRoom && !root.fullScreen
        Material.elevation: 4

        RowLayout {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 6

            CallButton {
                text: call.muted ? qsTr("Unmute") : qsTr("Mute")
                tip: call.muted ? qsTr("Unmute: the others hear you again")
                                : qsTr("Mute: the others do not hear you")
                iconName: call.muted ? "mic-off" : "mic"
                alarm: call.muted
                onClicked: call.muted = !call.muted
            }
            CallButton {
                text: call.deafened ? qsTr("Undeafen") : qsTr("Deafen")
                tip: call.deafened ? qsTr("Undeafen: hear the others, and be heard")
                                   : qsTr("Deafen: you hear nobody, and nobody hears you")
                iconName: call.deafened ? "headphone-off" : "headphones"
                visible: !root.compact
                alarm: call.deafened
                onClicked: call.deafened = !call.deafened
            }
            CallButton {
                text: call.camera ? qsTr("Camera off") : qsTr("Camera")
                tip: call.camera ? qsTr("Turn the camera off") : qsTr("Turn the camera on")
                iconName: call.camera ? "video" : "video-off"
                visible: !root.compact
                highlighted: call.camera
                onClicked: call.camera = !call.camera
            }
            CallButton {
                id: shareButton
                visible: !root.compact
                text: call.choosing ? qsTr("Choosing…")
                                    : call.sharing ? qsTr("Sharing") : qsTr("Share")
                tip: call.choosing ? qsTr("Choosing what to share: click to call it off")
                                   : call.sharing ? qsTr("Sharing: show another, or stop")
                                                  : qsTr("Share a screen or a window")
                iconName: call.choosing ? "loader-circle" : "screen-share"
                highlighted: call.sharing || call.choosing
                // The dialog open: called off, a share going on as it was.
                onClicked: call.choosing ? call.stopSharing()
                                         : call.sharing ? sharingMenu.open() : shareMenu.open()

                FittedMenu {
                    id: shareMenu
                    y: -height

                    MenuItem {
                        text: qsTr("A screen")
                        icon.source: "icons/monitor.svg"
                        onTriggered: call.share(false, withSound.checked)
                    }
                    MenuItem {
                        text: qsTr("A window")
                        icon.source: "icons/app-window.svg"
                        visible: !root.mobile
                        height: visible ? implicitHeight : 0
                        onTriggered: call.share(true, withSound.checked)
                    }
                    MenuSeparator {}
                    MenuItem {
                        id: withSound
                        text: qsTr("With its sound")
                        checkable: true
                        checked: true
                    }
                    MenuItem {
                        text: qsTr("Only the window's sound")
                        visible: call.windowSoundAvailable
                        height: visible ? implicitHeight : 0
                        enabled: withSound.checked
                        checkable: true
                        checked: call.onlyWindowSound
                        onTriggered: call.onlyWindowSound = checked
                    }
                }
                // Sharing: another in place of what is, the others watching
                // on, the sound as it is, or the window's own.
                Menu {
                    id: sharingMenu
                    y: -height

                    MenuItem {
                        text: qsTr("Show another screen")
                        icon.source: "icons/monitor.svg"
                        onTriggered: call.share(false, false)
                    }
                    MenuItem {
                        text: qsTr("Show another window")
                        icon.source: "icons/app-window.svg"
                        visible: !root.mobile
                        height: visible ? implicitHeight : 0
                        onTriggered: call.share(true, false)
                    }
                    MenuSeparator {}
                    MenuItem {
                        text: qsTr("Stop sharing")
                        icon.source: "icons/screen-share-off.svg"
                        onTriggered: call.stopSharing()
                    }
                }
            }
            // The room into a file: the pictures with the sound, as a
            // recording of the screen keeps them, or the sound alone; red
            // while it goes, its time beside it.
            CallButton {
                id: recordButton
                visible: !root.compact
                text: call.recording.length > 0 ? qsTr("Stop recording") : qsTr("Record")
                tip: call.recording.length > 0
                     ? qsTr("Recording, %1 so far: click to stop").arg(call.recordingSize)
                     : qsTr("Record the room into a file")
                iconName: call.recording.length > 0 ? "square" : "circle-dot"
                alarm: call.recording.length > 0
                onClicked: call.recording.length > 0 ? call.stopRecording() : recordMenu.open()

                Menu {
                    id: recordMenu
                    y: -height

                    // Pictures only where there are some: shared, or watched.
                    MenuItem {
                        text: qsTr("Video with sound")
                        icon.source: "icons/video.svg"
                        enabled: call.sharing || call.watching.length > 0
                        onTriggered: call.startRecording(true)
                    }
                    MenuItem {
                        text: qsTr("Sound only")
                        icon.source: "icons/audio-lines.svg"
                        onTriggered: call.startRecording(false)
                    }
                }
            }
            Label {
                visible: call.recording.length > 0
                text: root.clockTime(call.recordingTime)
                font.features: { "tnum": 1 }
                color: Material.color(Material.Red)
            }
            // How the call goes, its quality the dot in the corner; why, on
            // hovering.
            CallButton {
                Layout.leftMargin: 8
                text: qsTr("Stats")
                tip: qsTr("How the call goes (Ctrl+I)")
                     + (call.quality.length === 0 ? ""
                        : call.qualityReason.length > 0 ? "\n" + call.quality + ": " + call.qualityReason
                                                        : "\n" + call.quality)
                iconName: "activity"
                visible: !root.compact
                highlighted: stats.shown
                dot: root.qualityColor(call.quality)
                onClicked: stats.shown = !stats.shown
            }
            CallButton {
                text: qsTr("Chat")
                iconName: "message-square"
                highlighted: chatPane.shown
                count: call.chat.unread
                onClicked: chatPane.shown = !chatPane.shown
            }
            // Those known, within reach in a room; who asks counted.
            CallButton {
                text: qsTr("Groups and friends")
                iconName: "users"
                highlighted: friendsDrawer.visible
                count: people.asking
                onClicked: friendsDrawer.open()
            }
            // The settings and the rest of the app's menu; a dot for a
            // newer version in place.
            CallButton {
                id: roomMenuButton
                text: qsTr("Menu")
                tip: qsTr("Settings, updates, help")
                iconName: "menu"
                visible: !root.compact
                dot: updater.state === Updater.Installed ? Material.accent : "transparent"
                onClicked: appMenu.popup(roomMenuButton, roomMenuButton.width - appMenu.width,
                                         -appMenu.height)
            }
            // Narrow, what does not fit; the call's quality in its corner.
            CallButton {
                text: qsTr("More")
                iconName: "ellipsis"
                visible: root.compact
                dot: root.qualityColor(call.quality)
                onClicked: moreMenu.open()

                FittedMenu {
                    id: moreMenu
                    x: parent.width - width
                    y: -height
                    // The cameras there are, for the one to switch to.
                    onAboutToShow: if (call.camera) call.listDevices()

                    // An item hidden takes no room.
                    component MoreItem: MenuItem {
                        height: visible ? implicitHeight : 0
                    }

                    MoreItem {
                        text: call.deafened ? qsTr("Undeafen") : qsTr("Deafen")
                        icon.source: call.deafened ? "icons/headphones.svg" : "icons/headphone-off.svg"
                        onTriggered: call.deafened = !call.deafened
                    }
                    MoreItem {
                        text: call.camera ? qsTr("Camera off") : qsTr("Camera")
                        icon.source: call.camera ? "icons/video-off.svg" : "icons/video.svg"
                        onTriggered: call.camera = !call.camera
                    }
                    // The next of those listed: a phone's front and back.
                    MoreItem {
                        text: qsTr("Switch camera")
                        icon.source: "icons/switch-camera.svg"
                        visible: call.camera && call.cameraDevices.length > 1
                        onTriggered: {
                            const listed = call.cameraDevices
                            const at = listed.findIndex(d => d.id === call.cameraDevice)
                            call.cameraDevice = listed[(Math.max(at, 0) + 1) % listed.length].id
                        }
                    }
                    MoreItem {
                        text: root.mobile ? qsTr("Share the screen") : qsTr("Share a screen")
                        icon.source: root.mobile ? "icons/screen-share.svg" : "icons/monitor.svg"
                        visible: !call.sharing && !call.choosing
                        onTriggered: call.share(false, true)
                    }
                    MoreItem {
                        text: qsTr("Share a window")
                        icon.source: "icons/app-window.svg"
                        visible: !root.mobile && !call.sharing && !call.choosing
                        onTriggered: call.share(true, true)
                    }
                    MoreItem {
                        text: qsTr("Show another screen")
                        icon.source: "icons/monitor.svg"
                        visible: !root.mobile && call.sharing && !call.choosing
                        onTriggered: call.share(false, false)
                    }
                    MoreItem {
                        text: qsTr("Show another window")
                        icon.source: "icons/app-window.svg"
                        visible: !root.mobile && call.sharing && !call.choosing
                        onTriggered: call.share(true, false)
                    }
                    MoreItem {
                        text: call.choosing ? qsTr("Call off choosing") : qsTr("Stop sharing")
                        icon.source: "icons/screen-share-off.svg"
                        visible: call.sharing || call.choosing
                        onTriggered: call.stopSharing()
                    }
                    MoreItem {
                        text: qsTr("Record video with sound")
                        icon.source: "icons/circle-dot.svg"
                        visible: call.recording.length === 0
                                 && (call.sharing || call.watching.length > 0)
                        onTriggered: call.startRecording(true)
                    }
                    MoreItem {
                        text: qsTr("Record sound only")
                        icon.source: "icons/audio-lines.svg"
                        visible: call.recording.length === 0
                        onTriggered: call.startRecording(false)
                    }
                    MoreItem {
                        text: qsTr("Stop recording (%1)").arg(root.clockTime(call.recordingTime))
                        icon.source: "icons/square.svg"
                        visible: call.recording.length > 0
                        onTriggered: call.stopRecording()
                    }
                    MoreItem {
                        text: qsTr("Stats")
                        icon.source: "icons/activity.svg"
                        checkable: true
                        checked: stats.shown
                        onTriggered: stats.shown = checked
                    }
                    MoreItem {
                        text: qsTr("Settings")
                        icon.source: "icons/settings.svg"
                        onTriggered: settingsDialog.open()
                    }
                    MenuSeparator {}
                    MoreItem {
                        text: updater.state === Updater.Installed
                              ? qsTr("Version %1 is ready").arg(updater.version) : qsTr("Check for updates")
                        icon.source: "icons/refresh-cw.svg"
                        onTriggered: root.checkForUpdates()
                    }
                    MoreItem {
                        text: qsTr("What's new")
                        icon.source: "icons/history.svg"
                        onTriggered: whatsNewDialog.open()
                    }
                    MoreItem {
                        text: qsTr("Report a problem")
                        icon.source: "icons/bug.svg"
                        onTriggered: root.reportIssue(false)
                    }
                    MoreItem {
                        text: qsTr("Suggest a feature")
                        icon.source: "icons/lightbulb.svg"
                        onTriggered: root.reportIssue(true)
                    }
                    MoreItem {
                        text: qsTr("About ratcast")
                        icon.source: "icons/info.svg"
                        onTriggered: aboutDialog.open()
                    }
                }
            }
            Button {
                Layout.leftMargin: root.compact ? 0 : 8
                Layout.preferredHeight: 52
                topInset: 2
                bottomInset: 2
                text: qsTr("Leave")
                icon.source: "icons/phone-off.svg"
                display: root.compact ? AbstractButton.IconOnly : AbstractButton.TextBesideIcon
                Material.background: Material.color(Material.Red, Material.Shade700)
                Material.roundedScale: Material.FullScale
                onClicked: call.leave()
                ToolTip.visible: hovered && root.compact
                ToolTip.text: text
            }
        }
    }

    // ── Full screen's controls ──────────────────────────────────────────────

    // Whose share along the top, the controls along the bottom: there while
    // the mouse moves or is over the controls, gone with the cursor after a
    // moment still.
    Item {
        id: chrome

        property bool awake: true
        readonly property bool shown: awake || controlsHover.hovered

        function wake() {
            awake = true
            stillTimer.restart()
        }

        anchors.fill: parent
        visible: root.fullScreen && opacity > 0
        opacity: shown ? 1 : 0
        Behavior on opacity {
            NumberAnimation {
                duration: 250
            }
        }

        Timer {
            id: stillTimer
            interval: 2500
            onTriggered: chrome.awake = false
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            height: 64
            gradient: Gradient {
                GradientStop {
                    position: 0
                    color: "#cc000000"
                }
                GradientStop {
                    position: 1
                    color: "transparent"
                }
            }

            PlainLabel {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 16
                font.pixelSize: 16
                text: root.fullScreenCamera === "self" ? qsTr("Your camera")
                    : root.cameraFullScreen ? qsTr("%1's camera").arg(root.fullScreenName)
                    : qsTr("%1's share").arg(root.fullScreenName)
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 96
            gradient: Gradient {
                GradientStop {
                    position: 0
                    color: "transparent"
                }
                GradientStop {
                    position: 1
                    color: "#cc000000"
                }
            }

            // Round, their names on hovering, as the room's: one row on a phone
            // held either way, the sound's slider giving way.
            RowLayout {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 16
                width: Math.min(implicitWidth, parent.width - 32)
                spacing: 6

                HoverHandler {
                    id: controlsHover
                    // A touch is no pointer kept over them: they hide.
                    acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                }

                CallButton {
                    text: call.muted ? qsTr("Unmute") : qsTr("Mute")
                    tip: call.muted ? qsTr("Unmute: the others hear you again")
                                    : qsTr("Mute: the others do not hear you")
                    iconName: call.muted ? "mic-off" : "mic"
                    alarm: call.muted
                    onClicked: call.muted = !call.muted
                }
                CallButton {
                    text: call.deafened ? qsTr("Undeafen") : qsTr("Deafen")
                    tip: call.deafened ? qsTr("Undeafen: hear the others, and be heard")
                                       : qsTr("Deafen: you hear nobody, and nobody hears you")
                    iconName: call.deafened ? "headphone-off" : "headphones"
                    alarm: call.deafened
                    onClicked: call.deafened = !call.deafened
                }
                Dot {
                    Layout.leftMargin: 4
                    Layout.rightMargin: 4
                    color: root.qualityColor(call.quality)

                    HoverHandler {
                        id: fullQualityHover
                        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                    }
                    ToolTip.visible: fullQualityHover.hovered && call.quality.length > 0
                    ToolTip.text: call.qualityReason.length > 0
                                  ? call.quality + ": " + call.qualityReason : call.quality
                }
                // A share's; a camera has none.
                ShareVolume {
                    Layout.fillWidth: true
                    Layout.maximumWidth: implicitWidth
                    visible: !root.cameraFullScreen
                }
                CallButton {
                    visible: !root.cameraFullScreen
                    text: qsTr("Stop watching")
                    iconName: "eye-off"
                    onClicked: {
                        root.setFullScreen(false)
                        call.watch("")
                    }
                }
                CallButton {
                    text: qsTr("Leave full screen")
                    tip: text + "\n" + qsTr("Esc, F, or a double click")
                    iconName: "minimize"
                    highlighted: true
                    onClicked: root.setFullScreen(false)
                }
            }
        }
    }
}
