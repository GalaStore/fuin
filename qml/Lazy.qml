import QtQuick
// A popup built on first open, so a window does not pay at start for dialogs it may never show.
Loader {
  anchors.fill: parent
  active: false
  readonly property bool opened: item ? item.opened : false
  function open() { active = true; item.open() }
  function close() { if (item) item.close() }
}
