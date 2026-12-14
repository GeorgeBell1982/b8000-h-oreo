#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 2 ]]; then
    printf 'Usage: %s AOSP_DIR INPUTS_DIR\n' "$0" >&2
    exit 2
fi

aosp=$(realpath -e "$1")
inputs=$(realpath -e "$2")
bundles="$inputs/bundles"
device="$aosp/device/lenovo/b8000"

restore_bundle() {
    local project=$1 bundle=$2 base head current
    read -r base head < <(
        python3 - "$bundle" <<'PY'
import sys
with open(sys.argv[1], 'rb') as stream:
    header = stream.readline()
    if not header.startswith(b'# v'):
        raise SystemExit('unexpected Git bundle header')
    lines = []
    for line in stream:
        if line == b'\n':
            break
        lines.append(line)
base, = [line[1:].split()[0] for line in lines if line.startswith(b'-')]
head, = [line.split()[0] for line in lines if not line.startswith((b'-', b'@'))]
print(base.decode(), head.decode())
PY
    )
    current=$(git -C "$project" rev-parse HEAD)
    if [[ $current == "$head" ]]; then
        return
    fi
    if [[ $current != "$base" || -n $(git -C "$project" status --porcelain) ]]; then
        printf 'Unexpected base or working-tree edits in %s\n' "$project" >&2
        return 1
    fi
    git -C "$project" bundle verify "$bundle"
    git -C "$project" fetch --no-tags "$bundle" HEAD
    [[ $(git -C "$project" rev-parse FETCH_HEAD) == "$head" ]]
    git -C "$project" switch --detach FETCH_HEAD
}

for path in art external/swiftshader frameworks/av frameworks/base frameworks/native \
    frameworks/opt/net/wifi hardware/interfaces hardware/libhardware \
    packages/apps/Bluetooth packages/apps/LegacyCamera packages/apps/Settings \
    system/bt system/connectivity/wificond system/core system/hwservicemanager \
    system/netd system/vold; do
    restore_bundle "$aosp/$path" "$bundles/${path//\//-}.bundle"
done

if [[ ! -d $device/.git ]]; then
    git clone --no-tags "$bundles/device-lenovo-b8000.bundle" "$device"
fi
[[ $(git -C "$device" rev-parse HEAD) == 1e6156bb4cc1258d61972fe563268226f3132f5b ]]

apply_patch_once() {
    local project=$1 patch=$2
    if git -C "$project" apply --reverse --check "$patch" 2>/dev/null; then
        return
    fi
    git -C "$project" apply --check "$patch"
    git -C "$project" apply "$patch"
}

apply_patch_once "$device" "$inputs/b8000-h-device.patch"
apply_patch_once "$aosp/system/core" "$inputs/b8000-h-system-core.patch"
git -C "$device" diff --check
git -C "$aosp/system/core" diff --check
