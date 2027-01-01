# Development

Start with the [build instructions](../README.md#build-and-test).

## Source layout

| Path | Responsibility |
| --- | --- |
| `src/plugin.cpp` | Plugin lifecycle, camera alignment, gestures and maximized tile geometry |
| `src/wayland.cpp` | Wayland state synchronization, client geometry and fullscreen restoration |
| `src/floating.cpp` | Floating window stacking and visibility |
| `src/transitions.cpp` | Preserve tiled modes during mapping, resume displaced floating windows and keep pre-close geometry on maximized/fullscreen fadeout |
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

With hidden plugin visibility, do not reference Hyprland inline globals
directly. Use exported accessors such as `Fullscreen::controller()`,
`Event::bus()`, `Desktop::focusState()` and `Desktop::windowState()`.
If no accessor exists, resolve the host symbol with
`dlsym(RTLD_DEFAULT, ...)` and check the result.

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
8. Toggle fullscreen twice from a normal window and check its original width.
   Repeat from a maximized window and check that maximization returns.
   With Wayland synchronization enabled, a GTK client should see fullscreen
   without maximized during the second case, then maximized on exit. Enter via the client and exit via the binding,
   then reverse the order. Repeat with a floating window.
9. In a maximized Vivaldi window, enter fullscreen on an HTML video and
   exit with Escape. Check that both fullscreen fields return to 1 after
   the browser sends `unset_fullscreen` followed by `set_maximized`.
   Repeat from a normal window and check that both fields return to 0.
   The `CWindow::requestClientFullscreen` hook reads the original xdg
   request during the synchronous backend event on Hyprland 0.57.2.

10. Close a translucent maximized window with blur and verify that
    `CWindowFadeout::create()` keeps the corner shape captured before
    `unmapWindow()` resets the mode. Repeat with custom rounding and
    rounding power, and check the first and intermediate fadeout frames.

## Window opening regression matrix

Test two independent windows in the same scrolling workspace. For each
window choose a type (tiled or floating), a mode (normal, maximized or
fullscreen) and a request path (before mapping, application request after
mapping or key binding). This yields 324 ordered cases, including repeated
normal-mode controls. Apply floating rules before the first map.

Record `floating`, `fullscreen`, `fullscreenClient` and `size` from
`hyprctl -j clients` before opening the second window, after it takes focus
and after closing it. Verify the following invariants.

- A covered scrolling tile retains both modes. A new floating cover must
  receive focus, including when it requested fullscreen before mapping.
- A displaced synchronized float keeps its client mode. Its internal mode
  can temporarily be zero while another window needs the screen.
- When focus returns, the first window regains its original width and modes.
- Repeat with three windows, close the middle one first and move the
  remaining windows between workspaces. Check maximized → fullscreen →
  overlay → close overlay → exit fullscreen restores maximization.

## Wayland state and frame checks

Use an isolated scrolling workspace with a reserved top edge and animations
enabled. Check the client-visible flags in each xdg_toplevel configure
alongside the compositor modes. A zero-sized initial configure can precede
the first mapped buffer.

- For tiled and floating windows, send every sequence of zero through three
  requests from set_maximized, unset_maximized, set_fullscreen and
  unset_fullscreen before mapping. This gives 170 cases. The last request
  for each flag determines its requested state. Fullscreen takes precedence
  in configure events and preserves the maximized restore state. Repeat with the requests
  sent after the initial empty commit and before the first buffer.
- Repeat on mapped windows starting in each of the four flag combinations.
  Send every ordered pair of requests and reset between pairs. Fullscreen
  takes precedence for sizing. Updating maximization during fullscreen
  must leave the size unchanged until fullscreen ends.
- Open a frameless fullscreen child above a maximized parent. Hide and
  reopen it, then repeat with a maximize request followed by fullscreen
  before the first buffer. At RENDER_PRE_WINDOWS check the child's current
  dimensions and fade opacity from the first frame. The parent must keep
  its maximized geometry, including the reserved top edge.
- Check the actual output as well as window properties. Give a transient
  child a small initial size, a translucent background and an opaque
  marker outside the initial bounds but inside the fullscreen area.
  Sample the marker and background on the host output from the first
  changed frame. The marker must be present at full brightness, even
  with fadeDim enabled. Repeat without an explicit floating rule.
- Open a standalone floating window in fullscreen and leave fullscreen.
  Verify that it recovers its client-selected normal size.
- Open a second independent maximized tile beside a maximized tile.
  With a 1920 × 1200 logical output and 34 units reserved at the top,
  check for 1920 × 1166 and the maximized flag in the first configure.
  Sample the first visible frame at both top corners below the panel and
  both side edges. Check the center marker before resizing the client.
  Verify that a floating rule still permits normal size restoration.
- Close Vivaldi while fullscreen using the browser's normal shutdown path
  and reopen the same test profile without a fullscreen command-line
  flag. Check the first configure and pixels on both halves of the output.
  A forced restart with a fullscreen flag can use a different request order.

### First visible frame

Use a Wayland client that renders a conspicuous color while windowed and a
different color while fullscreen. Send the fullscreen request just after
the empty commit. Acknowledge the first fullscreen configure and withhold
its buffer until instructed. The ordinary buffer must remain invisible
until the fullscreen state is committed. A subsequent unfullscreen request
must release the hold and allow normal content to appear. Repeat by closing
the client before releasing its fullscreen buffer, then opening another
window. Record commits by configure serial and inspect the compositor output
from the first visible frame. Run the same case with and without animation.

Do not use the reported window size as the sole assertion. It can already
match the display while the compositor still holds the first ordinary
buffer. The adapter tracks configure events, acknowledgements and queued
surface states separately. The commit hook resolves the state when Hyprland
actually applies it, including commits queued behind a buffer fence.

For the geometry queue regression, use two commits with different
`xdg_window_geometry` origins and delay their application with
`wp_commit_timing_v1`. Submit both before the first deadline. Sample the
first buffer before the second deadline and verify that each buffer is
rendered with the geometry specified in its own commit. Also check a buffer
with geometry in the initial commit and an ordinary later geometry update.


Vary the minimum and maximum size in both delayed commits. While the first
buffer is displayed, check that the compositor exposes the first pair of
limits. The second pair should take effect only when the second commit is
applied. Smithay caches the geometry and both limits together.

For a fullscreen startup check, capture the whole transition before waiting
for the test page to finish loading. Sample a known page color below and
inside the titlebar region. After the page first appears, the titlebar
region and both halves should contain the page. Also check the browser's
reported state independently. A fullscreen state alone cannot establish
that the decorations have disappeared from the client pixels.


Repeat this check with a DMA-BUF for the first ordinary frame. After
acknowledging the fullscreen configure, commit geometry alone while
retaining that buffer. Check that the ordinary frame remains hidden, then
attach a buffer with the fullscreen marker and check that it appears.
Run with animations on and off, cancel fullscreen, and close or reopen
while waiting. An SHM-only variant does not reproduce the retained
DMA-BUF case.
