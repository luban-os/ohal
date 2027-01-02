#!/usr/bin/env bash
# Runs the cases of modules/display and modules/audio before a system's own windows and sound (CI job `desktop`). No case may be
# skipped, and what a system lacks is made: on Linux an X server and a Wayland compositor without a monitor, and sound servers with an
# endpoint nobody hears.
set -euo pipefail
cd "$(dirname "$0")/../.."
# modules/terminal has mcpp build another plan of this workspace while its own is built, which mcpp says of itself fails at times.
export MCPP_PLAN_LOCKS=configuration

# cases <what it is> <program> <NAME=VALUE or an option of mtest's>...: what is taken is said by the environment. The cases that begin a server
# of their own (tag own-server) and those of one system (tag mac) are run apart, where they can be.
cases() {
  echo "::group::$1"
  local program=$2 env=() which=(--exclude-tag=own-server --exclude-tag=mac) well=; shift 2
  for one in "$@"; do case $one in --*) which=("$one");; *) env+=(--env "$one");; esac; done
  # Each builds what changed, which asks after dependencies: one that does not answer is asked again.
  for _ in 1 2 3; do
    if mtest run --set full --program "$program" "${which[@]}" "${env[@]}" 2>&1 | tee run.txt; then well=1; break; fi
    grep -q 'mcpp test --no-run failed' run.txt || break
    sleep 20
  done
  # Why a package did not build is said by mcpp alone.
  [ -n "$well" ] || { ! grep -q 'mcpp test --no-run failed' run.txt || mcpp test --no-run --workspace 2>&1 | grep -v '^ \{2\}\(impact\|help\)' | tail -40; exit 1; }
  grep -qE '^run .* [1-9][0-9]* passed,' run.txt || { echo "::error::no case was chosen"; exit 1; }
  grep -qE '^run .* 0 skipped' run.txt || { mtest query --status skip --runs 1; echo "::error::a case was skipped"; exit 1; }
  echo "::endgroup::"
}
# there <file>: waits for what a server makes when it serves.
there() { for _ in $(seq 100); do [ -e "$1" ] && return; sleep 0.1; done; echo "::error::$1 is not there"; exit 1; }

if [ "$(uname -s)" != Linux ]; then
  cases "this system's windows" '*display/*' OPENHAL_TEST_WINDOWS=nobody
  [ "$(uname -s)" != Darwin ] || cases "what a Mac's windows have" '*display/*' --tag=mac OPENHAL_TEST_WINDOWS=1
  exit
fi

sudo apt-get update
# SDL opens a window of Wayland by these four libraries, which every desktop of Wayland has.
sudo apt-get install -y libwayland-client0 libwayland-cursor0 libwayland-egl1 libxkbcommon0
sudo apt-get install -y xvfb mutter libdecor-0-plugin-1-cairo python3-gi pulseaudio pipewire pipewire-pulse wireplumber dbus
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
there /tmp/.X11-unix/X99
cases "windows of an X server" '*display/*' OPENHAL_TEST_WINDOWS=nobody DISPLAY=:99
cases "windows of an X server of the case's own" '*display/*' --tag=own-server

# The programs of the cases are started by the C library they were built with, which looks in no directory of the system's by itself;
# what is packed for others is started by the system's own.
# GNOME's compositor, which has no X server beside it here and leaves the border of a window to the program.
own="${RUNNER_TEMP:-/tmp}/wayland"; mkdir -p -m 700 "$own"
(
  export HOME="$own" XDG_RUNTIME_DIR="$own"
  exec dbus-run-session -- sh -c 'mutter --headless --wayland --no-x11 --virtual-monitor 1280x720 --wayland-display nobody & exec /usr/bin/python3 "$0"' "$PWD/tools/ci/person.py"
) >"$own/mutter.log" 2>&1 &
there "$own/nobody"
cases "windows of a Wayland compositor" '*display/*' OPENHAL_TEST_WINDOWS=nobody SDL_VIDEO_DRIVER=wayland WAYLAND_DISPLAY=nobody \
  "XDG_RUNTIME_DIR=$own" "LD_LIBRARY_PATH=$(dirname "$(/sbin/ldconfig -p | awk '/libwayland-client\.so\.0/ { print $NF; exit }')")"

own="${RUNNER_TEMP:-/tmp}/sound"; mkdir -p "$own/pulse" "$own/pipewire"
HOME="$own" XDG_RUNTIME_DIR="$own/pulse" pulseaudio -n --daemonize=no --exit-idle-time=-1 --use-pid-file=no \
  --load="module-null-sink sink_name=nobody" --load="module-remap-source source_name=microphone master=nobody.monitor" \
  --load="module-native-protocol-unix auth-anonymous=1 socket=$own/pulse/native" >"$own/pulse.log" 2>&1 &
there "$own/pulse/native"
cases "sound of PulseAudio" '*audio/*' OPENHAL_TEST_SOUND=system "PULSE_SERVER=unix:$own/pulse/native"

(
  export HOME="$own" XDG_RUNTIME_DIR="$own/pipewire"
  exec dbus-run-session -- sh -c 'pipewire -c "$0" & sleep 1; wireplumber & sleep 1; exec pipewire-pulse' "$PWD/tools/ci/pipewire.conf"
) >"$own/pipewire.log" 2>&1 &
there "$own/pipewire/pulse/native"; sleep 2
cases "sound of PipeWire" '*audio/*' OPENHAL_TEST_SOUND=system "PULSE_SERVER=unix:$own/pipewire/pulse/native"

if sudo apt-get install -y "linux-modules-extra-$(uname -r)" && sudo modprobe snd-dummy; then
  sudo chmod a+rw /dev/snd/*
  cases "the kernel's sound devices" '*audio/system_test' OPENHAL_TEST_SOUND=devices
else
  echo "::notice::this kernel has no snd-dummy: its sound devices are checked in a machine, by mvm"
fi
