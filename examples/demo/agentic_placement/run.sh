#!/usr/bin/env bash
# Builds the demo image and opens a shell in it:
# - ./work (beside this script) is the working directory, /home/demo/work;
# - the design files directory (the first argument, default ./data) is
#   read-only at /data;
# - Claude Code's login and le's download cache are kept in named volumes,
#   so you log in and download once;
# - le_shell's window opens on the host's display: WSLg on WSL2, or the X
#   server on Linux (allowed for your user with xhost).
# Works the same on WSL2 and Linux; needs Docker.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
data=$(realpath -m "${1:-$here/data}")
image=le-agentic-demo

docker build --build-arg UID="$(id -u)" -t "$image" "$here"
mkdir -p "$here/work" "$data"

args=(--rm -it --hostname le-demo
      -v "$here/work:/home/demo/work"
      -v "$data:/data:ro"
      -v le-demo-claude:/home/demo/.claude
      -v le-demo-cache:/home/demo/.layout_engine)
if [[ -n "${ANTHROPIC_API_KEY:-}" ]]; then
    args+=(-e ANTHROPIC_API_KEY)
fi
if [[ -d /mnt/wslg ]]; then
    # WSL2: WSLg's X server and Wayland socket.
    args+=(-v /tmp/.X11-unix:/tmp/.X11-unix -v /mnt/wslg:/mnt/wslg
           -e DISPLAY="${DISPLAY:-:0}" -e WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-wayland-0}"
           -e XDG_RUNTIME_DIR=/mnt/wslg/runtime-dir)
elif [[ -n "${DISPLAY:-}" ]]; then
    args+=(-v /tmp/.X11-unix:/tmp/.X11-unix -e DISPLAY="$DISPLAY")
    if command -v xhost >/dev/null; then
        xhost +SI:localuser:"$(id -un)" >/dev/null
    else
        echo "run.sh: no xhost - if le_shell's window doesn't open, allow local X clients for your user" >&2
    fi
else
    echo "run.sh: no display found (DISPLAY unset) - le_shell runs without its window" >&2
fi
if [[ -e /dev/dri ]]; then
    args+=(--device /dev/dri)
fi
exec docker run "${args[@]}" "$image"
