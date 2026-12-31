#!/bin/sh
set -eu
umask 077
cd "$(dirname "$0")"

if [ "$#" -ne 2 ]; then
  echo "Usage: sh install.sh JOB_GB MAC_GB. See README.md to choose limits." >&2
  exit 2
fi
case "$HOME" in
  /*) ;;
  *) echo "HOME must be an absolute path." >&2; exit 2 ;;
esac

bin="$HOME/.local/bin/memguard"
plist="$HOME/Library/LaunchAgents/local.memguard.plist"
log="$HOME/Library/Logs/memguard.log"
if [ -e "$bin" ] || [ -L "$bin" ] || [ -e "$plist" ] || [ -L "$plist" ]; then
  echo "Existing installation found. Follow the removal steps in README.md before reinstalling." >&2
  exit 1
fi

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
cc -O2 -o "$stage/memguard" memguard.c
"$stage/memguard" --dry-run --for 0 --job "$1" --mac "$2"
config="$stage/local.memguard.plist"
cp local.memguard.plist "$config"
for arg in "$bin" --job "$1" --mac "$2" --every 100 --log "$log"; do
  plutil -insert ProgramArguments -string "$arg" -append "$config"
done
plutil -lint "$config"

mkdir -p "$HOME/.local/bin" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
install -m 700 "$stage/memguard" "$bin"
install -m 600 "$config" "$plist"
echo "Installed for the next login. See README.md to start now."
