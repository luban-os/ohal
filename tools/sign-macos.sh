#!/usr/bin/env bash
# Signs openhal-cpu-hvf ad hoc with the entitlement Hypervisor.framework asks of a program that makes a
# virtual machine. Without it the provider says `refused`. On a Mac: tools/sign-macos.sh <program>
set -euo pipefail
[ $# = 1 ] || { echo "usage: tools/sign-macos.sh <path to openhal-cpu-hvf>" >&2; exit 2; }
codesign --force -s - --entitlements "$(cd "$(dirname "$0")/.." && pwd)/modules/cpu-hvf/entitlements.plist" "$1"
codesign -d --entitlements - "$1" 2>/dev/null | grep -q com.apple.security.hypervisor || {
  echo "sign-macos: $1 does not hold the entitlement after signing" >&2; exit 1; }
