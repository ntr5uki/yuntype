#!/usr/bin/env bash
# Check an installed package without redirecting Fcitx's search path. For the
# local Arch archive check only, point both search paths into a staging tree.
set -euo pipefail
version=${1:?Expected upstream version}
root=${2:-}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET FCITX_ADDON_DIRS
export XDG_CONFIG_HOME="$tmp/config" XDG_CACHE_HOME="$tmp/cache" XDG_DATA_HOME="$tmp/data"
export XDG_RUNTIME_DIR="$tmp/run"
mkdir -m 700 "$XDG_RUNTIME_DIR"
if [[ -n $root ]]; then
  export XDG_DATA_DIRS="$root/usr/share:/usr/share"
  export FCITX_ADDON_DIRS="$root/usr/lib/fcitx5:/usr/lib/fcitx5"
fi

[[ -s $root/usr/share/fcitx5-yuntype/sentence-prompt.txt ]]
app_id=org.fcitx.Fcitx5.YunType.Config
grep -Fx "Icon=$app_id" "$root/usr/share/applications/$app_id.desktop"
[[ -s $root/usr/share/icons/hicolor/scalable/apps/$app_id.svg ]]
[[ -s $root/usr/share/licenses/fcitx5-yuntype/LICENSE || -s $root/usr/share/doc/fcitx5-yuntype/copyright ]]
grep -Fx "Version=$version" "$root/usr/share/fcitx5/addon/yuntype.conf"
config="$root/usr/bin/fcitx5-yuntype-config"
"$config" --self-test
if [[ -z $root ]]; then
  GTK_A11Y=none GSK_RENDERER=cairo xvfb-run -a dbus-run-session -- \
    python3 "$(dirname "$0")/../test/test_settings_gui.py" "$config"
fi

dbus-run-session -- bash -eu -s "$version" "$root" <<'CHECK'
fcitx5 -D --keep --disable=all --enable=keyboard,dbus,clipboard,yuntype &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" || true' EXIT
gdbus wait --session --timeout 10 org.fcitx.Fcitx.YunType
version=$(gdbus call --session -d org.fcitx.Fcitx.YunType -o /org/fcitx/YunType \
    -m org.fcitx.Fcitx.YunType1.Version)
[[ $version == "('$1',)" ]]
# Includes Debian multiarch, RPM lib64 and Arch lib directories.
grep -F "$2/usr/lib" "/proc/$pid/maps" | grep -q '/fcitx5/libyuntype\.so$'
printf 'Loaded YunType %s in Fcitx 5\n' "$1"
gdbus wait --session --timeout 10 org.fcitx.Fcitx5
fcitx5-remote -e
wait "$pid"
trap - EXIT
CHECK
