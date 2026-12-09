#!/usr/bin/env python3
"""Apply the relevant upstream and ph hunks to a partial Chromium source tree."""

import argparse
import io
import re
import subprocess
import tarfile
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
UPSTREAM = ROOT / "helium-chromium"
PH_PATCHES = (
    "custom/webui.patch",
    "custom/activation/activation.patch",
    "custom/ghostery-lab.patch",
    "custom/vaultwarden-lab.patch",
    "custom/storage.patch",
    "custom/downloads.patch",
    "custom/sidebar.patch",
    "custom/home-url.patch",
)
HEADER = re.compile(
    rb"^--- (?:a/([^\t\r\n ]+)|/dev/null)[^\r\n]*\r?\n"
    rb"\+\+\+ (?:b/([^\t\r\n ]+)|/dev/null)[^\r\n]*\r?$",
    re.MULTILINE,
)


def sections(patch):
    headers = list(HEADER.finditer(patch))
    for index, header in enumerate(headers):
        end = headers[index + 1].start() if index + 1 < len(headers) else len(patch)
        chunk = patch[header.start():end].split(b"\ndiff --git ", 1)[0]
        yield (header[2] or header[1]).decode(), chunk.rstrip(b"\n") + b"\n"


def patch_files(archive, platform=False):
    result = {}
    for entry in archive:
        name = entry.name.partition("/")[2] if platform else entry.name
        if name.startswith("patches/") and entry.isfile():
            result[name] = archive.extractfile(entry).read()
    return result


def patch_series(files):
    for line in files["patches/series"].decode().splitlines():
        entry = line.split("#", 1)[0].split()
        if entry:
            yield entry[0], files["patches/" + entry[0]]


def git(*args):
    return subprocess.check_output(["git", "-C", UPSTREAM, *args])


def apply(tree, name, patch, *options):
    result = subprocess.run(
        ["/usr/bin/patch", "-p1", "-d", tree, "-f", "-s", *options],
        input=patch,
        capture_output=True,
    )
    if result.returncode:
        raise SystemExit(f"{name}\n{result.stdout.decode()}{result.stderr.decode()}")


def check(revision, chromium_archive, macos_archive):
    chromium = git("show", revision + ":chromium_version.txt").decode().strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+\.\d+", chromium):
        raise SystemExit("Unexpected Chromium version in the Helium revision.")
    prefix = "chromium-" + chromium
    ph = {name: (ROOT / name).read_bytes() for name in PH_PATCHES}
    targets = {path for patch in ph.values() for path, _ in sections(patch)}
    raw = {path for patch in ph.values() for path, chunk in sections(patch)
           if not chunk.startswith(b"--- /dev/null")}
    with tarfile.open(fileobj=io.BytesIO(git("archive", revision, "patches"))) as upstream:
        upstream_patches = patch_files(upstream)
    with tarfile.open(macos_archive) as platform:
        macos_patches = patch_files(platform, platform=True)
    with tempfile.TemporaryDirectory(prefix="ph-rebase-") as directory:
        tree = Path(directory)
        subprocess.run(
            ["/usr/bin/tar", "-xf", chromium_archive, "-C", tree, "--strip-components=1",
             *(f"--include={prefix}/{name}" for name in sorted(raw))],
            check=True,
        )
        applied = 0
        for patchset in (upstream_patches, macos_patches):
            for name, patch in patch_series(patchset):
                relevant = b"".join(chunk for path, chunk in sections(patch) if path in targets)
                if relevant:
                    apply(tree, name, relevant, "-F", "0", "-l")
                    applied += 1
        if any(Path(path).suffix in {".grd", ".grdp", ".xtb"} for path in targets):
            raise SystemExit("This check does not reconstruct translated or rebranded GRIT targets.")
        domains = tree / "domains.list"
        domains.write_text("\n".join(path for path in git("show", revision + ":domain_substitution.list").decode().splitlines()
                                     if path in targets) + "\n")
        regex = tree / "domains.regex"
        regex.write_bytes(git("show", revision + ":domain_regex.list"))
        subprocess.run(
            ["python3", UPSTREAM / "utils/domain_substitution.py", "apply",
             "-r", regex, "-f", domains, tree],
            check=True,
            stdout=subprocess.DEVNULL,
        )
        for name, patch in ph.items():
            apply(tree, name, patch)
        for name, patch in reversed(ph.items()):
            apply(tree, name, patch, "--dry-run", "-R")
    print(f"{revision} / Chromium {chromium}. {len(targets)} chemins, {applied} patchs amont et {len(ph)} patchs ph vérifiés.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("helium_revision", help="Revision available in the helium-chromium object store")
    parser.add_argument("chromium_archive", type=Path, help="Helium Chromium base source archive")
    parser.add_argument("macos_archive", type=Path, help="Source archive of the corresponding helium-macos release")
    arguments = parser.parse_args()
    check(arguments.helium_revision, arguments.chromium_archive.resolve(), arguments.macos_archive.resolve())
