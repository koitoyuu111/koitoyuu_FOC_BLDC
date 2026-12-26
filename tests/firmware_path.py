"""Resolve the project in either the Git tree or an extracted release."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT if (ROOT / "build_swd.py").is_file() else ROOT / "4310-完整固件工程-R2"
