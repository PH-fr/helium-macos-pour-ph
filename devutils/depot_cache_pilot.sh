#!/usr/bin/env bash
set -euo pipefail

report="$RUNNER_TEMP/ph-cache-pilot"
cache_tmp="$RUNNER_TEMP/ph-cache-sccache"
mkdir -p "$report"
scenario="${PILOT_SCENARIO:-probe}"
marker='ph-depot-cache-pilot-d.css'
python_report="$PWD/devutils/depot_cache_pilot.py"

fail() { printf '%s\n' "$*" >&2; exit 1; }

install_sccache() {
  local version=0.21.0
  local asset="sccache-v${version}-aarch64-apple-darwin"
  mkdir -p "$cache_tmp"
  curl --fail --silent --show-error --location --max-time 120 \
    "https://github.com/mozilla/sccache/releases/download/v${version}/${asset}.tar.gz" \
    --output "$cache_tmp/$asset.tar.gz"
  (
    cd "$cache_tmp"
    printf '%s  %s.tar.gz\n' 64d017986906adbec6cadbae46d3c43ede9ce9a330c5a79fc4f00aaa80abecb1 "$asset" |
      shasum -a 256 -c -
    tar -xzf "$asset.tar.gz"
    install "$asset/sccache" .
  )
  export PATH="$cache_tmp:$PATH"
  test "$(sccache --version)" = "sccache $version"
  sccache --version
}

sanitize() { python3 "$python_report" redact; }

cache_environment() {
  test -n "${SCCACHE_WEBDAV_ENDPOINT:-}" ||
    fail 'Depot did not inject SCCACHE_WEBDAV_ENDPOINT. Check the organization cache connection setting.'
  unset SCCACHE_GHA_ENABLED SCCACHE_MULTILEVEL_CHAIN SCCACHE_RECACHE SCCACHE_IGNORE_SERVER_IO_ERROR
  export SCCACHE_WEBDAV_KEY_PREFIX="$1"
  export SCCACHE_CONF="$cache_tmp/config.toml" SCCACHE_CACHED_CONF="$cache_tmp/cached-config"
  export SCCACHE_DIR="$cache_tmp/disk" SCCACHE_DIRECT=false SCCACHE_IDLE_TIMEOUT=21600
  export SCCACHE_ERROR_LOG="$cache_tmp/daemon.log" SCCACHE_LOG=warn
  : > "$SCCACHE_CONF"
}

start_cache() {
  sccache --start-server 2>&1 | sanitize | tee -a "$report/sccache-session.log"
}

cache_stats() {
  local label="$1"
  sccache --show-stats --stats-format=json 2> >(sanitize >&2) | sanitize > "$report/$label.json"
}

stop_cache() {
  sccache --stop-server 2>&1 | sanitize | tee -a "$report/sccache-session.log"
}

cache_cleanup() {
  local result=$?
  trap - EXIT
  if [ -f "$SCCACHE_ERROR_LOG" ]; then
    sanitize < "$SCCACHE_ERROR_LOG" > "$report/sccache-daemon.log"
  fi
  exit "$result"
}

cache_scope="ph-fr-helium-macos-26-arm64-official-v1/${GITHUB_RUN_ID}-${GITHUB_RUN_ATTEMPT}"
[ "$(uname -m)" = arm64 ] || fail 'The pilot requires an ARM64 macOS runner.'

if [ "$1" = probe ]; then
  install_sccache
  cache_environment "$cache_scope/probe"
  trap cache_cleanup EXIT
  cd "$cache_tmp"
  printf 'int ph_depot_cache_probe() { return 42; }\n' > probe.cc
  clang=$(xcrun --find clang++)
  start_cache
  cache_stats probe-before
  python3 "$python_report" stats ready "$report/probe-before.json"
  sccache "$clang" -O2 -c probe.cc -o probe.o 2>&1 | sanitize | tee -a "$report/sccache-session.log"
  cache_stats probe-cold
  python3 "$python_report" stats probe "$report/probe-cold.json" | tee "$report/probe-cold.txt"
  cp probe.o expected.o
  stop_cache
  rm probe.o
  start_cache
  sccache "$clang" -O2 -c probe.cc -o probe.o 2>&1 | sanitize | tee -a "$report/sccache-session.log"
  cmp expected.o probe.o
  cache_stats probe-warm
  python3 "$python_report" stats C "$report/probe-warm.json" | tee "$report/probe-warm.txt"
  stop_cache
  exit
fi

case "$scenario" in A|B|C|D) ;; *) fail "Unknown scenario: $scenario" ;; esac
source ./devutils/shared.sh

