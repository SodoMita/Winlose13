#!/usr/bin/env bash
# Try Winlose13 in a web browser without touching your own session or files:
# a headless labwc, wayvnc, and noVNC served by websockify.
#
#   scripts/preview.sh                            # open http://127.0.0.1:6080/
#   HOST=0.0.0.0 PORT=8080 RES=1280x800 scripts/preview.sh
#
# Needs cmake, labwc, wayvnc, wlr-randr, websockify and noVNC. There is no password:
# with HOST=0.0.0.0, anyone who can reach the port controls this desktop.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
host=${HOST:-127.0.0.1}
port=${PORT:-6080}
vnc_port=${VNC_PORT:-5900}
res=${RES:-1440x900}
novnc=${NOVNC:-/usr/share/novnc}
keyboard=${KEYBOARD:-winlosevnc} # default: US and Russian typing (scripts/demo/xkb-us-ru)
state=${PREVIEW_DIR:-/tmp/winlose-preview}

for c in cmake labwc wayvnc wlr-randr websockify; do
    command -v "$c" >/dev/null || { echo "preview: $c is not installed" >&2; exit 1; }
done
[ -f "$novnc/core/rfb.js" ] || { echo "preview: noVNC not found in $novnc (set NOVNC)" >&2; exit 1; }
[ -f "$root/build/CMakeCache.txt" ] || cmake -S "$root" -B "$root/build"
cmake --build "$root/build" --parallel

mkdir -p "$state/run" "$state/bin" "$state/web"
chmod 700 "$state/run"

# A throwaway home with a few things to look at.
home="$state/home"
if [ ! -d "$home" ]; then
    mkdir -p "$home/Desktop" "$home/Documents/Projects" "$home/Documents/Invoices" \
        "$home/Downloads" "$home/Music" "$home/Pictures" "$home/Videos"
    cp "$root/scripts/demo/neva-winter.webp" "$home/Pictures/"
    cat >"$home/Desktop/Welcome.txt" <<'EOF'
Welcome to Winlose13!

Your own computer keeps most Win-key shortcuts from a browser. To use
them, open the preview in its own tab and click the full-screen button
at the top (Chrome or Edge). Or use the taskbar:

  - Start button (or the Search box) for apps and files
  - Bottom right for quick settings and notifications
  - Right-click the desktop, files and taskbar icons for more

Lock, volume, Wi-Fi and power have no hardware behind them here.
EOF
    cat >"$home/Documents/release-notes.txt" <<'EOF'
Winlose13

- Windows 11 style taskbar, Start menu and search
- Snap layouts, task view and notifications
- Files, Notepad, Photos, Calculator, Task Manager, Settings
EOF
    printf 'Новогодний список\n\n- Мандарины\n- Шампанское\n- Гирлянда\n- Салат оливье\n' \
        >"$home/Documents/Новогодний список.txt"
    printf 'print("С наступающим 2027 годом!")\n' >"$home/Documents/hello.py"
fi

# The power menu must not reach the machine running the preview.
cat >"$state/bin/systemctl" <<'EOF'
#!/bin/sh
notify-send -a Winlose13 "Switched off in the preview" "Sleep, restart and shut down would act on the host."
EOF
chmod +x "$state/bin/systemctl"

mkdir -p "$home/.config/xkb/symbols"
cp "$root/scripts/demo/xkb-us-ru" "$home/.config/xkb/symbols/winlosevnc"

ln -sfn "$novnc/core" "$state/web/core"
ln -sfn "$novnc/vendor" "$state/web/vendor"
cp "$root/scripts/demo/preview.html" "$state/web/index.html"

export HOME="$home" XDG_RUNTIME_DIR="$state/run" PATH="$state/bin:$PATH"
unset XDG_CONFIG_HOME XDG_DATA_HOME XDG_CACHE_HOME WAYLAND_DISPLAY DISPLAY DBUS_SESSION_BUS_ADDRESS
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 WLR_HEADLESS_OUTPUTS=1

# Sign out ends labwc; start a fresh session, as a login screen would.
run_session() {
    local session vnc
    while true; do
        rm -f "$XDG_RUNTIME_DIR"/wayland-* "$XDG_RUNTIME_DIR"/winlose13-*
        "$root/session/winlose-session" >"$state/session.log" 2>&1 &
        session=$!
        # A cold start, with nothing cached yet, can take longer than ten seconds.
        for _ in $(seq 600); do
            [ -S "$XDG_RUNTIME_DIR/wayland-0" ] && break
            kill -0 "$session" 2>/dev/null || break
            sleep 0.1
        done
        WAYLAND_DISPLAY=wayland-0 wlr-randr --output HEADLESS-1 --custom-mode "$res" || true
        WAYLAND_DISPLAY=wayland-0 wayvnc -r -f 30 -k "$keyboard" 127.0.0.1 "$vnc_port" >"$state/wayvnc.log" 2>&1 &
        vnc=$!
        wait "$session" || true
        kill "$vnc" 2>/dev/null || true
        wait "$vnc" 2>/dev/null || true
        sleep 1
    done
}

trap 'trap - EXIT INT TERM; kill 0' EXIT INT TERM
run_session &
echo "preview: http://$host:$port/  (logs in $state)"
websockify --web="$state/web" "$host:$port" "127.0.0.1:$vnc_port"
