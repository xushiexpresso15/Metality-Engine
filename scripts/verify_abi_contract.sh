#!/usr/bin/env bash
set -euo pipefail

# Verify that Metality Engine, Native Bridge, TypeScript SDK, Java Core, and Shader Packs
# all agree on the frozen Metality Shader Platform ABI contract.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

EXPECTED_ABI=2

echo "==> Checking Metality Shader Platform ABI v${EXPECTED_ABI} Contract..."

# 1. Single-source ABI version parity across Gradle/CMake/SDK/Native
grep -q "shader.abi.current=${EXPECTED_ABI}" core/src/main/resources/metality-engine.properties
grep -q "METALITY_SHADER_ABI_CURRENT=${EXPECTED_ABI}u" native/CMakeLists.txt
grep -q "export const METALITY_SHADER_ABI_VERSION = ${EXPECTED_ABI};" sdk/src/index.ts
grep -q "const METALITY_SHADER_ABI_VERSION = ${EXPECTED_ABI};" native/src/aperture_pack_loader.mm

# 2. Frozen Slang ABI v2 intrinsics in native/src/slang_msl_bridge.mm
REQUIRED_SLANG_SYMBOLS=(
  "METALITY_CAP_HWRT"
  "METALITY_CAP_CLUSTERED_LIGHTS"
  "METALITY_CAP_ENTITY_SHADOW_MAP"
  "METALITY_CAP_SPEC_CONSTANTS"
  "METALITY_CAP_EDR"
  "metality_shader_abi_version"
  "metality_has_capability"
  "metality_light_total_count"
  "metality_light_pos_power"
  "metality_light_color_radius"
  "metality_light_cluster_offset"
  "metality_light_cluster_query"
  "metality_light_cluster_index"
  "metality_shadow_cascade_count"
  "metality_shadow_inv_resolution"
  "metality_shadow_cascade_half_extent"
  "metality_shadow_project_cascade"
  "metality_shadow_has_entity_map"
  "metality_shadow_entity_half_extent"
  "metality_shadow_entity_z_half_extent"
  "metality_shadow_project_entity"
  "metality_shadow_cascade_z_half_extent"
  "metality_shadow_cascade_row"
  "metality_entity_caster_count"
  "metality_entity_caster_center_extx"
  "metality_entity_caster_extyz_angles"
  "metality_voxel_read_byte"
  "metality_voxel_tag"
  "metality_voxel_sub"
  "metality_voxel_macro_water_bit"
  "metality_voxel_macro_stained_glass_bit"
  "metality_voxel_top_solid_opaque_y"
  "metality_voxel_sea_water_mask"
  "metality_voxel_top_water_y"
  "metality_spec_or_runtime_flags"
  "metality_spec_is_raining"
  "metality_spec_is_submerged"
  "metality_spec_is_overworld"
)

for sym in "${REQUIRED_SLANG_SYMBOLS[@]}"; do
  if ! grep -q "$sym" native/src/slang_msl_bridge.mm; then
    echo "ERROR: Missing required ABI v${EXPECTED_ABI} Slang bridge symbol '$sym' in native/src/slang_msl_bridge.mm" >&2
    exit 1
  fi
done

# 3. Required TypeScript SDK & JS bootstrap symbols
for sym in "PackManifest" "EngineCapability" "hasCapability" "shaderAbiVersion" "engineVersion"; do
  if ! grep -q "$sym" sdk/src/index.ts; then
    echo "ERROR: Missing required ABI v${EXPECTED_ABI} SDK symbol '$sym' in sdk/src/index.ts" >&2
    exit 1
  fi
done
for sym in "shaderAbiVersion" "engineVersion" "hasCapability"; do
  if ! grep -q "$sym" native/src/aperture_pack_loader.mm; then
    echo "ERROR: Missing required ABI v${EXPECTED_ABI} JS runtime symbol '$sym' in native/src/aperture_pack_loader.mm" >&2
    exit 1
  fi
done

# 4. Shader pack manifests & shared library parity (when shaderpacks/ checkout is present)
if [[ -d "shaderpacks/meteor-dusk" && -d "shaderpacks/meteor-zenith" ]]; then
  for pack in shaderpacks/meteor-dusk shaderpacks/meteor-zenith; do
    if [[ ! -f "${pack}/pack.json" ]]; then
      echo "ERROR: Missing ${pack}/pack.json" >&2
      exit 1
    fi
    if ! grep -Eq "\"shaderAbi\"[[:space:]]*:[[:space:]]*${EXPECTED_ABI}" "${pack}/pack.json"; then
      echo "ERROR: ${pack}/pack.json does not declare \"shaderAbi\": ${EXPECTED_ABI}" >&2
      exit 1
    fi
    if ! grep -Eq "\"engineMinVersion\"[[:space:]]*:" "${pack}/pack.json"; then
      echo "ERROR: ${pack}/pack.json missing required engineMinVersion field" >&2
      exit 1
    fi
    if ! grep -q "pipeline.hasCapability(" "${pack}/pack.ts"; then
      echo "ERROR: ${pack}/pack.ts must query pipeline.hasCapability(...) for optional engine features" >&2
      exit 1
    fi
    if grep -rnE '(emissiveLights|tileLightGrid|shadowMatrices|entityShadowCasters|voxelGrid|vGrid|sMats|casters)\[' "${pack}/shaders" >/dev/null 2>&1; then
      echo "ERROR: Direct internal buffer indexing found in ${pack}/shaders — use metality_* ABI intrinsics instead" >&2
      grep -rnE '(emissiveLights|tileLightGrid|shadowMatrices|entityShadowCasters|voxelGrid|vGrid|sMats|casters)\[' "${pack}/shaders" >&2
      exit 1
    fi
    if grep -rnE '8388608|8404992|8421376|8552448|8585216' "${pack}/shaders" >/dev/null 2>&1; then
      echo "ERROR: Hardcoded voxel auxiliary buffer offsets found in ${pack}/shaders — use metality_voxel_* ABI intrinsics instead" >&2
      exit 1
    fi
  done
  diff -rq shaderpacks/meteor-dusk/shaders/lib shaderpacks/meteor-zenith/shaders/lib
fi

echo "    ABI v${EXPECTED_ABI} contract verification PASSED."
