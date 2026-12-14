#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 1 || -e "$1" || -L "$1" ]]; then
    printf 'Usage: %s NEW_STAGING_DIRECTORY\n' "$0" >&2
    exit 2
fi

package='libwidevinecdm0_4.10.2662.3+1_armhf.deb'
archive='https://archive.raspberrypi.com/debian/pool/main/w/widevine'
package_hash='17c6d1f144c5063a34fbd55e772b0dec8629fcb1869156ff2f03c22adb96d22f'
cdm_hash='f676be06ade5ae6ec35097f2a08bf3d9154f982a38f9d5e482bd273ea889605c'

temporary=$(mktemp -d)
trap 'rm -rf -- "$temporary"' EXIT

curl --fail --silent --show-error --location --proto '=https' \
    --output "$temporary/$package" "$archive/$package"
printf '%s  %s\n' "$package_hash" "$temporary/$package" | sha256sum -c -
[[ $(dpkg-deb -f "$temporary/$package" Architecture) == armhf ]]
dpkg-deb -x "$temporary/$package" "$temporary/extracted"
cdm="$temporary/extracted/opt/WidevineCdm/_platform_specific/linux_arm/libwidevinecdm.so"
printf '%s  %s\n' "$cdm_hash" "$cdm" | sha256sum -c -

mkdir -- "$1"
cp -a -- "$temporary/extracted/opt" "$1/"
printf 'Verified ARMHF Widevine staged at %s/opt/WidevineCdm\n' "$1"
