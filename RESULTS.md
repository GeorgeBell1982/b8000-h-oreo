# Reference images and playback checks

These SHA-256 values identify private images from the original test device. The images are not release downloads. Local rebuilds may have different hashes.

| Artifact | SHA-256 |
| --- | --- |
| H base boot | `3762c550fd60a19f4b013fd763af0648cd5bb2ce6d4c119249a4e8b4827c94bc` |
| H base system | `dba07205e5797757efa2db9139ec7bcf9acc000dafe682146cdf09f6a1905a92` |
| Speaker-fixed system | `cc9c4d6d64b8956a2211485a398a1e06095155e4ad4314ad2a81f4957cf883eb` |
| Sandbox plus getrandom boot | `3df69e764772fa6b1e1701499f57260a6085954ae63a6494c7dd5c2f5fb26ff1` |
| Widevine performance system | `64e23177ff58219672b9cebac1f46a2ec3c4246953991f74f35d15330457ad2c` |
| Installed Android bridge library | `be33517167e9f74aa398b922d730f49e0f867d0bb933db616758e23deba2303a` |

The final boot image was verified by readback before and after reboot. On the tablet, ARM getrandom, no-new-privileges, seccomp filtering and TSYNC passed. A separate privileged test created PID and network namespaces. The full final ANDROID readback matched the prepared image byte-for-byte. Android started the codec worker automatically after boot.

- Chromium 156 with Widevine 4.10.2662.3 played the public encrypted sample. Signed-in browser playback of Encanto failed with Error 83.
- The standalone Android bridge opened a license, but standalone `Decrypt()` returned `kNoKey` on the same sample that `DecryptAndDecodeFrame()` accepted. The combined prototype decoded 50 protected frames. The final Android codec integration decoded 48 protected frames in the reference test.
- In the signed-in Android app, Encanto advanced during the 97-second 360p observation with about 24 fps and zero AudioFlinger underruns. The shaped 480p test held 480p for the final 99 seconds of a 121-second run. Quality switching caused pauses up to 601 ms. These are frame and audio-pipeline measurements.
- The temporary offline bridge decoded 48 protected public-sample frames after restarting the DRM worker with Wi-Fi off. The Disney+ offline service returned HTTP 400 `illegal-browser-download` for this client. No offline commercial title was verified.
- The standalone Acer and Harmony native probes received signed HTTPS responses with encrypted-key and certificate fields. A writable store let Harmony provision and open a session, including through Android MediaDrm. Acer kept returning `-2000`. Harmony aborted Android’s DRM service when the public sample requested streaming or offline keys. Temporary candidates were removed and the streaming baseline passed again.

## Status of offline downloads

Closed on 15 December 2026. Disney+ offline licenses require a Widevine-certified Android device. Making this tablet pass as one would mean using another device's DRM identity, which this project won't do. The test device keeps Disney+ streaming. Downloads belong on a certified device.
