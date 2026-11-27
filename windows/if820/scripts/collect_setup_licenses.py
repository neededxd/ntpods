"""Collect installed dependency notices for the separately packaged setup tool."""
import importlib.metadata
from pathlib import Path
import re
import shutil
import sys


def collect(destination):
    destination.mkdir(parents=True, exist_ok=True)
    packages = []
    for distribution in importlib.metadata.distributions():
        name = distribution.metadata.get("Name", "unknown")
        version = distribution.version
        folder = destination / re.sub(r"[^A-Za-z0-9_.-]", "_", f"{name}-{version}")
        notices = []
        for file in distribution.files or []:
            if any(part.lower().startswith(("license", "licence", "copying", "notice")) for part in file.parts):
                source = Path(distribution.locate_file(file))
                if not source.is_file():
                    continue
                # Keep all distinct notices even when packages repeat a basename.
                target = folder / Path(*[p for p in file.parts if p not in ("..", ".")])
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, target)
                notices.append(str(target.relative_to(destination)))
        packages.append(f"{name}=={version}\n" + "\n".join(f"  {n}" for n in notices))
    for name in ("LICENSE_PYTHON.txt", "LICENSE.txt", "LICENSE"):
        source = Path(sys.base_prefix) / name
        if source.is_file():
            shutil.copyfile(source, destination / f"Python-{name}")
    (destination / "DEPENDENCIES.txt").write_text("\n\n".join(sorted(packages)) + "\n", encoding="utf-8")


if __name__ == "__main__":
    collect(Path(sys.argv[1]))
