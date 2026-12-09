#!/usr/bin/env bash

# Shared build steps for local, development, and CI entry points.
if [ "${BASH_SOURCE[0]:-}" = "$0" ]; then
  set -euo pipefail
fi
if [ -z "${_root_dir:-}" ]; then
  _root_dir="$(dirname "$(dirname "$(greadlink -f "${BASH_SOURCE[0]}")")")"
fi

source "$_root_dir/env.sh"

helium_resources() {
  python3 "$_main_repo/utils/generate_resources.py" "$_main_repo/resources/generate_resources.txt" "$_main_repo/resources" || return
  python3 "$_main_repo/utils/replace_resources.py" "$_root_dir/resources/platform_resources.txt" "$_root_dir/resources" "$_src_dir" || return
  python3 "$_main_repo/utils/replace_resources.py" "$_main_repo/resources/helium_resources.txt" "$_main_repo/resources" "$_src_dir"
}

apply_custom_patch() {
  local patch_file="$1"
  shift
  local patch_command=(/usr/bin/patch -d "$_src_dir" -p1 -f -s "$@" -i "$patch_file")
  if "${patch_command[@]}" --dry-run >/dev/null 2>&1; then
    "${patch_command[@]}" || return
  elif ! "${patch_command[@]}" --dry-run -R >/dev/null 2>&1; then
    echo "Unable to apply $patch_file to $_src_dir" >&2
    return 1
  fi
}

install_ph_overlay() (
  local overlay="$1" assets="${PH_HOME_ASSETS_DIR:-}"
  local dashboard="${PH_DASHBOARD_SOURCE_DIR:-$_root_dir/../ph.fr}"
  if [ -z "$assets" ]; then
    if [ -z "${PH_DASHBOARD_SOURCE_DIR:-}" ] && [ ! -f "$dashboard/vite.browser-home.config.ts" ]; then
      dashboard="$_root_dir/../../7-fr/ph.fr"
    fi
    if [ ! -f "$dashboard/vite.browser-home.config.ts" ]; then
      echo 'Set PH_DASHBOARD_SOURCE_DIR to ph.fr or PH_HOME_ASSETS_DIR to its compiled browser home.' >&2
      return 1
    fi
    assets=$(mktemp -d "${TMPDIR:-/tmp}/ph-home.XXXXXXXX") || return
    trap 'rm -rf -- "$assets"' EXIT
    npm --prefix "$dashboard" run build:browser-home -- --outDir "$assets" || return
  fi
  python3 "$_root_dir/devutils/install_ph_activation.py" "$overlay" "$_src_dir" "$assets"
)

helium_custom() {
  local custom_dir="$_root_dir/custom"
  install_ph_overlay "$custom_dir/activation/chromium" &&
    apply_custom_patch "$custom_dir/webui.patch" &&
    apply_custom_patch "$custom_dir/activation/activation.patch" &&
    apply_custom_patch "$custom_dir/ghostery-lab.patch" &&
    apply_custom_patch "$custom_dir/vaultwarden-lab.patch" -F 0 &&
    apply_custom_patch "$custom_dir/storage.patch" &&
    apply_custom_patch "$custom_dir/downloads.patch" &&
    apply_custom_patch "$custom_dir/sidebar.patch" &&
    apply_custom_patch "$custom_dir/ph-navigation.patch" &&
    apply_custom_patch "$custom_dir/home-url.patch" &&
    apply_custom_patch "$custom_dir/cyber-demo.patch" &&
  python3 "$_root_dir/devutils/apply_custom_strings.py" "$custom_dir" "$_src_dir" &&
    python3 "$_main_repo/utils/replace_resources.py" "$custom_dir/resources.txt" "$custom_dir" "$_src_dir"
}

