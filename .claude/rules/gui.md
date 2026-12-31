---
paths:
  - "src/gui/**"
  - "assets/icons/**"
---

# GUI

- `GuiProvider` is the GUI's only contact with the session (`le_gui.cpp`'s
  render thread uses `Renderer`, its show/close polling `SessionRequests`):
  `refresh()` reads each frame's state under one `ReadView`.
- Every dockable panel but the design view, core and extension, is a `Panel`
  on one `PanelList` (`make_panels`): drawn with a close button, toggled from
  the Window menu, its open state saved in `window_layout.ini`.
- Rendering runs on a background thread woken by
  `Renderer::wait_until_needed`; panels read under the shared lock, so they
  never block on a render.
- Actions that should appear in command history (layer visibility, hierarchy
  depth, ...) are queued as Tcl commands
  (`SessionRequests::enqueue_tcl_command`) for le_shell's console thread.
- `components/file_dialog.*` is shared by the File menu and the Settings
  panel; `components/design_saver.*` (Save, Save As, the overwrite question) by
  the File menu and the exit dialog.
- Icons are `le::Icon`, vector paths `scripts/generate_icons.py` builds from
  `assets/icons/cad-icons-hairline.svg` into `generated/gui/icons.hpp`; a new
  icon is a new `<symbol>` in that sheet.
- Settings persist to `~/.layout_engine/settings.json` (loaded in interactive
  mode only; versioned in `src/api/settings.cpp`), the dock layout to
  `~/.layout_engine/window_layout.ini`.
- The schematic window (`components/schematic_panel.*`) is a `Panel` drawn with
  ImGui's own lines, not by the render pipeline. `GuiProvider::schematic_view`
  keeps its `Scene`, made again when the database, the contents or the
  cells' functions change: at once up to 100 symbols, else on another thread. A click waits in the panel
  until the session is free (`session_is_busy`).
- `panels.*`, the schematic panel and the extension GUI SDK run headless
  (`gui_tests`); the render/input loop itself has no automated coverage.
