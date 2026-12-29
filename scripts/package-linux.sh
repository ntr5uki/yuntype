#!/usr/bin/env bash
# Native build: run in the distribution that will load the addon.
set -euo pipefail
cd "$(dirname "$0")/.."
version=$(<VERSION)
release=${1:-1}
out=$(realpath -m "${2:-dist}")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && $release =~ ^[0-9]+(\.[0-9]+)*$ ]] || exit 1

# shellcheck source=/dev/null
. /etc/os-release
case "$ID" in
  arch|cachyos|endeavouros|manjaro)
    exec ./scripts/package-arch.sh "$version-$release" "$out" ;;
  debian|ubuntu) suffix="$ID$VERSION_ID" ;;
  fedora) suffix="fc$VERSION_ID" ;;
  opensuse-leap) suffix="leap$VERSION_ID" ;;
  opensuse-tumbleweed) suffix=tumbleweed ;;
  *) echo "Unsupported distribution: $ID" >&2; exit 1 ;;
esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cmake -S . -B "$work/build" -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DYUNTYPE_DISTRO="$ID" -DYUNTYPE_PACKAGE_RELEASE="$release.$suffix"
cmake --build "$work/build" --parallel
(cd "$work/build" && dbus-run-session -- ctest --output-on-failure)
cpack --config "$work/build/CPackConfig.cmake" -B "$work/packages"

mkdir -p "$out"
cd "$work/packages"
shopt -s nullglob
files=(fcitx5-yuntype*.deb fcitx5-yuntype*.rpm)
[[ ${#files[@]} == 1 ]]
sha256sum -c "${files[0]}.sha256"
install -m644 "${files[0]}" "${files[0]}.sha256" "$out/"
printf '%s\n' "$out/${files[0]}"