fetch_sources() {
  local download="${1:-true}" host_arch
  local downloads=("$_root_dir/downloads.ini" "$_main_repo/deps.ini")

  mkdir -p "$_download_cache" || return
  if [ "$download" = false ]; then
    python3 "$_main_repo/utils/clone.py" -o "$_src_dir" || return
  else
    # Select host tools; each overlay supports both target architectures.
    case "$(uname -m)" in
      arm64) host_arch=arm64 ;;
      x86_64) host_arch=x64 ;;
      *) echo "Unsupported macOS host architecture: $(uname -m)" >&2; return 1 ;;
    esac
    downloads=("$_main_repo/downloads.ini" "$_root_dir/downloads.$host_arch.ini" "${downloads[@]}")
  fi

  python3 "$_main_repo/utils/downloads.py" retrieve -i "${downloads[@]}" -c "$_download_cache" || return
  python3 "$_main_repo/utils/downloads.py" unpack -i "${downloads[@]}" -c "$_download_cache" "$_src_dir" || return

  # The macOS remote wrapper uses a separate Linux compiler on workers.
  if [ -n "${SISO_REAPI_ADDRESS:-}" ]; then
    python3 "$_src_dir/tools/clang/scripts/update.py" \
      --host-os=linux \
      --output-dir="$_src_dir/third_party/llvm-build/Release+Asserts_linux"
  fi
}

prepare_sources() {
  rm -rf "$_src_dir/out" || return
  fetch_sources "${1:-true}" || return

  mkdir -p "$_out_dir" || return
  python3 "$_main_repo/utils/prune_binaries.py" --keep-build-dependencies "$_src_dir" "$_main_repo/pruning.list" || return

  python3 "$_main_repo/utils/patches.py" apply "$_src_dir" "$_main_repo/patches" "$_root_dir/patches" || return
  python3 "$_main_repo/utils/domain_substitution.py" apply -r "$_main_repo/domain_regex.list" -f "$_main_repo/domain_substitution.list" "$_src_dir" || return
  python3 "$_main_repo/utils/name_substitution.py" --sub -t "$_src_dir" || return
  python3 "$_main_repo/utils/i18n_apply.py" -t "$_src_dir" || return
  python3 "$_main_repo/utils/helium_version.py" \
    --tree "$_main_repo" --platform-tree "$_root_dir" --chromium-tree "$_src_dir" || return

  helium_resources && helium_custom
}

