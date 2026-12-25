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
    libxkbcommon-dev libegl-dev libgles-dev libwebp-dev libfreetype-dev libfontconfig-dev libharfbuzz-dev \
    libdbus-1-dev librsvg2-dev librsvg2-bin webp \
    libx11-dev libx11-xcb-dev libxcb1-dev libxrandr-dev libxext-dev libxtst-dev libxkbcommon-x11-dev
cmake -S . -B build
cmake --build build --parallel
```

## Fonts for other scripts

Text is shaped with HarfBuzz, so scripts such as Devanagari join and reorder as they should. Where the
UI font lacks a script, a system font is used instead. For Chinese and Hindi, install one that has
them, for example `fonts-noto-cjk` and `fonts-noto-core` on Debian.

## Input methods

Typing Chinese, Japanese and other languages that need an input method goes
through fcitx5 or ibus: text-input-v3 on Wayland (with the composition at the
caret) and XIM on X11. Both sessions start fcitx5 when it is installed and
point toolkits at it; install an engine too, for example `fcitx5-pinyin`.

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

Running needs labwc. These are optional: `foot` (terminal), `swaylock` (lock screen), `grim` and
`cwebp` (screenshots), `slurp` (screenshots of a region), `wl-clipboard` (copying screenshots),
`unzip` (adding icon themes from `.zip` files), `xdg-utils` (web results and files that open in other
apps) and `kdeconnect` (your phone in Start). The terminal uses Cascadia Mono if it is installed.
For the volume you need the tool of your sound system: `pactl` (PulseAudio, or PipeWire with
`pipewire-pulse`), `wpctl` (PipeWire alone) or `amixer` from `alsa-utils` (ALSA and JACK2).

```sh
session/winlose-session                          # from the source tree
sudo cmake --install build --prefix /usr/local   # or install, then pick Winlose13 at login
```

Installing is optional. However the programs are started (also `build/bin/winlose-shell` run from
your own labwc setup), they find their own apps and scripts, and apps installed just for you:
in `~/.local/bin`, `~/.local/share/applications` or with `flatpak --user`. AppImages and other
programs marked as executable run when opened.

### X11 sessions

`session/winlose-session-x11` starts the desktop on an X11 window manager: openbox, jwm or xfwm4.
The `session/xsessions/*.desktop` entries are installed to `.../share/xsessions`, so greeters that
scan that path (SDDM, GDM) can select **Winlose13 (Openbox)**, **Winlose13 (JWM)** or
**Winlose13 (XFWM4)** as an X11 session. The window manager is passed to the launcher as its
argument.

emptty does not scan the GNUInstallDirs path by default; set in `/etc/emptty/conf`:

```
XORG_SESSIONS_PATH=/usr/local/share/xsessions
WAYLAND_SESSIONS_PATH=/usr/local/share/wayland-sessions
```

Or, without touching the system config, copy the `.desktop` files into `~/.config/emptty-custom-sessions/`.

`scripts/preview.sh` runs the desktop headless and serves it to a web browser. It needs labwc,
wayvnc, wlr-randr, websockify and noVNC.

## Windows, taskbar and desktop

- **Window frames** of the built-in apps are Windows 11's: drag the title bar to move, double-click
  it to maximize, resize from any edge or corner, right-click it for the window menu. Other apps get
  labwc frames styled to match.
- **Snap layouts** open when you rest the pointer on the maximize button, or with Super+Z. Dragging a
  window to a screen edge or corner snaps it too. **Snap Assist** then offers your other windows for
  the remaining space.
- **Taskbar**: hover a running app for live previews of its windows (click one to switch, × or middle
  click to close it). Drag buttons to reorder them; pinned apps stay where you put them.
- **Desktop icons** go where you drop them and stay there; **Sort by name** lines them up again. Drop
  them on a folder or Trash, rename them in place, and cut, copy and paste between the desktop,
  Files and other file managers. Pasting a copied picture or text on the desktop makes a file of it.
- **Files** selects with a rubber band and moves by drag and drop, also onto the sidebar and the path
  bar. Holding Ctrl copies instead. F2 and new items are named in place.
- **Pointers** are Windows-style (`session/cursors`, redrawn by `scripts/make-cursors.py`). To use
  another theme, change `XCURSOR_THEME` in `session/labwc/environment`. Some toolkits keep the theme
  from your desktop settings.

## File types and Open with

Winlose13 keeps its own extension → MIME type list, so icons and file types do not depend on the
system's `shared-mime-info` database. Right-clicking a file offers **Open** (with its default app),
a few quick **Open with** apps, and **Choose another app…**, which opens the Windows 11 style
"How do you want to open this file?" dialog: pick an app and press **Just once** or **Always**,
expand **More apps**, or type a command under **Look for another app…** (`%f` is replaced by the
file). Installed `.desktop` entries contribute candidate apps through their `MimeType=` field;
your choices are saved per extension in `~/.config/winlose13/open-with.conf` and apply across the
desktop (Start, desktop icons and Files). Unknown file types still fall back to `xdg-open` until
you choose an app for them.

## Sound

The taskbar, Quick Settings, Settings and the volume keys control the output of whichever sound
system is running; Settings shows which. They are found by their sockets and processes, so the
desktop doesn't start a sound server itself.

1. PulseAudio, or PipeWire through `pipewire-pulse`: the default sink.
2. PipeWire without it: the default sink, with `wpctl`.
3. JACK2 (`jackd` or `jackdbus`): JACK has no volume of its own, so this is the ALSA mixer of the
   card it plays on. A sound server still holding a real output of its own takes precedence.
4. Otherwise plain ALSA: `Master`, or else `PCM`, `Speaker` or `Headphone`.

## Icons

Icons are configurable as in KDE. **Settings → Icons** lets you:

- **pick a theme**: any installed freedesktop icon theme, such as Breeze, Papirus or Adwaita
  (`sudo apt install breeze-icon-theme papirus-icon-theme`). The default is the built-in Windows 11
  style, which also fills in whatever a theme lacks;
- **add a theme** from a `.tar.xz`, `.tar.gz` or `.zip` file, such as one from the KDE Store. It goes
  into `~/.local/share/icons`, and themes there can be removed again (to the Trash);
- **use the theme's symbols** on the taskbar and in menus and toolbars (title bar buttons keep
  their Windows 11 look);
- set the **desktop icon size**;
- **change single icons**: Start button, This computer, Home, Trash, folders and the built-in apps.

**Change icon…** in the right-click menu (taskbar, Start, desktop, Files) gives an app or folder an
icon of its own: one from a theme, from the built-in art, or a picture of yours. Folder icons are
kept in the folder's `.directory` file, as KDE does. **Your icons** on the same Settings page lists
what you changed and resets it.

## Start menu

Laid out like the Windows 11 Start menu:

- **Pinned**: apps, files, folders, websites and settings. Drag to reorder, or drop one icon on
  another to make a folder (F2 renames it). Pin from Start, the desktop or Files; a website by typing
  its address in search. A pin, or an app from All, can be dragged to the desktop or the taskbar.
- **Recent**: newly installed apps and recently opened or saved files. **More** shows the full list.
- **All**: by category, as a grid or a list, with your most used apps and jumping by letter.
- **Search**: All, Apps, Documents, Web, Settings and More (Folders, Photos, Music, Videos), with a
  preview of the selected result. Web results open in your browser, with DuckDuckGo, Google, Bing or
  Yandex. Typing a sum shows the answer, an address offers the site, and a command offers to run it.
- **Bottom row**: your account (lock, sign out, switch user), the folders you choose, and power.
- **Phone**: with KDE Connect and a paired phone, the button beside the search box shows its battery
  and notifications (needs `gdbus`), rings it, and sends it the clipboard.

How search finds things:

- By any word of a name or its initials (`tm` → Task Manager), by the English or translated name,
  keywords and program name. Capitals, accents and ё/е do not matter.
- Typed on the wrong layout, Russian/English or whichever others you have set up (`ыеуфь` →
  `steam`). Apps and settings also forgive a typo or two when none of them matches otherwise.
- What you opened for the same words last time comes first; apps you use often move up.
- Files in your Desktop, Documents, Downloads, Pictures, Music and Videos folders (three levels
  down) and elsewhere in your home folder (two). Hidden files, `node_modules`, build output and
  partial downloads are left out. The list is read in the background each time Start opens.

Right-click an app for its recent files, **Run as administrator**, **Hide from Start** and
**Uninstall**; administrator and uninstall run in a terminal with `sudo`. Hidden apps are listed in
**Settings → Start**, which also sets the size, and which sections, folders and search engine to show.
**Switch user** appears when the display manager offers it.

Wheel and touchpad scrolling is smooth throughout, and a touchpad flick keeps coasting.

## Keys

Super is the Windows key.

| Keys | Action |
| --- | --- |
| Super, Ctrl+Esc | Start |
| Super+S, Super+Q | Search |
| Super+E, Super+I | Files, Settings |
| Super+Enter, Ctrl+Alt+T | Terminal |
| Ctrl+Shift+Esc | Task Manager |
| Super+Pause | About this PC |
| Super+R | Run |
| Super+X | Quick link menu, then the underlined letter |
| Super+V | Clipboard history (kept until you sign out) |
| Ctrl+Alt+Del | Lock, sign out, Task Manager, power |
| Super+A, Super+N, Super+W | Quick settings, notifications and calendar, widgets |
| Super+1 … Super+0 | Open or switch to a taskbar app (1st to 10th); with Shift, open a new window |
| Super+L | Lock (needs `swaylock` or `gtklock`) |
| Print, Super+Print | Screenshot, saved to Pictures/Screenshots |
| Super+Shift+S | Screenshot of a region |

**Windows**

| Keys | Action |
| --- | --- |
| Super+Tab | Task view: arrows or Tab, then Enter; Delete closes a window |
| Alt+Tab, Alt+Shift+Tab | Switch windows |
| Super+Up, Super+Down | Maximize; restore or minimize. After Left or Right: quarter the screen |
| Super+Left, Super+Right | Snap to a side |
| Super+Z | Snap layouts: the layout's number, then the zone's |
| Super+Shift+Up, Super+Shift+Down | Stretch to full height, and back |
| Super+Shift+Left, Super+Shift+Right | Move to the other screen |
| Super+D, Super+M, Super+Shift+M | Show the desktop, minimize all, restore them |
| Super+Home | Minimize the other windows, or bring them back |
| Super+Ctrl+Left, Super+Ctrl+Right, Super+Ctrl+D | Switch virtual desktop (there are four) |
| Alt+Space, Alt+F4 | Window menu, close |
| Super+Plus, Super+Minus, Super+Esc | Magnifier: zoom in, zoom out, off |

**Start and search.** Type to search. Arrows and Tab move, Enter opens, Menu or Shift+F10 shows
the context menu, Esc goes back a step and then closes. In search results, Ctrl+Tab and
Ctrl+Shift+Tab change the tab, and Right and Left move into and out of the preview's actions.

**Desktop icons** (click the desktop first): arrows, Home, End or a first letter select; Enter
opens, Alt+Enter shows properties, F2 renames, Ctrl+X, C and V cut, copy and paste, Delete moves to
the Trash, Ctrl+A selects all, F5 refreshes, Menu or Shift+F10 shows the context menu.

**Built-in apps.** F11 is full screen, Ctrl+W closes, Menu or Shift+F10 shows the context menu.

| App | Keys |
| --- | --- |
| Files | Ctrl+X, C, V, A; Delete, Shift+Delete (for good); F2 rename; F5 refresh; Enter, Alt+Enter (properties); Alt+Left, Right, Up and Backspace; Ctrl+L, Alt+D or F4 (go to a folder); Ctrl+F, Ctrl+E or F3 (search); Ctrl+N (new window), Ctrl+Shift+N (new folder), Ctrl+Shift+C (copy path), Ctrl+H (hidden files), Ctrl+Shift+2 and 6 (icons, details); Shift+arrows select; type a name to jump to it |
| Notepad | Ctrl+N, O, S, Shift+S; Ctrl+Z, Y, X, C, V, A; Ctrl+F find, F3 and Shift+F3, Ctrl+H replace, Ctrl+G go to line, F5 time and date; Ctrl+Plus, Minus, 0 zoom; Alt+F, E, V menus |
| Task Manager | Arrows; Delete ends a task, Shift+Delete forces it; Ctrl+F filters, then Enter or Down moves to the results |
| Settings | Ctrl+F, then Enter opens the first match |
| Photos | Left, Right; Plus, Minus, 0 (fit); R rotates |
| Calculator | Digits and operators, Enter, Esc (clear), Delete (clear entry), Backspace, Ctrl+C, Ctrl+V |

If you use your own labwc settings in `~/.config/winlose13/labwc`, copy the `<keyboard>` section of
`session/labwc/rc.xml` into them to get these keys.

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
