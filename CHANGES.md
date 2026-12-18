# Linux (X11): crash when the screen size changes

fauxwm called `XRRUpdateConfiguration(NULL)` on a RandR screen-change (or root resize) event; libXrandr dereferences that
argument, so servers that send such an event at start-up or when their window is resized (Xephyr, some nested or remote servers)
crashed it, while servers that never send one did not. It is now given the event.

# Linux (X11): glass is much cheaper, and there is a profiler

Measured on a 4K test display with three glass windows: a repaint took about 94 ms, almost all of it the X server blurring
the whole of every glass window. Now:

- The blur is made only for the glass itself (the frame ring around the client area), not the whole window.
- It is kept between repaints and made again only when something *below* the window changed or the window moved. A
  terminal scrolling inside a glass window no longer re-blurs it (blur cost on that case: 32 ms -> 0.07 ms per repaint).
- On high-dpi screens the blur is computed at 1/8 scale instead of 1/4 (same softness, a quarter of the pixels).
- A frame redraw that changes neither size nor hole sends only the ring around the hole to the X server, and an unchanged
  glass mask is not rebuilt (dragging a glass window: 8 ms -> 1.3 ms of drawing per move).
- Measured result, same test: repaint 94 -> 17 ms with all three windows glass and being dragged.

`fauxwm --profile` writes `/tmp/fauxwm-profile.txt` every 2 s (per-step timings that include the X server's time, event and
damage counts, bytes uploaded). `--force-glass` is a developer switch that makes any theme's frames translucent glass so the
blur path can be tested without an Aero style.

# Capture start-up can no longer freeze fauxdwm

Two freeze reports showed the window thread stuck inside GraphicsCapture.dll, in a COM call to another process that has no
timeout. Starting a capture now runs on a short-lived worker thread; if it has not finished after 5 s it is given up on (and
that window is retried a minute later), and a note naming the window and the exact step it is stuck in goes to
`%TEMP%\\fauxdwm-freeze.txt`. Stopping a capture also happens on a worker thread.

# Freeze watchdog

New `fxwatch.h`: a heartbeat from the message loop, breadcrumbs for what the window thread is doing (scan, which window it is
probing, compositor build / Present), and a watchdog thread that writes `%TEMP%\\fauxdwm-freeze.txt` with a stack trace and restarts
fauxdwm after a stall (`--watchdog SECONDS`, `--watchdog-action restart|exit|none`).

# Performance round 1 (from the --profile reports)

- **Frame pacing:** the GPU path is now driven by a high-resolution waitable timer in the message loop (5 ms) instead of a 16 ms
  WM_TIMER, which fired about every 31 ms and only when the queue was empty (measured: 23-35 fps, gaps up to 214 ms).
- **Input layer:** rebuilt only when frames or holes move (not on hover, press, title or focus changes), and painted as the
  rings around the holes instead of whole windows (measured: 46 ms to build + 10 ms to upload at 4K).
- No `DwmFlush()` after a scan in GPU mode (it blocked the message loop for up to a frame).
- The profile now splits `scan()` into EnumWindows / probing windows / theme layout, and lists the windows that produce the most
  captured frames per second.

# Profiler (`--profile`)

New `fxprof.h`: timers on the CPU side and GPU timestamp queries around capture copies, clear + wallpaper, blur, window
draw and the present pass; per-second counters; a report in `%TEMP%\fauxdwm-profile.txt`. See the README.

# fauxwm for Wayland (Weston 13)

New `wayland/` directory: `fauxwm-shell.so`, a Weston shell plugin that frames windows with every theme the X11 and
Windows editions read (xfwm4, Metacity, Openbox, GTK, XP/Vista/7/8/10/11 `.msstyles`). It uses libweston-desktop and
xdg-decoration, draws frames and shadows through an in-process helper client, and handles move/resize/maximize/
fullscreen/minimize, Alt+Tab and the usual hotkeys, themed cursors, wallpaper and HiDPI. X11 programs under `--xwayland` are themed too: a small xcb helper switches off Weston's own X frame. Glass is drawn over a
blurred wallpaper because Weston cannot blur what is behind a window. Launch with `fauxwm-wayland`.
Not yet: a panel/taskbar (needs layer-shell or a custom protocol), other Weston versions.


## Aero: blur confined to each frame

Blur was requested for one window covering the whole screen, with the frames cut out of its region.
Windows 10/11's accent-policy blur does not reliably honour a window region, so the blur could cover
the entire screen. Each glass frame now has its own pane, sized to that frame's box, with the frame's
ring as its region. Whatever the compositor blurs, it can only reach that box. Panes are created,
moved and destroyed as frames change; `--no-blur` still turns all of it off.

## Own windows are never mirrored

The scan skipped the overlay, the host and the backdrop, but not the glass panes, so the debug dump
listed a `FauxDwmGlass` window as a mirrored thumbnail. Every window of this process is now left out.

## Aero: blur stays out of the client area

A conhost window came out blurred inside its client area: the frame's single glass pane covered the
whole frame, and the blur filled the pane's box rather than only its region. Each glass frame is now
split into its title bar and left, right and bottom borders, and each strip has its own pane. The
client area is in no strip, so nothing can blur it.

