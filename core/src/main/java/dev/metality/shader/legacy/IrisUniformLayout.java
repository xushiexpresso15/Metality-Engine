package dev.metality.shader.legacy;

import dev.metality.shader.legacy.IrisExpressionEvaluator.CustomUniformSlot;
import java.lang.foreign.Arena;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.Map;

/**
 * Canonical std140 UBO layout & Panama FFM memory layout shared identically across ALL
 * Legacy Iris / OptiFine shaders ({@code shadow}, {@code gbuffers_*}, {@code deferred*},
 * {@code composite*}, {@code final}) and C++ {@code MetalityIrisFrameUniforms} /
 * {@code MetalityIrisDrawUniforms}.
 */
public final class IrisUniformLayout {

    public static final int FRAME_UBO_BYTES = 2192;
    public static final int DRAW_UBO_BYTES = 512;

    // 12 * mat4 (768) + 18 * vec4 (288) + 7 * ivec4 (112) + 64 * vec4 (1024) = 2192 bytes
    public static final MemoryLayout IRIS_FRAME_LAYOUT = MemoryLayout.structLayout(
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferModelView"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferModelViewInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferProjection"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferProjectionInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferPreviousModelView"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferPreviousProjection"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("shadowModelView"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("shadowModelViewInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("shadowProjection"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("shadowProjectionInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("gbufferModelViewProj"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("reservedMat0"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("camPos_ftc"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("prevCamPos_ft"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("sunPos_sunAngle"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("moonPos_shadowAngle"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("shLightPos_rain"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("upPos_wetness"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("skyCol_aspect"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("fogCol_fogStart"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("fogParams"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("viewParams"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("statusParams"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("look_mood"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("eyePos_cloudH"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("relEye_centerD"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("camFract_rainF"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("prevCamFract_thunder"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("lightningBoltPos"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("extraFloat0"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("int0"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("int1"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("int2"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("int3"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("camInt"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("prevCamInt"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("voxelGridInfo"),
            MemoryLayout.sequenceLayout(64 * 4, ValueLayout.JAVA_FLOAT).withName("customU")
    );

    // 7 * mat4 (448) + 2 * vec4 (32) + 1 * ivec4 (16) + 1 * vec4 (16) = 512 bytes
    public static final MemoryLayout IRIS_DRAW_LAYOUT = MemoryLayout.structLayout(
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("modelView"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("projection"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("modelViewProjection"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("modelViewInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("projectionInverse"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("textureMatrix0"),
            MemoryLayout.sequenceLayout(16, ValueLayout.JAVA_FLOAT).withName("textureMatrix1"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("entityColor"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("chunkOffsetAndAlphaRef"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_INT).withName("drawMeta"),
            MemoryLayout.sequenceLayout(4, ValueLayout.JAVA_FLOAT).withName("colorModulator")
    );

    static {
        if (IRIS_FRAME_LAYOUT.byteSize() != FRAME_UBO_BYTES) {
            throw new AssertionError("IRIS_FRAME_LAYOUT byteSize mismatch: " + IRIS_FRAME_LAYOUT.byteSize());
        }
        if (IRIS_DRAW_LAYOUT.byteSize() != DRAW_UBO_BYTES) {
            throw new AssertionError("IRIS_DRAW_LAYOUT byteSize mismatch: " + IRIS_DRAW_LAYOUT.byteSize());
        }
    }

    private static final Map<String, String> STANDARD_UNIFORM_MACROS = Map.ofEntries(
            Map.entry("gbufferModelView", "_m_gbufferModelView"),
            Map.entry("gbufferModelViewInverse", "_m_gbufferModelViewInverse"),
            Map.entry("gbufferProjection", "_m_gbufferProjection"),
            Map.entry("gbufferProjectionInverse", "_m_gbufferProjectionInverse"),
            Map.entry("gbufferPreviousModelView", "_m_gbufferPreviousModelView"),
            Map.entry("gbufferPreviousProjection", "_m_gbufferPreviousProjection"),
            Map.entry("shadowModelView", "_m_shadowModelView"),
            Map.entry("shadowModelViewInverse", "_m_shadowModelViewInverse"),
            Map.entry("shadowProjection", "_m_shadowProjection"),
            Map.entry("shadowProjectionInverse", "_m_shadowProjectionInverse"),
            Map.entry("cameraPosition", "(_m_camPos_ftc.xyz)"),
            Map.entry("frameTimeCounter", "(_m_camPos_ftc.w)"),
            Map.entry("previousCameraPosition", "(_m_prevCamPos_ft.xyz)"),
            Map.entry("frameTime", "(_m_prevCamPos_ft.w)"),
            Map.entry("sunPosition", "(_m_sunPos_sunAngle.xyz)"),
            Map.entry("sunAngle", "(_m_sunPos_sunAngle.w)"),
            Map.entry("moonPosition", "(_m_moonPos_shadowAngle.xyz)"),
            Map.entry("shadowAngle", "(_m_moonPos_shadowAngle.w)"),
            Map.entry("shadowLightPosition", "(_m_shLightPos_rain.xyz)"),
            Map.entry("rainStrength", "(_m_shLightPos_rain.w)"),
            Map.entry("upPosition", "(_m_upPos_wetness.xyz)"),
            Map.entry("wetness", "(_m_upPos_wetness.w)"),
            Map.entry("skyColor", "(_m_skyCol_aspect.rgb)"),
            Map.entry("aspectRatio", "(_m_skyCol_aspect.w)"),
            Map.entry("fogColor", "(_m_fogCol_fogStart.rgb)"),
            Map.entry("fogStart", "(_m_fogCol_fogStart.w)"),
            Map.entry("fogEnd", "(_m_fogParams.x)"),
            Map.entry("fogDensity", "(_m_fogParams.y)"),
            Map.entry("near", "(_m_fogParams.z)"),
            Map.entry("far", "(_m_fogParams.w)"),
            Map.entry("viewWidth", "(_m_viewParams.x)"),
            Map.entry("viewHeight", "(_m_viewParams.y)"),
            Map.entry("screenBrightness", "(_m_viewParams.z)"),
            Map.entry("eyeAltitude", "(_m_viewParams.w)"),
            Map.entry("blindness", "(_m_statusParams.x)"),
            Map.entry("nightVision", "(_m_statusParams.y)"),
            Map.entry("darknessFactor", "(_m_statusParams.z)"),
            Map.entry("darknessLightFactor", "(_m_statusParams.w)"),
            Map.entry("playerLookVector", "(_m_look_mood.xyz)"),
            Map.entry("playerMood", "(_m_look_mood.w)"),
            Map.entry("eyePosition", "(_m_eyePos_cloudH.xyz)"),
            Map.entry("cloudHeight", "(_m_eyePos_cloudH.w)"),
            Map.entry("relativeEyePosition", "(_m_relEye_centerD.xyz)"),
            Map.entry("centerDepthSmooth", "(_m_relEye_centerD.w)"),
            Map.entry("cameraPositionFract", "(_m_camFract_rainF.xyz)"),
            Map.entry("previousCameraPositionFract", "(_m_prevCamFract_thunder.xyz)"),
            Map.entry("thunderStrength", "(_m_prevCamFract_thunder.w)"),
            Map.entry("lightningBoltPosition", "(_m_lightningBoltPos)"),
            Map.entry("endFlashIntensity", "(_m_extraFloat0.x)"),
            Map.entry("atlasSize", "ivec2(int(_m_extraFloat0.z), int(_m_extraFloat0.w))"),
            Map.entry("worldTime", "(_m_int0.x)"),
            Map.entry("worldDay", "(_m_int0.y)"),
            Map.entry("moonPhase", "(_m_int0.z)"),
            Map.entry("frameCounter", "(_m_int0.w)"),
            Map.entry("isEyeInWater", "(_m_int1.x)"),
            Map.entry("eyeBrightness", "(_m_int1.yz)"),
            Map.entry("eyeBrightnessSmooth", "ivec2(_m_int1.w, _m_int2.x)"),
            Map.entry("heldItemId", "(_m_int2.y)"),
            Map.entry("heldBlockLightValue", "(_m_int2.z)"),
            Map.entry("heldItemId2", "(_m_int2.w)"),
            Map.entry("heldBlockLightValue2", "(_m_int3.x)"),
            Map.entry("biome", "(_m_int3.y)"),
            Map.entry("dimensionId", "(_m_int3.z)"),
            Map.entry("shadowMapResolution", "(_m_int3.w)"),
            Map.entry("cameraPositionInt", "(_m_camInt.xyz)"),
            Map.entry("previousCameraPositionInt", "(_m_prevCamInt.xyz)"),
            // Per-draw uniforms
            Map.entry("entityColor", "(_metality_EntityColor)"),
            Map.entry("alphaTestRef", "(_metality_ChunkOffsetAndAlphaRef.w)"),
            Map.entry("renderStage", "(_metality_DrawMeta.x)"),
            Map.entry("entityId", "(_metality_DrawMeta.y)"),
            Map.entry("blockEntityId", "(_metality_DrawMeta.z)"),
            Map.entry("currentRenderedItemId", "(_metality_DrawMeta.z)"),
            Map.entry("is_invisible", "(false)"),
            Map.entry("isSpectator", "(false)"),
            // Iris 1.6+ & Chocapic/Bliss standard aliases
            Map.entry("projectionMatrix", "_metality_ProjectionMatrix"),
            Map.entry("projectionMatrixInverse", "_metality_ProjectionMatrixInverse"),
            Map.entry("modelViewMatrix", "_metality_ModelViewMatrix"),
            Map.entry("modelViewMatrixInverse", "_metality_ModelViewMatrixInverse"),
            Map.entry("normalMatrix", "mat3(_metality_ModelViewMatrix)"),
            Map.entry("textureMatrix", "_metality_TextureMatrix0"),
            Map.entry("chunkOffset", "(_metality_ChunkOffsetAndAlphaRef.xyz)"),
            Map.entry("texelSize", "vec2(1.0 / max(_m_viewParams.x, 1.0), 1.0 / max(_m_viewParams.y, 1.0))"),
            Map.entry("hideGUI", "(0)"),
            Map.entry("isFirstPerson", "(true)")
    );

    private IrisUniformLayout() {}

    public static String standardUniformMacro(String name) {
        if ("atlasSize".equals(name)) {
            return "ivec2(int(_m_extraFloat0.z), int(_m_extraFloat0.w))";
        }
        return STANDARD_UNIFORM_MACROS.get(name);
    }

    public static String customUniformMacro(CustomUniformSlot slot) {
        int i = slot.slotIndex();
        return switch (slot.glslType()) {
            case "vec2" -> "(_m_customU[" + i + "].xy)";
            case "vec3" -> "(_m_customU[" + i + "].xyz)";
            case "vec4" -> "(_m_customU[" + i + "])";
            case "int" -> "int(_m_customU[" + i + "].x)";
            case "bool" -> "(_m_customU[" + i + "].x != 0.0)";
            default -> "(_m_customU[" + i + "].x)";
        };
    }

    public static String emitCanonicalUboDeclarations(boolean includeDrawUbo) {
        StringBuilder sb = new StringBuilder(1800);
        sb.append("layout(std140, binding = 0) uniform MetalityIrisFrame {\n");
        sb.append("    mat4 _m_gbufferModelView;\n");
        sb.append("    mat4 _m_gbufferModelViewInverse;\n");
        sb.append("    mat4 _m_gbufferProjection;\n");
        sb.append("    mat4 _m_gbufferProjectionInverse;\n");
        sb.append("    mat4 _m_gbufferPreviousModelView;\n");
        sb.append("    mat4 _m_gbufferPreviousProjection;\n");
        sb.append("    mat4 _m_shadowModelView;\n");
        sb.append("    mat4 _m_shadowModelViewInverse;\n");
        sb.append("    mat4 _m_shadowProjection;\n");
        sb.append("    mat4 _m_shadowProjectionInverse;\n");
        sb.append("    mat4 _m_gbufferModelViewProj;\n");
        sb.append("    mat4 _m_reservedMat0;\n");
        sb.append("    vec4 _m_camPos_ftc;\n");
        sb.append("    vec4 _m_prevCamPos_ft;\n");
        sb.append("    vec4 _m_sunPos_sunAngle;\n");
        sb.append("    vec4 _m_moonPos_shadowAngle;\n");
        sb.append("    vec4 _m_shLightPos_rain;\n");
        sb.append("    vec4 _m_upPos_wetness;\n");
        sb.append("    vec4 _m_skyCol_aspect;\n");
        sb.append("    vec4 _m_fogCol_fogStart;\n");
        sb.append("    vec4 _m_fogParams;\n");
        sb.append("    vec4 _m_viewParams;\n");
        sb.append("    vec4 _m_statusParams;\n");
        sb.append("    vec4 _m_look_mood;\n");
        sb.append("    vec4 _m_eyePos_cloudH;\n");
        sb.append("    vec4 _m_relEye_centerD;\n");
        sb.append("    vec4 _m_camFract_rainF;\n");
        sb.append("    vec4 _m_prevCamFract_thunder;\n");
        sb.append("    vec4 _m_lightningBoltPos;\n");
        sb.append("    vec4 _m_extraFloat0;\n");
        sb.append("    ivec4 _m_int0;\n");
        sb.append("    ivec4 _m_int1;\n");
        sb.append("    ivec4 _m_int2;\n");
        sb.append("    ivec4 _m_int3;\n");
        sb.append("    ivec4 _m_camInt;\n");
        sb.append("    ivec4 _m_prevCamInt;\n");
        sb.append("    ivec4 _m_voxelGridInfo;\n");
        sb.append("    vec4 _m_customU[64];\n");
        sb.append("};\n");
        if (includeDrawUbo) {
            sb.append("layout(std140, binding = 1) uniform MetalityIrisDraw {\n");
            sb.append("    mat4 _metality_ModelViewMatrix;\n");
            sb.append("    mat4 _metality_ProjectionMatrix;\n");
            sb.append("    mat4 _metality_ModelViewProjectionMatrix;\n");
            sb.append("    mat4 _metality_ModelViewMatrixInverse;\n");
            sb.append("    mat4 _metality_ProjectionMatrixInverse;\n");
            sb.append("    mat4 _metality_TextureMatrix0;\n");
            sb.append("    mat4 _metality_TextureMatrix1;\n");
            sb.append("    vec4 _metality_EntityColor;\n");
            sb.append("    vec4 _metality_ChunkOffsetAndAlphaRef;\n");
            sb.append("    ivec4 _metality_DrawMeta;\n");
            sb.append("    vec4 _metality_ColorModulator;\n");
            sb.append("};\n");
        }
        return sb.toString();
    }

    public static void writeMat4(MemorySegment seg, long byteOffset, float[] m16) {
        if (m16 == null) return;
        MemorySegment.copy(m16, 0, seg, ValueLayout.JAVA_FLOAT, byteOffset, Math.min(16, m16.length));
    }

    public static void writeVec4(MemorySegment seg, long byteOffset, float x, float y, float z, float w) {
        seg.set(ValueLayout.JAVA_FLOAT, byteOffset, x);
        seg.set(ValueLayout.JAVA_FLOAT, byteOffset + 4, y);
        seg.set(ValueLayout.JAVA_FLOAT, byteOffset + 8, z);
        seg.set(ValueLayout.JAVA_FLOAT, byteOffset + 12, w);
    }

    public static void writeIvec4(MemorySegment seg, long byteOffset, int x, int y, int z, int w) {
        seg.set(ValueLayout.JAVA_INT, byteOffset, x);
        seg.set(ValueLayout.JAVA_INT, byteOffset + 4, y);
        seg.set(ValueLayout.JAVA_INT, byteOffset + 8, z);
        seg.set(ValueLayout.JAVA_INT, byteOffset + 12, w);
    }
}
