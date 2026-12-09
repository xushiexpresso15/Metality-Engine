package dev.metality.shader;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.*;

/**
 * Enforces the frozen Metality Shader Platform ABI v2 boundary between engine and shader packs.
 */
final class ShaderAbiContractTest {

    private static final List<String> REQUIRED_SLANG_BRIDGE_INTRINSICS = List.of(
            "METALITY_CAP_HWRT",
            "METALITY_CAP_CLUSTERED_LIGHTS",
            "METALITY_CAP_ENTITY_SHADOW_MAP",
            "METALITY_CAP_SPEC_CONSTANTS",
            "METALITY_CAP_EDR",
            "metality_shader_abi_version",
            "metality_has_capability",
            "metality_light_total_count",
            "metality_light_pos_power",
            "metality_light_color_radius",
            "metality_light_cluster_offset",
            "metality_light_cluster_query",
            "metality_light_cluster_index",
            "metality_shadow_cascade_count",
            "metality_shadow_inv_resolution",
            "metality_shadow_cascade_half_extent",
            "metality_shadow_project_cascade",
            "metality_shadow_has_entity_map",
            "metality_shadow_entity_half_extent",
            "metality_shadow_entity_z_half_extent",
            "metality_shadow_project_entity",
            "metality_shadow_cascade_z_half_extent",
            "metality_shadow_cascade_row",
            "metality_entity_caster_count",
            "metality_entity_caster_center_extx",
            "metality_entity_caster_extyz_angles",
            "metality_voxel_read_byte",
            "metality_voxel_tag",
            "metality_voxel_sub",
            "metality_voxel_macro_water_bit",
            "metality_voxel_macro_stained_glass_bit",
            "metality_voxel_top_solid_opaque_y",
            "metality_voxel_sea_water_mask",
            "metality_voxel_top_water_y",
            "metality_spec_or_runtime_flags",
            "metality_spec_is_raining",
            "metality_spec_is_submerged",
            "metality_spec_is_overworld"
    );

    @Test
    void nativeBridgeSdkAndEnginePropertiesAgreeOnAbiV2() throws IOException {
        assertEquals(2, ShaderPackCompatibility.currentShaderAbi());
        assertTrue(ShaderPackCompatibility.minSupportedShaderAbi() <= ShaderPackCompatibility.currentShaderAbi());

        Path repoRoot = findRepoRoot();
        String bridgeSrc = Files.readString(repoRoot.resolve("native/src/slang_msl_bridge.mm"), StandardCharsets.UTF_8);
        for (String sym : REQUIRED_SLANG_BRIDGE_INTRINSICS) {
            assertTrue(bridgeSrc.contains(sym), () -> "Missing frozen ABI v2 symbol in slang_msl_bridge.mm: " + sym);
        }

        String sdkSrc = Files.readString(repoRoot.resolve("sdk/src/index.ts"), StandardCharsets.UTF_8);
        assertTrue(sdkSrc.contains("export const METALITY_SHADER_ABI_VERSION = 2;"));
        assertTrue(sdkSrc.contains("export interface PackManifest"));
        assertTrue(sdkSrc.contains("hasCapability(cap: EngineCapability): boolean"));

        String cmakeSrc = Files.readString(repoRoot.resolve("native/CMakeLists.txt"), StandardCharsets.UTF_8);
        assertTrue(cmakeSrc.contains("METALITY_SHADER_ABI_CURRENT=2u"));
    }

    private static Path findRepoRoot() {
        Path cur = Path.of("").toAbsolutePath().normalize();
        for (int i = 0; i < 6 && cur != null; i++) {
            if (Files.isRegularFile(cur.resolve("settings.gradle.kts"))
                    && Files.isDirectory(cur.resolve("native/src"))) {
                return cur;
            }
            cur = cur.getParent();
        }
        fail("Could not locate Metality repository root from " + Path.of("").toAbsolutePath());
        return cur;
    }
}
