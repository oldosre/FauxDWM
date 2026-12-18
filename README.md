# FauxDWM – custom window styles for Windows 10/11 and Linux (X11)

FauxDWM gives your windows a new look. It draws its own title bars and borders around your
open windows, using themes you choose, such as Linux (GTK, Metacity, Xfce, Openbox) themes or the
classic Windows Vista "Aero" glass style.

## What it is (and isn't)

- **Nothing on your system is changed.** FauxDWM doesn't edit Windows files, doesn't need Secure
  Boot or driver signing turned off, and doesn't install anything. It's one program you run and quit.
- **It works on top of Windows.** Windows keeps running your windows exactly as before. FauxDWM
  draws a copy of the desktop with the new borders over it and passes your mouse clicks through, so
  you can still move, resize, minimise, maximise and close windows.
- **Quitting puts everything back.** Close it and your desktop looks as it did before.

## Quick start

1. Download or build `fauxdwm.exe` and put it in a folder you'll keep, for example `C:\Tools\fauxdwm`.
2. Double-click it. Windows will get the built-in flat style.
3. To use a theme, run it with the theme's location (see "Choosing a style" below).

## Choosing a style

Run FauxDWM from a shortcut or Command Prompt and tell it which style to use:

| Style | How to use it |
|---|---|
| Windows Vista, 7, 8, 10 or 11 `.msstyles` | `fauxdwm.exe "C:\path\to\aero.msstyles"` |
| Windows XP (Luna, Royale, Royale Noir) | `fauxdwm.exe "C:\path\to\luna.msstyles"` (add `--variant homestead` or `metallic` to pick a colour scheme) |
| Linux theme (GTK, Metacity, Xfce, Openbox) | `fauxdwm.exe "C:\path\to\theme-folder"` |
| Built-in flat style | `fauxdwm.exe` |

Windows 7's style files haven't been tested.

The Aero style uses your graphics card for a glass look with blur, reflections and soft shadows.
If your PC can't do that, FauxDWM tells you and switches to a simpler drawing method.

## Keyboard shortcuts

| Keys | What it does |
|---|---|
| Ctrl + Alt + F12 | Quit FauxDWM (use this if anything looks wrong) |
| Ctrl + Alt + F11 | Reload the style (handy while editing a theme) |
| Ctrl + Alt + F10 | Save a report about your windows, for troubleshooting |

## Starting FauxDWM automatically when you sign in

**Easy way: the Startup folder**

1. Right-click `fauxdwm.exe` and choose *Show more options* → *Create shortcut* (or hold Alt and drag it to make one).
2. To pick a style, right-click the shortcut → *Properties*, and in the **Target** box add the style's location after the program's path, for example:
   `C:\Tools\fauxdwm\fauxdwm.exe "C:\Themes\aero.msstyles"`
3. Press **Win + R**, type `shell:startup` and press Enter. This opens your Startup folder.
4. Move the shortcut into that folder.

FauxDWM now starts every time you sign in. To stop this, delete the shortcut from the same folder.

**Alternative: Task Scheduler** (if you'd like a short delay so the desktop is ready first)

1. Open *Task Scheduler* from the Start menu and choose *Create Task*.
2. *General* tab: give it a name such as "FauxDWM".
3. *Triggers* tab: *New* → *At log on* (you can add a delay of 10–15 seconds).
4. *Actions* tab: *New* → *Start a program*. Browse to `fauxdwm.exe`, and put the style's location in the *Add arguments* box if you want one.
5. Click OK.

**Tip:** try your style by hand first. If something looks wrong, press Ctrl + Alt + F12.

## Troubleshooting

- **Nothing happens when I start it.** Only one copy can run at a time. Press Ctrl + Alt + F12 and try again.
- **A window shows a "no preview" icon or looks wrong.** Press Ctrl + Alt + F10 and look at the report that opens. It's useful to include when asking for help.
- **The Aero style says it can't start.** Your graphics driver or Windows version may be too old for it. It will carry on with the simpler drawing method. If you'd like that every time, start it with `--no-gpu`.
- **Windows still look blurry or odd with a theme.** Try `--no-blur`.

## Extra options

Add these after `fauxdwm.exe` if you need them:

- `--engine flat` (or `xfwm4`, `metacity`, `openbox`, `msstyles`): force a particular kind of style.
- `--no-gpu`: don't use the graphics card for the Aero style.
- `--no-blur`: turn off the glass blur.
- `--no-mirror`: only draw borders, don't redraw the desktop.

## Freeze watchdog

A second thread watches the window thread's heartbeat. If it stops for 10 seconds (or a redraw has been needed for 20
seconds and never happened), fauxdwm writes `%TEMP%\fauxdwm-freeze.txt` (what it was doing, which program's window it was
talking to, and a stack trace of the stuck thread) and **restarts itself**, so the desktop gets its frames back. After three
freezes in a row it stops restarting. Please send me that file, with the `fauxdwm.pdb` that came with the exe.

```
fauxdwm.exe --watchdog 20                  # wait 20 s before deciding it is stuck (0 turns it off)
fauxdwm.exe --watchdog-action exit         # just quit instead of restarting (or: none = only write the report)
```

## Finding out what is slow on Linux (`fauxwm --profile`)

`fauxwm --profile` writes `/tmp/fauxwm-profile.txt` every two seconds: per-step timings of a repaint (background, shadow,
blur behind glass, window composite, copy to screen) and of drawing a frame, how many damage and motion events arrived, and how
many bytes of frame art were sent to the X server. In this mode the timer waits for the X server after each step, so the
numbers include the server's work, not just fauxwm's.

## Finding out what is slow (`--profile`)

