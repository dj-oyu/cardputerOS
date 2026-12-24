"""QEMU + panel + real stdio MCP transport. Run like demo.py -B build/claw."""
import json
from pathlib import Path
import subprocess
import sys
import threading
import time
import demo
import panel


def capture(emu, token):
    demo.send(token, dict(scene=2, daylight="night", visible=False))
    server = threading.Thread(target=panel.serve, args=(emu, token, demo.send, demo.pixels), daemon=True)
    server.start()
    with subprocess.Popen(["node", str(Path(__file__).with_name("expression-mcp.mjs"))],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
        def rpc(method, params):
            proc.stdin.write(json.dumps(dict(jsonrpc="2.0", id=1, method=method, params=params))+"\n")
            proc.stdin.flush()
            return json.loads(proc.stdout.readline())["result"]

        def show(key):
            return rpc("tools/call", dict(name="set_expression", arguments=dict(key=key, seconds=3)))

        try:
            assert rpc("initialize", dict(protocolVersion="2025-06-18"))["capabilities"] == {"tools": {}}
            proc.stdin.write('{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
            tools = rpc("tools/list", {})["tools"]
            keys = tools[0]["inputSchema"]["properties"]["key"]["enum"]
            assert len(set(keys)) == 12 and show("invalid")["isError"]
            with (demo.out/"faces.rgb").open("wb") as out:
                for key in keys:
                    result = show(key)
                    assert result["content"][0]["text"] == key, result
                    assert demo.send(token, {})["expression"] == key
                    start = time.monotonic()
                    for j in range(30):
                        time.sleep(max(0, start+.10+j/20-time.monotonic()))
                        out.write(demo.pixels(emu))
                    print(key, flush=True)
            time.sleep(1.6)
            assert demo.send(token, {})["expression"] == "calm"
            assert "KERNEL PANIC" not in emu.log
        finally:
            proc.stdin.close()


if __name__ == "__main__":
    demo.sky = capture
    sys.argv.append("--sky")
    demo.main()
