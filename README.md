# FP Fixes

A KernelSU/Zygisk module that fixes false positives (FP) in detector apps. Every fix has its own
switch in the WebUI and takes effect the next time the detector starts.

## Mount ID gaps (Honeypot, C5)

The kernel numbers mounts with the lowest free ID. When apps exit, their IDs become free in
scattered pieces, so the next app can get IDs with gaps, which look like hidden mounts.

For a listed process the module copies the mount namespace before the app is specialized
until a copy has no gaps, at most 8 times. The earlier copies stay open until zygote has
created the app's own namespace, which therefore gets the gap-free IDs. Nothing is hooked,
and no mount is changed. `logcat -s FpFixes` shows `gaps before -> after, tries`.

## Write count (Honeypot, B15)

LSPosed sends 6 short writes to its companion in every app process but skips isolated ones,
and Honeypot compares the two. This one is a real trace, not a false alarm. The module makes the same number of one-byte writes to
`/dev/null` in every isolated process. The number is the value in `config.conf`.

## Fingerprint payment key (Honeypot, A11)

Samsung's SOTER service signs without a prompt while the last fingerprint unlock counts, and
Honeypot takes the fingerprint ID in that signature for a forgery. The module hooks one call
inside the SOTER service and fails it for the listed packages, so they get an error code. All
other apps, such as WeChat, pass through. Off by default, and only for Samsung phones that
use `vendor.samsung.hardware.soter@3.x`.

## Steady CPU frequency (Duck)

Timing checks in Duck can turn red when a CPU cluster changes frequency while they run, most
often right after the screen is unlocked. For the first 3 seconds after a listed detector
starts, and then while it is in the foreground, the module's root process keeps the minimum
frequency of every cluster at its current ceiling. The system's power service can undo this,
so it is checked once a second, also to lock again after a detector returns from the
background. Afterwards each cluster gets its earlier minimum back. If a boost was hiding that
value, the last known one is restored, or none, which leaves the minimum to the system. A
boost that ends within the 20 ms of this check can still be mistaken for the earlier value.
`logcat -s FpFixes` shows the restored values.

## App image (Duck, "Inconsistent runtime or verdict state observed")

Native methods that were never called point to `boot.oat` when their class comes from an app
image, and Duck takes that for a redirected method (upstream fix: Duck PR #547). The module
compiles Duck with the `speed` filter, which creates no app image. An app update resets this,
so it is checked after every boot and whenever Duck exits.

## SELinux status contention (Luna, "Found KernelSU")

Luna opens `/sys/fs/selinux/status` hundreds of thousands of times from two threads pinned to
CPU 0 and CPU 1, expecting them to contend on `selinux_state.status_lock`. On fast cores the
critical section is only ~30 ns, so the kernel's 250 Hz tick can miss it for the entire ~800 ms
burst; the lock never enters Linux's waiter slow path and Luna flags a false `Found KernelSU`
(~25% of launches on Snapdragon 8 Elite Gen 5).

While a listed process is in the foreground (and for the first 3 seconds after launch), the
companion runs a 5 kHz, 2 us `SCHED_FIFO` pulse on CPU 0 (< 1% CPU), raising the hit probability
by ~20x without modifying the kernel or affecting other detectors. It stops within a millisecond
when Luna leaves the foreground, the screen turns off, or Luna exits. `logcat -s FpFixes` shows
`status preempt on` / `status preempt off`.

## Settings

`/data/adb/modules/fp_fixes/config.conf` has one line per fix: `1` or `0`, then the exact
process names, separated by spaces (the count for `isolated_writes`). Your settings are kept
when the module is updated.

Needs arm64, Android 14 or later, and a Zygisk implementation with API v5. Build in Termux
with `bash build.sh`.

## License

[MIT](LICENSE). `src/zygisk.hpp` is the Zygisk API header by John Wu and keeps its own license.
