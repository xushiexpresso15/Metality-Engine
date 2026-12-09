package dev.metality.mc263;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.device.GpuDebugOptions;
import dev.metality.api.shader.ShaderPackFormat;
import dev.metality.api.shader.ShaderPackService;
import dev.metality.backend.MetalGpuBuffer;
import dev.metality.backend.MetalGpuDevice;
import dev.metality.backend.MetalGpuTexture;
import dev.metality.impl.DefaultMetalityEngine;
import dev.metality.mc263.renderpearl.MetalDeviceBackend;
import dev.metality.mc263.renderpearl.MetalRenderPearlBackend;
import dev.metality.mc263.shader.Mc263IrisBridge;
import dev.metality.nativebridge.MetalityFFM;
import dev.metality.shader.legacy.IrisExpressionEvaluator;
import dev.metality.shader.legacy.IrisPropertiesAndOptionParser.CustomUniformDecl;
import dev.metality.shader.legacy.IrisUniformLayout;
import dev.metality.shader.legacy.LegacyIrisRuntimePack;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import org.joml.Matrix4f;
import org.joml.Vector3f;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

public final class LegacyIrisMetalExecutionTest {

    @TempDir
    Path tempDir;

    @Test
    void testIrisExpressionEvaluatorAccuracy() {
        List<CustomUniformDecl> decls = List.of(
                new CustomUniformDecl(false, "float", "isDay", "if(sunPosition.y > 0.0, 1.0, 0.0)"),
                new CustomUniformDecl(true, "float", "daySmooth", "smooth(isDay, 1.0, 1.0)"),
                new CustomUniformDecl(true, "vec3", "sunColorBoost", "vec3(skyColor.r * 2.0, in(moonPhase, 0, 2, 4), gbufferModelView.1.1)")
        );
        IrisExpressionEvaluator eval = new IrisExpressionEvaluator(decls);
        assertTrue(eval.uniformSlots().containsKey("daySmooth"));
        assertTrue(eval.uniformSlots().containsKey("sunColorBoost"));

        float[] identityMat = {
                1, 0, 0, 0,
                0, 2, 0, 0,
                0, 0, 1, 0,
                0, 0, 0, 1
        };
        IrisExpressionEvaluator.FrameInputProvider inputs = new IrisExpressionEvaluator.FrameInputProvider() {
            @Override public float[] gbufferModelView() { return identityMat; }
            @Override public float[] gbufferModelViewInverse() { return identityMat; }
            @Override public float[] gbufferProjection() { return identityMat; }
            @Override public float[] gbufferProjectionInverse() { return identityMat; }
            @Override public float[] shadowModelView() { return identityMat; }
            @Override public float[] shadowModelViewInverse() { return identityMat; }
            @Override public float[] shadowProjection() { return identityMat; }
            @Override public float[] shadowProjectionInverse() { return identityMat; }
            @Override public float[] cameraPosition() { return new float[]{0f, 64f, 0f}; }
            @Override public float[] previousCameraPosition() { return new float[]{0f, 64f, 0f}; }
            @Override public float[] sunPosition() { return new float[]{0f, 50f, -50f}; }
            @Override public float[] moonPosition() { return new float[]{0f, -50f, 50f}; }
            @Override public float[] shadowLightPosition() { return new float[]{0f, 50f, -50f}; }
            @Override public float[] upPosition() { return new float[]{0f, 100f, 0f}; }
            @Override public float[] skyColor() { return new float[]{0.35f, 0.65f, 1.0f}; }
            @Override public float[] fogColor() { return new float[]{0.6f, 0.75f, 0.95f}; }
            @Override public float viewWidth() { return 1280f; }
            @Override public float viewHeight() { return 720f; }
            @Override public float aspectRatio() { return 16f / 9f; }
            @Override public float near() { return 0.05f; }
            @Override public float far() { return 256f; }
            @Override public float frameTime() { return 0.016f; }
            @Override public float frameTimeCounter() { return 10.0f; }
            @Override public int frameCounter() { return 100; }
            @Override public int worldTime() { return 6000; }
            @Override public int worldDay() { return 1; }
            @Override public int moonPhase() { return 2; }
            @Override public float sunAngle() { return 0.25f; }
            @Override public float shadowAngle() { return 0.25f; }
            @Override public float rainStrength() { return 0.0f; }
            @Override public float wetness() { return 0.0f; }
            @Override public int eyeBrightnessX() { return 0; }
            @Override public int eyeBrightnessY() { return 240; }
            @Override public int eyeBrightnessSmoothX() { return 0; }
            @Override public int eyeBrightnessSmoothY() { return 240; }
            @Override public int isEyeInWater() { return 0; }
            @Override public float eyeAltitude() { return 64f; }
            @Override public float blindness() { return 0f; }
            @Override public float nightVision() { return 0f; }
            @Override public float darknessFactor() { return 0f; }
            @Override public float darknessLightFactor() { return 0f; }
            @Override public float screenBrightness() { return 0.5f; }
            @Override public float playerMood() { return 0f; }
            @Override public float endFlashIntensity() { return 0f; }
            @Override public int biomeId() { return 1; }
            @Override public int biomeCategory() { return 0; }
            @Override public int biomePrecipitation() { return 1; }
            @Override public boolean isAlive() { return true; }
        };

        float[] out = new float[256];
        eval.evaluateAll(inputs, out);
        int daySlot = eval.uniformSlots().get("daySmooth").slotIndex();
        int vecSlot = eval.uniformSlots().get("sunColorBoost").slotIndex();
        assertEquals(1.0f, out[daySlot * 4], 1e-4f);
        assertEquals(0.70f, out[vecSlot * 4], 1e-4f);
        assertEquals(1.0f, out[vecSlot * 4 + 1], 1e-4f);
        assertEquals(2.0f, out[vecSlot * 4 + 2], 1e-4f);
    }

