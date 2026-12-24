# QuickJS Node API call graph (QEMU only)

Historical benchmark. Use CardputerOS commit c57b637 for the diagnostic kernel. The current runtime uses [Oxide](../../../lib/oxide/SHELL.md).

Use a disposable copy of the existing CZC diagnostic build and a scratch SD
containing the matching Node modules. The tools instrument the QuickJS-NG
interpreter that runs Node, not Oxide. Do not deploy this image. The profiler
uses fixed global storage and assumes a single test VM. It does not run in
normal builds.

From the OS worktree root, with the same prerequisites as tests/oxide/zcode-link.sh
(including the offline Rust dependencies), use relative paths without spaces.
BASE must match the paths in the linker script and include the TypeScript build
of QuickJS with the original .o.cmd file.

```sh
set -e
P=tests/oxide/node-profile
W=build/node-profile
BASE=build/czc
python3 "$P/build.py" "$BASE" "$W"
python3 "$P/link.py" "$W" "$BASE" tests/oxide/zcode-link.sh
SIX_CZC="$GRAPH4" bash "$W/link.sh"
cp build/oxsix/kernel8.img "$W/profile.img"
cp "$PRISTINE_SD" "$W/test.sd"
mcopy -o -i "$W/test.sd@@1048576" "$P/calls.mjs" ::
python3 tools/emu/czrun.py -k "$W/profile.img" --sd "$W/test.sd" --timeout 60 \
  --run 'wait boot complete;sleep 1;serial node /sd/calls.mjs\n;waitnew profile-ok;sleep 1' > "$W/calls.log" 2>&1
python3 "$P/report.py" "$W/calls.log"
```

The example assumes a FAT partition at 1 MiB. The measured WSL build used
build/typedhono and its adapted graph-v4 linker script. Run calls.mjs on the
same six diagnostic kernel without the profile changes for TIME rows (median
and p95, microseconds, 48 iterations). Add --qemu-arg=-icount
--qemu-arg=shift=0,sleep=off for virtual time. Do not time the instrumented VM.

The output graph.html, nodes.csv and edges.csv are next to the log. Each case
warms up 4 times then counts 16 operations. Idle TCP connections have both ends
in this VM. File I/O uses /tmp. Stream passes eight 4 KiB buffers per operation.
Counts are per operation. The graph contains observed JS execution only.
A parent is the nearest active JS frame, including calls through C. Async
resumption after the stack unwinds generally starts at <runtime>. Resumptions
are included in edge counts and separated in nodes.csv. Identical labels
(file, line, column, function name) merge, notably anonymous initializers at
0:0. The node table omits the harness; edges retain it. Self ops count
interpreter dispatches, excluding children, native work and waits. They do
not measure time or allocation. Profile collection fails on table overflow.
