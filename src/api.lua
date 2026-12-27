-- This chunk runs once per configuration load inside hyprniri.setup().
local api, options = ...
options = options or {}
local gestures = options.gestures or {}
local scrolling = options.scrolling or {}
assert(scrolling.align_left == nil or type(scrolling.align_left) == "boolean",
  "scrolling.align_left must be a boolean")
local workspace = options.workspace or {}
local fullscreen = options.fullscreen or {}
local floating = options.floating or {}
local window = options.window or {}
assert(window.sync_maximized == nil or type(window.sync_maximized) == "boolean",
  "window.sync_maximized must be a boolean")
assert(floating.above_fullscreen == nil or type(floating.above_fullscreen) == "boolean",
  "floating.above_fullscreen must be a boolean")
local fingers = gestures.fingers or 3
local sensitivity = gestures.sensitivity or 1
local distance = gestures.distance or 650
local center = scrolling.center_focused_column or "never"
local direction = workspace.direction or "vertical"
assert(math.type(fingers) == "integer" and fingers >= 3 and fingers <= 9, "fingers must be 3..9")
assert(type(sensitivity) == "number" and sensitivity > 0 and sensitivity <= 10, "sensitivity must be in (0, 10]")
assert(type(distance) == "number" and distance >= 1 and distance < math.huge, "invalid gesture distance")
assert(center == "never" or center == "always", "center_focused_column must be never or always")
assert(direction == "vertical" or direction == "none", "workspace.direction must be vertical or none")

local dynamic = workspace.dynamic ~= false
local wrap = scrolling.wrap_focus == true
local follow = scrolling.focus_follows_mouse ~= false
api._configure(gestures.inertia ~= false, gestures.snap ~= false,
  gestures.warp_cursor ~= false, fullscreen.preserve_window_visibility ~= false,
  floating.above_fullscreen == true, window.sync_maximized == true, scrolling.align_left == true)

hl.config({
  general = { layout = "scrolling", no_focus_fallback = not wrap },
  scrolling = {
    direction = "right", fullscreen_on_one_column = false,
    focus_fit_method = center == "never" and 1 or 0,
    follow_focus = follow and 2 or 0, follow_min_visible = 0,
    wrap_focus = wrap, wrap_swapcol = false,
  },
  input = { follow_mouse = follow and 1 or 0 },
  gestures = { workspace_swipe_create_new = dynamic },
})

if gestures.enabled ~= false then
  hl.gesture({
    fingers = fingers, direction = "horizontal",
    action = {
      start = function(e) api._start(e.time_ms) end,
      update = function(e) api._update(e.delta.x * sensitivity / distance, e.time_ms) end,
      finish = function(e) api._finish(e.time_ms, e.cancelled) end,
    },
  })
  if direction == "vertical" then
    hl.gesture({ fingers = fingers, direction = "vertical", action = "workspace" })
  end
end
