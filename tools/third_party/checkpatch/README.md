# checkpatch (vendored build tool)

`checkpatch.pl`, `spelling.txt` and `const_structs.checkpatch` from the `scripts/` directory of Linux v7.0
(`https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git`, tag `v7.0`), unchanged. Licence: GPL-2.0-only
(the SPDX line of `checkpatch.pl`; the kernel's `COPYING`). A build tool: it runs on the build host in the gate `style`
(`tools/gates/gate_style.sh` through `tools/style/run_checkpatch.py`, options in `.checkpatch.conf`) and is never
linked into or shipped with the firmware. SHA-256 of the three files: `toolchain.lock`.

To update: copy the three files of a newer kernel tag, put the tag and the hashes into `toolchain.lock`, run
`make gates` on every variant and fix or reason every new finding (CONTRIBUTING.md, coding style).
