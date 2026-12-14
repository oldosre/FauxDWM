# FauxDWM – custom window styles for Windows 10 and 11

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

## Building from source

You need a C++ compiler (Visual Studio, or MinGW) and CMake:

```
cmake -B build
cmake --build build --config Release
```

The program ends up in the `build` folder.

## Credits

This project was made with help from Claude, ChatGPT and Perplexity.
