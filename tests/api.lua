-- Run the embedded setup entry point against a deterministic compositor model.
local calls, gestures = {}, {}
local active, current
local spaces = {
  { id = 1, monitor = 0 }, { id = 4, monitor = 0 }, { id = 2, monitor = 1 },
  { id = -1, special = true, monitor = 0 },
}
current = spaces[1]
local function record(name)
  return function(...) calls[name] = {...} end
end
local function dispatcher(name)
  return function(arg) return { name = name, arg = arg } end
end
local api = {
  setup = setup, _configure = record("settings"), _start = record("start"),
  _update = record("update"), _finish = record("finish"), _maximize_column = record("column"),
}
local function focus(w)
  if active then active.active = false end
  active = w
  if w then
    w.active = true
    current = w.workspace
  end
end
local function workspace(id)
  for _, ws in ipairs(spaces) do if ws.id == id then return ws end end
end
local function tile(id, width)
  local w = {stable_id = id, mapped = true, fullscreen = 0, workspace = current}
  w.layout = {column = {index = 0, width = width, windows = {w}}}
  return w
end
local failAt, changes, moved = nil, 0, {}
hl = {
  plugin = {hyprniri = api},
  config = record("config"),
  gesture = function(spec) gestures[spec.direction] = spec end,
  get_active_window = function() return active end,
  get_active_workspace = function() return current end,
  get_workspaces = function() return spaces end,
  workspace_rule = function() error("Maximization must not alter workspace rules") end,
  dsp = {
    layout = dispatcher("layout"), focus = dispatcher("focus"),
    window = { move = dispatcher("move") },
    workspace = { change_id = dispatcher("change") },
  },
}
function hl.dispatch(action)
  local arg = action.arg
  calls.last = action
  if action.name == "change" then
    changes = changes + 1
    if changes == failAt then return end
    assert(not workspace(arg.id))
    workspace(arg.workspace).id = arg.id
  elseif action.name == "focus" and arg.window then
    focus(arg.window)
  elseif action.name == "move" then
    local win = arg.window
    win.workspace = assert(workspace(arg.workspace))
    win.layout.column = {index = #moved, width = 0.5, windows = {win}}
    table.insert(moved, win)
    focus(win)
  elseif action.name == "layout" then
    local width = arg:match("^colresize (%d+%.?%d*)$")
    if width then active.layout.column.width = tonumber(width) end
    if arg == "consume_or_expel prev" then
      active.layout.column = moved[1].layout.column
      table.insert(active.layout.column.windows, active)
    end
  end
end
assert(not pcall(setup, { scrolling = { align_left = "yes" } }))
assert(setup({scrolling = {align_left = true}}) == api and calls.settings[7] == true)
assert(setup({}) == api and calls.settings[7] == false)
assert(not pcall(setup, { gestures = { distance = 0 } }))
assert(not pcall(setup, { floating = { above_fullscreen = "yes" } }))
assert(not pcall(setup, { window = { sync_maximized = 1 } }))
assert(setup({}) == api and calls.settings[5] == false and calls.settings[6] == false)
assert(setup({window = {sync_maximized = true}}) == api and calls.settings[6] == true)
assert(not calls.settings[5])
assert(setup({window = {sync_maximized = false}}) == api and not calls.settings[6])
assert(setup({floating = {above_fullscreen = true}}) == api and calls.settings[5] == true)
assert(setup({floating = {above_fullscreen = false}, gestures = { sensitivity = 2, inertia = false }}) == api)
assert(calls.settings[5] == false)
assert(not calls.settings[1] and calls.settings[2] and calls.settings[4])
assert(calls.config[1].general.layout == "scrolling")
local g = gestures.horizontal.action
g.start({time_ms = 30})
g.update({time_ms = 50, delta = {x = 65}})
assert(calls.start[1] == 30 and calls.update[1] == 0.2 and not calls.last)
g.finish({time_ms = 65, cancelled = true})
assert(calls.finish[1] == 65 and calls.finish[2])
assert(gestures.vertical.action == "workspace")
assert(not api.edit and not api.maximize_window and not api.fullscreen_window)

local a = tile("a", 0.33333)
local b = tile("b", 0.5)
focus(a)
for _, mode in ipairs({1, 2}) do
  a.fullscreen = mode
  api.maximize_column()
  assert(not calls.column)
end
a.fullscreen = 0
api.maximize_column()
assert(calls.column)

api.workspace_down()
assert(calls.last.arg.workspace == 4)
assert(not api.swap_workspace(2))
for _, stop in ipairs({1, 2, 3}) do
  failAt, changes = stop, 0
  assert(not api.swap_workspace_down())
  assert(spaces[1].id == 1 and spaces[2].id == 4)
end
failAt = nil
assert(api.swap_workspace_down())
assert(spaces[1].id == 4 and spaces[2].id == 1)
api.workspace_down()
assert(calls.last.arg.workspace == 5)
current.is_empty = true
calls.last = nil
api.workspace_down()
assert(not calls.last)
current.is_empty = false
assert(api.swap_workspace_up())

a.layout.column.windows = {a,b}
b.layout.column = a.layout.column
assert(api.move_column_down())
assert(#moved == 2 and a.active and a.workspace.id == 4 and b.workspace.id == 4)
assert(a.layout.column == b.layout.column and b.layout.column.width == 0.33333)
assert(not api.move_column_to_workspace(4))
print("Embedded API, gesture callbacks, column guards, navigation, transfers and swap recovery passed")