    @Test
    void testRealWorldIrisPacksFullMetalCompilationAndRendering() throws Exception {
        MetalRenderPearlBackend gpuBackend = new MetalRenderPearlBackend(tempDir);
        gpuBackend.loadLibrary();
        MetalDeviceBackend backendDevice = new MetalDeviceBackend(tempDir, new GpuDebugOptions(0, false, false, false));
        try {
            DefaultMetalityEngine engine = backendDevice.publicEngine();
            MetalGpuDevice gpu = backendDevice.metalDevice();
            MetalityFFM ffm = gpu.ffm();

            List<Path> candidatePacks = new ArrayList<>();
            String exampleLegacy = System.getProperty("metality.legacy.example.pack");
            if (exampleLegacy != null && !exampleLegacy.isBlank()) {
                candidatePacks.add(Path.of(exampleLegacy));
            }
            Path home = Path.of(System.getProperty("user.home"));
            Path previewPacks = home.resolve("Library/Application Support/PrismLauncher/instances/metality-preview/minecraft/shaderpacks");
            Path inst263Packs = home.resolve("Library/Application Support/PrismLauncher/instances/26.3/minecraft/shaderpacks");
            List<Path> externalCandidates = List.of(
                    previewPacks.resolve("ComplementaryReimagined_r5"),
                    previewPacks.resolve("Solas-Shader-V3"),
                    inst263Packs.resolve("ComplementaryUnbound_r5.9.3.zip"),
                    inst263Packs.resolve("Solas Shader V3.9.zip"),
                    inst263Packs.resolve("Bliss_v2.1.2_(Chocapic13_Shaders_edit).zip")
            );
            for (Path p : externalCandidates) {
                if (Files.exists(p)) {
                    candidatePacks.add(p);
                }
            }
            assertFalse(candidatePacks.isEmpty(), "Expected at least iris-aurora-legacy pack");

            final int w = 1280;
            final int h = 720;

            try (MetalGpuTexture outColor = gpu.createTexture(w, h, 1, MetalityFFM.FORMAT_RGBA16_FLOAT,
                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED);
                 MetalGpuTexture outDepth = gpu.createTexture(w, h, 1, MetalityFFM.FORMAT_DEPTH32_FLOAT,
                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED);
                 MetalGpuTexture atlasTex = createSolidTestTexture(gpu, (byte) 110, (byte) 168, (byte) 84, (byte) 255);
                 MetalGpuTexture lmTex = createSolidTestTexture(gpu, (byte) 235, (byte) 230, (byte) 220, (byte) 255);
                 MetalGpuBuffer vb0 = createPaddedTestTerrainQuadBuffer(gpu);
                 MetalGpuBuffer idxBuf = createQuadIndexBuffer(gpu);
                 MetalGpuBuffer readback = gpu.createBuffer((long) w * h * 8L, false);
                 Arena uboArena = Arena.ofConfined()) {

                long linearSampler = gpu.getOrCreateSamplerEx(false, false, false, false, 1, 0.0f);
                MemorySegment frameUbo = uboArena.allocate(IrisUniformLayout.FRAME_UBO_BYTES, 16);
                MemorySegment drawUbo = uboArena.allocate(IrisUniformLayout.DRAW_UBO_BYTES, 16);
                populateTestUniforms(frameUbo, drawUbo, w, h);

                for (Path packPath : candidatePacks) {
                    long loadStartNs = System.nanoTime();
                    ShaderPackService.ActivePackInfo info = engine.shaders().loadPack(packPath, w, h, 1.0f);
                    double loadMs = (System.nanoTime() - loadStartNs) / 1_000_000.0;

                    assertEquals(ShaderPackFormat.LEGACY_IRIS_GLSL, info.format(), packPath.getFileName().toString());
                    assertTrue(engine.isLegacyIrisRuntimeReady(),
                            () -> "Legacy Iris runtime NOT ready for " + packPath.getFileName()
                                    + " errors=" + (engine.activeLegacyPack() != null ? engine.activeLegacyPack().passCompileErrors() : "null"));

                    LegacyIrisRuntimePack pack = engine.activeLegacyPack();
                    assertNotNull(pack);
                    assertTrue(pack.compiledGbufferPasses() >= 1, packPath + " gbuffer=" + pack.compiledGbufferPasses());
                    assertTrue(pack.compiledFinalPasses() >= 1, packPath + " final=" + pack.compiledFinalPasses());

                    // Execute warm-up + measured GPU frames
                    for (int frame = 0; frame < 6; ++frame) {
                        gpu.beginFrame();
                        assertTrue(pack.frameBegin(MemorySegment.NULL, w, h, frameUbo),
                                "frameBegin failed for " + packPath.getFileName());
                        if (pack.hasShadowShader()) {
                            // Leave a sky gbuffer encoder open (matching SkyRenderer externallyManaged RenderPass)
                            assertTrue(pack.gbufferBeginDraw(
                                    LegacyIrisRuntimePack.SLOT_SKYBASIC,
                                    MetalityFFM.DEPTH_GREATER,
                                    false,
                                    MetalityFFM.CULL_NONE,
                                    false,
                                    MetalityFFM.BLEND_OPAQUE,
                                    drawUbo,
                                    vb0.handle(), 0L,
                                    0L, 0L,
                                    atlasTex.handle(), linearSampler,
                                    lmTex.handle(), linearSampler,
                                    0L
                            ), "sky gbufferBeginDraw failed for " + packPath.getFileName());
                            ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);

                            // Regression: skytextured (Moon stage=5) with BlendFunction.OVERLAY additive blend
                            final int overlayBlend = MetalityFFM.CUSTOM_BLEND_FLAG | 6 | (1 << 4) | (1 << 8);
                            IrisUniformLayout.writeIvec4(drawUbo, 480, 5, 0, 0, 6 | (5 << 8));
                            assertTrue(pack.gbufferBeginDraw(
                                    LegacyIrisRuntimePack.SLOT_SKYTEXTURED,
                                    MetalityFFM.DEPTH_GREATER,
                                    false,
                                    MetalityFFM.CULL_NONE,
                                    false,
                                    overlayBlend,
                                    drawUbo,
                                    vb0.handle(), 0L,
                                    0L, 0L,
                                    atlasTex.handle(), linearSampler,
                                    lmTex.handle(), linearSampler,
                                    0L
                            ), "skytextured OVERLAY gbufferBeginDraw failed for " + packPath.getFileName());
                            ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                            IrisUniformLayout.writeIvec4(drawUbo, 480, 8, 0, 0, 1 | (7 << 8));

                            if (frame > 0) {
                                assertTrue(pack.shadowBeginDraw(
                                        true, MetalityFFM.CULL_NONE, drawUbo,
                                        vb0.handle(), 0L, 0L, 0L,
                                        atlasTex.handle(), linearSampler,
                                        lmTex.handle(), linearSampler
                                ), "shadowBeginDraw failed for " + packPath.getFileName());
                                ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                            }
                            // Frame 0 exercises 0 opaque shadow draws with sky encoder still open
                            pack.shadowSnapshotOpaque();
                            pack.shadowEnd();
                        }
                        assertTrue(pack.gbufferBeginDraw(
                                LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID,
                                MetalityFFM.DEPTH_GREATER,
                                true,
                                MetalityFFM.CULL_NONE,
                                true,
                                MetalityFFM.BLEND_OPAQUE,
                                drawUbo,
                                vb0.handle(), 0L,
                                0L, 0L,
                                atlasTex.handle(), linearSampler,
                                lmTex.handle(), linearSampler,
                                0L
                        ), "gbufferBeginDraw failed for " + packPath.getFileName());
                        ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);

                        // Regression: entities with true zero entityColor + translucent water with unaligned baseVertex=1,2,3
                        assertTrue(pack.gbufferBeginDraw(
                                LegacyIrisRuntimePack.SLOT_ENTITIES,
                                MetalityFFM.DEPTH_GREATER,
                                true,
                                MetalityFFM.CULL_NONE,
                                false,
                                MetalityFFM.BLEND_OPAQUE,
                                drawUbo,
                                vb0.handle(), 0L,
                                0L, 0L,
                                atlasTex.handle(), linearSampler,
                                lmTex.handle(), linearSampler,
                                0L
                        ), "entities gbufferBeginDraw failed for " + packPath.getFileName());
                        ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);

                        assertTrue(pack.gbufferBeginDraw(
                                LegacyIrisRuntimePack.SLOT_WATER,
                                MetalityFFM.DEPTH_GREATER,
                                true,
                                MetalityFFM.CULL_NONE,
                                false,
                                MetalityFFM.BLEND_ALPHA,
                                drawUbo,
                                vb0.handle(), 0L,
                                0L, 0L,
                                atlasTex.handle(), linearSampler,
                                lmTex.handle(), linearSampler,
                                0L
                        ), "water gbufferBeginDraw failed for " + packPath.getFileName());
                        for (int bv = 1; bv <= 3; ++bv) {
                            ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, bv, 0);
                        }
                        ffm.cmdEndRenderPass(gpu.nativeContext());
                        assertTrue(pack.executeDeferred(), "executeDeferred failed for " + packPath.getFileName());
                        assertTrue(pack.executeCompositeAndFinal(outColor.handle(), outDepth.handle()),
                                "executeCompositeAndFinal failed for " + packPath.getFileName());
                        if (frame == 5) {
                            gpu.commandEncoder().copyTextureToBuffer(outColor, readback, 0L, w * 8, w, h);
                        }
                        long fid = gpu.endFrame(false);
                        assertTrue(gpu.waitFrameComplete(fid, 5000L));
                    }

