# Metality Engineering & Platform Interface Rules

All future changes in this repository MUST obey [docs/SHADER_ABI.md](docs/SHADER_ABI.md) and the rules below so engine and shader pack development stay cleanly decoupled.

## 1. Frozen External Boundaries
1. **Java Public API (`api/`)**:
   - Do **not** modify files under `api/` unless explicitly bumping `api_version` in `gradle.properties`.
   - When modifying `core/`, `mod/`, or `native/`, verify `git status --short api` stays clean.
2. **Shader Platform ABI (`ABI v2`)**:
   - Every engine change affecting `tileLightGrid`, `shadowMatrices`, `emissiveLights`, `voxelGrid`, `MetalityFrame`, or `pack.ts` capabilities MUST remain **strictly additive and backwards-compatible** within `SHADER_ABI = 2`.
   - Never remove, rename, or break existing `metality_*` intrinsics in `native/src/slang_msl_bridge.mm` or `PipelineConfig` / `DeviceEnvironment` exports in `sdk/src/index.ts` and `native/src/aperture_pack_loader.mm`.
   - If an internal engine buffer layout changes, update the `metality_*` wrapper functions in `slang_msl_bridge.mm` to translate transparently for all existing ABI v2 shader packs.
3. **Shader Packs (`shaderpacks/`, third-party packs)**:
   - Every Aperture shader pack MUST declare `"shaderAbi": 2` and `"engineMinVersion"` in `pack.json`.
   - New shaders MUST use `import metality;` intrinsics (`metality_light_*`, `metality_shadow_*`, `metality_voxel_*`, `metality_has_capability`, `metality_shader_abi_version`) and `pipeline.hasCapability(...)` instead of indexing internal buffer layouts directly.
   - Keep `shaderpacks/meteor-dusk/shaders/lib` and `shaderpacks/meteor-zenith/shaders/lib` byte-identical.

## 2. Build & Verification Rules
- Always use `gradle` (not `./gradlew`).
- Never manually copy `libmetality_native.dylib` into `core/src/main/resources/` or `mod/src/main/resources/`.
- Never use `static const` inside function scope in `.slang`.
- Run `./scripts/verify_abi_contract.sh` alongside `ctest --test-dir native/build --output-on-failure` and `gradle :core:test :mod:test :mod:jar` before shipping any release or Prism deployment.
