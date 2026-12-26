First public release.

- **Honeypot**: mount ID gaps (C5), write count (B15), fingerprint payment key on Samsung (A11, off by default)
- **Duck**: steady CPU frequency for its timing checks, app image
- **Luna**: SELinux status contention ("Found KernelSU")

Every fix has its own switch in the WebUI. Needs arm64, Android 14 or later, and a Zygisk implementation with API v5. Flash the zip and reboot.
