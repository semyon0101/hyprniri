# Configuration

[Quick start](../README.md) · [Complete Lua example](../examples/hyprland.lua)

## Options

Pass a single table to `hl.plugin.hyprniri.setup` on each configuration load.
The plugin selects rightward scrolling and disables focus wrapping by default.
Column widths, gaps, blur and key assignments remain in your Hyprland config.

| Option | Default | Effect |
| --- | --- | --- |
| `gestures.enabled` | `true` | Register the horizontal gesture and optional vertical gesture |
| `gestures.fingers` | `3` | Finger count from 3 to 9 |
| `gestures.distance` | `650` | Touchpad distance per viewport |
| `gestures.sensitivity` | `1` | Positive multiplier up to 10 |
| `gestures.inertia` | `true` | Project short flicks on release |
| `gestures.snap` | `true` | Land on column edges within the tape bounds |
| `gestures.warp_cursor` | `true` | Move the cursor to the selected window on release |
| `scrolling.align_left` | `false` | Align columns to the left when they fit in the viewport. Keep native scrolling on overflow. |
| `scrolling.center_focused_column` | `"never"` | Select fit or `"always"` center for keyboard navigation |
| `scrolling.focus_follows_mouse` | `true` | Focus and reveal a partially visible window on hover |
| `scrolling.wrap_focus` | `false` | Allow focus to wrap between columns |
| `workspace.direction` | `"vertical"` | Use `"none"` to leave vertical gestures unbound |
| `workspace.dynamic` | `true` | Allow a new trailing workspace on demand |
| `window.sync_maximized` | `false` | Synchronize native Wayland maximization and honor initial maximize requests |
| `floating.above_fullscreen` | `false` | Keep floating windows above maximized and fullscreen scrolling tiles on their own workspace |
| `fullscreen.preserve_window_visibility` | `true` | Suppress fullscreen fading for on-screen tiles during drawing |

## Column alignment

With `scrolling.align_left = true`, a single half-width column starts at the
left edge. A second half-width column fills the remaining space. Opening a
third scrolls the viewport. Closing columns brings the remaining content back
to the left when it fits. The default keeps Hyprland's centering behavior.

`scrolling.center_focused_column` controls how Hyprland brings the focused
column into view when the layout overflows. Set it to `"never"` to move only
as far as needed to reveal the column.

## Workspace focus

When a workspace switch leaves keyboard focus empty, hyprniri restores the
last focused window on the active scrolling workspace. The pointer stays in
place. Existing focus, special workspaces and empty workspaces are left alone.

## Wayland window state

Set `window.sync_maximized = true` to synchronize
the Wayland maximized flag. This follows `fullscreenClient`, including
explicit differences from the internal mode. Applications may draw their
own decorations when the flag is cleared. For untransformed Wayland buffers,
the plugin hooks `IElementRenderer::calculateUVForSurface` to exclude shadow
insets reported in the main surface's xdg window geometry. This keeps the
content aligned with the compositor border. Pointer hit testing uses the
same rectangle, including when a fixed-size dialog is stretched to fit its
window. Surfaces without insets and XWayland keep native input handling.

Hyprland 0.57.2 ignores maximize requests sent before the first buffer.
While native Wayland windows are opening, the plugin observes the two
xdg_toplevel maximize requests and updates Hyprland's pending client mode.
It does not log messages or store application state across launches. Normal
window rules still apply. A client that sends no request uses the layout default.

For Vivaldi windows that start fullscreen, the compositor assigns the full
geometry immediately. The plugin sends the fullscreen flag to the browser
after its first nonempty title update, with a five-second fallback. This
avoids restoring a half-width browser view inside a fullscreen surface.
Closing the window or changing mode cancels the pending notification.

## Floating windows

Set `floating.above_fullscreen = true` to keep floating overlays visible.
The plugin leaves pinning, focus and workspace assignment to Hyprland.
A floating fullscreen window still uses the native stacking policy. Turning
the option off restores the original list of windows hidden by each cover.

## Commands

The plugin registers no key combinations by itself. Bind the functions below
after setup using `local niri = hl.plugin.hyprniri`. The example uses optional keys that you can leave unbound.

Use `hl.dsp.layout` directly for focus, resizing and column edits. These
bindings leave mode changes to Hyprland. For edge-to-edge maximization, set
`general.gaps_out = { top = 10, right = 0, bottom = 10, left = 0 }` as in the
example. The scrolling layout still applies `gaps_in` to ordinary tiles.
Horizontal outer gaps narrow the column and are respected by the plugin.

- `maximize_column` toggles the entire stack and remembers its previous width.
- `workspace_up` and `workspace_down` visit numbered workspaces on the same
  monitor. Moving past the last occupied one can open a fresh workspace.
  Empty workspace removal follows Hyprland's normal policy.
- `swap_workspace_up`, `swap_workspace_down` and `swap_workspace(id)` exchange
  nonpersistent workspace IDs on one monitor via an unused number. ID-based
  rules still refer to the number. The operation attempts rollback on failure.
- `move_column_up`, `move_column_down` and `move_column_to_workspace(id)`
  transfer a stack in order, preserving its width. Grouped and fullscreen tiles
  are excluded. Transfers run as a sequence of dispatches. A failed transfer
  can leave tiles split between workspaces. Check the boolean return value.
  Use a callback for an explicit ID, for example
  `hl.bind("SUPER + CTRL + 2", function() niri.move_column_to_workspace(2) end)`.
