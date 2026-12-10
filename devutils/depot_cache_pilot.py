"""Validate the cache observations and the native test edit in the CI pilot."""

import difflib
import json
import mmap
import os
import re
import subprocess
import sys
from pathlib import Path


def redact():
    secrets = [os.environ.get(f"SCCACHE_WEBDAV_{name}", "") for name in ("ENDPOINT", "TOKEN", "PASSWORD")]
    for line in sys.stdin:
        for secret in filter(None, secrets):
            line = line.replace(secret, "[redacted]")
        sys.stdout.write(line)


def report_stats(scenario, path):
    info = json.loads(Path(path).read_text())
    stats = info["stats"]
    location = info["cache_location"]
    hits = sum(stats["cache_hits"]["counts"].values())
    misses = sum(stats["cache_misses"]["counts"].values())
    errors = (
        sum(stats["cache_errors"]["counts"].values())
        + stats["cache_read_errors"]
        + stats["cache_write_errors"]
        + stats["cache_timeouts"]
    )
    print(f"Cache backend: {location}")
    print(f"Requests: {stats['compile_requests']}; hits: {hits}; misses: {misses}")
    print(f"Non-cacheable requests: {stats['requests_not_cacheable']}; unsupported: {stats['requests_unsupported_compiler']}")
    print(f"Non-cacheable compilations: {stats['non_cacheable_compilations']}; compile failures: {stats['compile_fails']}")
    print(f"Writes: {stats['cache_writes']}; cache errors/timeouts: {errors}; cache size (bytes): {info['cache_size']}")
    for label, key, count in (
        ("Successful reads", "cache_read_hit_duration", hits),
        ("Successful writes", "cache_write_duration", stats["cache_writes"]),
    ):
        duration = stats[key]
        seconds = duration["secs"] + duration["nanos"] / 1e9
        print(f"{label}: {seconds:.3f} s cumulative, {seconds * 1000 / count if count else 0:.3f} ms average")
    print(f"Non-cacheable reasons: {stats['not_cached']}")
    if "webdav" not in location.lower() or errors:
        sys.exit("WebDAV was not selected or reported errors. See the daemon log and JSON counters.")
    if scenario in ("B", "probe") and (not misses or not stats["cache_writes"]):
        sys.exit("The isolated cold scenario did not show misses and successful remote writes.")
    if scenario == "probe" and hits:
        sys.exit("A fresh namespace unexpectedly returned a cached probe object.")
    if scenario in ("C", "D") and not hits:
        sys.exit("The warm scenario recorded no remote hits.")


def edit_source(path, marker):
    source = Path(path)
    before = source.read_text()
    anchor = '  source->AddResourcePath("home.css", IDR_PH_HOME_CSS);\n'
    if before.count(anchor) != 1 or marker in before:
        sys.exit("The native edit target has changed; examine the source before rerunning.")
    after = before.replace(anchor, anchor + f'  source->AddResourcePath("{marker}", IDR_PH_HOME_CSS);\n')
    source.write_text(after)
    sys.stdout.writelines(difflib.unified_diff(before.splitlines(True), after.splitlines(True), source.name, source.name))


def check_marker(scenario, path, text):
    with Path(path).open("rb") as binary, mmap.mmap(binary.fileno(), 0, access=mmap.ACCESS_READ) as data:
        present = data.find(text.encode() + b"\0") >= 0
    print(f"Native WebUI resource alias {text}: {'present' if present else 'absent'}")
    if present != (scenario == "D"):
        sys.exit(f"Unexpected native resource alias in scenario {scenario}.")


def check_custom_sources(root, out, autoninja):
    custom = Path(root) / "custom"
    overlay = custom / "activation/chromium"
    source_pattern = re.compile(r"^\+\+\+ b/(\S+\.(?:cc|mm))$", re.MULTILINE)
    sources = {path for patch in custom.rglob("*.patch") for path in source_pattern.findall(patch.read_text())}
    sources.update(
        path.relative_to(overlay).as_posix()
        for path in overlay.rglob("*")
        if path.suffix in (".cc", ".mm")
    )
    sources = {path for path in sources if not re.search(r"(?:_test|_unittest|_browsertest|run_all_unittests)\.cc$", path)}

    edge = re.compile(r"^build (obj/\S+\.o): (?:cxx|objcxx) \.\./\.\./(\S+)", re.MULTILINE)
    targets = {
        output
        for manifest in (Path(out) / "obj").rglob("*.ninja")
        for output, path in edge.findall(manifest.read_text(encoding="utf-8", errors="surrogateescape"))
        if path in sources
    }
    if not targets:
        sys.exit("No ph.fr object targets were found in the generated build graph.")
    print(f"Checking {len(targets)} generated object targets for the ph.fr customizations.", flush=True)
    sys.exit(subprocess.call([sys.executable, autoninja, "-C", out, "-k", "0", *sorted(targets)]))


if __name__ == "__main__":
    command, *args = sys.argv[1:]
    {"redact": redact, "stats": report_stats, "edit": edit_source, "marker": check_marker, "preflight": check_custom_sources}[command](*args)
