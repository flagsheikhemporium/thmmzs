"""Relocate a CLI-only installation and run the bundled acceptance exercise."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

cmake, build, *config = sys.argv[1:]
with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    prefix = root / "first prefix"
    args = [cmake, "--install", build, "--prefix", prefix]
    if config and config[0]:
        args.extend(["--config", config[0]])
    subprocess.run(args, check=True)
    moved = root / "relocated"
    prefix.rename(moved)
    package = moved / "share/marketreplay"
    for item in ("LICENSE", "THIRD_PARTY_NOTICES.md", "examples/acceptance/README.md"):
        if not (package / item).is_file():
            raise RuntimeError(f"missing {item}")
    # The exercise must not need the source tree, Git, demo binary or PYTHONPATH.
    subprocess.run([sys.executable, "-I", package / "examples/acceptance/check.py",
                    moved / "bin/marketreplay"], check=True, cwd=root,
                   env={"PATH": os.environ["PATH"], "HOME": work, "TMPDIR": work})
