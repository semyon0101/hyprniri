-- Install with cmake --install build --prefix "$HOME/.local".
hl.plugin.load(os.getenv("HOME") .. "/.local/lib/hyprland/hyprniri.so")

hl.config({
  general = { layout = "scrolling", gaps_out = { top = 10, right = 0, bottom = 10, left = 0 } },
  scrolling = { column_width = 0.5, explicit_column_widths = "0.33333, 0.5, 0.66667" },
})
hl.animation({ leaf = "workspaces", enabled = true, speed = 4, bezier = "default", style = "slidevert" })

hl.window_rule({
  name = "gapless-maximized",
  match = { fullscreen_state_internal = 1 },
  border_size = 0,
  rounding = 0,
  no_shadow = true,
})

-- Plugin functions become available on the automatic second config pass.
local niri = hl.plugin.hyprniri
if niri and niri.setup then
  niri.setup({
    gestures = { enabled = true, fingers = 3, sensitivity = 1, distance = 650, inertia = true, snap = true },
    scrolling = { align_left = true, center_focused_column = "never", focus_follows_mouse = true, wrap_focus = false },
    workspace = { dynamic = true, direction = "vertical" },
    floating = { above_fullscreen = true },
    fullscreen = { preserve_window_visibility = true },
  })
  hl.bind("SUPER + F", niri.maximize_column)
  hl.bind("SUPER + I", niri.workspace_up)
  hl.bind("SUPER + U", niri.workspace_down)
  hl.bind("SUPER + CTRL + I", niri.move_column_up)
  hl.bind("SUPER + CTRL + U", niri.move_column_down)
  hl.bind("SUPER + SHIFT + I", niri.swap_workspace_up)
  hl.bind("SUPER + SHIFT + U", niri.swap_workspace_down)
end

hl.bind("SUPER + H", hl.dsp.layout("focus l"))
hl.bind("SUPER + L", hl.dsp.layout("focus r"))
hl.bind("SUPER + D", hl.dsp.window.fullscreen({ mode = "maximized", action = "toggle", layout_aware = true }))
hl.bind("SUPER + S", hl.dsp.window.fullscreen({ mode = "fullscreen", action = "toggle" }))
hl.bind("SUPER + R", hl.dsp.layout("colresize +conf"))
