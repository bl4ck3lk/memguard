#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export HOME="$tmp/Test & User"

reject() {
  if "$@" >"$tmp/rejected" 2>&1; then
    echo "Unexpected success: $*" >&2
    exit 1
  else
    test "$?" -eq 2
  fi
}

for file in tests/jobs.c tests/eat.c tests/fakeagent.c memguard.c; do
  cc -O2 -Wall -Wextra -Werror "$file" -o "$tmp/$(basename "$file" .c)"
done
"$tmp/jobs"
for opt in --least --job --mac --every --marks --agents --log --for; do
  reject "$tmp/memguard" --for 0 "$opt" --dry-run
  reject "$tmp/memguard" --for 0 "$opt"
done
for bad in nan inf 1junk -1 0 1e999; do
  reject "$tmp/memguard" --dry-run --for 0 --job "$bad"
done
reject "$tmp/memguard" --dry-run --for 0 --every 20.5
reject "$tmp/memguard" --dry-run --for 0 --every 9999999999
reject "$tmp/memguard" --for 0 --log "$tmp/log" --least --list
test ! -e "$tmp/log"
"$tmp/memguard" --for 0 --dry-run --job 0.3 --every 20 | grep -q 'dry run'

"$tmp/eat" 5 4 0 >"$tmp/output"
grep -q '5 MB taken' "$tmp/output"
reject "$tmp/eat" 1 0
reject "$tmp/eat" 513 1 0 2
reject "$tmp/eat" 9223372036854775807 1 0 2
reject "$tmp/eat" 4 1 0 -1

reject sh install.sh 0 51
test ! -e "$HOME/.local/bin/memguard"
sh install.sh 7.5 51
plist="$HOME/Library/LaunchAgents/local.memguard.plist"
bin="$HOME/.local/bin/memguard"
test -x "$bin"
test "$(plutil -extract ProgramArguments raw "$plist")" = 9
i=0
for arg in "$bin" --job 7.5 --mac 51 --every 100 --log "$HOME/Library/Logs/memguard.log"; do
  test "$(plutil -extract "ProgramArguments.$i" raw "$plist")" = "$arg"
  i=$((i + 1))
done
if sh install.sh 8 60 >/dev/null 2>&1; then exit 1; fi
test "$(plutil -extract ProgramArguments.2 raw "$plist")" = 7.5
echo "Option validation, workload cap and fresh-home installation passed."