## Direct3D 11 compositor for the Aero (aero.msstyles) engine

When the theme is an aero.msstyles whose frame art has rounded corners, fauxdwm no longer draws
frames in software or mirrors windows with DWM thumbnails. fxd3d.h does it all on the GPU:

* One Windows.Graphics.Capture session per window supplies its contents as a texture
  (this should also cure the Chrome "no preview" icon: that was a DWM-thumbnail limitation).
* The scene is drawn bottom to top into an off-screen target. Each window is ONE draw call: the
  pixel shader paints the frame (glass, highlight, stripes, outline art, buttons, glows, title) and
  samples the captured contents in the same pass.
* Before a glass window's draw call, what has been drawn so far is blurred (dual Kawase,
  3 levels, 4 at 144+ DPI) over the window's area only. The blur never touches the client area.
* Rounded corners: coverage per pixel comes from the corner profile read out of the frame art
  (cornerInset), anti-aliased; the same profile clips the contents. Outside it the window is
  transparent. The outline art and the edge line follow the same profile.
* The picture is presented through DirectComposition with premultiplied alpha and a coverage
  mask, so anything not painted (desktop, windows whose capture is unavailable) shows the real thing.
* The software overlay stays as the input layer: invisible (alpha 1) over frames, alpha 0 elsewhere.
* The HLSL mirrors gpuRefShade() in fxgpu.h; h/gpuharness renders both on Linux for comparison.
* Any failure (no D3D11, shader compile error, no capture API) shows a message with the reason and
  falls back to the previous software path. --no-gpu forces the software path;
  --content-opaque treats captured contents as opaque. The debug dump (Ctrl+Alt+F10) lists GPU
  state, per-window capture state and HRESULTs.
* Build: add -I winrt (vendored WinRT headers) and -ld3d11 -ldxgi -ldcomp.
  Or use CMake: `cmake -B build && cmake --build build` (MinGW or MSVC).
* Title text and the icon are still rasterised with GDI (into a small per-window strip texture).

## Glass reflection, window shadow, corner fix
* Stronger glass: two soft diagonal reflection bands across the frame (strength 1.0 active, 0.45 inactive),
  in addition to the top highlight. Shader `reflectBands`, mirrored by `gpuReflect` in fxgpu.h.
* Aero-style soft drop shadow around rounded windows (12 px reach at 96 DPI, 2 px down, darker when active),
  drawn in the same draw call by expanding the window's quad.
* Corner bug: outside the rounded outline the window was transparent, so the REAL window's own corners
  showed through as small grey squares. A themed window now owns its whole rectangle: corner pixels show
  the scene behind it (wallpaper and lower windows) plus the shadow, never the real window underneath.
  (Desktop icons are not part of the scene, so they are not shown inside those few corner pixels.)

## More msstyles generations
- **Windows 7 / 8 aero.msstyles**: Win7 numbers its DWMWindow parts one lower than Vista after part 41; this is now detected, which removes the stray "tab" shape behind titles.
- **Windows 10 / 11 aero.msstyles**: flat frames. Solid title bar (light or dark following the app mode), 1px outline, caption buttons and glyphs from the file, 8px rounded corners on Windows 11 (build 22000+). Runs on the GPU path, with a software fallback.
- **Windows XP**: Luna (Blue, Homestead, Metallic), Royale and Royale Noir `.msstyles` (`--variant homestead|metallic|...` picks a colour scheme).
- New `platWinBuild()` hook. The 1px outline is a new shader feature.
- Untested on Windows; the Win10/11 part numbering was worked out from the art shapes.
- **Vista/7 corners**: the rounded outline is now read from the strongest-alpha ridge of the frame art rather than its faint outer glow, so the corners are properly masked.

## Linux (X11) edition: fauxwm
- New `linux/` folder: `fauxwm`, a reparenting X11 window manager built on the same theme engines
  (xfwm4, Metacity, Openbox, GTK colours, `.msstyles` XP to 11). Text and images go through cairo.
- EWMH/ICCCM: window types, states (maximised, fullscreen, hidden, above/below), struts, `_NET_WM_MOVERESIZE`,
  frame extents, client lists, WM_DELETE_WINDOW/WM_TAKE_FOCUS, client-side-decorated windows are left alone.
- Compositing (when the server has Composite/Render/Damage/Fixes): ARGB frames, damage-driven repainting,
  soft nine-piece shadows, and glass blur behind Aero frames (downscale, separable gaussian, upscale, masked to the
  frame's rounded outline). Without it, rounded corners use the Shape extension.
- `--replace`, `--run`, `--dpi`, `--wallpaper`, config file `~/.config/fauxwm/config`, session file `linux/fauxwm.desktop`.
- Luna/Homestead bitmaps now key out pure magenta even when the style does not say so (this also fixes stray
  pink corner dots on Homestead buttons in the Windows build).
- CMake: on Linux it builds `fauxwm`; on Windows `fauxdwm` as before.
- Linux: the Aero glass reflection is pinned to the screen (frames are drawn with real screen coordinates and redrawn while moving), as on Windows.
