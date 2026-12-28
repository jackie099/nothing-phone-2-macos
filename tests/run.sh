#!/bin/bash
# run.sh [AREA ...]: all host tests, tests/AREA/run.sh, two areas at a time. One line for each area; the whole output of one that failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); work=$(mktemp -d "${TMPDIR:-/tmp}/pong-tests.XXXXXX"); trap 'rm -rf "$work"' EXIT
areas=("$@"); if (( $# == 0 )); then for f in "$here"/*/run.sh; do [[ -f $f ]] && areas+=("$(basename "$(dirname "$f")")"); done; fi
(( ${#areas[@]} )) || { echo 'no tests'; exit 1; }
one() {
  local start=$SECONDS code=0
  "$here/$1/run.sh" >"$work/$1.log" 2>&1 </dev/null || code=$?
  local count; count="$(grep -c '^ok' "$work/$1.log") ok, $(grep -c '^FAILED' "$work/$1.log") failed, $(grep -c '^SKIPPED' "$work/$1.log") skipped, $((SECONDS-start)) s"
  if (( code == 0 )); then echo "ok      $1: $count"; else echo "FAILED  $1 ($code): $count"; cat "$work/$1.log"; touch "$work/failed"; fi
}
for area in "${areas[@]}"; do
  while (( $(jobs -rp | wc -l) >= 2 )); do sleep .2; done
  one "$area" &
done
wait
[[ ! -e $work/failed ]]
