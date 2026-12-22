# Winlose13

A glass desktop for Wayland, written in C and running on [labwc](https://github.com/labwc/labwc):
a shell (taskbar, Start menu, notifications, widgets, snap layouts, desktop icons) and six apps
(Files, Notepad, Photos, Calculator, Task Manager, Settings). It draws with
[raylib](https://github.com/raysan5/raylib) on OpenGL ES 2 and lays out the UI with
[Clay](https://github.com/nicbarker/clay).

## Build

CMake downloads raylib and Clay when it configures. On Debian 13:

```sh
sudo apt install build-essential cmake git pkg-config libwayland-dev libwayland-bin \
    libxkbcommon-dev libegl-dev libgles-dev libwebp-dev libdbus-1-dev librsvg2-bin webp
cmake -S . -B build
cmake --build build --parallel
```

## Run

Running needs labwc. `foot` (terminal), `swaylock` (lock screen) and `grim` (screen capture)
are optional.

```sh
session/winlose-session                          # from the source tree
sudo cmake --install build --prefix /usr/local   # or install, then pick Winlose13 at login
```

`scripts/preview.sh` runs the desktop headless and serves it to a web browser. It needs labwc,
wayvnc, wlr-randr, websockify and noVNC.

## Keys

- **Super**: Start
- **Super+E**: Files
- **Super+Z**: snap layouts
- **F11**: full screen in the built-in apps

## Keyboard layouts

For English and Russian switched with Alt+Shift, uncomment the two `XKB_DEFAULT_*` lines in
`session/labwc/environment`. The taskbar then shows the active layout.

## Credits

The Inter font (SIL Open Font License) and Lucide icons (ISC) keep their licence files in
`assets/`. The wallpapers and the demo photo are AI-generated.
