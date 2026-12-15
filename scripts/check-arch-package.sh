#!/usr/bin/env bash
# Exercise the exact files users get, without installing them on the host.
set -euo pipefail
package=$(realpath "${1:?Usage: check-arch-package.sh path/to/package.pkg.tar.zst}")
cd "$(dirname "$package")"
file=${package##*/}
sha256sum -c "$file.sha256"
read -r name version < <(pacman -Qp "$file")
[[ $name == fcitx5-yuntype && $file == "$name-$version-x86_64.pkg.tar.zst" ]]

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
bsdtar -xf "$file" -C "$root"
[[ -s $root/usr/lib/fcitx5/libyuntype.so ]]
[[ -s $root/usr/share/fcitx5-yuntype/sentence-prompt.txt ]]
[[ -s $root/usr/share/applications/org.fcitx.Fcitx5.YunType.Config.desktop ]]
grep -Fx "Version=${version%-*}" "$root/usr/share/fcitx5/addon/yuntype.conf"

unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET
export XDG_CONFIG_HOME="$root/config" XDG_CACHE_HOME="$root/cache" XDG_DATA_HOME="$root/data"
export XDG_RUNTIME_DIR="$root/run" XDG_DATA_DIRS="$root/usr/share:/usr/share"
export FCITX_ADDON_DIRS="$root/usr/lib/fcitx5:/usr/lib/fcitx5"
mkdir -m 700 "$XDG_RUNTIME_DIR"
"$root/usr/bin/fcitx5-yuntype-config" --self-test

dbus-run-session -- bash -eu -s "${version%-*}" <<'CHECK'
fcitx5 -D -k --disable=all --enable=keyboard,dbus,clipboard,yuntype &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" || true' EXIT
gdbus wait --session --timeout 10 org.fcitx.Fcitx.YunType
version=$(gdbus call --session -d org.fcitx.Fcitx.YunType -o /org/fcitx/YunType \
    -m org.fcitx.Fcitx.YunType1.Version)
[[ $version == "('$1',)" ]]
grep -Fq "${FCITX_ADDON_DIRS%%:*}/libyuntype.so" "/proc/$pid/maps"
printf 'Loaded YunType %s in Fcitx 5\n' "$1"
fcitx5-remote -e
wait "$pid"
trap - EXIT
CHECK
