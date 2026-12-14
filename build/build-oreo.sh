#!/usr/bin/env bash
set -eo pipefail

if [[ ${WSL_DISTRO_NAME:-} != B8000-Oreo || $(id -un) != aospbuild ]]; then
    printf 'Run this as aospbuild in the dedicated B8000-Oreo distribution.\n' >&2
    exit 1
fi

base=/opt/b8000
inputs="$base/build-inputs"
cd "$base/aosp"

case "${1:-}" in
    sync)
        repo="$base/host-bin/repo"
        "$repo" init -u https://android.googlesource.com/platform/manifest \
            -b android-8.1.0_r81 --depth=1 --no-clone-bundle --no-tags
        "$repo" sync -c -j8 --no-tags --no-clone-bundle --retry-fetches=2
        bash "$inputs/restore-oreo-bundles.sh" "$PWD" "$inputs"
        ;;
    build)
        export JAVA_HOME=/usr/lib/jvm/java-8-openjdk-amd64
        export PATH="$base/legacy-shim:$JAVA_HOME/bin:$PATH"
        export ANDROID_DATA="$base/android-data"
        export ANDROID_COMPILE_WITH_JACK=false
        mkdir -p "$ANDROID_DATA/dalvik-cache"
        source build/envsetup.sh
        lunch aosp_b8000-userdebug
        m systemimage ramdisk -j"${2:-6}"
        product="$PWD/out/target/product/b8000"
        [[ $(stat -c '%s' "$product/system.img") == 1073741824 ]]
        build_props=$(debugfs -R 'cat /build.prop' "$product/system.img")
        grep -Fxq 'ro.build.version.release=8.1.0' <<<"$build_props"
        grep -Fxq 'ro.product.model=Lenovo B8000-H' <<<"$build_props"
        grep -Fq '/dev/block/mmcblk0p6' "$product/root/fstab.mt6589"
        grep -Fq '/dev/block/mmcblk0p7' "$product/root/fstab.mt6589"
        grep -Fq '/dev/block/mmcblk0p8' "$product/root/fstab.mt6589"
        grep -aFq '/sys/class/block/mmcblk0p6' "$product/root/init"
        python3 "$inputs/pack-h-boot.py" "$inputs/pack-boot.py" \
            "$inputs/stock-boot.img" "$inputs/kernel_blade10.bin" \
            "$product/ramdisk.img" "$product/boot-h.img"
        sha256sum "$product/boot-h.img" "$product/system.img"
        ;;
    *)
        printf 'Usage: %s sync | build [JOBS]\n' "$0" >&2
        exit 2
        ;;
esac
