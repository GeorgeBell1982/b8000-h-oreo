# Build the B8000-H Android 8.1 images

## Source inputs

| Input | Tested reference |
| --- | --- |
| AOSP manifest | [android-8.1.0_r81](https://android.googlesource.com/platform/manifest/+/refs/tags/android-8.1.0_r81), manifest commit `d4ab87d25f7aa942e79e4f06b229df1f10a6aceb` |
| Oreo port and bundle index | [mark304188/b8000-oreo](https://github.com/mark304188/b8000-oreo/tree/03beb6bcbb2911c79ecf2842a54bc9f4ab3006e9/bundles/2026-12-08) at `03beb6bcbb2911c79ecf2842a54bc9f4ab3006e9` |
| Base device project | `device-lenovo-b8000.bundle` at `1e6156bb4cc1258d61972fe563268226f3132f5b` |
| Kernel | [mark304188/android_kernel_lenovo_b8000-new](https://github.com/mark304188/android_kernel_lenovo_b8000-new/tree/e9ef3bc8b41b08c2897a48e190ecc06983d0a67f) at `e9ef3bc8b41b08c2897a48e190ecc06983d0a67f` |
| Host | Ubuntu 22.04 WSL2, OpenJDK 8, Python 2.7 and 3, bundled Clang 5.0, bundled ARM GCC 4.7 for the kernel |

The verified host used a dedicated WSL distribution named `B8000-Oreo`, an unprivileged build account named `aospbuild` and an AOSP tree at `/opt/b8000/aosp`. Allow about 210 GiB of host storage for the source and output. Obtain the signed [AOSP repo launcher](https://source.android.com/docs/setup/download) and the pinned upstream bundle checkout separately.

## Build sequence

1. Read back your own stock boot image and preserve an independently verified private firmware backup. Confirm the H partition map and legacy boot header. The tested stock header had board field `14` and a 2 KiB page size. The packer checks the board field and the original boot ID.
2. Build the kernel with the upstream ARM GCC 4.7 toolchain and the vendor sequence `./makeMtk -t -o=TARGET_BUILD_VARIANT=user blade10 n k`. A parallel top-level `MAKEFLAGS` setting made clean race with configuration generation. Clear it for the vendor sequence. For the sandbox variant, apply [the sandbox patch](../kernel/boot-h-sandbox-source.patch) and then [the getrandom follow-up](../kernel/boot-h-sandbox-getrandom-source.patch) in the layout indicated by their patch headers. Verify the patch roots against the pinned checkout. Use the resulting MTK-framed kernel binary as the boot-packer input.
3. Stage the upstream bundles, verified `repo` executable, upstream `scripts/pack-boot.py`, your private `stock-boot.img`, and locally built `kernel_blade10.bin`. The [host setup script](prepare-wsl.sh) accepts those inputs and expects a dedicated Ubuntu WSL instance. Run it as root in that instance with four arguments in this order: the upstream Oreo checkout, the verified repo launcher, your stock boot image, and your rebuilt MTK kernel.
4. As `aospbuild`, run `bash /opt/b8000/build-inputs/build-oreo.sh sync` to sync and validate the 17 incremental bundles and apply the H device and early-init changes. For speaker output, apply [the audio policy patch](b8000-h-speaker-policy.patch) in `/opt/b8000/aosp/device/lenovo/b8000` after sync.
5. Run `bash /opt/b8000/build-inputs/build-oreo.sh build 8` as `aospbuild`. The build stages the H boot image and raw 1 GiB ext4 system image. Check the three H mount points. Keep the generator output and use a separate local copy if ext4 inode bitmap padding needs repair. Verify the final staged copy with `e2fsck -fn` and hash it.
6. Review the intended partition and rollback images before any write. The original verified deployment used SP Flash Tool 5.1708 and an H-specific scatter. On the tested unit the EMMC_USER offsets for BOOTIMG and ANDROID are `0x02180000` and `0x10980000`. This DA’s tool-linear addresses are `0x02780000` and `0x10f80000`. Confirm the offset convention and target on your own unit. Read back and compare after an approved write.
7. Test boot, touch, Wi-Fi, local video, speakers and a normal reboot before adding DRM. A stale stock package registry blocked first boot on the test unit. The Android log identified the signature mismatch, and moving the old registry files aside let the system regenerate them.

The scripts and source preserve the original workflow. A fresh end-to-end build and readback from this public tree are still needed. Use [the reference hashes](../RESULTS.md) for the historical test images. Build paths and output hashes may differ with locally obtained stock inputs and toolchains.
