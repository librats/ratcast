import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts
import Ratcast.Update

// What the updater does, said, and what to do about it: a new version on its
// way, or in place and to restart into; a newer one waiting for the call to
// end; a check asked for; and what the new one changes. The start shows it,
// and the About dialog.
ColumnLayout {
    id: panel

    required property Updater updater
    /// A check offered even while the updater checks by itself.
    property bool alwaysOfferCheck: false
    /// The check and whether to update by itself offered: the start leaves
    /// them to the About dialog, saying only what goes on — and offering what
    /// the new version changes, which that dialog has a button of its own for.
    property bool controls: true
    /// Something to say: a version on its way, in place, or a notice. By its
    /// text: the start hides the panel while there is none, and an item
    /// inside one hidden is never visible itself.
    readonly property bool news: status.text.length > 0

    /// What the releases changed is asked for.
    signal whatsNew()

    spacing: 4

    Label {
        id: status
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        opacity: 0.6
        text: {
            switch (panel.updater.state) {
            case Updater.Checking:
                return qsTr("Looking for a new version…")
            case Updater.Downloading:
                return qsTr("Downloading version %1… %2%").arg(panel.updater.version)
                                                         .arg(Math.round(panel.updater.progress * 100))
            case Updater.Installing:
                return qsTr("Installing version %1…").arg(panel.updater.version)
            case Updater.Installed:
                return qsTr("Version %1 is installed: it starts next time.").arg(panel.updater.version)
            default:
                if (panel.updater.notice.length > 0)
                    return panel.updater.notice
                // Found, and nothing downloaded while a call is on.
                if (panel.updater.version.length > 0 && panel.updater.quiet)
                    return qsTr("Version %1 is out: it downloads once the call is over.")
                               .arg(panel.updater.version)
                return ""
            }
        }
        visible: text.length > 0
    }

    // Narrow — a phone — one under another.
    GridLayout {
        Layout.alignment: Qt.AlignHCenter
        columns: panel.width < 400 ? 1 : 4
        columnSpacing: 8
        rowSpacing: 0

        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Restart now")
            icon.source: "icons/rotate-ccw.svg"
            highlighted: true
            visible: panel.updater.state === Updater.Installed
            onClicked: panel.updater.restart()
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("What's new")
            icon.source: "icons/history.svg"
            flat: true
            visible: !panel.controls && panel.updater.version.length > 0
            onClicked: panel.whatsNew()
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Download page")
            icon.source: "icons/external-link.svg"
            flat: true
            visible: panel.updater.state === Updater.Idle && panel.updater.notice.length > 0
                     && panel.updater.page.toString().length > 0
            onClicked: Qt.openUrlExternally(panel.updater.page)
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Check for updates")
            icon.source: "icons/refresh-cw.svg"
            flat: true
            visible: panel.controls && panel.updater.state === Updater.Idle
                     && (panel.alwaysOfferCheck || !panel.updater.automatic)
            onClicked: panel.updater.check()
        }
        CheckBox {
            Layout.alignment: Qt.AlignHCenter
            visible: panel.controls
            text: qsTr("Update automatically")
            checked: panel.updater.automatic
            onToggled: panel.updater.automatic = checked
        }
    }
}
