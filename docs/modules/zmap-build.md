# ZClaw and Tokyo Maps hardware trial

Run from the CardputerOS checkout in PowerShell. This local profile uses
Windows Git, Python 3, WSL with AArch64 GCC/binutils, rustup with the
aarch64-unknown-none target, and an offline Cargo cache. It does not install
software, fetch dependencies, change Git state, flash the board or publish
a release. It builds committed sources. Uncommitted OS and Maps edits are
excluded. The Oxide checkout must be clean and match the selected OS gitlink.

```powershell
python tools/build_zmap.py --maps ../../../cardputer-maps --name next
```

The example path is relative to this worktree under build/webgl-main.
Choose an unused name for each build. By default the script takes the two
current HEAD revisions. For this exact source combination use

```powershell
python tools/build_zmap.py --maps ../../../cardputer-maps --name replay --os-ref 05db0663295752925d1a686c611cdeb860d5f122 --maps-ref 2c5776b0ea02e8aa966c54e80febd50bc1b76222
```

The matching QuickJS-Oxide revision is
`8c36205874f8697b8c54ef5f77c470ba4c0d7011`. For an uninitialized checkout
with this OS revision, use `git submodule update --init --checkout -- third_party/quickjs-oxide`.
The script does not follow the Oxide branch tip. Inspect local changes
before switching submodule revisions.

Keep these local inputs under the OS checkout, outside Git:

- `build/zmap-inputs/toolchain.tar` contains the installed tamago-go directory.
- `build/zmap-inputs/deps.tar` contains ts, esdeps and tsgo-deps. Both input
  archives are SHA-256 pinned in the script. Retain these cached files across
  build cleanups. Custom --inputs paths must be under the OS checkout.
- `build/g6/{full,packed}/sd` holds the original and repacked station snapshots.
  See the Maps trial README for generation. The script checks paired data
  compatibility and records hashes. The board needs the same files at
  /sd/tokfull and /sd/tokpack. These files are never bundled into the update.

Every run starts in a new WSL directory, uses the selected Maps converter
and verifies the ZClaw home, Maps, trace and cache symbols. It checks the
GitHub Releases repository marker in both binaries and verifies the paired
Oxide compiler when creating the update. The output folder
`build/zmap/<name>` contains profile.json, toolchain.txt, the build log,
symbols, the kernel, matching probe and zmap.czu. Build IDs and timestamps
vary by design. Use the profile and tool versions to compare runs.

For a device test use `python tools/czterm.py update build/zmap/next/zmap.czu`
and check `python tools/czterm.py run "update status"` against profile.json.
The baked-in repository is dj-oyu/cardputerOS. The runtime setting update.url
takes precedence. The read-only `update online` command needs a reachable
release asset named cardputeros-index.txt. Building this profile does not
create the GitHub release or guarantee its availability.
