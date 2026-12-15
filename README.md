# Lenovo B8000-H Android 8.1 port

An experimental Wi-Fi-only Android Oreo port for the **Lenovo Yoga Tablet 10 B8000-H** (`blade10_row_3gdata`, MT8389/MT6589, ARMv7). This repository contains the H-specific AOSP changes, kernel patches, Android media bridge source, and instructions for getting the third-party runtime from its original distributor.

The B8000-H and B8000-F have different partition layouts. On the tested H unit, p5 is FAC, p6 is ANDROID, p7 is CACHE, and p8 is USRDATA. Verify the actual unit and create a private stock backup before attempting installation. Stock restoration was planned from verified readbacks and has not been exercised.

## What worked on the test tablet

| Feature | Result |
| --- | --- |
| Android 8.1.0 | Boot and reboot, touch, display sleep and wake, Wi-Fi reconnect, USB charging and three-minute local 720p H.264 playback passed. A corrected audio policy enabled the built-in speakers. |
| Google Widevine sample | Angel One passed in isolated Chromium and through Android MediaCodec using the combined decoder. |
| Disney+ streaming | The official app streamed Encanto at 360p with Save data. A controlled 4.5 Mbps test held 480p after startup and quality changes. 720p dropped to about 7 fps in the measured test. Full-movie and unshaped 480p stability remain unverified. |
| Offline downloads | **Not supported, and no longer pursued.** Google’s public sample worked offline with a temporary bridge extension, but Disney+ rejected the offline license request with `illegal-browser-download`. Disney+ issues download licenses only to Widevine-certified Android devices, and the B8000-H never had certification. Use a Play Protect–certified phone or tablet for downloads. |
| Native Android Widevine | Earlier experiments loaded Widevine clients from other devices. None produced a working license path. This line of work is closed. The project won't add another device's Widevine client, keybox or certificate. |
| Other hardware | Cellular is outside scope. Camera, Bluetooth, sensors, unplugged deep suspend and complete GPU acceleration remain unverified. |

The test build is userdebug, uses test keys and permissive SELinux, and reports a December 2017 Android patch level. It is an experimental port.

## Build and test

- [Oreo and H-specific image build](build/README.md)
- [Widevine runtime acquisition, bridge and test guide](widevine/README.md)
- [Verified image hashes and test results](RESULTS.md)
- [Contribution and device verification notes](AGENTS.md)

Start with AOSP `android-8.1.0_r81` and the pinned upstream Oreo bundles. Build and boot the H-specific base before attempting the optional Widevine path. The bridge uses a Debian Bookworm ARMHF runtime in Android userdata and the Raspberry Pi Widevine package described in the runtime guide. The supplied fetch script verifies the package and the exact CDM digest observed on the tablet.

The public checkout provides source and tested reference values. A complete clean build and installation from this checkout has yet to be demonstrated. The runtime guide identifies which steps still require reconstruction or verification. Keep firmware backups, vendor blobs, the Widevine binary, accounts, licenses and personal device data on your own machine. Third-party components retain their upstream terms.