Start fauxdwm with `--profile` and use the desktop the way that feels slow. Every two seconds it rewrites
`%TEMP%\fauxdwm-profile.txt` (it is also added to the Ctrl+Alt+F10 dump). Each row says how often something ran, its
average and worst time, and its **load** in milliseconds per second: 100 ms/s is a tenth of a core (or of the GPU).
The last line names the three biggest loads. Rows marked (gpu) are measured with GPU timestamps; the rest with the CPU
clock. It costs very little, and does nothing unless `--profile` is given.

Useful runs, a few seconds each, copying the file after each: (1) leave the mouse still with a glass window open;
(2) move the mouse across title bars and caption buttons; (3) drag a glass window around; (4) type in a terminal
or play a video behind a glass window.

## Linux (X11): FauxWM

On Linux the same theme engines run as a real **window manager**, `fauxwm`. It frames your windows
itself, so there is no overlay: moving, resizing, minimising and maximising are all handled by it.
If your X server supports compositing it also becomes the **compositing manager**, adding
translucent frames, soft shadows and a blur behind glass title bars (Vista/7 Aero).

It reads the same themes: xfwm4, Metacity, Openbox, GTK colours, and Windows `.msstyles` files from
**Windows XP (Luna, Royale, Royale Noir), Vista and 7, to the flat styles of Windows 10 and 11**.

```
fauxwm /path/to/aero.msstyles          # start it (stop your current window manager first, or add --replace)
fauxwm --replace ~/.themes/Greybird    # take over from a running window manager
fauxwm --variant homestead /path/to/luna.msstyles
fauxwm --help                          # every option
```

**Build** (needs the X11 and cairo development packages; on Debian/Ubuntu:
`sudo apt install build-essential pkg-config libx11-dev libxrender-dev libxcomposite-dev libxdamage-dev libxfixes-dev libxext-dev libxrandr-dev libcairo2-dev`):

```
cd linux && make && sudo make install     # or: cmake -B build && cmake --build build
```

**Keys:** Alt+Tab / Alt+Shift+Tab switch windows, Alt+F4 close, Alt+F10 maximise, Alt+F9 minimise,
Alt+F11 fullscreen, Alt+drag moves, Alt+right-drag resizes, Ctrl+Alt+T opens a terminal,
Ctrl+Alt+R reloads the theme, Ctrl+Alt+Q quits.

**Start it at login.** Installing with `make install` adds a "FauxWM" entry to your login screen's
session list. Put your options in `~/.config/fauxwm/config`, one per line:

```
theme /home/me/themes/aero.msstyles
wallpaper /home/me/wall.png
# no-shadow
```

Or, with a plain `startx`, end your `~/.xinitrc` with `exec fauxwm /home/me/themes/aero.msstyles`.

**Good to know**
- Compositing needs the X server's Composite, Render, Damage and Fixes extensions (all standard). If
  they are missing, or another compositor is running, fauxwm tells you and carries on without them:
  title bars become opaque and corners are cut with the Shape extension. `--no-composite` does that on purpose.
- Docks and panels (anything declaring `_NET_WM_WINDOW_TYPE_DOCK` and struts) are respected. There is
  one desktop and no built-in taskbar; use Alt+Tab, or a panel that speaks EWMH.
- High-DPI: the scale comes from `Xft.dpi` (or `--dpi`).
- For Wayland, see the next section.

## Linux (Wayland): FauxWM on Weston

`fauxwm-wayland` runs the same themes as a **Weston 13 shell plugin** (`fauxwm-shell.so`). On Wayland the
compositor is the window manager, so this is Weston with its stock shell replaced by fauxwm.

```
cd wayland && ./build.sh                 # needs libweston-13-dev wayland-protocols libcairo2-dev libxcb1-dev (Ubuntu 24.04: apt install them)
wayland/fauxwm-wayland /path/to/aero.msstyles --wallpaper ~/wall.png
wayland/fauxwm-wayland --xwayland ~/.themes/Greybird -- --width=1600 --height=900   # options after -- go to Weston
```

It takes the same options and the same `~/.config/fauxwm/config` as the X11 edition, the same keys
(Alt+Tab, Alt+F4, Alt+drag, Ctrl+Alt+T/R/Q...) and the same engines.
Run it from a text console, or inside another desktop where it opens as a window. Installing with CMake adds a
"FauxWM (Wayland)" entry to the login screen.

**Good to know**
- **Weston 13 only** for now. Weston's plugin interface changes between releases.
- **No blur behind glass.** Weston has no hook for it, so Vista/7 glass is laid over a blurred copy of the
  wallpaper. It looks frosted, but windows behind a title bar do not show through it.
- **Frames come from xdg-decoration.** Clients that ask for server-side decorations (foot, Qt, Firefox
  with the option on, most terminals) get a fauxwm frame. Clients that insist on drawing their own title
  bar (GTK 3 and older, weston-terminal) keep it.
- **X11 programs (`--xwayland`) are themed too.** Weston's own X window manager would paint a plain frame into every X11
  window, so fauxwm connects to Xwayland as a normal X client and switches that frame off (`_MOTIF_WM_HINTS`). It needs
  libxcb to build. If fauxwm cannot reach Xwayland, X11 windows simply keep Weston's frame. For a moment at start-up a
  new X11 window may show Weston's frame before ours replaces it.
- **No panel or taskbar.** Stock Weston has neither layer-shell nor foreign-toplevel, so the xpshell panel cannot attach
  yet. Window management itself needs no shell and works as is; use Alt+Tab. A panel will need a small custom protocol.
- Scaling follows the output scale (Weston's `--scale`); `--dpi` still overrides.

## Building from source (Windows)

You need a C++ compiler (Visual Studio, or MinGW) and CMake:

```
cmake -B build
cmake --build build --config Release
```

The program ends up in the `build` folder.

## Credits

This project was made with help from Claude, ChatGPT and Perplexity.
