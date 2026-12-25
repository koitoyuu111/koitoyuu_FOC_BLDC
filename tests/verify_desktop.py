"""Check a locally built Koitoyuu Scope Windows ZIP and run its stdio entry point."""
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
            names = [
                "Koitoyuu Scope.exe", "LICENSE", "NOTICE.md", "THIRD_PARTY_NOTICES.txt",
                "README.md", "CHANGELOG.md", "CONTRIBUTING.md", "使用指南.md", "固件指令速查.md",
                "examples/模拟速度环.csv", "docs/使用手册.md", "docs/工程文档.md",
                "docs/正式版工作台.png", "docs/工程导入预览.png", "docs/工作台方案.png",
                "docs/界面原型.html", "使用手册.html", "portable_data/README.txt",
            ]
            prefix = "Koitoyuu Scope/"
            if prefix + "WebView2Loader.dll" in archive.namelist():
                names.append("WebView2Loader.dll")
            files = [entry.filename for entry in archive.infolist() if not entry.is_dir()]
            if sorted(files) != sorted(prefix + n for n in names):
                raise ValueError("Unexpected portable archive contents")
            checksum = package.with_name(package.name + ".sha256")
            if hashlib.sha256(package.read_bytes()).hexdigest() != checksum.read_text(encoding="utf-8-sig").split()[0]:
                raise ValueError("Archive checksum mismatch")
            for name in names:
                content = archive.read(prefix + name)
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
            [str(work / "Koitoyuu Scope.exe"), "--mcp"], cwd=work,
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
    parser.add_argument("package", type=Path, help="Windows ZIP next to its .sha256 file")
    verify(parser.parse_args().package)
