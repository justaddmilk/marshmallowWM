# marshmallowWM

A small, floating-first X11 window manager written in C with XCB.

This version keeps the original working window-management and input code, with
Gelatin added as a separate in-process compositor. Gelatin does not replace the
WM's pointer grabs, click replay, move/resize handling, or key handling.

## Dependencies (Arch Linux)

```sh
sudo pacman -S --needed base-devel pkgconf libxcb xcb-util-keysyms \
  xorg-server-xephyr xterm
```

## Build

```sh
make clean
make
```

## Test in Xephyr

Start a nested X server:

```sh
Xephyr :99 -screen 1280x800 -ac -noreset
```

In another terminal, launch the WM:

```sh
DISPLAY=:99 ./marshmallowwm
```

Then open test windows from another terminal:

```sh
DISPLAY=:99 xterm
DISPLAY=:99 xterm
```

Default controls:

- Super + left-drag: move a window
- Super + right-drag: resize a window
- Super + Tab: focus next window
- Super + Enter: open terminal
- Super + Q / F4: close focused window
- Super + Shift + Q: kill focused window
- Super + F11: toggle fullscreen
- Super + 1 through 9: switch between workspaces 1 through 9

## Workspaces

marshmallowWM provides nine numbered workspaces. Switch to one with Super + 1
through Super + 9. Windows stay on the workspace where they were opened, and
remain running when you switch away. The current and per-window desktop
properties are also exposed through the EWMH desktop hints.

## Custom keybindings

Add `keybind` entries to `~/.config/marshmallowwm/marshmallowwm.conf`. Custom
commands use the `exec` action and are launched through `/bin/sh -c`, so
arguments and shell syntax are supported. Built-in shortcuts remain available;
a custom binding takes priority if it uses the same key combination.

For example, to open Rofi with Super + R:

```ini
keybind = Super+r exec rofi -show drun
```

Install the binary and the SDDM X11 session entry with:

```sh
sudo make install PREFIX=/usr
```

To disable Gelatin while keeping the original WM input implementation, add
`compositor = false` to `~/.config/marshmallowwm/marshmallowwm.conf`.
