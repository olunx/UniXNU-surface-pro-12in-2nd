# Native Metal for the Adreno X2-45: work in progress

Branch `native-metal` only. Nothing here is built or used by the build yet.

The userland is `UniXNU/NativeMetal` with the Gen8 work of its pull request 97
(`deanu/NativeMetal-A830`, revision `9cf9cce`). The changes for this machine are
kept as patches against that revision until the owner's fork of the component
exists; then they move there and this directory goes away.

| Patch | What | Checked on the host |
| --- | --- | --- |
| 0001 | The X2-45's constants, chip profile and lookup; the Gen8 chip tests and per-chip numbers of the emitter in one place | `cargo test -p backend-xnu-adreno` (28 pass), `tools/test-a830` (74 checks), `tools/verify_schemas.py` |

Not done: the emitter's own chip comparisons (149 places in 19 files), the slice
count in the LRZ layout, the compiler's device entry, the plugin's build on macOS,
a menu entry that chooses the plugin, the display component's update. Nothing has
run on the device.
