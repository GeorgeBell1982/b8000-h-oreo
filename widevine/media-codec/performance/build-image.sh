set -eu
base=$(realpath -e "${1:?Pass the verified speaker-fixed raw system image}")
candidate=system-h-widevine-perf.img
baseline=cc9c4d6d64b8956a2211485a398a1e06095155e4ad4314ad2a81f4957cf883eb
printf '%s  %s\n' "$baseline" "$base" | sha256sum -c -
test ! -e "$candidate"
cp --sparse=always -- "$base" "$candidate"
debugfs -R "ea_get -f $PWD/system.context /lib/libstagefright.so security.selinux" "$base"
debugfs -R "ea_get -f $PWD/vendor.context /vendor/bin/b8000-wifi-up.sh security.selinux" "$base"
test "$(stat -c %s system.context)" = 26
test "$(stat -c %s vendor.context)" = 26
cat > files.tsv <<'MAPPING'
staged/libstagefright.so /lib/libstagefright.so 0100644 0 system replace
libmediadrm.so /lib/libmediadrm.so 0100644 0 system replace
libdrmwidevinebridge.so /vendor/lib/mediadrm/libdrmwidevinebridge.so 0100644 0 vendor add
android.hardware.drm@1.0-impl.so /vendor/lib/hw/android.hardware.drm@1.0-impl.so 0100644 0 vendor add
codec-worker /vendor/bin/b8000-widevine-codec 0100755 2000 vendor add
b8000-widevine-chroot /vendor/bin/b8000-widevine-chroot 0100755 2000 vendor add
b8000-start-widevine.sh /vendor/bin/b8000-start-widevine.sh 0100755 2000 vendor add
b8000-widevine-codec.rc /etc/init/b8000-widevine-codec.rc 0100644 0 system add
MAPPING
while read -r source path mode group label action; do
    test -s "$source"
    if [ "$action" = replace ]; then
        printf 'rm %s\n' "$path"
    else
        if debugfs -R "stat $path" "$base" 2>/dev/null | grep -q '^Inode:'; then exit 3; fi
    fi
    printf 'write %s %s\n' "$source" "$path"
    printf 'set_inode_field %s mode %s\n' "$path" "$mode"
    printf 'set_inode_field %s uid 0\n' "$path"
    printf 'set_inode_field %s gid %s\n' "$path" "$group"
    printf 'ea_set -f %s.context %s security.selinux\n' "$label" "$path"
done < files.tsv > patch.debugfs
debugfs -w -f patch.debugfs "$candidate" > build.log 2>&1
if grep -Ei 'not found|error|usage:|file exists|unsupported' build.log; then exit 4; fi
test "$(stat -c %s "$candidate")" = 1073741824
e2fsck -fn "$candidate" > filesystem-check.log 2>&1
cat filesystem-check.log

mkdir -p extracted
while read -r source path mode group label action; do
    filename=$(basename "$path")
    debugfs -R "dump $path extracted/$filename" "$candidate" >/dev/null 2>&1
    cmp "$source" "extracted/$filename"
    debugfs -R "ea_get -f extracted/$filename.context $path security.selinux" "$candidate" >/dev/null 2>&1
    cmp "$label.context" "extracted/$filename.context"
    metadata=$(debugfs -R "stat $path" "$candidate" 2>/dev/null)
    printf '%s\n' "$metadata" | grep -q "Mode:  $(printf '%s' "$mode" | cut -c4-)"
    printf '%s\n' "$metadata" | grep -Eq "User:[ ]+0[ ]+Group:[ ]+$group([ ]|$)"
    sha256sum "extracted/$filename"
done < files.tsv

for path in /vendor/etc/audio_policy.conf /etc/audio_policy.conf /vendor/lib/mediadrm/libdrmclearkeyplugin.so /etc/init/b8000-wifi.rc /build.prop; do
    filename=$(printf '%s' "$path" | tr '/' '_')
    if debugfs -R "stat $path" "$base" 2>/dev/null | grep -q '^Inode:'; then
        debugfs -R "dump $path extracted/base-$filename" "$base" >/dev/null 2>&1
        debugfs -R "dump $path extracted/candidate-$filename" "$candidate" >/dev/null 2>&1
        cmp "extracted/base-$filename" "extracted/candidate-$filename"
        printf 'Unchanged %s\n' "$path"
    fi
done
sha256sum "$candidate"
