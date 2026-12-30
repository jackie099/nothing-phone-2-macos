#!/bin/bash
# run.sh [AREA ...]: all host tests, tests/AREA/run.sh, two at a time. One line for each area; the whole output of one that failed.
# An area with a file `groups` runs in that many pieces, a line of parts each.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); work=$(mktemp -d "${TMPDIR:-/tmp}/pong-tests.XXXXXX"); trap 'rm -rf "$work"' EXIT
areas=("$@"); if (( $# == 0 )); then for f in "$here"/*/run.sh; do [[ -f $f ]] && areas+=("$(basename "$(dirname "$f")")"); done; fi
(( ${#areas[@]} )) || { echo 'no tests'; exit 1; }
one() {
  local start=$SECONDS code=0
  local log=$work/$1.${2// /-}.log name=$1${2:+ ($2)}
  "$here/$1/run.sh" $2 >"$log" 2>&1 </dev/null || code=$?
  local count; count="$(grep -c '^ok' "$log") ok, $(grep -c '^FAILED' "$log") failed, $(grep -c '^SKIPPED' "$log") skipped, $((SECONDS-start)) s"
  if (( code == 0 )); then echo "ok      $name: $count"; else echo "FAILED  $name ($code): $count"; cat "$log"; touch "$work/failed"; fi
}
start() { while (( $(jobs -rp | wc -l) >= 2 )); do sleep .2; done; one "$@" & }
for area in "${areas[@]}"; do
  if [[ -f $here/$area/groups ]]; then while read -r group; do start "$area" "$group"; done <"$here/$area/groups"; else start "$area" ""; fi
done
wait
[[ ! -e $work/failed ]]
