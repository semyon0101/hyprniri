-- Keep navigation local to the active monitor. A spare workspace is created
-- on demand; Hyprland retires it when it is left empty.
local function numbered(ws)
  return ws and not ws.special and ws.id and ws.id > 0
end

local function neighbor(step, create)
  local source = hl.get_active_workspace()
  if not numbered(source) then return end
  local nearest, used = nil, {}
  for _, ws in ipairs(hl.get_workspaces()) do
    if numbered(ws) then
      used[ws.id] = true
      if ws.monitor == source.monitor and (ws.id - source.id) * step > 0 and
          (not nearest or (ws.id - nearest) * step < 0) then
        nearest = ws.id
      end
    end
  end
  if nearest then return nearest end
  if create and step > 0 and not source.is_empty then
    local id = source.id + 1
    while used[id] do id = id + 1 end
    return id
  end
end

local function navigate(step)
  local id = neighbor(step, dynamic)
  if id then hl.dispatch(hl.dsp.focus({ workspace = id })) end
end
function api.workspace_up() navigate(-1) end
function api.workspace_down() navigate(1) end

-- Swap IDs using an unused temporary number. Check each change before
-- proceeding, and undo completed changes if the next one is rejected.
local function renumber(ws, id)
  local ok = pcall(hl.dispatch, hl.dsp.workspace.change_id({ workspace = ws.id, id = id }))
  return ok and ws.id == id
end

function api.swap_workspace(id)
  local a = hl.get_active_workspace()
  if not numbered(a) or not id or id == a.id then return false end
  local b, used = nil, {}
  for _, ws in ipairs(hl.get_workspaces()) do
    if numbered(ws) then
      used[ws.id] = true
      if ws.id == id then b = ws end
    end
  end
  if not b or a.monitor ~= b.monitor or a.is_persistent or b.is_persistent then return false end
  local original, spare = a.id, 1
  while used[spare] do spare = spare + 1 end
  if not renumber(a, spare) then return false end
  if not renumber(b, original) then
    renumber(a, original)
    return false
  end
  if renumber(a, id) then return true end
  if renumber(b, id) then renumber(a, original) end
  return false
end

function api.swap_workspace_up() return api.swap_workspace(neighbor(-1)) end
function api.swap_workspace_down() return api.swap_workspace(neighbor(1)) end

local function columnOf(window)
  local layout = window and window.layout
  return layout and layout.column
end

-- Snapshot the stack before moving its first member. Only merge a window
-- when the adjacent column is the one we just created on the destination.
function api.move_column_to_workspace(id)
  local active = hl.get_active_window()
  if math.type(id) ~= "integer" or id < 1 or not active or not numbered(active.workspace)
      or active.workspace.id == id then return false end
  local column = columnOf(active)
  if not column then
    hl.dispatch(hl.dsp.window.move({ workspace = id, follow = true }))
    return active.workspace and active.workspace.id == id
  end
  for _, win in ipairs(column.windows) do
    if not win.mapped or win.fullscreen ~= 0 or win.group then return false end
  end
  local first = column.windows[1]
  for i, win in ipairs(column.windows) do
    hl.dispatch(hl.dsp.window.move({ window = win, workspace = id, follow = true }))
    if not win.workspace or win.workspace.id ~= id then return false end
    hl.dispatch(hl.dsp.focus({ window = win }))
    if i > 1 then
      local base, incoming = columnOf(first), columnOf(win)
      if not base or not incoming or #incoming.windows ~= 1 or
          #base.windows ~= i - 1 or not win.active then return false end
      local diff = incoming.index - base.index
      if math.abs(diff) ~= 1 then return false end
      hl.dispatch(hl.dsp.layout(diff == 1 and "consume_or_expel prev" or "consume_or_expel next"))
      if #columnOf(first).windows ~= i then return false end
    end
  end
  hl.dispatch(hl.dsp.focus({ window = active }))
  if not active.active then return false end
  hl.dispatch(hl.dsp.layout("colresize " .. column.width))
  return true
end

function api.move_column_up() return api.move_column_to_workspace(neighbor(-1)) end
function api.move_column_down() return api.move_column_to_workspace(neighbor(1, dynamic)) end
