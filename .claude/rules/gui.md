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
- `MainWindow` (`main_window.*`) draws a whole frame (menu bar, docking,
  panels, design view and its input, close dialog) with Dear ImGui alone;
  `le_gui.cpp` gives it the GLFW window, the OpenGL texture and the render
  thread. Keep GLFW and OpenGL out of it.
- The design view's presses and releases made while a render or a command runs
  wait in `GuiProvider` (`keep_mouse_event`) and are forwarded to the design
  point they were on in the picture shown (`RenderedFrame::view`). Commands the
  window queues go through `run_tcl_command`, which keeps them behind those.
- Tests: `gui_tests` draws single panels. `gui_window_tests` draws the whole
  window without a screen: its `WindowDriver` finds a widget by the text it
  shows, scrolls to it, clicks it with real mouse events, and runs the Tcl
  commands that queues. A new button, menu item or checkbox gets a test
  there. Everything runs on one thread and time is counted in frames, so wait
  with `settle()`, never by sleeping. Not covered: GLFW, OpenGL, the render
  thread, system file dialogs.
