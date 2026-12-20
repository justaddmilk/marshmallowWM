# marshmallowWM

A small, floating-first X11 window manager written in C with XCB.

This version keeps the original working window-management and input code, with
Gelatin added as a separate in-process compositor. Gelatin does not replace the
WM's pointer grabs, click replay, move/resize handling, or key handling.

## Dependencies  

base-devel pkgconf libxcb xcb-util-keysyms xorg-server-xephyr xterm


## Default controls:

- Super + left-drag: move a window
- Super + right-drag: resize a window
- Super + Tab: focus next window
- Super + Enter: open terminal
- Super + Q / F4: close focused window
- Super + Shift + Q: kill focused window
- Super + F11: toggle fullscreen

## Custom keybindings

Add `keybind` entries to `~/.config/marshmallowwm/marshmallowwm.conf`. Custom
commands use the `exec` action and are launched through `/bin/sh -c`, so
arguments and shell syntax are supported. Built-in shortcuts remain available;
a custom binding takes priority if it uses the same key combination.

For example, to open Rofi with Super + R:

```ini
keybind = Super+r exec rofi -show drun
```

To disable Gelatin while keeping the original WM input implementation, add
`compositor = false` to `~/.config/marshmallowwm/marshmallowwm.conf`.
