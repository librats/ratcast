import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts
import Ratcast.Update

// What each release changed, the newest first, as GitHub's releases say —
// asked of it each time the dialog opens —, with this version marked among
// them and the ones after it.
Dialog {
    id: dialog

    required property Updater updater

    title: qsTr("What's new")
    modal: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(parent.width - 32, 560)
    height: Math.min(parent.height - 32, 640)
    onAboutToShow: history.load()

    footer: DialogButtonBox {
        Button {
            text: qsTr("All releases")
            icon.source: "icons/external-link.svg"
            flat: true
            DialogButtonBox.buttonRole: DialogButtonBox.HelpRole
            onClicked: Qt.openUrlExternally(dialog.updater.repository + "/releases")
        }
        Button {
            text: qsTr("Close")
            flat: true
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }

    ReleaseHistory {
        id: history
    }

    // In place of the list while there is none.
    ColumnLayout {
        anchors.centerIn: parent
        width: parent.width
        spacing: 8
        visible: history.releases.length === 0

        BusyIndicator {
            Layout.alignment: Qt.AlignHCenter
            visible: history.loading
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            opacity: 0.6
            visible: !history.loading
            text: history.error.length > 0 ? history.error
                                           : qsTr("There are no release notes yet.")
        }
        Button {
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("Try again")
            icon.source: "icons/refresh-cw.svg"
            flat: true
            visible: !history.loading && history.error.length > 0
            onClicked: history.load()
        }
    }

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        visible: history.releases.length > 0

        ColumnLayout {
            width: parent.width
            spacing: 24

            Repeater {
                model: history.releases

                ColumnLayout {
                    id: release

                    required property var modelData

                    Layout.fillWidth: true
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            text: qsTr("Version %1").arg(release.modelData.version)
                            font.pixelSize: 18
                            font.bold: true
                        }
                        Label {
                            visible: text.length > 0
                            text: release.modelData.current ? qsTr("your version")
                                                            : release.modelData.newer ? qsTr("newer") : ""
                            color: Material.accent
                            font.pixelSize: 12
                        }
                        Item {
                            Layout.fillWidth: true
                        }
                        Label {
                            text: release.modelData.date.toLocaleDateString(Qt.locale(), Locale.ShortFormat)
                            font.pixelSize: 12
                            opacity: 0.6
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        // In English, whichever way the window is written.
                        horizontalAlignment: Text.AlignLeft
                        LayoutMirroring.enabled: false
                        wrapMode: Text.Wrap
                        textFormat: Text.MarkdownText
                        text: release.modelData.notes
                        onLinkActivated: link => Qt.openUrlExternally(link)

                        HoverHandler {
                            enabled: parent.hoveredLink.length > 0
                            cursorShape: Qt.PointingHandCursor
                        }
                    }
                }
            }
        }
    }
}
