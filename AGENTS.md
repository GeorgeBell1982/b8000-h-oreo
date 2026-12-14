# Working on this port

- Read the [build guide](build/README.md), [Widevine guide](widevine/README.md), and [recorded results](RESULTS.md) before changing a device image or playback path.
- Target the Lenovo B8000-H Wi-Fi configuration on Android 8.1. The B8000-F has a different partition map. Check the actual model, layout and image hashes.
- Obtain the device owner's approval for any flash or data erase. Keep a verified private backup and confirm readback before booting. Never add private firmware dumps, credentials, provisioning data, licenses, account data or proprietary binaries to Git.
- Use reversible staging and keep the installed streaming bridge available for comparison. Use Google's public Angel One test before attempting a commercial title. Record streaming, offline license restore, frame output and audible playback separately.
- Harmony's provisioning success and its abort during license generation are separate observations. Preserve the signed response, normal license checks and app authorization.
- Open changes through pull requests. The default branch requires approval from the repository's code owner.
