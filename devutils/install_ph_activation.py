#!/usr/bin/env python3
"""Copy the ph activation overlay without touching unchanged build inputs."""

from pathlib import Path
from shutil import copy2
import sys


def install(source: Path, chromium: Path) -> None:
    for file in sorted(source.rglob("*")):
        if not file.is_file() or file.name == ".DS_Store":
            continue
        install_file(file, chromium / file.relative_to(source))


def install_file(source: Path, destination: Path) -> None:
    if destination.is_file() and destination.read_bytes() == source.read_bytes():
        return
    destination.parent.mkdir(parents=True, exist_ok=True)
    copy2(source, destination)


if __name__ == "__main__":
    chromium = Path(sys.argv[2])
    install(Path(sys.argv[1]), chromium)
    if len(sys.argv) == 4:
        assets = Path(sys.argv[3])
        for filename in ("home.css", "home.js", "public-sans.woff2"):
            install_file(assets / filename, chromium / "components/ph_activation/resources" / filename)
