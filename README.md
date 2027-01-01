# wwm

Windows tiling window manager for Blood 0.0.19. Build from the workspace root with a Windows SDK and Clang installed.

```powershell
blood check
blood test
blood lint
blood build wwm.main -o wwm.exe
blood build wwmctl.main -o wwmctl.exe
blood build wwmbar.main -o wwmbar.exe
.\wwm.exe --probe
```

## First run

If Windows reports a missing `vcruntime140.dll`, install the Microsoft Visual C++ Redistributable (x64) or place the x64 `vcruntime140.dll` beside `wwm.exe`.

`--probe` prints monitor geometry and window counts. `--dry-run` prints a JSON snapshot, including window titles. Both exit before installing hooks or moving windows.

Use `--init-config [PATH]` to write the starter file. It defaults to `wwm.toml` in the current directory and refuses to overwrite an existing file. Use `--config PATH` to load a specific file. Otherwise wwm searches the current directory, the executable directory, then `%APPDATA%\wwm\wwm.toml`. If none exists, it uses built-in defaults and watches for `wwm.toml` beside the executable.

## Background and startup

Test live management on a disposable desktop first. Running `wwm.exe` validates the config, starts one background instance per Windows session and waits up to five seconds for startup. Use `--foreground` or `-f` to keep console diagnostics and Ctrl+C available.

If wwm crashes, the next startup automatically restores windows it hid, moved offscreen or cloaked. To recover without restarting the daemon, run `.\wwm.exe --recover` or `.\wwmctl.exe recover` while wwm is stopped. The latter prints the count as JSON. Both commands refuse to run while the daemon is active.

Recovery checks the window handle and process ID in `%LOCALAPPDATA%\wwm\recovery.state` and only reverses the recorded action if the window is still concealed. It leaves unrelated windows alone. A clean shutdown restores the windows and removes the ledger.

Right-click the tray icon to toggle Animations, Square Corners, Cursor Follows Focus or Start with Windows. You can also pause tiling, reload config, reconcile windows or quit. Hover for the workspace and layout. Double-click to pause or resume. While paused, the icon turns amber and only resume, toggle-pause and quit bindings are intercepted. Resuming rescans windows.

```powershell
.\wwm.exe --autostart status
.\wwm.exe --autostart enable
.\wwm.exe --autostart disable
```

Start with Windows manages the current user's `wwm` value under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`. To pin a config at sign-in, use `wwm.exe --autostart enable --config PATH`. The tray toggle also remembers an explicit config path. Otherwise the normal search runs at sign-in.

Quit from the tray, press Alt+Shift+E or use `wwmctl dispatch quit`. Normal shutdown releases hidden windows and restores border and corner settings. Visible tiled windows retain their final positions. Forced process termination bypasses cleanup.

## Default shortcuts

| Keys | Action |
| --- | --- |
| Alt + H/J/K/L or arrows | Focus left/down/up/right |
| Ctrl + `` ` `` | Cycle through non-minimized windows of the same app on this workspace |
| Alt + Shift + H/J/K/L | Move the focused window by swapping tiles within the workspace or crossing to the adjacent monitor at an edge |
| Alt + Shift + Arrows | Move the active workspace to the adjacent monitor |
| Alt + Shift + M | Move the active workspace to the next monitor |
| Alt + Shift + X | Swap left and right groups at the nearest horizontal tree split |
| Alt + Shift + Y | Swap top and bottom groups at the nearest vertical tree split |
| Alt + 1–9 | Select workspace |
| Alt + Shift + 1–9 | Send window and follow |
| Alt + V | Change the next tree split |
| Alt + Space | Cycle layouts |
| Alt + Shift + Space | Toggle floating |
| Alt + F | Toggle fullscreen |
| Alt + M | Minimize focused window |
| Alt + U | Restore last minimized window |
| Alt + R then H/J/K/L | Resize a tree split. Escape or Enter exits resize mode |
| Alt + Shift + A | Toggle animations |
| Alt + Shift + P | Pause or resume tiling |
| Alt + Shift + B | Balance tree splits |
| Alt + Shift + Q | Close focused window |
| Alt + Shift + / | Toggle shortcut help overlay |
| Alt + Shift + R | Reload configuration |

If Ctrl + `` ` `` conflicts with an application shortcut, change `key = "ctrl+grave"` or remove the `cycle-app` block in your config. Defining any `[[keybind]]` replaces the built-in list, so start with `wwm.example.toml` to keep the other shortcuts. Use `cycle-app prev` to cycle backward.

Gaps and padding use 96-DPI logical pixels. The parser supports the tables and one-line scalar assignments in the example file. Each explicitly defined array of tables replaces its built-in list. Invalid edits leave the previous configuration active. Restart for port changes.

## Workspaces and monitors

By default, the primary monitor starts on workspace 1. Secondary monitors start on workspaces 2, 3 and so on from left to right. Monitor indices still start at 0 on the left. To pin a workspace to the leftmost monitor, set `bind_monitor = 0` in its `[[workspace]]` entry.

