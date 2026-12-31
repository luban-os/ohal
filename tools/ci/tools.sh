#!/usr/bin/env bash
# Installs the tools a CI job names (mcpp, mtest, okrun) at the versions of xlings.toml, through xlings, on
# Linux, macOS and Windows. A download that fails is tried again: a mirror answers late after a release. On
# Linux okrun is prepared once, as an administrator does, so that what the system lets nobody else do is tested.
set -euo pipefail
windows=; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows=1 ;; esac
if [ -n "$windows" ]; then
  for attempt in 1 2 3 4 5; do
    if powershell -NoProfile -Command 'irm https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.ps1 | iex'; then break; fi
    [ "$attempt" != 5 ] || { echo "::error::xlings could not be installed"; exit 1; }
    sleep 30
  done
  home=$(cygpath "$USERPROFILE")
else
  curl -fsSL --retry 5 https://raw.githubusercontent.com/openxlings/xlings/main/tools/other/quick_install.sh | bash
  home=$HOME
fi

# For this script, and for the steps after it.
on_the_path() {
  export PATH="$1:$PATH"
  if [ -n "$windows" ]; then cygpath -w "$1"; else echo "$1"; fi >> "$GITHUB_PATH"
}
version_of() { sed -n "s/^$1 *= *\"\\([^\"]*\\)\".*/\\1/p" xlings.toml; }
install() {
  local version; version=$(version_of "$1")
  for attempt in 1 2 3 4 5; do
    # In the home, for the trees a job gets beside this one, and here. In this order: the other way round the second fails.
    if xlings install -y -g "$1${version:+@$version}" && xlings install -y "$1${version:+@$version}"; then return; fi
    sleep 30
  done
  echo "::error::$1 $version could not be installed"; exit 1
}

# THE OPENKAL FAMILY BEFORE ITS RELEASE. Its repositories are changed together on branches of one name. A pull request from a branch of that name
# is built against what they hold, and run by the okrun openkal-image's pull request packed (openkal's tools/unreleased.py).
unreleased=
if [ -n "${GITHUB_HEAD_REF:-}" ] && git ls-remote --exit-code --heads https://github.com/openkal-org/openkal.git "$GITHUB_HEAD_REF" > /dev/null; then
  unreleased="$(mktemp -d)/unreleased.py"
  curl -fsSL --retry 5 --retry-all-errors "https://raw.githubusercontent.com/openkal-org/openkal/$GITHUB_HEAD_REF/tools/unreleased.py" -o "$unreleased"
  echo "UNRELEASED=$unreleased" >> "$GITHUB_ENV"
fi
python() { if [ -n "$windows" ]; then command python "$@"; else python3 "$@"; fi; }

on_the_path "$home/.xlings/subos/current/bin"
for tool in "$@"; do
  if [ "$tool" = okrun ] && [ -n "$unreleased" ]; then
    into="$(mktemp -d)"
    python "$unreleased" "$GITHUB_HEAD_REF" --okrun "$(if [ -n "$windows" ]; then cygpath -w "$into"; else echo "$into"; fi)"
    within=$into
  else
    install "$tool"
    within="$home/.xlings/data/xpkgs/xim-x-okrun/$(version_of okrun)"
  fi
  # The program itself: its name in xlings may be another version's, and a confined run has the loader's own directory.
  if [ "$tool" = okrun ]; then on_the_path "$(dirname "$(find "$within" -type f \( -name okrun -o -name okrun.exe \) | sort | head -1)")"; fi
  # What it adds is in this machine's copy of the index, which is not fetched again after it: later steps ask INDEX_IS_KEPT.
  if [ "$tool" = mcpp ] && [ -n "$unreleased" ]; then python "$unreleased" "$GITHUB_HEAD_REF"; echo "INDEX_IS_KEPT=1" >> "$GITHUB_ENV"; fi
  "$tool" --version
  if [ "$tool" = okrun ] && [ "$(uname -s)" = Linux ]; then sudo -E env "PATH=$PATH" okrun --prepare; fi
done
