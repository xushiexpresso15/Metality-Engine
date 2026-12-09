package dev.metality.shader.legacy;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.metality.shader.legacy.LegacyGlslPreprocessor.PassKind;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.PreprocessResult;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.SamplerBindingSpec;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.VaryingLocationTable;
import dev.metality.spi.GlslSpirvTranspilerSpi.ShaderStage;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

public final class LegacyIrisGlslPipelineTest {

    @TempDir
    Path tempDir;

    @Test
    void testDrawUboLayout512Bytes() {
        assertEquals(512, IrisUniformLayout.DRAW_UBO_BYTES);
        assertEquals(512L, IrisUniformLayout.IRIS_DRAW_LAYOUT.byteSize());
        String uboDecl = IrisUniformLayout.emitCanonicalUboDeclarations(true);
        assertTrue(uboDecl.contains("vec4 _metality_ColorModulator;"));
        assertTrue(uboDecl.contains("vec4 _metality_EntityColor;"));
    }

    @Test
    void testUnusedSamplerStrippingPrioritySlotsQuadAlignmentAndColorModulator() throws Exception {
        Path packDir = tempDir.resolve("test_pack");
        Files.createDirectories(packDir.resolve("shaders"));
        ShaderPackArchive archive = ShaderPackArchive.open(packDir);

        StringBuilder fragSrc = new StringBuilder();
        for (int i = 0; i < 16; ++i) {
            fragSrc.append("uniform sampler2D colortex").append(i).append(";\n");
        }
        fragSrc.append("uniform sampler2D tex;\n");
        fragSrc.append("uniform sampler2D shadowtex0;\n");
        fragSrc.append("uniform sampler2D depthtex0;\n");
        fragSrc.append("varying vec2 uv;\n");
        fragSrc.append("void main() {\n");
        fragSrc.append("    vec4 c = texture2D(tex, uv) * texture2D(colortex2, uv) * texture2D(shadowtex0, uv);\n");
        fragSrc.append("    /* DRAWBUFFERS:0 */\n");
        fragSrc.append("    gl_FragData[0] = c;\n");
        fragSrc.append("}\n");

        VaryingLocationTable varyings = new VaryingLocationTable();
        String vshSrc = """
                varying vec2 uv;
                void main() {
                    uv = gl_MultiTexCoord0.xy;
                    gl_Position = ftransform();
                }
                """;
        PreprocessResult vsRes = LegacyGlslPreprocessor.preprocessSource(
                archive, "shaders/gbuffers_water.vsh", vshSrc, ShaderStage.VERTEX,
                Map.of(), Map.of(), null, null, PassKind.GBUFFER_TERRAIN, false, -1.0f, varyings
        );
        PreprocessResult fsRes = LegacyGlslPreprocessor.preprocessSource(
                archive, "shaders/gbuffers_water.fsh", fragSrc.toString(), ShaderStage.FRAGMENT,
                Map.of(), Map.of(), null, null, PassKind.GBUFFER_TERRAIN, false, -1.0f, varyings
        );

        String vsGlsl = vsRes.preprocessedGlsl();
        assertTrue(vsGlsl.contains("_m_bvMod4 = (uint(_metality_DrawMeta.w) >> 18u) & 3u;"), vsGlsl);
        assertTrue(vsGlsl.contains("(((uint(gl_VertexID) - _m_bvMod4) & ~3u) + _m_bvMod4) * _m_strideW"), vsGlsl);
        assertTrue(vsGlsl.contains("} else if (_m_fmt == 4u) {\n        _m_col = _metality_ColorModulator;"), vsGlsl);
        assertTrue(vsGlsl.contains("} else if (_m_fmt == 6u) {\n        _m_uv0 = _m_f2(_m_w + 3u);\n        _m_col = _metality_ColorModulator;"), vsGlsl);

        // 19 declared samplers, only 3 referenced -> 16 stripped, all active slots < 16 with tier-0 first
        assertEquals(3, fsRes.samplerBindings().size(), "Only used samplers should remain");
        SamplerBindingSpec gtex = fsRes.samplerBindings().stream()
                .filter(s -> "gtexture".equals(s.canonicalName())).findFirst().orElse(null);
        SamplerBindingSpec stex = fsRes.samplerBindings().stream()
                .filter(s -> "shadowtex0".equals(s.canonicalName())).findFirst().orElse(null);
        SamplerBindingSpec ctex2 = fsRes.samplerBindings().stream()
                .filter(s -> "colortex2".equals(s.canonicalName())).findFirst().orElse(null);
        assertNotNull(gtex);
        assertNotNull(stex);
        assertNotNull(ctex2);
        assertTrue(gtex.slot() < 16 && stex.slot() < 16 && ctex2.slot() < 16);
        assertTrue(gtex.slot() < ctex2.slot() && stex.slot() < ctex2.slot());
        assertFalse(fsRes.samplerBindings().stream().anyMatch(s -> "colortex0".equals(s.canonicalName())));
        assertFalse(fsRes.samplerBindings().stream().anyMatch(s -> "depthtex0".equals(s.canonicalName())));
    }
}
