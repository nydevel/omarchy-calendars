#!/bin/sh
# Builds the C++ backend on first use (and after every update), then runs it
# with the given arguments. The binary lives in the user's cache, never in
# the plugin folder, so building does not trigger the shell's hot reload.
#
# Needs qt6-base (already part of Omarchy) and a C++ compiler (base-devel).
set -eu

dir=$(cd "$(dirname "$0")" && pwd)
src="$dir/backend"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/omarchy-calendars"
hash=$(cd "$src" && find omarchy-calendars.pro src -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.pro' -o -name '*.pri' \) -print0 \
  | sort -z | xargs -0 sha256sum | sha256sum | cut -c1-16)
bin="$cache/omarchy-calendars-$hash"

if [ ! -x "$bin" ]; then
  mkdir -p "$cache"
  # One build at a time: the shell may start a widget per monitor.
  exec 9>"$cache/build.lock"
  flock 9
  if [ ! -x "$bin" ]; then
    build="$cache/build-$hash"
    rm -rf "$build"
    mkdir -p "$build"
    jobs=$(nproc 2>/dev/null || echo 2)
    [ "$jobs" -gt 4 ] && jobs=4
    if ! (cd "$build" && qmake6 "$src/omarchy-calendars.pro" && nice make -j"$jobs") >"$cache/build.log" 2>&1; then
      echo '{"ok":false,"error":{"code":"build_failed","message":"The calendar backend failed to build; see ~/.cache/omarchy-calendars/build.log"}}'
      exit 1
    fi
    mv -f "$build/omarchy-calendars" "$bin"
    rm -rf "$build"
    # Drop builds of older versions.
    find "$cache" -maxdepth 1 -type f -name 'omarchy-calendars-*' ! -name "omarchy-calendars-$hash" -delete
  fi
  exec 9>&-
fi

exec "$bin" "$@"