To follow a physical display when Windows renumbers monitors, run `wwm.exe --probe` (look for `id=`) or `wwmctl query monitors` (look for `device_id`). Set `bind_monitor` to the identifier in single quotes to keep backslashes literal, or use a pattern such as `bind_monitor = '*DELA0EC*'`. Matching is case-insensitive and accepts `*` and `?` against the device ID or display name. The first match from the left wins, so use a unique identifier when displays share a model. While the display is missing, the workspace uses the primary monitor and returns when the display reconnects.

Press the current workspace shortcut again to return to the previous workspace. For example, starting on workspace 1, press `Alt+3` twice to visit workspace 3 and return to 1. If the previous workspace is visible on another monitor, focus returns there and both monitors keep their active workspaces.

This shortcut behavior defaults to `workspace_back_and_forth = true` in `[general]`. Set it to `false` to disable it. The `workspace-back` action (alias `previous-workspace`) works either way, in a keybind or with `wwmctl workspace-back`.

An active workspace stays on its monitor even when empty. If workspace 2 is visible on another monitor, `Alt+2` focuses it there and `Alt+Shift+2` moves the focused window there and follows it. Moving a window without following it or targeting a workspace with a window rule also leaves the workspace in place. Workspaces with windows stay on their monitor.

When a workspace becomes both empty and inactive, it resets its layout overrides and releases its monitor assignment. Pinned workspaces and those reserved for a disconnected monitor keep their assignment. With `keep_alive = true`, a workspace keeps both its assignment and its layout overrides while inactive. An unassigned workspace opens on the current monitor when you switch to it or send a window there. A window rule uses the monitor where the window opens.

Use `move-workspace-monitor <left|right|up|down|next|prev|INDEX>` in a keybind or run `wwmctl dispatch move-workspace-monitor next`. Directions also accept `h`, `l`, `k` and `j` for left, right, up and down. `next` and `prev` wrap around. Numeric indices run from 0 to 63.

Focus follows the workspace and its windows. The destination's previous workspace becomes inactive. The original monitor activates a remaining workspace, preferring one with windows. If none remain, it takes an unassigned workspace. If none are available, the monitors swap active workspaces. An invalid target or the current monitor leaves everything in place.

## App shortcuts

Add a block to `wwm.toml` for each shortcut. Set `mode` to restrict a shortcut to a named mode. App shortcuts take precedence over ordinary bindings regardless of table order. Existing `exec` actions and IPC commands still accept a command line.

```toml
# [[app]] adds shortcuts without replacing the default [[keybind]] list.
# The last app wins for the same key and mode (default mode is "default").
# Use PATH executables, App Paths (chrome, msedge), .cmd/.bat, .lnk,
# URIs (ms-settings:) or %ENV% paths. Uncomment a complete block to enable it.
# [[app]]
# key = "alt+return"
# command = "wt.exe"

# [[app]]
# key = "alt+c"
# command = "chrome"
# args = "--new-window"

# [[app]]
# key = "alt+e"
# command = "code"
# args = "."
# dir = "%USERPROFILE%"
```

## Scratchpads

Press Alt+Grave or run `wwmctl scratchpad term` to show a floating terminal on the current monitor. Toggle it again to hide it and return focus to the previous window. Switching workspaces leaves it visible on that monitor. Toggling from a different monitor brings it there. The actions `scratchpad <name>` and `toggle-scratchpad <name>` work in keybinds and through `wwmctl dispatch`.

```toml
[[scratchpad]]
name = "term"
key = "alt+grave"
command = "wt.exe"
exe = "WindowsTerminal.exe"
width = 960
height = 600
center = true
```

wwm adopts the first matching managed window. If none exists, it launches `command` with optional `args` and `dir`. Repeated toggles wait for that window without launching duplicates. Omit `command` to use only existing windows. All supplied `exe`, `class_name` and `title` patterns must match (case-insensitive, with `*` and `?`). Without patterns, wwm matches the command filename with an optional `.exe` suffix.

Give each scratchpad a unique name. The optional `key` overrides just its shortcut in the selected `mode` (default `default`). Windows start centered by default and remember manual moves and resizes. Once adopted, a scratchpad stays outside the tile layout. Hidden scratchpads use the configured `hide_method` and the recovery ledger, so clean shutdown or crash recovery restores them. Check their status with `wwmctl query state`.

## Status bar

By default, `wwmbar` shows the active workspace and any workspace with windows on each monitor. To keep an empty inactive workspace visible, set `keep_alive = true` in its `[[workspace]]` entry. To show all workspace badges, set `show_empty_workspaces = true` in `[bar]`. Setting `show_workspaces = false` hides all badges.

Keep `wwmbar.exe` beside `wwm.exe`. By default, wwm starts a native bar on each monitor and stops it on exit. Edit `[bar]` in `wwm.toml` to change the position (`"top"` or `"bottom"`), height, font, colors and individual widgets. wwm reloads changes automatically. Set `enabled = false` to stop the managed bar.

