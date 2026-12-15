# Widevine runtime and Android playback

The Android-side project code talks over a local UNIX socket to an unprivileged ARMHF codec worker. The worker loads Google's vendor-distributed CDM and uses the combined decrypt-and-decode API with normal license requests. The Android media patch lets apps use that combined decoder through their existing MediaDrm and MediaCodec path.

## Obtain the exact CDM

The tested binary is Raspberry Pi OS Bookworm ARMHF package [libwidevinecdm0 4.10.2662.3+1](https://archive.raspberrypi.com/debian/pool/main/w/widevine/). The binary stays with its distributor. Use the package that matches your applicable terms. The Android vendor engine, provisioning state and Disney+ APK are separate from this runtime.

On a Debian or Ubuntu Linux host with `curl`, `dpkg-deb` and coreutils:

~~~sh
bash widevine/runtime/fetch-cdm.sh ./widevine-cdm-staging
~~~

The script independently checks the package SHA-256 and the embedded CDM’s SHA-256. It extracts only to the specified new staging directory. It does not alter the host or the tablet. The tested CDM's SHA-256 is `f676be06ade5ae6ec35097f2a08bf3d9154f982a38f9d5e482bd273ea889605c`.

## Assemble the runtime on a test device

1. Prepare a minimal **Debian 12 Bookworm ARMHF** rootfs using Debian’s signed repositories, for example with `debootstrap --arch=armhf` and a matching ARM host or QEMU user emulation for the second stage. The tested rootfs used Debian libc6 2.36, libstdc++6 12.2 and libgcc-s1. Keep the glibc libraries and loader from the same build.
2. Copy the staged `opt/WidevineCdm/` tree into the rootfs, preserving relative symlinks. The installed service expects `/data/local/b8000-playback/rootfs/opt/WidevineCdm/_platform_specific/linux_arm/libwidevinecdm.so`. The startup script checks the CDM hash, root-owned directory layout and ARM `libgcc_s.so.1` before launching the worker.
3. The older loader initially failed on ARM `DT_RELR` relocations. The tested workaround used isolated glibc 2.36 ARMHF built for Linux 3.2 or later, retaining relocation handling. [The diagnostic patch](runtime/glibc-2.36-armhf-relr-test.patch) allows the compatibility probe for a specific test filename. It is a diagnostic snapshot. It does not recreate the final loader installed on the test device. Reproduce CDM loading locally before attempting Chromium or the Android worker. Keep the host and Android system loaders separate from the chroot.
4. The test image used an Android ARM launcher to enter the rootfs, change into it, and drop to UID/GID 29001 with the Android network group (3003) and no effective capabilities before executing the worker. The exact launcher source is missing from the captured build inputs. The worker expects that UID and checks its Android peer’s UID 1013. The launcher and matched glibc build are the two remaining runtime reconstruction tasks. Do not substitute a launcher that runs the worker as root.

## Build the Android bridge and worker

- `initial/` is the original native bridge with the standalone decrypt limitation. `combined-codec/` is the app-local proof of combined decode. `media-codec/` is the Android media-framework integration.
- Obtain the two C++ API headers from [Chromium CDM revision de15835e4369e8915bfb86744e158c847c96d936](https://chromium.googlesource.com/chromium/cdm/+/de15835e4369e8915bfb86744e158c847c96d936/) and use that directory as an include path. Build `media-codec/codec-worker.cpp` with ARM hard-float GCC 13 in C++17 mode against the matching playback runtime's libstdc++ and libdl.
- After building the pinned AOSP port, apply `media-codec/media-framework.patch` to `frameworks/av`. Put `CombinedBinder.h` beside the patched `ICrypto.cpp` and `CryptoHal.cpp` and also beside `MediaCodec.cpp`. Use `media-codec/performance/CombinedDecoder.h` beside `MediaCodec.cpp` for the threaded performance variant.
- Recompile the changed AOSP objects with the original Ninja compile flags and relink `libmediadrm.so` and `libstagefright.so`. Build `BridgePlugin.cpp` and `bridge_wire.h` using the ARM ClearKey plugin target's flags, with the changed SONAME and Binder dependency. `media-codec/link-recipe.py` takes the original compile/link commands and dependency queries. Build the Oreo `android.hardware.drm@1.0-impl` target for the legacy DRM factories.
- The performance image recipe expects the speaker-fixed 1 GiB base image and staged payloads in its working directory. It verifies the baseline hash, writes a **separate** ext4 image, verifies its filesystem and checks the installed bytes and metadata. Review its path and hashes for your own build. The startup script’s worker and launcher hashes refer to the original test image. For a local rebuild substitute only hashes of your locally verified payloads. This is a manual build recipe.

## Test before commercial playback

1. Confirm the Android build and DRM services. `adb shell getprop init.svc.b8000_widevine_codec` should report `running` once the permanent service has validated the runtime. Inspect bounded startup logs if it does not.
2. Use [Google’s Angel One sample](https://storage.googleapis.com/shaka-demo-assets/angel-one-widevine/dash.mpd). Build the supplied Android API 27 instrumentation with the public 144p AVC track as uncompressed `sample.mp4` and the first Widevine PSSH as `sample.pssh`. The harness seeks past the clear lead, negotiates a public test license and counts decoded protected frames. Use the media-framework test for the end-to-end Android path.
3. For a signed-in account, the official Disney+ Android app may be tested using its normal license and playback flow. The test device used the ARMv7 splits of version `26.15.0+rc1-2026.08.14`. Start with **Save data** for the verified 360p mode. Adaptive 480p was only verified with temporary bandwidth shaping.
4. Commercial downloads aren't supported on this device and are out of scope. The experimental local offline storage path restored Google's public test license and decoded protected frames with Wi-Fi off. Disney+ rejected the Linux CDM’s offline license request, as expected for an uncertified device. Streaming is the supported Disney+ mode. [Full reference results](../RESULTS.md)