                    // Benchmark 10 frames steady-state
                    long benchStartNs = System.nanoTime();
                    for (int frame = 0; frame < 10; ++frame) {
                        gpu.beginFrame();
                        pack.frameBegin(MemorySegment.NULL, w, h, frameUbo);
                        pack.gbufferBeginDraw(
                                LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID,
                                MetalityFFM.DEPTH_GREATER,
                                true,
                                MetalityFFM.CULL_NONE,
                                true,
                                MetalityFFM.BLEND_OPAQUE,
                                drawUbo,
                                vb0.handle(), 0L, 0L, 0L,
                                atlasTex.handle(), linearSampler, lmTex.handle(), linearSampler, 0L
                        );
                        ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                        ffm.cmdEndRenderPass(gpu.nativeContext());
                        pack.executeDeferred();
                        pack.executeCompositeAndFinal(outColor.handle(), outDepth.handle());
                        long fid = gpu.endFrame(false);
                        assertTrue(gpu.waitFrameComplete(fid, 5000L));
                    }
                    double avgFrameMs = (System.nanoTime() - benchStartNs) / (10.0 * 1_000_000.0);

                    // Benchmark steady-state at Retina 2560x1440
                    double avg1440pMs;
                    try (MetalGpuTexture outColor1440 = gpu.createTexture(
                                    2560, 1440, 1, MetalityFFM.FORMAT_RGBA16_FLOAT,
                                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED);
                         MetalGpuTexture outDepth1440 = gpu.createTexture(
                                    2560, 1440, 1, MetalityFFM.FORMAT_DEPTH32_FLOAT,
                                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED)) {
                        for (int frame = 0; frame < 2; ++frame) {
                            gpu.beginFrame();
                            pack.frameBegin(MemorySegment.NULL, 2560, 1440, frameUbo);
                            pack.gbufferBeginDraw(
                                    LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID,
                                    MetalityFFM.DEPTH_GREATER, true, MetalityFFM.CULL_NONE,
                                    true, MetalityFFM.BLEND_OPAQUE, drawUbo,
                                    vb0.handle(), 0L, 0L, 0L,
                                    atlasTex.handle(), linearSampler, lmTex.handle(), linearSampler, 0L
                            );
                            ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                            ffm.cmdEndRenderPass(gpu.nativeContext());
                            pack.executeDeferred();
                            pack.executeCompositeAndFinal(outColor1440.handle(), outDepth1440.handle());
                            long fid = gpu.endFrame(false);
                            assertTrue(gpu.waitFrameComplete(fid, 5000L));
                        }
                        long bench1440StartNs = System.nanoTime();
                        for (int frame = 0; frame < 6; ++frame) {
                            gpu.beginFrame();
                            pack.frameBegin(MemorySegment.NULL, 2560, 1440, frameUbo);
                            pack.gbufferBeginDraw(
                                    LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID,
                                    MetalityFFM.DEPTH_GREATER, true, MetalityFFM.CULL_NONE,
                                    true, MetalityFFM.BLEND_OPAQUE, drawUbo,
                                    vb0.handle(), 0L, 0L, 0L,
                                    atlasTex.handle(), linearSampler, lmTex.handle(), linearSampler, 0L
                            );
                            ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                            ffm.cmdEndRenderPass(gpu.nativeContext());
                            pack.executeDeferred();
                            pack.executeCompositeAndFinal(outColor1440.handle(), outDepth1440.handle());
                            long fid = gpu.endFrame(false);
                            assertTrue(gpu.waitFrameComplete(fid, 5000L));
                        }
                        avg1440pMs = (System.nanoTime() - bench1440StartNs) / (6.0 * 1_000_000.0);
                    }

