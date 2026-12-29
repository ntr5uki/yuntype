#!/usr/bin/env bash
# Only for disposable Docker containers: /src read-only, /packages shared
# between two runs. Never install into or remove packages from the host.
set -euo pipefail
[[ -f /.dockerenv && $EUID == 0 && -d /packages ]] || exit 1
cd /src
# shellcheck source=/dev/null
. /etc/os-release
export DEBIAN_FRONTEND=noninteractive
version=$(<VERSION)
release=${2:?Package release number required}

if [[ $1 == build ]]; then
  case "$ID" in
    arch)
      pacman -Syu --noconfirm --needed cmake dbus curl fcitx5 fcitx5-chinese-addons \
        python python-gobject gtk4 libadwaita ;;
    debian|ubuntu)
      apt-get update
      apt-get install -y --no-install-recommends build-essential cmake pkg-config file \
        libfcitx5core-dev fcitx5-modules-dev fcitx5 fcitx5-pinyin dbus-daemon curl python3 ;;
    fedora)
      dnf install -y --setopt=install_weak_deps=False gcc-c++ make cmake rpm-build \
        fcitx5-devel fcitx5 fcitx5-chinese-addons dbus-daemon curl python3 shadow-utils util-linux ;;
    opensuse-*)
      zypper -n install --no-recommends gcc-c++ make cmake rpm-build fcitx5-devel fcitx5 \
        fcitx5-chinese-addons dbus-1-daemon curl python3 shadow util-linux ;;
    *) exit 1 ;;
  esac
  useradd -m builder
  install -d -o builder /tmp/output
  runuser -u builder -- env CI=true ./scripts/package-linux.sh "$release" /tmp/output
  if [[ $ID == arch ]]; then
    runuser -u builder -- ./scripts/check-arch-package.sh /tmp/output/*.pkg.tar.zst
  fi
  install -m644 /tmp/output/* /packages/
  exit 0
fi

# Resolve runtime dependencies from the package itself, not the build image.
[[ $1 == check ]]
cd /packages
shopt -s nullglob
files=(fcitx5-yuntype*.deb fcitx5-yuntype*.rpm fcitx5-yuntype*.pkg.tar.zst)
[[ ${#files[@]} == 1 ]]
file=${files[0]}
sha256sum -c "$file.sha256"
case "$ID" in
  arch)
    pacman -Syu --noconfirm --needed dbus glib2 xorg-server-xvfb xorg-xauth
    pacman -U --noconfirm "./$file"
    [[ $(pacman -Q fcitx5-yuntype) == "fcitx5-yuntype $version-$release" ]]
    remove=(pacman -R --noconfirm) ;;
  debian|ubuntu)
    apt-get update
    apt-get install -y --no-install-recommends dbus-daemon libglib2.0-bin xvfb xauth "./$file"
    [[ $(dpkg-query -W -f='${Version}' fcitx5-yuntype) == "$version-$release.$ID$VERSION_ID" ]]
    remove=(dpkg --remove) ;;
  fedora|opensuse-*)
    if [[ $ID == fedora ]]; then
      dnf install -y --setopt=install_weak_deps=False dbus-daemon glib2 shadow-utils util-linux \
        xorg-x11-server-Xvfb xorg-x11-xauth "./$file"
    else
      zypper -n install --no-recommends --allow-unsigned-rpm dbus-1-daemon glib2-tools \
        shadow util-linux xorg-x11-server-Xvfb xvfb-run xauth google-noto-sans-sc-fonts "./$file"
    fi
    [[ $(rpm -q --qf '%{VERSION}-%{RELEASE}' fcitx5-yuntype) == "$version-$release."* ]]
    remove=(rpm -e) ;;
  *) exit 1 ;;
esac
useradd -m tester
runuser -u tester -- /src/scripts/check-addon.sh "$version"
"${remove[@]}" fcitx5-yuntype
[[ ! -e /usr/bin/fcitx5-yuntype-config && ! -e /usr/share/fcitx5/addon/yuntype.conf ]]
