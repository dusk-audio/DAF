#!/bin/bash
# Runs a command against a headless Weston of its own, the way CI runs the Wayland side of the tests:
#
#   env -u DISPLAY LIBGL_ALWAYS_SOFTWARE=1 tests/headless-wayland.sh make -C tests run
#
# Weston gets a private XDG_RUNTIME_DIR, so the command sees only this compositor, through
# WAYLAND_DISPLAY. DISPLAY is passed through as it is: unset it for a Wayland-only run, or keep it,
# under xvfb-run say, to give the command an X server as well. Weston draws with pixman and needs no
# GPU; GL clients need Mesa's software rasterizer, which LIBGL_ALWAYS_SOFTWARE=1 selects.
#
# DAF_TEST_WAYLAND_SCALE=N gives Weston's output a scale of N, which RuntimeBackendWindow then expects
# a Wayland window to follow.
# DAF_TEST_WESTON_MODULE loads a fixture module from an absolute path.
set -eu

# Weston 9, which Ubuntu 22.04 ships, names the backend headless-backend.so and takes --use-pixman; the
# Weston 13 of 24.04 names it headless and takes --renderer=pixman (--use-pixman is a deprecated alias
# there). Its --help lists both, so ask this Weston which it takes.
weston_help=$(weston --help 2>&1 || true)
case "$weston_help" in
    *headless-backend.so*) headless=(--backend=headless-backend.so) ;;
    *) headless=(--backend=headless) ;;
esac
if [ -n "${DAF_TEST_WESTON_MODULE:-}" ]; then
    headless+=(--no-config --modules="$DAF_TEST_WESTON_MODULE")
fi
case "$weston_help" in
    *--renderer=*) headless+=(--renderer=pixman) ;;
    *) headless+=(--use-pixman) ;;
esac

runtime=$(mktemp -d)
chmod 700 "$runtime"
weston_pid=

# shellcheck disable=SC2329 # run by the EXIT trap below
cleanup() {
    if [ -n "$weston_pid" ]; then
        kill "$weston_pid" 2>/dev/null || true
        wait "$weston_pid" 2>/dev/null || true
    fi
    rm -rf "$runtime"
}
trap cleanup EXIT

XDG_RUNTIME_DIR=$runtime weston "${headless[@]}" --socket=daf-headless \
    --width=1280 --height=720 --idle-time=0 ${DAF_TEST_WAYLAND_SCALE:+--scale="$DAF_TEST_WAYLAND_SCALE"} \
    > "$runtime/weston.log" 2>&1 &
weston_pid=$!

for _ in $(seq 100); do
    [ -S "$runtime/daf-headless" ] && break
    kill -0 "$weston_pid" 2>/dev/null || break
    sleep 0.1
done

if [ ! -S "$runtime/daf-headless" ]; then
    echo "headless-wayland.sh: weston did not start" >&2
    cat "$runtime/weston.log" >&2
    exit 1
fi

status=0
XDG_RUNTIME_DIR=$runtime WAYLAND_DISPLAY=daf-headless "$@" || status=$?

if [ "$status" != 0 ]; then
    echo "headless-wayland.sh: '$*' exited $status, weston's log:" >&2
    tail -n 30 "$runtime/weston.log" >&2
fi

exit "$status"
