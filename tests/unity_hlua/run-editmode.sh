#!/usr/bin/env bash
# Runs all Unity EditMode tests in batchmode; exits non-zero on any failure.
# Usage: UNITY=/path/to/Unity ./run-editmode.sh   (or pass the path as $1)
set -euo pipefail
UNITY="${1:-${UNITY:?set UNITY or pass the Unity executable as the first argument}}"
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
cmake -S "$root" -B "$root/build"
cmake --build "$root/build" --config Release --target unity_package
mkdir -p "$here/Logs"
xml="$here/Logs/editmode.xml"
rm -f "$xml"
code=0
"$UNITY" -batchmode -nographics -projectPath "$here" -runTests -testPlatform EditMode -testResults "$xml" -logFile "$here/Logs/editor.log" || code=$?
if [ -f "$xml" ]; then
  grep -m1 -o '<test-run [^>]*' "$xml" | grep -oE '(total|passed|failed)="[0-9]+"' | tr '\n' ' '; echo
else
  echo "no results file; see Logs/editor.log"; [ "$code" -ne 0 ] || code=1
fi
exit "$code"
