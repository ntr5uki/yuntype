#!/usr/bin/env bash
# Exercise the exact files users get, without installing them on the host.
set -euo pipefail
scripts=$(realpath "$(dirname "$0")")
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
"$scripts/check-addon.sh" "${version%-*}" "$root"