                    // Inspect output pixels (RGBA16F)
                    MemorySegment seg = readback.cpuSegment();
                    int nanCount = 0;
                    double lumaSum = 0.0;
                    int sampleCount = 0;
                    double topSkyLuma = 0.0;
                    double bottomTerrainLuma = 0.0;
                    int skySamples = 0;
                    int terrainSamples = 0;
                    for (int y = 0; y < h; y += 16) {
                        for (int x = 0; x < w; x += 16) {
                            long off = ((long) y * w + x) * 8L;
                            float r = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off));
                            float g = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 2L));
                            float b = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 4L));
                            if (!Float.isFinite(r) || !Float.isFinite(g) || !Float.isFinite(b)) {
                                ++nanCount;
                                continue;
                            }
                            double luma = Math.max(0.0, 0.2126 * r + 0.7152 * g + 0.0722 * b);
                            lumaSum += luma;
                            ++sampleCount;
                            if (y < h / 4) {
                                topSkyLuma += luma;
                                ++skySamples;
                            } else if (y > (h * 3) / 4) {
                                bottomTerrainLuma += luma;
                                ++terrainSamples;
                            }
                        }
                    }
                    double avgLuma = sampleCount > 0 ? lumaSum / sampleCount : 0.0;
                    double skyLuma = skySamples > 0 ? topSkyLuma / skySamples : 0.0;
                    double terrLuma = terrainSamples > 0 ? bottomTerrainLuma / terrainSamples : 0.0;

                    System.out.printf(
                            "[LegacyIrisTest] pack=%s loadMs=%.1f shadow=%d gbuf=%d def=%d comp=%d final=%d failed=%d inlinedSamplers=%d fp16Ops=%d avgFrameMs=%.2f avg1440pMs=%.2f avgLuma=%.4f sky=%.4f terr=%.4f%n",
                            packPath.getFileName(), loadMs,
                            pack.compiledShadowPasses(), pack.compiledGbufferPasses(), pack.compiledDeferredPasses(),
                            pack.compiledCompositePasses(), pack.compiledFinalPasses(), pack.failedPasses(),
                            pack.inlinedSamplersTotal(), pack.relaxedFp16DecorationsTotal(),
                            avgFrameMs, avg1440pMs, avgLuma, skyLuma, terrLuma
                    );
                    if (!pack.passCompileErrors().isEmpty()) {
                        for (String err : pack.passCompileErrors()) {
                            System.out.println("  [PassErr] " + err);
                        }
                    }

                    assertEquals(0, pack.failedPasses(), packPath.getFileName() + " had failed passes: " + pack.passCompileErrors());
                    assertEquals(0, nanCount, packPath.getFileName() + " produced NaN/Inf pixels!");
                    assertTrue(avgLuma > 0.002,
                            packPath.getFileName() + " rendered near-black frame (avgLuma=" + avgLuma + ")");
                    if (packPath.getFileName().toString().contains("Complementary")) {
                        assertEquals(0, pack.inlinedSamplersTotal(),
                                packPath.getFileName() + " must fit all active samplers under 16 slots without inlining");
                    }
                    if (!packPath.getFileName().toString().contains("aurora")) {
                        assertTrue(pack.hasShadowShader() && pack.compiledShadowPasses() >= 1,
                                packPath.getFileName() + " expected compiled real shadow shader pass");
                    }
                }
            }
        } finally {
            backendDevice.close();
        }
    }

    private static MetalGpuTexture createSolidTestTexture(
            MetalGpuDevice gpu, byte r, byte g, byte b, byte a
    ) {
        MetalGpuTexture tex = gpu.createTexture(16, 16, 1, MetalityFFM.FORMAT_RGBA8_UNORM, MetalityFFM.TEX_USAGE_SAMPLED);
        ByteBuffer px = ByteBuffer.allocateDirect(16 * 16 * 4);
        for (int i = 0; i < 16 * 16; ++i) {
            px.put(r).put(g).put(b).put(a);
        }
        px.flip();
        gpu.commandEncoder().writeToTexture(tex, 0, 0, 0, 16, 16, px, 16 * 4);
        return tex;
    }

    private static MetalGpuBuffer createPaddedTestTerrainQuadBuffer(MetalGpuDevice gpu) {
        // 7 vertices so baseVertex = 0, 1, 2, 3 all have 4 valid quad vertices (7 * 28 bytes = 196B)
        MetalGpuBuffer buf = gpu.createBuffer(7L * 28L, true);
        ByteBuffer bb = ByteBuffer.allocateDirect(7 * 28).order(ByteOrder.nativeOrder());
        float[][] pos = {
                {-40f, -4f, -40f},
                {-40f, -4f,  40f},
                { 40f, -4f,  40f},
                { 40f, -4f, -40f},
                {-40f, -4f, -40f},
                {-40f, -4f,  40f},
                { 40f, -4f,  40f}
        };
        float[][] uvs = {{0f, 0f}, {0f, 1f}, {1f, 1f}, {1f, 0f}, {0f, 0f}, {0f, 1f}, {1f, 1f}};
        for (int i = 0; i < 7; ++i) {
            bb.putFloat(pos[i][0]).putFloat(pos[i][1]).putFloat(pos[i][2]);
            bb.put((byte) 160).put((byte) 220).put((byte) 140).put((byte) 255);
            bb.putFloat(uvs[i][0]).putFloat(uvs[i][1]);
            bb.putShort((short) 0).putShort((short) 240);
        }
        bb.flip();
        buf.writeBytes(bb, 0L);
        return buf;
    }

    private static MetalGpuBuffer createQuadIndexBuffer(MetalGpuDevice gpu) {
        MetalGpuBuffer buf = gpu.createBuffer(24L, true);
        ByteBuffer bb = ByteBuffer.allocateDirect(24).order(ByteOrder.nativeOrder());
        bb.putInt(0).putInt(1).putInt(2).putInt(0).putInt(2).putInt(3);
        bb.flip();
        buf.writeBytes(bb, 0L);
        return buf;
    }

    private static void populateTestUniforms(MemorySegment frameUbo, MemorySegment drawUbo, int w, int h) {
        Matrix4f mv = new Matrix4f().lookAt(0f, 0f, 0f, 0f, -0.35f, -1f, 0f, 1f, 0f);
        Matrix4f mvInv = new Matrix4f(mv).invert();
        Matrix4f proj = new Matrix4f().perspective((float) Math.toRadians(70.0), (float) w / h, 0.05f, 256.0f);
        Matrix4f projInv = new Matrix4f(proj).invert();
        Matrix4f mvp = new Matrix4f(proj).mul(mv);

        float sunAngle = 0.25f;
        float shadowAngle = 0.25f;
        float rotRad = (float) Math.toRadians(-40.0);
        Vector3f sunWorld = new Vector3f(0.0f, (float) Math.cos(rotRad), -(float) Math.sin(rotRad)).normalize();
        Matrix4f shadMv = new Matrix4f()
                .translate(0f, 0f, -100f)
                .rotateX((float) Math.toRadians(90.0))
                .rotateX(rotRad);
        Matrix4f shadMvInv = new Matrix4f(shadMv).invert();
        Matrix4f shadProj = new Matrix4f().ortho(-128f, 128f, -128f, 128f, 0.05f, 256f, false);
        Matrix4f shadProjInv = new Matrix4f(shadProj).invert();

        float[] m16 = new float[16];
        float[] ident = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        float[] lmMat = {
                1f / 256f, 0, 0, 0,
                0, 1f / 256f, 0, 0,
                0, 0, 1f, 0,
                1f / 32f, 1f / 32f, 0, 1f
        };
        IrisUniformLayout.writeMat4(frameUbo, 0, mv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 64, mvInv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 128, proj.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 192, projInv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 256, mv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 320, proj.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 384, shadMv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 448, shadMvInv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 512, shadProj.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 576, shadProjInv.get(m16));
        IrisUniformLayout.writeMat4(frameUbo, 640, mvp.get(m16));

        Vector3f vsSun = mv.transformDirection(sunWorld, new Vector3f()).mul(100f);
        Vector3f vsUp = mv.transformDirection(new Vector3f(0f, 1f, 0f), new Vector3f()).mul(100f);
        IrisUniformLayout.writeVec4(frameUbo, 768, 0f, 70f, 0f, 15.0f);
        IrisUniformLayout.writeVec4(frameUbo, 784, 0f, 70f, 0f, 0.016f);
        IrisUniformLayout.writeVec4(frameUbo, 800, vsSun.x, vsSun.y, vsSun.z, 0.25f);
        IrisUniformLayout.writeVec4(frameUbo, 816, -vsSun.x, -vsSun.y, -vsSun.z, 0.25f);
        IrisUniformLayout.writeVec4(frameUbo, 832, vsSun.x, vsSun.y, vsSun.z, 0.0f);
        IrisUniformLayout.writeVec4(frameUbo, 848, vsUp.x, vsUp.y, vsUp.z, 0.0f);
        IrisUniformLayout.writeVec4(frameUbo, 864, 0.42f, 0.68f, 1.0f, (float) w / h);
        IrisUniformLayout.writeVec4(frameUbo, 880, 0.58f, 0.78f, 0.98f, 180f);
        IrisUniformLayout.writeVec4(frameUbo, 896, 256f, 0.01f, 0.05f, 256f);
        IrisUniformLayout.writeVec4(frameUbo, 912, w, h, 0.5f, 70f);
        IrisUniformLayout.writeVec4(frameUbo, 928, 0f, 0f, 0f, 0f);
        IrisUniformLayout.writeVec4(frameUbo, 944, 0f, -0.35f, -1f, 0f);
        IrisUniformLayout.writeVec4(frameUbo, 960, 0f, 70f, 0f, 192f);
        IrisUniformLayout.writeVec4(frameUbo, 976, 0f, 0f, 0f, 0.5f);
        IrisUniformLayout.writeVec4(frameUbo, 992, 0f, 0f, 0f, 0f);
        IrisUniformLayout.writeVec4(frameUbo, 1008, 0f, 0f, 0f, 0f);
        IrisUniformLayout.writeVec4(frameUbo, 1024, 0f, 0f, 0f, 0f);
        IrisUniformLayout.writeVec4(frameUbo, 1040, 0f, 0f, 1024f, 512f);

        IrisUniformLayout.writeIvec4(frameUbo, 1056, 6000, 1, 0, 10);
        IrisUniformLayout.writeIvec4(frameUbo, 1072, 0, 0, 240, 0);
        IrisUniformLayout.writeIvec4(frameUbo, 1088, 240, 0, 0, 0);
        IrisUniformLayout.writeIvec4(frameUbo, 1104, 0, 1, 0, 2048);
        IrisUniformLayout.writeIvec4(frameUbo, 1120, 0, 70, 0, 0);
        IrisUniformLayout.writeIvec4(frameUbo, 1136, 0, 70, 0, 0);
        IrisUniformLayout.writeIvec4(frameUbo, 1152, -64, 32, -64, 0);

        IrisUniformLayout.writeMat4(drawUbo, 0, mv.get(m16));
        IrisUniformLayout.writeMat4(drawUbo, 64, proj.get(m16));
        IrisUniformLayout.writeMat4(drawUbo, 128, mvp.get(m16));
        IrisUniformLayout.writeMat4(drawUbo, 192, mvInv.get(m16));
        IrisUniformLayout.writeMat4(drawUbo, 256, projInv.get(m16));
        IrisUniformLayout.writeMat4(drawUbo, 320, ident);
        IrisUniformLayout.writeMat4(drawUbo, 384, lmMat);
        IrisUniformLayout.writeVec4(drawUbo, 448, 0f, 0f, 0f, 0f);
        IrisUniformLayout.writeVec4(drawUbo, 464, 0f, 0f, 0f, -1.0f);
        IrisUniformLayout.writeIvec4(drawUbo, 480, 8, 0, 0, 1 | (7 << 8));
        IrisUniformLayout.writeVec4(drawUbo, 496, 1f, 1f, 1f, 1f);
    }

    @Test
    void testIrisBridgeSlotAndVertexFormatClassification() {
        assertEquals(LegacyIrisRuntimePack.SLOT_ENTITIES, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/entity_cutout_no_cull"));
        assertEquals(LegacyIrisRuntimePack.SLOT_ENTITIES_TRANS, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/entity_translucent"));
        assertEquals(LegacyIrisRuntimePack.SLOT_ENTITIES, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/armor_cutout_no_cull"));
        assertEquals(LegacyIrisRuntimePack.SLOT_ENTITIES_TRANS, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/item_entity_translucent_cull"));
        assertEquals(LegacyIrisRuntimePack.SLOT_ENTITIES, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/entity_solid"));
        assertEquals(LegacyIrisRuntimePack.SLOT_TEXTURED_LIT, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/text"));
        assertEquals(LegacyIrisRuntimePack.SLOT_TEXTURED_LIT, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/text_intensity"));
        assertEquals(LegacyIrisRuntimePack.SLOT_BASIC, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/text_background"));
        assertEquals(LegacyIrisRuntimePack.SLOT_LINE, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/lines"));
        assertEquals(LegacyIrisRuntimePack.SLOT_HAND, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/hand"));
        assertEquals(LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/cutout"));
        assertEquals(LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID, Mc263IrisBridge.mapPipelineToGbufferSlot("pipeline/solid"));

        // 36B ENTITY -> fmt=2, strideWords=9
        var entityVbs = new MetalityFFM.VertexBufferLayoutDesc[]{new MetalityFFM.VertexBufferLayoutDesc(0, 36, 0)};
        var entityAttrs = new MetalityFFM.VertexAttributeDesc[]{
                new MetalityFFM.VertexAttributeDesc(0, 0, 0, MetalityFFM.VTX_FLOAT3),
                new MetalityFFM.VertexAttributeDesc(1, 0, 12, MetalityFFM.VTX_UBYTE4_NORM),
                new MetalityFFM.VertexAttributeDesc(2, 0, 16, MetalityFFM.VTX_FLOAT2),
                new MetalityFFM.VertexAttributeDesc(3, 0, 24, MetalityFFM.VTX_SHORT2),
                new MetalityFFM.VertexAttributeDesc(4, 0, 28, MetalityFFM.VTX_SHORT2),
                new MetalityFFM.VertexAttributeDesc(5, 0, 32, MetalityFFM.VTX_BYTE4_NORM)
        };
        int metaEntity = Mc263IrisBridge.mapVertexFormatMeta("pipeline/entity_cutout_no_cull", entityVbs, entityAttrs, false);
        assertEquals(2, metaEntity & 0xFF);
        assertEquals(9, (metaEntity >>> 8) & 0xFF);

        // 44B ENTITY_GLINT_SPECIAL -> fmt=2, strideWords=11
        var glintVbs = new MetalityFFM.VertexBufferLayoutDesc[]{new MetalityFFM.VertexBufferLayoutDesc(0, 44, 0)};
        var glintAttrs = new MetalityFFM.VertexAttributeDesc[]{
                new MetalityFFM.VertexAttributeDesc(0, 0, 0, MetalityFFM.VTX_FLOAT3),
                new MetalityFFM.VertexAttributeDesc(1, 0, 12, MetalityFFM.VTX_UBYTE4_NORM),
                new MetalityFFM.VertexAttributeDesc(2, 0, 16, MetalityFFM.VTX_FLOAT2),
                new MetalityFFM.VertexAttributeDesc(3, 0, 24, MetalityFFM.VTX_FLOAT2),
                new MetalityFFM.VertexAttributeDesc(4, 0, 32, MetalityFFM.VTX_SHORT2),
                new MetalityFFM.VertexAttributeDesc(5, 0, 36, MetalityFFM.VTX_SHORT2),
                new MetalityFFM.VertexAttributeDesc(6, 0, 40, MetalityFFM.VTX_BYTE4_NORM)
        };
        int metaGlint = Mc263IrisBridge.mapVertexFormatMeta("pipeline/entity_glint", glintVbs, glintAttrs, false);
        assertEquals(2, metaGlint & 0xFF);
        assertEquals(11, (metaGlint >>> 8) & 0xFF);

        // 28B POSITION_TEX_LIGHTMAP_COLOR (world text) -> fmt=9, strideWords=7
        var textVbs = new MetalityFFM.VertexBufferLayoutDesc[]{new MetalityFFM.VertexBufferLayoutDesc(0, 28, 0)};
        var textAttrs = new MetalityFFM.VertexAttributeDesc[]{
                new MetalityFFM.VertexAttributeDesc(0, 0, 0, MetalityFFM.VTX_FLOAT3),
                new MetalityFFM.VertexAttributeDesc(1, 0, 12, MetalityFFM.VTX_FLOAT2),
                new MetalityFFM.VertexAttributeDesc(2, 0, 20, MetalityFFM.VTX_SHORT2),
                new MetalityFFM.VertexAttributeDesc(3, 0, 24, MetalityFFM.VTX_UBYTE4_NORM)
        };
        int metaText = Mc263IrisBridge.mapVertexFormatMeta("pipeline/text", textVbs, textAttrs, false);
        assertEquals(9, metaText & 0xFF);
        assertEquals(7, (metaText >>> 8) & 0xFF);

        // 20B POSITION_COLOR_LIGHTMAP -> fmt=12, strideWords=5
        var colLmVbs = new MetalityFFM.VertexBufferLayoutDesc[]{new MetalityFFM.VertexBufferLayoutDesc(0, 20, 0)};
        var colLmAttrs = new MetalityFFM.VertexAttributeDesc[]{
                new MetalityFFM.VertexAttributeDesc(0, 0, 0, MetalityFFM.VTX_FLOAT3),
                new MetalityFFM.VertexAttributeDesc(1, 0, 12, MetalityFFM.VTX_UBYTE4_NORM),
                new MetalityFFM.VertexAttributeDesc(2, 0, 16, MetalityFFM.VTX_SHORT2)
        };
        int metaColLm = Mc263IrisBridge.mapVertexFormatMeta("pipeline/lightning", colLmVbs, colLmAttrs, false);
        assertEquals(12, metaColLm & 0xFF);
        assertEquals(5, (metaColLm >>> 8) & 0xFF);
    }

    @Test
    void testSolasEntityTranslucentDrawsTexturedForegroundOverTerrain() throws Exception {
        Path home = Path.of(System.getProperty("user.home"));
        Path solasDir = home.resolve("Library/Application Support/PrismLauncher/instances/metality-preview/minecraft/shaderpacks/Solas-Shader-V3");
        if (!Files.exists(solasDir)) {
            solasDir = home.resolve("Library/Application Support/PrismLauncher/instances/26.3/minecraft/shaderpacks/Solas Shader V3.9.zip");
        }
        if (!Files.exists(solasDir)) {
            return;
        }

        MetalRenderPearlBackend gpuBackend = new MetalRenderPearlBackend(tempDir);
        gpuBackend.loadLibrary();
        MetalDeviceBackend backendDevice = new MetalDeviceBackend(tempDir, new GpuDebugOptions(0, false, false, false));
        try {
            DefaultMetalityEngine engine = backendDevice.publicEngine();
            MetalGpuDevice gpu = backendDevice.metalDevice();
            MetalityFFM ffm = gpu.ffm();

            final int w = 640;
            final int h = 360;
            var info = engine.shaders().loadPack(solasDir, w, h, 1.0f);
            assertEquals(ShaderPackFormat.LEGACY_IRIS_GLSL, info.format());
            LegacyIrisRuntimePack pack = engine.activeLegacyPack();
            assertNotNull(pack);
            assertEquals(0, pack.failedPasses(), "Solas had failed passes: " + pack.passCompileErrors());

            try (MetalGpuTexture outColor = gpu.createTexture(w, h, 1, MetalityFFM.FORMAT_RGBA16_FLOAT,
                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED);
                 MetalGpuTexture outDepth = gpu.createTexture(w, h, 1, MetalityFFM.FORMAT_DEPTH32_FLOAT,
                    MetalityFFM.TEX_USAGE_RENDER_TARGET | MetalityFFM.TEX_USAGE_SAMPLED);
                 MetalGpuTexture terrainTex = createSolidTestTexture(gpu, (byte) 40, (byte) 150, (byte) 45, (byte) 255);
                 MetalGpuTexture entityTex = createHalfRedHalfTransparentEntityTex(gpu);
                 MetalGpuTexture lmTex = createSolidTestTexture(gpu, (byte) 240, (byte) 240, (byte) 240, (byte) 255);
                 MetalGpuBuffer terrVb = createPaddedTestTerrainQuadBuffer(gpu);
                 MetalGpuBuffer entVb = createEntity36BQuadBuffer(gpu);
                 MetalGpuBuffer idxBuf = createQuadIndexBuffer(gpu);
                 MetalGpuBuffer readback = gpu.createBuffer((long) w * h * 8L, false);
                 Arena arena = Arena.ofConfined()) {

                long nearestSamp = gpu.getOrCreateSamplerEx(false, false, false, false, 1, 0.0f);
                MemorySegment frameUbo = arena.allocate(2192L, 16L);
                MemorySegment terrDrawUbo = arena.allocate(512L, 16L);
                MemorySegment entDrawUbo = arena.allocate(512L, 16L);
                populateTestUniforms(frameUbo, terrDrawUbo, w, h);
                MemorySegment.copy(terrDrawUbo, 0L, entDrawUbo, 0L, 512L);
                IrisUniformLayout.writeVec4(entDrawUbo, 464, 0f, 0f, 0f, 0.01f);
                IrisUniformLayout.writeIvec4(entDrawUbo, 480, 11, 0, 0, 2 | (9 << 8));

                for (int f = 0; f < 2; ++f) {
                    gpu.beginFrame();
                    pack.frameBegin(MemorySegment.NULL, w, h, frameUbo);
                    pack.gbufferBeginDraw(
                            LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID,
                            MetalityFFM.DEPTH_GREATER, true, MetalityFFM.CULL_NONE,
                            true, MetalityFFM.BLEND_OPAQUE, terrDrawUbo,
                            terrVb.handle(), 0L, 0L, 0L,
                            terrainTex.handle(), nearestSamp, lmTex.handle(), nearestSamp, 0L
                    );
                    ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                    pack.gbufferBeginDraw(
                            LegacyIrisRuntimePack.SLOT_ENTITIES_TRANS,
                            MetalityFFM.DEPTH_GREATER, true, MetalityFFM.CULL_NONE,
                            false, MetalityFFM.BLEND_ALPHA, entDrawUbo,
                            entVb.handle(), 0L, 0L, 0L,
                            entityTex.handle(), nearestSamp, lmTex.handle(), nearestSamp, 0L
                    );
                    ffm.cmdDrawIndexedInstanced(gpu.nativeContext(), idxBuf.handle(), 0L, 6, false, 1, 0, 0);
                    ffm.cmdEndRenderPass(gpu.nativeContext());
                    pack.executeDeferred();
                    pack.executeCompositeAndFinal(outColor.handle(), outDepth.handle());
                    if (f == 1) {
                        ffm.cmdCopyTextureToBuffer(gpu.nativeContext(), outColor.handle(), readback.handle(), 0L, w * 8, w, h);
                    }
                    long fid = gpu.endFrame(false);
                    assertTrue(gpu.waitFrameComplete(fid, 5000L));
                }

                MemorySegment seg = readback.cpuSegment();
                int nanCount = 0;
                double leftR = 0.0, leftG = 0.0, leftB = 0.0;
                double rightR = 0.0, rightG = 0.0, rightB = 0.0;
                int leftN = 0, rightN = 0;
                for (int y = h * 3 / 8; y < h * 5 / 8; y += 4) {
                    for (int x = w / 4; x < (w * 7) / 16; x += 4) {
                        long off = ((long) y * w + x) * 8L;
                        float r = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off));
                        float g = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 2L));
                        float b = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 4L));
                        if (!Float.isFinite(r) || !Float.isFinite(g) || !Float.isFinite(b)) { ++nanCount; continue; }
                        leftR += r; leftG += g; leftB += b; ++leftN;
                    }
                    for (int x = (w * 9) / 16; x < (w * 3) / 4; x += 4) {
                        long off = ((long) y * w + x) * 8L;
                        float r = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off));
                        float g = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 2L));
                        float b = Float.float16ToFloat(seg.get(ValueLayout.JAVA_SHORT, off + 4L));
                        if (!Float.isFinite(r) || !Float.isFinite(g) || !Float.isFinite(b)) { ++nanCount; continue; }
                        rightR += r; rightG += g; rightB += b; ++rightN;
                    }
                }
                leftR /= leftN; leftG /= leftN; leftB /= leftN;
                rightR /= rightN; rightG /= rightN; rightB /= rightN;
                System.out.printf("[SolasEntityTest] leftRed=(%.4f,%.4f,%.4f) rightTransparentBg=(%.4f,%.4f,%.4f)%n",
                        leftR, leftG, leftB, rightR, rightG, rightB);
                assertEquals(0, nanCount, "Solas entity test produced NaNs");
                assertTrue(leftR > leftB + 0.02 && leftR > rightR + 0.02,
                        "Expected opaque red Solas entity quad on left half over terrain/sky background");
            }
        } finally {
            backendDevice.close();
        }
    }

    private static MetalGpuTexture createHalfRedHalfTransparentEntityTex(MetalGpuDevice gpu) {
        MetalGpuTexture tex = gpu.createTexture(16, 16, 1, MetalityFFM.FORMAT_RGBA8_UNORM, MetalityFFM.TEX_USAGE_SAMPLED);
        ByteBuffer px = ByteBuffer.allocateDirect(16 * 16 * 4);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                if (x < 8) {
                    px.put((byte) 245).put((byte) 25).put((byte) 25).put((byte) 255);
                } else {
                    px.put((byte) 0).put((byte) 0).put((byte) 0).put((byte) 0);
                }
            }
        }
        px.flip();
        gpu.commandEncoder().writeToTexture(tex, 0, 0, 0, 16, 16, px, 16 * 4);
        return tex;
    }

    private static MetalGpuBuffer createEntity36BQuadBuffer(MetalGpuDevice gpu) {
        MetalGpuBuffer buf = gpu.createBuffer(4L * 36L, true);
        ByteBuffer bb = ByteBuffer.allocateDirect(4 * 36).order(ByteOrder.nativeOrder());
        float[][] pos = {
                {-4f, -3.5f, -5f},
                {-4f,  0.5f, -5f},
                { 4f,  0.5f, -5f},
                { 4f, -3.5f, -5f}
        };
        float[][] uvs = {{0f, 1f}, {0f, 0f}, {1f, 0f}, {1f, 1f}};
        for (int i = 0; i < 4; ++i) {
            bb.putFloat(pos[i][0]).putFloat(pos[i][1]).putFloat(pos[i][2]);
            bb.put((byte) 255).put((byte) 255).put((byte) 255).put((byte) 255);
            bb.putFloat(uvs[i][0]).putFloat(uvs[i][1]);
            bb.putShort((short) 0).putShort((short) 10);
            bb.putShort((short) 240).putShort((short) 240);
            bb.put((byte) 0).put((byte) 0).put((byte) 127).put((byte) 0);
        }
        bb.flip();
        buf.writeBytes(bb, 0L);
        return buf;
    }
}
