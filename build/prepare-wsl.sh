#!/usr/bin/env bash
set -euo pipefail

if [[ ${WSL_DISTRO_NAME:-} != B8000-Oreo ]]; then
    printf 'Run this only inside the dedicated B8000-Oreo WSL distribution.\n' >&2
    exit 1
fi
if [[ $# != 4 ]]; then
    printf 'Usage: %s UPSTREAM_PORT REPO_LAUNCHER STOCK_BOOT KERNEL_BLADE10\n' "$0" >&2
    exit 2
fi

upstream=$(realpath -e "$1")
repo_launcher=$(realpath -e "$2")
stock_boot=$(realpath -e "$3")
kernel=$(realpath -e "$4")
inputs=$(dirname "$(realpath -e "$0")")
base=/opt/b8000
install -d "$base"

apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    bc bison build-essential ca-certificates cpio curl e2fsprogs flex fontconfig \
    g++-multilib gcc-multilib git gnupg lib32ncurses-dev lib32z1-dev libgl1-mesa-dev libncurses5 \
    liblz4-tool libx11-dev libxml2-utils openjdk-8-jdk-headless python2 python3 \
    rsync unzip x11proto-dev xsltproc zip zlib1g-dev

if ! id aospbuild >/dev/null 2>&1; then
    useradd --create-home --home-dir "$base/user" --shell /bin/bash aospbuild
fi

install -d -o aospbuild -g aospbuild "$base/aosp" "$base/build-inputs/bundles" \
    "$base/logs" "$base/host-bin" "$base/legacy-shim" "$base/android-data"

install -m 755 "$repo_launcher" "$base/host-bin/repo"
for file in b8000-h-device.patch b8000-h-system-core.patch pack-h-boot.py restore-oreo-bundles.sh build-oreo.sh; do
    install -m 644 "$inputs/$file" "$base/build-inputs/$file"
done
for bundle in "$upstream/bundles/2026-12-08"/*.bundle; do
    install -m 644 "$bundle" "$base/build-inputs/bundles/$(basename "$bundle")"
done
install -m 644 "$kernel" "$base/build-inputs/kernel_blade10.bin"
install -m 644 \
    "$upstream/scripts/pack-boot.py" "$base/build-inputs/"

# The packer needs only the stock header, ID and its referenced boot-image bytes.
install -m 600 -o aospbuild -g aospbuild \
    "$stock_boot" "$base/build-inputs/stock-boot.img"

ln -sfn "$(command -v python2)" "$base/legacy-shim/python"
# The bundled Clang wrappers use an absolute Python 2 shebang.
if [[ ! -e /usr/bin/python && ! -L /usr/bin/python ]]; then
    ln -s python2 /usr/bin/python
fi
runuser -u aospbuild -- git config --global user.name 'Local B8000 build'
runuser -u aospbuild -- git config --global user.email b8000-build@localhost
java -version
python2 --version