wwm adds the DPI-scaled bar height to `bar_padding` while the managed bar runs or a `subscribe bar` client is connected. Fullscreen hides the bar on that monitor.

Click a workspace to switch to it or the layout to cycle layouts. The `PAUSED` badge appears only when tiling is paused. Click it to resume tiling. The bar shows non-default key modes such as `RESIZE` and displays `wwm offline` when disconnected.

The bar also shows the focused app and title, CPU and memory usage, battery status when available, and date and time.

To run the bar separately, disable automatic startup and connect to the running daemon. Use `--foreground` to keep the console open.

```powershell
.\wwmbar.exe --port 6123 --config .\wwm.toml --foreground
```

## Drag placement

Drag a tiled window over another tile to preview its final position. Release over the center to swap windows. In the tree layout, release in the outer 20% of a tile to split it along the nearest edge. Drag to an empty monitor to fill its available workspace.

Press Escape during the drag to cancel and hide the preview.

## Animations

The defaults in `wwm.example.toml` animate moves and drag returns, newly opened windows and same-monitor workspace switches. Focus changes snap the border immediately unless `border_glide = true` is set. Initial placement skips the opening effect. Set `enabled = false` to disable all effects or turn off individual effects below.

```toml
[animation]
enabled = true
duration_ms = 140
border_duration_ms = 100
curve = "ease_out_cubic"
window_move = true
window_open = true
workspace_switch = true
border_glide = false
```

Other curves are `linear`, `ease_out_quint` and `ease_out_expo`. Use `wwmctl pause`, `wwmctl resume` or `wwmctl animation on|off|toggle` for runtime changes.

## Smart gaps

Set `smart = true` under `[gaps]` to remove the outer gap when a workspace has exactly one tiled window. Bar space and manual padding stay in place. A second tile restores the configured gaps. Floating and minimized windows do not count. Smart gaps are off by default.

Run `wwmctl smart-gaps on|off|toggle` at runtime. Keybinds and IPC also accept `toggle-smart-gaps`. Check `smart_gaps` with `wwmctl query state` or subscribe to `SmartGapsChanged` events.

## Cursor follows focus

Set `cursor_follows_focus = true` in `[general]` to move the pointer to the center of the visible window frame when wwm changes focus or moves the focused workspace to another monitor. This is off by default.

Use `cursor-follows-focus on|off|toggle` or `toggle-cursor-follows-focus` in a keybind or IPC dispatch. Run `wwmctl cursor-follows-focus on|off|toggle` to change the setting at runtime. Read `cursor_follows_focus` with `wwmctl query state` or subscribe to `CursorFollowsFocusChanged` events.

## Window corners

Set `corner_preference` in `[general]` to `round` (the wwm default), `round_small`, `square` or `default` (let Windows decide). Set `corner` in a `[[rule]]` entry to override it for matching windows. The aliases `none` and `sharp` mean `square`, `rounded` means `round` and `small` means `round_small`.

Use `corner <style|toggle>` or `toggle-corner` in a keybind or IPC dispatch. From the command line, run `wwmctl corner default|square|round|round_small|toggle`. Toggling Square Corners switches from `square` to `round` and from any other style to `square`.

## IPC

The daemon listens on IPv4 loopback port 6123. Use `wwmctl --port PORT` for another port. Any local process that can connect can query window titles and dispatch actions including `exec`. Run as a standard user on a trusted single-user machine. Keep this port private.

```powershell
.\wwmctl.exe ping
.\wwmctl.exe query windows
.\wwmctl.exe dispatch layout master_stack
.\wwmctl.exe dispatch move-follow-workspace 3
.\wwmctl.exe subscribe
```

Run `wwmctl inspect` (or `wwmctl inspect focused`) to diagnose the foreground window. Use `wwmctl inspect <HWND>` for a specific window, with a decimal or hexadecimal handle such as `42` or `0x2A`. Run `wwmctl inspect all` to list visible or tracked top-level windows, including ignored and unmanaged windows. Use a handle to inspect an invisible window missing from the list. The daemon excludes its own windows.

The JSON describes how the current rules would classify each window. Check `manage` first. If it is false, `reason` explains why the window is ignored. Otherwise, `initial_state` shows whether it starts tiled, floating, or minimized. The `flags` object shows the Win32 inputs. The `matched_rules` array lists matches in declaration order with zero-based indices, stopping at the first ignore rule. Elevated windows and built-in exclusions bypass user rules.

Send one UTF-8 JSON object followed by a newline per connection, for example `{"command":"query workspaces"}`. A subscription starts with the state snapshot, followed by one JSON object per event. Slow readers are disconnected when their output exceeds 1 MiB. An action acknowledgement means the command parsed and was queued. Windows may still decline activation or placement.

## Implementation

The core produces complete placement plans without calling Windows. The daemon applies them through a private C FFI behind the Win32 service. The same thread pumps Windows messages, advances animation, polls nonblocking sockets and checks the config file. The controller uses a blocking client. Elevated or inaccessible processes are skipped. Windows 11 visual attributes depend on app and OS support.
