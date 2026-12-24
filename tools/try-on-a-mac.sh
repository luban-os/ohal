#!/usr/bin/env bash
# What a person runs on a Mac with Apple silicon and macOS 15 or later to see openhal's checks of processors
# pass on Hypervisor.framework: builds openhal-cpu-hvf and its cases, signs the program, runs them and prints
# what passed. Needs mcpp.
# Status: 0 every case passed; 3 this Mac gives no virtual machine (the reason is printed); 1 a case failed.
set -euo pipefail
cd "$(dirname "$0")/.."
[ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] || { echo "try-on-a-mac: a Mac with Apple silicon is needed" >&2; exit 2; }
mcpp test --no-run -p cpu-hvf
program=$(ls -t $(find target -type f -name openhal-cpu-hvf -path '*/bin/*') | head -1)
cases=$(ls -t $(find target -type f -name hvf_provider_test -path '*/bin/*') | head -1)
tools/sign-macos.sh "$program"
said=$(mktemp)
trap 'rm -f "$said"' EXIT
status=0
MCPP_BIN_OPENHAL_CPU_HVF="$PWD/$program" "./$cases" 2>&1 | tee "$said" || status=$?
[ "$status" = 0 ] || { echo "try-on-a-mac: a case failed" >&2; exit 1; }
if grep -q '0 skipped' "$said"; then echo "try-on-a-mac: every case passed on this Mac"; exit 0; fi
echo "try-on-a-mac: the cases that need a virtual machine were skipped; the reason is above"
exit 3
