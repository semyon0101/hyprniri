# Development

Start with the [build instructions](../README.md#build-and-test).

## Source layout

| Path | Responsibility |
| --- | --- |
| `src/plugin.cpp` | Plugin lifecycle, camera alignment, gestures and maximized tile geometry |
| `src/wayland.cpp` | Wayland state synchronization, client geometry and fullscreen restoration |
| `src/floating.cpp` | Floating window stacking and visibility |
| `src/api.lua`, `src/maximize.lua`, `src/workspaces.lua` | Setup, column controls and workspace commands |
| `include/` | Motion, geometry and visibility helpers |
| `tests/` | C++ tests and a Lua model of the compositor |

CMake embeds the Lua sources into the shared library through `src/api.hpp.in`.
Rebuild the library after changing these files.

## Compatibility

The camera hook adjusts `CScrollTapeController::calculateCameraOffset` for
left alignment. The Wayland adapter hooks `IElementRenderer::calculateUVForSurface`
to account for client shadow insets when state synchronization is enabled.
The `CViewHitTester::windowSurfaceAt` hook maps pointer positions back into
the same xdg rectangle. Hyprland 0.57.2 already adds the origin in
`surfaceLocalAt`. Applying it again there would shift the pointer twice.

The scrolling and rendering code uses version-specific Hyprland interfaces.
The floating adapter hooks the scrolling fullscreen handler and accesses
its private visibility snapshot. Recheck that adapter when upgrading Hyprland.
The plugin hooks `CWindowTarget::setPositionGlobal` on Hyprland 0.57.2 to
replace the visual box of maximized scrolling tiles. Floating windows use
native geometry. The example hides the border, shadow and rounding for
maximized windows regardless of focus. Workspace gaps remain unchanged. Saved column widths are
session state. Gestures and workspace functions assume rightward scrolling.

## Verification

CTest covers motion, geometry and floating window visibility and runs the embedded Lua setup entry
point against a model of windows and workspaces. It does not exercise a live
compositor. For a live check, try normal and maximized tiles on both sides,
quick flicks and cancellations, changing focus within a stack, and swapping
two disposable numbered workspaces. Check both the plugin list and config
errors after a reload.

Use an isolated session for compositor tests. A faulty hook can terminate
the entire session, including running applications.

1. With left alignment enabled, open one, two and three half-width windows.
   Close them in reverse order and check that the first returns to the left.
2. Repeat with third-width columns. Disable left alignment and check that a
   single narrow column is centered again.
3. Switch between normal, maximized and fullscreen windows with the keyboard
   and gestures. Check the reserved panel area and the focus on release.
4. Check floating overlays on two workspaces. They should stay on their own
   workspace when you switch.
5. With Wayland synchronization enabled, compare the client's maximize button
   with `fullscreenClient` in `hyprctl -j clients`. Check the content edges at
   fractional scale and reopen a client that requests maximization.
6. Check pointer positions near all four edges in a floating GTK window,
   a fixed-size dialog and a window without shadow insets. Repeat after
   maximizing, restoring and toggling `window.sync_maximized`. For a cropped
   surface, each local coordinate should equal the xdg origin plus the
   fraction of the displayed window traversed times the xdg extent.
7. Open two half-width windows on workspace 1 and one on the left of
   workspace 2. Keep the pointer over the right window and swipe to
   workspace 2. Check that the left window receives keyboard input while
   the pointer stays on the right. Swipe back and check the right window.
   Repeat with rapid switches and an empty third workspace.
