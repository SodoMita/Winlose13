# Winlose13

A Windows 11 style desktop for Wayland, written in C and running on [labwc](https://github.com/labwc/labwc):
a shell (taskbar, Start menu, notifications, widgets, snap layouts, desktop icons) and six apps
(Files, Notepad, Photos, Calculator, Task Manager, Settings). It draws with
[raylib](https://github.com/raysan5/raylib) on OpenGL ES 2, renders text with FreeType and lays
out the UI with [Clay](https://github.com/nicbarker/clay).

## Build

CMake downloads raylib and Clay when it configures. On Debian 13:

```sh
sudo apt install build-essential cmake git pkg-config python3 libwayland-dev libwayland-bin \
    libxkbcommon-dev libegl-dev libgles-dev libwebp-dev libfreetype-dev libdbus-1-dev librsvg2-bin webp
cmake -S . -B build
cmake --build build --parallel
```

## Windows fonts (optional)

For the closest match, Winlose13 uses Segoe UI Variable and Segoe Fluent Icons. They belong to
Microsoft and are not part of this repository. This downloads them from Microsoft into
`~/.local/share/fonts/winlose13-segoe`:

```sh
cmake --build build --target fonts    # once installed: winlose-fonts
```

It shows Microsoft's licence and installs only if you type `yes`. Read it first: it allows the
fonts only to design, develop and test programs that run on Microsoft platforms, which a Linux
desktop is not, and it does not allow passing them on. (`-DWINLOSE_ACCEPT_MS_EULA=ON` accepts it
and downloads during the build.) Without these fonts Winlose13 uses the included Inter font and
Lucide icons.

## Run

Running needs labwc. `foot` (terminal), `swaylock` (lock screen) and `grim` (screen capture)
are optional. The terminal uses Cascadia Mono if it is installed.

```sh
session/winlose-session                          # from the source tree
sudo cmake --install build --prefix /usr/local   # or install, then pick Winlose13 at login
```

`scripts/preview.sh` runs the desktop headless and serves it to a web browser. It needs labwc,
wayvnc, wlr-randr, websockify and noVNC.

## Keys

Super is the Windows key.

| Keys | Action |
| --- | --- |
| Super | Start |
| Super+S | Search |
| Super+E, Super+I, Super+Enter | Files, Settings, Terminal |
| Ctrl+Shift+Esc | Task Manager |
| Super+A, Super+N, Super+W | Quick settings, notifications and calendar, widgets |
| Super+Tab, Alt+Tab | Task view, switch windows |
| Super+Left, Super+Right, Super+Up, Super+Down | Snap, maximise, restore or minimise |
| Super+Z | Snap layouts |
| Super+D or Super+M | Show the desktop |
| Alt+F4 | Close the window |
| Super+L | Lock (needs `swaylock` or `gtklock`) |
| Print | Screenshot |
| F11 | Full screen in the built-in apps |

**In the browser preview** your own computer keeps most Super shortcuts. Open the preview in its
own tab and click the full-screen button at the top (move the pointer to the top edge to bring the
button back). Chrome and Edge can then pass them on, apart from a few such as Win+L on Windows.
If Winlose13 runs in a window inside another desktop, that desktop keeps the Super key as well.

## Keyboard layouts

For English and Russian switched with Alt+Shift, uncomment the two `XKB_DEFAULT_*` lines in
`session/labwc/environment`. The taskbar then shows the active layout.

## Credits

The Inter font (SIL Open Font License) and Lucide icons (ISC) keep their licence files in
`assets/`. The wallpapers and the demo photo are AI-generated.
