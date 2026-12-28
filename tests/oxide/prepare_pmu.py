"""Embed the QEMU fixture and align each run entry to the same page offset."""
from pathlib import Path

out = Path("build/oxide")
data = (out / "typed.ts.czc").read_bytes()
if not data.startswith(b"CZC1"):
    raise SystemExit("Run tests/oxide/run.sh first")
(out / "out/sample.inc").write_text(",".join(map(str, data)))

layout = Path("kernel/arch/linker.ld").read_text()
anchor = "*(.text.vectors)"
if layout.count(anchor) != 1:
    raise SystemExit("Review vector placement in kernel/arch/linker.ld")
sections = "".join(f"\n        . = ALIGN(4096) + 0x480; KEEP(*(.czbench{i}))" for i in range(3))
(out / "layout.ld").write_text(layout.replace(anchor, anchor + sections))
