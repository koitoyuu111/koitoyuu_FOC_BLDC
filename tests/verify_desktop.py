"""Check a locally built FluxScope Windows ZIP and run its stdio entry point."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import zipfile


def verify(package):
    with tempfile.TemporaryDirectory(prefix="fluxscope_test_") as temp:
        work = Path(temp)
        with zipfile.ZipFile(package) as archive:
            names = ["FluxScope.exe", "WebView2Loader.dll", "LICENSE", "portable_data/说明.txt"]
            names.extend(name for name in ("使用指南.md", "模拟速度环.csv", "固件指令速查.md")
                         if (package.parent / "FluxScope" / name).is_file())
            if sorted(archive.namelist()) != sorted("FluxScope/" + n for n in names):
                raise ValueError("Archive file list differs from build output")
            for name in names:
                content = archive.read("FluxScope/" + name)
                if content != (package.parent / "FluxScope" / name).read_bytes():
                    raise ValueError(f"Archive differs from build output: {name}")
                dest = work / name
                dest.parent.mkdir(exist_ok=True)
                dest.write_bytes(content)

        requests = [
            {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
                "protocolVersion": "2024-11-05", "capabilities": {},
                "clientInfo": {"name": "smoke", "version": "1"}}},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
        ]
        run = subprocess.run(
            [str(work / "FluxScope.exe"), "--mcp"], cwd=work,
            input="".join(json.dumps(req) + "\n" for req in requests),
            stdout=subprocess.PIPE, encoding="utf-8", timeout=25, check=True,
            creationflags=subprocess.CREATE_NO_WINDOW,
        )
        replies = [json.loads(line) for line in run.stdout.splitlines() if line.strip()]
        if [r["id"] for r in replies] != [1, 2]:
            raise ValueError("Missing or unexpected JSON-RPC response")
        server = replies[0]["result"]["serverInfo"]
        tools = replies[1]["result"]["tools"]
        if server["name"].lower() != "fluxscope" or not tools:
            raise ValueError("Unexpected server or empty tool list")
        print(f"PASS {server['name']} {server['version']}, tools/list: {len(tools)}")
        print("ZIP SHA-256", hashlib.sha256(package.read_bytes()).hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("package", type=Path, help="Windows ZIP next to the FluxScope directory")
    verify(parser.parse_args().package)
