#!/system/bin/sh
set -eu
umask 077

runtime=/data/local/b8000-playback
rootfs="$runtime/rootfs"
install_dir="$rootfs/opt/b8000-codec"
payload=/system/vendor/bin/b8000-widevine-codec
launcher=/system/vendor/bin/b8000-widevine-chroot
cdm=/opt/WidevineCdm/_platform_specific/linux_arm/libwidevinecdm.so

check_layout() {
    for directory in "$runtime" "$rootfs" "$rootfs/opt"; do
        [ -d "$directory" ] && [ ! -L "$directory" ] || return 1
        case "$(/system/bin/stat -c '%u:%g:%a' "$directory")" in
            0:0:700|0:0:755) ;;
            *) return 1 ;;
        esac
    done
    [ -f "$rootfs$cdm" ] && [ -f "$rootfs/lib/arm-linux-gnueabihf/libgcc_s.so.1" ]
}

verified() {
    check=$(/system/bin/sha256sum "$1") || return 1
    checksum=$(printf '%s\n' "$check" | /system/bin/cut -d ' ' -f 1)
    [ "$2" = "$checksum" ]
}

if ! check_layout ||
   ! verified "$payload" 4c4ce3ade4b1256976c502bc7c244db7851d3791a84a5b3fc833bf9480bbb14b ||
   ! verified "$launcher" 358a1698c8f12be3c7d1f6a2476d3e2dfaf7a7d29719daa5d3dcd30bd4205066 ||
   ! verified "$rootfs$cdm" f676be06ade5ae6ec35097f2a08bf3d9154f982a38f9d5e482bd273ea889605c; then
    /system/bin/log -t B8000Widevine "Codec startup skipped because the verified playback runtime is unavailable"
    exit 1
fi

if [ ! -e "$install_dir" ]; then
    /system/bin/mkdir -m 0755 "$install_dir"
fi
[ ! -L "$install_dir" ] && [ -d "$install_dir" ]
[ "$(/system/bin/stat -c '%u:%g:%a' "$install_dir")" = 0:0:755 ]
next="$install_dir/worker.next"
[ ! -L "$next" ]
/system/bin/cp "$payload" "$next"
/system/bin/chmod 0755 "$next"
/system/bin/mv -f "$next" "$install_dir/worker"

/system/bin/log -t B8000Widevine "Starting the combined video codec worker"
exec "$launcher" /usr/bin/env LD_PRELOAD=/lib/arm-linux-gnueabihf/libgcc_s.so.1 \
    /opt/b8000-codec/worker "$cdm"
