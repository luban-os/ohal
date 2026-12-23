#!/usr/bin/env bash
# Installs the tools a CI job names (mcpp, mtest, okrun) at the versions of .xlings.json, through xlings, on
# Linux, macOS and Windows. A download that fails is tried again: a mirror answers late after a release. On
# Linux okrun is prepared once, as an administrator does, so that what the system lets nobody else do is tested.
#
# UNRELEASED names a branch of the openkal family this repository is reviewed with before it is released: its
# packages are then listed in this machine's index and its okrun is the one its pull request packed (openkal's
# tools/unreleased.py).
set -euo pipefail
windows=; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows=1 ;; esac
if [ -n "$windows" ]; then
  powershell -NoProfile -Command 'irm https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.ps1 | iex'
  bin="$USERPROFILE\\.xlings\\subos\\current\\bin"; export PATH="$(cygpath "$bin"):$PATH"
else
  curl -fsSL --retry 5 https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.sh | bash
  bin="$HOME/.xlings/subos/current/bin"; export PATH="$bin:$PATH"
fi
echo "$bin" >> "$GITHUB_PATH"

unreleased() {
  mkdir -p .cache
  curl -fsSL --retry 5 -o .cache/unreleased.py "https://raw.githubusercontent.com/openkal-org/openkal/$UNRELEASED/tools/unreleased.py"
  local python=python3; [ -z "$windows" ] || python=python
  "$python" .cache/unreleased.py "$UNRELEASED" "$@"
}
install() {
  local version; version=$(sed -n "s/^ *\"$1\": *\"\\([^\"]*\\)\".*/\\1/p" .xlings.json)
  for attempt in 1 2 3 4 5; do
    if xlings install -y "$1${version:+@$version}"; then return; fi
    sleep 30
  done
  echo "::error::$1 $version could not be installed"; exit 1
}
for tool in "$@"; do
  if [ "$tool" = okrun ] && [ -n "${UNRELEASED:-}" ]; then
    unreleased --okrun .cache/okrun
    bin=$(dirname "$(find "$PWD/.cache/okrun" -type f \( -name okrun -o -name okrun.exe \))"); export PATH="$bin:$PATH"
    [ -z "$windows" ] || bin=$(cygpath -w "$bin")
    echo "$bin" >> "$GITHUB_PATH"
  else
    install "$tool"
  fi
  "$tool" --version
  if [ "$tool" = mcpp ] && [ -n "${UNRELEASED:-}" ]; then unreleased; fi
  if [ "$tool" = okrun ] && [ "$(uname -s)" = Linux ]; then sudo -E env "PATH=$PATH" okrun --prepare; fi
done
