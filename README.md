# hyprniri

A Hyprland plugin that brings niri-style navigation to the built-in scrolling
layout. Swipe horizontally through columns, move vertically between workspaces
and keep narrow layouts aligned to the left.

- Pan smoothly with a touchpad. On release, snap to a column edge and focus
  the newly visible window.
- Move a stack between workspaces or swap two workspaces on the same monitor.
- Keep neighboring tiles visible during fullscreen transitions.
- Optionally synchronize Wayland maximization and keep floating windows above
  fullscreen tiles on their own workspace.

[Configuration reference](docs/configuration.md) · [Lua example](examples/hyprland.lua) · [Development](docs/development.md)

## Compatibility

Tested on Arch Linux with **Hyprland 0.57.2** and **Lua 5.5.1**.
The plugin hooks internal Hyprland functions. Build against the headers of
the running compositor and rebuild after each Hyprland upgrade. The plugin
checks the ABI hash at load time. Other Hyprland versions may require code
changes.

## Build and test

Install a C++23 compiler, CMake 3.22 or newer, pkg-config, and the development
headers for Hyprland, Lua 5.5 and hyprutils. Run these commands from the
repository root.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$HOME/.local"
```

The build produces `build/hyprniri.so`. The install step copies it to
`~/.local/lib/hyprland/hyprniri.so`. The library includes the Lua API.
A [hyprpm manifest](hyprpm.toml) is also available.

## Configure Hyprland

Add this to `~/.config/hypr/hyprland.lua`. If hyprpm already loads the
plugin, omit the `hl.plugin.load` line. Use a single provider for each gesture.

```lua
hl.plugin.load(os.getenv("HOME") .. "/.local/lib/hyprland/hyprniri.so")

hl.config({
  scrolling = { column_width = 0.5 },
})

local niri = hl.plugin.hyprniri
if niri and niri.setup then
  niri.setup({
    scrolling = { align_left = true },
  })
end
```

Hyprland reads the configuration again after registering the plugin.
The guard lets the first pass finish before the Lua API is available.
Check the loaded version and configuration errors with these commands.

```sh
hyprctl plugin list
hyprctl configerrors
```

## Navigation

The default gestures use three fingers. The plugin leaves keyboard shortcuts
to your configuration. The [example](examples/hyprland.lua) includes these bindings.

| Input | Action |
| --- | --- |
| Horizontal swipe | Scroll columns and select a window on release |
| Vertical swipe | Switch workspaces |
| Super + H / L | Focus the previous or next column |
| Super + D | Toggle maximization within the usable area |
| Super + S | Toggle fullscreen and restore the previous maximization state |
| Super + R | Cycle through configured column widths |
| Super + I / U | Visit the previous or next workspace |

## Update or disable

Avoid overwriting a shared library while Hyprland has it loaded. Install
updates after ending the session, or use a new filename and update the
loader path. Keep the previous binary until you verify the new version.

To disable a manually loaded build, remove the loader and plugin-specific
configuration, then start a fresh session.
