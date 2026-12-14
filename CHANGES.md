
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