case "$1" in
  configure)
    test -d "$_out_dir" && test -z "$(ls -A "$_out_dir")" || fail 'The build directory must be empty.'
    test -z "${SISO_REAPI_ADDRESS:-}" || fail 'Siso remote execution would invalidate the comparison.'
    machine=$(sysctl -n kern.bootsessionuuid | shasum -a 256 | cut -d ' ' -f 1)
    for previous in ${PILOT_PRIOR_MACHINES:-}; do
      [ "$machine" != "$previous" ] || fail 'A previous job used this boot session.'
    done
    if [ "$scenario" != A ]; then
      test -n "${PILOT_BASELINE:-}" || fail 'Missing toolchain fingerprint from scenario A.'
      test -n "${PILOT_PRIOR_MACHINES:-}" || fail 'Missing boot session from the preceding job.'
    fi
    {
      printf 'scenario=%s\nrunner=%s\nboot_hash=%s\n' "$scenario" "$RUNNER_NAME" "$machine"
      git rev-parse HEAD
      git ls-tree HEAD helium-chromium
      sw_vers
      sysctl hw.ncpu hw.memsize
      xcodebuild -version
      xcrun --sdk macosx --show-sdk-build-version
      "$_src_dir/third_party/llvm-build/Release+Asserts/bin/clang" --version
      "$_siso_path" version
      df -k "$_src_dir"
    } | tee "$report/environment.txt"
    if [ "$scenario" = D ]; then
      python3 "$python_report" edit \
        "$_src_dir/chrome/browser/ui/webui/ph_activation/activation_ui.cc" "$marker" |
        tee "$report/source-change.diff"
    fi
    write_gn_args arm64 ci
    if [ "$scenario" != A ]; then
      printf 'cc_wrapper="sccache"\n' >> "$_out_dir/args.gn"
    fi
    gn_gen 2>&1 | tee "$report/gn.log"
    {
      sed '/^cc_wrapper=/d' "$_out_dir/args.gn" | shasum -a 256
      xcodebuild -version
      xcrun --sdk macosx --show-sdk-build-version
      cd "$_src_dir"
      shasum -a 256 third_party/llvm-build/Release+Asserts/bin/clang third_party/siso/cipd/siso
      shasum -a 256 chrome/build/pgo_profiles/*.profdata
    } > "$report/toolchain.txt"
    fingerprint=$(shasum -a 256 "$report/toolchain.txt" | cut -d ' ' -f 1)
    if [ "$scenario" != A ] && [ "$fingerprint" != "$PILOT_BASELINE" ]; then
      fail 'The production GN options or toolchain differ from scenario A.'
    fi
    for arg in target_cpu is_debug is_official_build chrome_pgo_phase use_thin_lto use_siso cc_wrapper; do
      "$_gn_path" args "$_out_dir" --list="$arg" --short
    done | tee "$report/gn-options.txt"
    grep -Eq '^chrome_pgo_phase = 2$' "$report/gn-options.txt"
    if [ "$scenario" = A ]; then
      grep -Eq '^cc_wrapper = ""$' "$report/gn-options.txt"
    else
      grep -Eq '^cc_wrapper = "sccache"$' "$report/gn-options.txt"
      grep -Em 1 'command = sccache .*clang' "$_out_dir/toolchain.ninja" > "$report/compiler-command.txt"
    fi
    printf 'fingerprint=%s\nmachine=%s\n' "$fingerprint" "$machine" >> "$GITHUB_OUTPUT"
    printf '%s\n' "$fingerprint" > "$report/fingerprint.txt"
    ;;
  compile)
    if [ "$scenario" != A ]; then
      install_sccache
      cache_environment "$cache_scope/$(cat "$report/fingerprint.txt")"
      trap cache_cleanup EXIT
      start_cache
      cache_stats sccache-before
      python3 "$python_report" stats ready "$report/sccache-before.json"
    fi
    begin=$SECONDS
    set +e
    timeout -k 30s 320m ./devutils/shared.sh build chrome/installer/mac 2>&1 |
      sanitize | tee "$report/build.log"
    build_status=$?
    set -e
    printf 'compile_seconds=%s\nexit_code=%s\n' "$((SECONDS - begin))" "$build_status" |
      tee "$report/compile.txt" >> "$GITHUB_STEP_SUMMARY"
    df -k "$_out_dir" | tee "$report/disk-after.txt"
    du -sk "$_src_dir" "$_out_dir" | tee -a "$report/disk-after.txt"
    if [ "$scenario" != A ]; then
      cache_stats sccache-after
      stop_cache
      python3 "$python_report" stats "$scenario" "$report/sccache-after.json" |
        tee "$report/cache-summary.txt" >> "$GITHUB_STEP_SUMMARY"
    fi
    exit "$build_status"
    ;;
  verify)
    exec > >(tee "$report/startup.log") 2>&1
    app="$_out_dir/Helium.app/Contents"
    plist="$app/Info.plist"
    binary="$app/MacOS/$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$plist")"
    expected=$(python3 "$_main_repo/utils/helium_version.py" --tree "$_main_repo" --platform-tree "$_root_dir" --print)
    version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$plist")
    printf 'Expected version: %s\nBundle version: %s\n' "$expected" "$version"
    [ "$version" = "$expected" ]
    [ "$(lipo -archs "$binary")" = arm64 ]
    python3 "$python_report" marker "$scenario" \
      "$app/Frameworks/Helium Framework.framework/Versions/Current/Helium Framework" "$marker"
    timeout -k 5s 3m node devutils/check_ph_browser.mjs "$binary" "$expected"
    ;;
  *) fail "Unknown pilot command: $1" ;;
esac
