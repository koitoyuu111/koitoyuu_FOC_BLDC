"""Run the 4310 offline regression suite. No serial port, programmer or motor required."""
import argparse
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]


def run(*args):
    print("+", *args, flush=True)
    subprocess.run(args, cwd=ROOT, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--image-dir", type=Path, help="Keil output folder with HEX and BIN")
    parser.add_argument("--firmware-only", action="store_true", help="Skip Node.js and Rust tests")
    args = parser.parse_args()
    for suite in ("startup_test", "reinit_test", "commands_test", "control_test", "portable_control", "feedback_test", "damping_test", "brake_test"):
        run(sys.executable, f"tests/{suite}.py")
    if args.image_dir:
        run(sys.executable, "tests/verify_image.py", args.image_dir.resolve())
    if not args.firmware_only:
        for source in sorted((ROOT / "Koitoyuu-Scope/ui").glob("*.js")):
            run("node", "--check", source.relative_to(ROOT))
        run("node", "--test", "tests/host_status.test.cjs", "tests/chart.test.cjs", "tests/lab.test.cjs", "tests/group.test.cjs", "tests/mapping.test.cjs", "tests/workbench.test.cjs", "tests/controls.test.cjs", "tests/project.test.cjs")