write_gn_args() {
  local arch="$1" mode="$2" args="$_out_dir/args.gn"
  local target_cpu=arm64
  if [ "$arch" = x86_64 ]; then
    target_cpu=x64
  fi

  mkdir -p "$_out_dir"
  cat "$_main_repo/flags.gn" "$_root_dir/flags.macos.gn" > "$args"
  printf 'target_cpu = "%s"\n' "$target_cpu" >> "$args"
  if [ "$mode" = dev ]; then
    echo 'ph_activation_enable_local = true' >> "$args"
  fi

  local activation_origin_pattern='^https://[a-z0-9.-]+(:[0-9]{1,5})?/?$'
  local activation_group_pattern='^[A-Za-z0-9._-]+$'
  if [ -n "${PH_ACTIVATION_SERVER_ORIGIN:-}" ]; then
    if [[ ! "$PH_ACTIVATION_SERVER_ORIGIN" =~ $activation_origin_pattern ]]; then
      echo 'Invalid PH_ACTIVATION_SERVER_ORIGIN. Expected an HTTPS origin.' >&2
      return 2
    fi
    printf 'ph_activation_server_origin = "%s"\n' "$PH_ACTIVATION_SERVER_ORIGIN" >> "$args"
  fi
  if [ -n "${PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP:-}" ]; then
    if [[ ! "$PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP" =~ $activation_group_pattern ]]; then
      echo 'Invalid PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP.' >&2
      return 2
    fi
    printf 'ph_activation_keychain_access_group = "%s"\n' "$PH_ACTIVATION_KEYCHAIN_ACCESS_GROUP" >> "$args"
  fi
  local configuration_root_pattern='^[A-Za-z0-9_-]{43}$'
  if [ -n "${PH_CONFIGURATION_ROOT_PUBLIC_KEY:-}" ]; then
    if [[ ! "$PH_CONFIGURATION_ROOT_PUBLIC_KEY" =~ $configuration_root_pattern ]]; then
      echo 'Invalid PH_CONFIGURATION_ROOT_PUBLIC_KEY. Expected a raw Ed25519 public key in base64url.' >&2
      return 2
    fi
    printf 'ph_configuration_root_public_key = "%s"\n' "$PH_CONFIGURATION_ROOT_PUBLIC_KEY" >> "$args"
  fi

  if [ "$mode" = ci ]; then
    if [ -n "${PROD_MACOS_SPECIAL_ENTITLEMENTS_PROFILE_B64:-}" ]; then
      echo 'include_branded_entitlements=true' >> "$args"
    fi
    if [ -n "${PROD_MACOS_SPARKLE_ED_PUB_KEY:-}" ]; then
      echo 'enable_sparkle=true' >> "$args"
      printf 'sparkle_ed_key="%s"\n' "$PROD_MACOS_SPARKLE_ED_PUB_KEY" >> "$args"
    fi
  else
    if [ "$mode" = dev ] && [ -n "${SISO_REAPI_ADDRESS:-}" ]; then
      echo 'use_remoteexec = true' >> "$args"
    elif command -v sccache >/dev/null 2>&1; then
      echo 'cc_wrapper="sccache"' >> "$args"
    elif command -v ccache >/dev/null 2>&1; then
      echo 'cc_wrapper="env CCACHE_COMPILERCHECK=content CCACHE_SLOPPINESS=time_macros ccache"' >> "$args"
    else
      echo 'warn: sccache or ccache is not available' >&2
    fi

    if [ "$mode" = release ] && [ -n "${MACOS_CERTIFICATE_NAME:-}" ] && [ -n "${PROD_MACOS_SPECIAL_ENTITLEMENTS_PROFILE_PATH:-}" ]; then
      echo 'include_branded_entitlements=true' >> "$args"
    fi
    if [ "$mode" = dev ]; then
      sed s/is_official_build/is_component_build/ "$args" > "$args.tmp"
      mv "$args.tmp" "$args"
    fi
  fi
}

configure_siso() {
  local backend=""
  if [ -n "${SISO_REAPI_ADDRESS:-}" ]; then
    export SISO_REAPI_INSTANCE="${SISO_REAPI_INSTANCE:-main}"
    backend=nativelink.star
  fi

  python3 "$_src_dir/build/config/siso/configure_siso.py" \
    --rbe_instance=projects/rbe-chrome-untrusted/instances/default_instance \
    --reapi_address="${SISO_REAPI_ADDRESS:-}" \
    --reapi_instance="${SISO_REAPI_INSTANCE:-}" \
    --reapi_backend_config_path="$backend"
}

gn_gen() {
  cd "$_src_dir"
  configure_siso
  "$_gn_path" gen "$_out_dir" --fail-on-unused-args "$@"
}

configure_build() {
  write_gn_args "$1" "$2" || return
  gn_gen
}

helium_build() {
  cd "$_src_dir"
  local SISO_PATH="${SISO_PATH:-$_siso_path}"
  export SISO_PATH
  local -a command=(python3 "$_depot_tools_dir/autoninja.py" -C "$_out_dir" chrome chromedriver)
  if [ "${_helium_exec_build:-}" = true ]; then
    exec "${command[@]}" "$@"
  fi
  "${command[@]}" "$@"
}

if [ "${BASH_SOURCE[0]:-}" = "$0" ]; then
  if [ "${1:-}" != build ]; then
    echo "Usage: $0 build [options and targets]" >&2
    exit 2
  fi
  shift
  _helium_exec_build=true
  helium_build "$@"
fi
