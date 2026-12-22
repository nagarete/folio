import QtQuick

// The menu of a folder pinned in the sidebar: Rename…, Unpin, Move Up and
// Move Down among the pins, and Trash, which with Shift held becomes
// Delete… (for good, after asking).
FolioMenu {
    id: menu
    trackShift: true

    // The sidebar's row for the folder: {name, path}.
    property var place: ({})
    readonly property int pinIndex: places.pinned.findIndex(pin => pin.path === place.path)

    signal renameRequested(string path)
    signal trashRequested(string path)
    signal deleteRequested(string path)
    signal movePinRequested(string path, string destination)

    // Opens at the pointer (`at`, in the window), or (from the keyboard)
    // beside the row, with its first entry already highlighted. When opened
    // via Shift+F10, ignore the Shift key that opened the menu until it is
    // released and pressed again.
    function show(row, near, at, ignoreInitialShift) {
        place = row
        syncShift(ignoreInitialShift)
        openAt(near, at)
        currentIndex = 0
    }

    FolioMenuItem {
        text: qsTr("Rename…")
        onTriggered: menu.renameRequested(menu.place.path)
    }
    FolioMenuItem {
        text: qsTr("Unpin")
        onTriggered: places.unpin(menu.place.path)
    }
    FolioMenuItem {
        shown: places.pinned.length > 1
        enabled: menu.pinIndex > 0
        text: qsTr("Move Up")
        onTriggered: menu.movePinRequested(menu.place.path, places.pinned[menu.pinIndex - 1].path)
    }
    FolioMenuItem {
        shown: places.pinned.length > 1
        enabled: menu.pinIndex >= 0 && menu.pinIndex < places.pinned.length - 1
        text: qsTr("Move Down")
        onTriggered: menu.movePinRequested(menu.place.path, places.pinned[menu.pinIndex + 1].path)
    }
    MenuLine { }
    FolioMenuItem {
        text: menu.shifted ? qsTr("Delete…") : qsTr("Trash")
        onTriggered: menu.shifted ? menu.deleteRequested(menu.place.path) : menu.trashRequested(menu.place.path)
    }
}
