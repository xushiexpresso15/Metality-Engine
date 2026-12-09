package dev.metality.shader.legacy;

import dev.metality.api.shader.ShaderPackFormat;
import dev.metality.api.shader.ShaderPackOption;
import dev.metality.api.shader.ShaderPackProfile;
import dev.metality.api.shader.ShaderPackService.ActivePackInfo;
import dev.metality.backend.MetalGpuDevice;
import dev.metality.nativebridge.MetalityFFM;
import dev.metality.nativebridge.MetalityFFM.IrisSamplerBinding;
import dev.metality.shader.LiveShaderComposer.ComposerParams;
import dev.metality.shader.legacy.IrisGlslPreprocessorEvaluator.ExtractedDirectives;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.PassKind;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.PreprocessResult;
import dev.metality.shader.legacy.LegacyGlslPreprocessor.SamplerBindingSpec;
import dev.metality.spi.GlslSpirvTranspilerSpi;
import dev.metality.spi.GlslSpirvTranspilerSpi.ShaderStage;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.lang.foreign.MemorySegment;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Optional;
import java.util.ServiceLoader;
import java.util.Set;
import javax.imageio.ImageIO;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Legacy Iris / OptiFine 光影封裝載入器：
 * 解析選項/畫質檔、條件預處理、透過 {@link GlslSpirvTranspilerSpi} 轉譯至 Apple Silicon FP16 MSL、
 * 建立原生 Metal 多 Pass 執行期 ({@link LegacyIrisRuntimePack}) 與 TBDR RenderGraph 計畫，並設定 fallback Composer。
 */
public final class LegacyIrisPackLoader {

    private static final Logger LOGGER = LoggerFactory.getLogger("Metality/LegacyIrisLoader");

    private static final Map<String, Integer> GBUFFER_SLOTS = Map.ofEntries(
            Map.entry("gbuffers_basic", LegacyIrisRuntimePack.SLOT_BASIC),
            Map.entry("gbuffers_skybasic", LegacyIrisRuntimePack.SLOT_SKYBASIC),
            Map.entry("gbuffers_skytextured", LegacyIrisRuntimePack.SLOT_SKYTEXTURED),
            Map.entry("gbuffers_clouds", LegacyIrisRuntimePack.SLOT_CLOUDS),
            Map.entry("gbuffers_terrain", LegacyIrisRuntimePack.SLOT_TERRAIN),
            Map.entry("gbuffers_textured", LegacyIrisRuntimePack.SLOT_TEXTURED),
            Map.entry("gbuffers_textured_lit", LegacyIrisRuntimePack.SLOT_TEXTURED_LIT),
            Map.entry("gbuffers_entities", LegacyIrisRuntimePack.SLOT_ENTITIES),
            Map.entry("gbuffers_block", LegacyIrisRuntimePack.SLOT_BLOCK),
            Map.entry("gbuffers_hand", LegacyIrisRuntimePack.SLOT_HAND),
            Map.entry("gbuffers_water", LegacyIrisRuntimePack.SLOT_WATER),
            Map.entry("gbuffers_weather", LegacyIrisRuntimePack.SLOT_WEATHER),
            Map.entry("gbuffers_spidereyes", LegacyIrisRuntimePack.SLOT_SPIDEREYES),
            Map.entry("gbuffers_armor_glint", LegacyIrisRuntimePack.SLOT_ARMOR_GLINT),
            Map.entry("gbuffers_beaconbeam", LegacyIrisRuntimePack.SLOT_BEACONBEAM),
            Map.entry("gbuffers_damagedblock", LegacyIrisRuntimePack.SLOT_DAMAGEDBLOCK),
            Map.entry("gbuffers_line", LegacyIrisRuntimePack.SLOT_LINE),
            Map.entry("gbuffers_terrain_solid", LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID),
            Map.entry("gbuffers_terrain_cutout", LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT),
            Map.entry("gbuffers_entities_glowing", LegacyIrisRuntimePack.SLOT_ENTITIES_GLOW),
            Map.entry("gbuffers_entities_translucent", LegacyIrisRuntimePack.SLOT_ENTITIES_TRANS),
            Map.entry("gbuffers_block_translucent", LegacyIrisRuntimePack.SLOT_BLOCK_TRANS)
    );

    private static final String DEFAULT_FULLSCREEN_VSH = """
            #version 120
            varying vec2 texcoord;
            void main() {
                gl_Position = ftransform();
                texcoord = (gl_TextureMatrix[0] * gl_MultiTexCoord0).xy;
            }
            """;

    private static final String DEFAULT_GBUFFER_VSH = """
            #version 120
            varying vec2 texcoord;
            varying vec2 lmcoord;
            varying vec4 glcolor;
            void main() {
                gl_Position = ftransform();
                texcoord = gl_MultiTexCoord0.xy;
                lmcoord = gl_MultiTexCoord1.xy;
                glcolor = gl_Color;
            }
            """;

    public record LoadedLegacyPack(
            ActivePackInfo info,
            List<ShaderPackOption> options,
            List<ShaderPackProfile> profiles,
            ComposerParams composerParams,
            List<Long> compiledLibraryHandles,
            LegacyIrisRuntimePack runtimePack
    ) {
        public LoadedLegacyPack(
                ActivePackInfo info,
                List<ShaderPackOption> options,
                List<ShaderPackProfile> profiles,
                ComposerParams composerParams,
                List<Long> compiledLibraryHandles
        ) {
            this(info, options, profiles, composerParams, compiledLibraryHandles, null);
        }
    }

    private record ProgramPassSpec(
            String name,
            int stageKind,
            int gbufferSlot,
            PassKind passKind,
            String vertexPath,
            String fragmentPath
    ) {}

    private record PreparedPass(
            ProgramPassSpec spec,
            LegacyGlslPreprocessor.VaryingLocationTable varyings,
            PreprocessResult vsSolid,
            PreprocessResult fsSolid,
            PreprocessResult vsCutout,
            PreprocessResult fsCutout
    ) {}

    private LegacyIrisPackLoader() {}

    public static LoadedLegacyPack load(
            MetalGpuDevice gpuDevice,
            Path packRootOrZip,
            int width,
            int height,
            float internalScale,
            Map<String, String> optionOverrides
    ) {
        try (ShaderPackArchive archive = ShaderPackArchive.open(packRootOrZip)) {
            IrisPropertiesAndOptionParser.ParsedMetadata meta =
                    IrisPropertiesAndOptionParser.parse(archive, optionOverrides);
            IrisPropertiesAndOptionParser.IrisPackConfig packConfig = meta.packConfig();
            IrisExpressionEvaluator exprEval = new IrisExpressionEvaluator(packConfig.customExpressions());

            int renderW = Math.max(1, Math.round(width * internalScale));
            int renderH = Math.max(1, Math.round(height * internalScale));

            List<ProgramPassSpec> discoveredPasses = discoverOrderedPasses(archive, packConfig);
            List<Long> compiledHandles = new ArrayList<>();
            List<String> passErrors = new ArrayList<>();
            MetalityFFM ffm = gpuDevice.ffm();

            // Check both MetalGpuDevice-registered SPI and ServiceLoader SPI
            Optional<GlslSpirvTranspilerSpi> spiOpt = gpuDevice.glslTranspilerSpi()
                    .or(() -> ServiceLoader.load(GlslSpirvTranspilerSpi.class).findFirst());

            // Phase A: Preprocess all passes & merge active directives across the pack
            Map<Integer, String> mergedColortexFormats = new LinkedHashMap<>();
            Map<Integer, Boolean> mergedColortexClear = new LinkedHashMap<>();
            Map<Integer, float[]> mergedColortexClearColors = new LinkedHashMap<>();
            Map<Integer, Boolean> mergedColortexMipmaps = new LinkedHashMap<>();
            int shadowRes = 2048;
            float shadowDist = 128.0f;
            float shadowBias = 0.85f;
            float sunPathRot = -40.0f;

            boolean hasDeferredPass = discoveredPasses.stream()
                    .anyMatch(p -> p.stageKind == MetalityFFM.IRIS_STAGE_DEFERRED);

            List<PreparedPass> preparedPasses = new ArrayList<>(discoveredPasses.size());
            for (ProgramPassSpec spec : discoveredPasses) {
                boolean isShadow = spec.stageKind == MetalityFFM.IRIS_STAGE_SHADOW;
                boolean isGbuf = spec.stageKind == MetalityFFM.IRIS_STAGE_GBUFFER;
                float alphaRef = isShadow
                        ? Math.max(0.05f, resolveAlphaThreshold(packConfig, "shadow"))
                        : resolveAlphaThreshold(packConfig, spec.name);
                String progDefine = programDefineFor(spec.name);
                boolean isTerrainOrWater = isTerrainOrAlphaTestedGbuffer(spec.name, spec.gbufferSlot);

                var varyings = new LegacyGlslPreprocessor.VaryingLocationTable();
                String vsInput = spec.vertexPath != null ? spec.vertexPath
                        : syntheticVshPath(spec.passKind != PassKind.FULLSCREEN);

                PreprocessResult vsSolid = preprocessStage(
                        archive, spec.vertexPath,
                        spec.passKind != PassKind.FULLSCREEN ? DEFAULT_GBUFFER_VSH : DEFAULT_FULLSCREEN_VSH,
                        ShaderStage.VERTEX, meta, exprEval, progDefine, spec.passKind,
                        (isShadow || (isTerrainOrWater && spec.gbufferSlot != LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT)),
                        isShadow ? -1.0f : alphaRef, varyings,
                        spec.passKind != PassKind.FULLSCREEN ? vsInput : "<builtin_fullscreen_vsh>"
                );
                PreprocessResult fsSolid = LegacyGlslPreprocessor.preprocess(
                        archive, spec.fragmentPath, ShaderStage.FRAGMENT,
                        meta.effectiveDefines(), meta.optionKinds(), exprEval,
                        progDefine, spec.passKind,
                        (isShadow || (isTerrainOrWater && spec.gbufferSlot != LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT)),
                        isShadow ? -1.0f : alphaRef, varyings
                );

                for (PreprocessResult r : List.of(vsSolid, fsSolid)) {
                    if (r == null || r.directives() == null) continue;
                    ExtractedDirectives d = r.directives();
                    mergedColortexFormats.putAll(d.colortexFormats());
                    mergedColortexClear.putAll(d.colortexClear());
                    mergedColortexClearColors.putAll(d.colortexClearColors());
                    mergedColortexMipmaps.putAll(d.colortexMipmaps());
                    if (d.shadowMapResolution() != null) shadowRes = d.shadowMapResolution();
                    if (d.shadowDistance() != null) shadowDist = d.shadowDistance();
                    if (d.shadowMapBias() != null) shadowBias = d.shadowMapBias();
                    if (d.sunPathRotation() != null) sunPathRot = d.sunPathRotation();
                }

                PreprocessResult vsCutout = null;
                PreprocessResult fsCutout = null;
                if ((isShadow || (isTerrainOrWater && (fsSolid.usesDiscard() || alphaRef >= 0.0f)
                        && spec.gbufferSlot != LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID
                        && spec.gbufferSlot != LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT))) {
                    var cutoutVars = new LegacyGlslPreprocessor.VaryingLocationTable();
                    vsCutout = preprocessStage(
                            archive, spec.vertexPath, DEFAULT_GBUFFER_VSH,
                            ShaderStage.VERTEX, meta, exprEval, progDefine, spec.passKind,
                            false, alphaRef, cutoutVars, "<builtin_gbuf_vsh>"
                    );
                    fsCutout = LegacyGlslPreprocessor.preprocess(
                            archive, spec.fragmentPath, ShaderStage.FRAGMENT,
                            meta.effectiveDefines(), meta.optionKinds(), exprEval,
                            progDefine, spec.passKind, false, alphaRef, cutoutVars
                    );
                }

                preparedPasses.add(new PreparedPass(spec, varyings, vsSolid, fsSolid, vsCutout, fsCutout));
            }

            // Phase B: Build TBDR RenderGraph (for telemetry + ActivePackInfo metrics)
            MemorySegment graph = ffm.graphCreate();
            int compiledGbuf = 0;
            int compiledDef = 0;
            int compiledComp = 0;
            int compiledFinal = 0;
            int compiledShadow = 0;
            int failedCount = 0;
            int inlinedSamplersTotal = 0;
            int relaxedFp16Total = 0;
            MemorySegment irisPackHandle = MemorySegment.NULL;

            try {
                int shadowtexId = ffm.graphDeclareTexture(graph, "shadowtex0", MetalityFFM.FORMAT_DEPTH32_FLOAT, shadowRes, shadowRes, true);
                int depthtexId = ffm.graphDeclareTexture(graph, "depthtex0", MetalityFFM.FORMAT_DEPTH32_FLOAT, renderW, renderH, false);
                Map<Integer, Integer> colortexIds = new LinkedHashMap<>();
                colortexIds.put(0, ffm.graphDeclareTexture(graph, "colortex0", MetalityFFM.FORMAT_RGBA16_FLOAT, renderW, renderH, false));
                Set<Integer> writtenColortexes = new LinkedHashSet<>();

                for (PreparedPass pp : preparedPasses) {
                    if (pp.spec.stageKind == MetalityFFM.IRIS_STAGE_SHADOW) {
                        ffm.graphAddPass(graph, "shadow", new int[0], false, new int[]{shadowtexId});
                        continue;
                    }
                    boolean isGbuf = pp.spec.stageKind == MetalityFFM.IRIS_STAGE_GBUFFER;
                    Set<Integer> reads = new LinkedHashSet<>();
                    if (!isGbuf) {
                        for (int rc : pp.fsSolid.readColortexIndices()) {
                            if (writtenColortexes.contains(rc) && colortexIds.containsKey(rc)) {
                                reads.add(colortexIds.get(rc));
                            }
                        }
                        if (reads.isEmpty()) reads.add(colortexIds.get(0));
                        if (pp.fsSolid.readsDepth()) reads.add(depthtexId);
                    }
                    int[] rts = effectiveRenderTargets(pp.spec, pp.fsSolid.renderTargets(), hasDeferredPass);
                    List<Integer> writes = new ArrayList<>(rts.length + 1);
                    for (int rt : rts) {
                        writtenColortexes.add(rt);
                        writes.add(colortexIds.computeIfAbsent(rt, id -> ffm.graphDeclareTexture(
                                graph, "colortex" + id, MetalityFFM.FORMAT_RGBA16_FLOAT, renderW, renderH, false
                        )));
                    }
                    if (isGbuf) writes.add(depthtexId);
                    ffm.graphAddPass(
                            graph, pp.spec.name,
                            reads.stream().mapToInt(Integer::intValue).toArray(),
                            !isGbuf && ("final".equals(pp.spec.name) || pp.fsSolid.samplesNeighbors()),
                            writes.stream().mapToInt(Integer::intValue).toArray()
                    );
                }

                // Phase C: Create native Metal Multi-Pass Iris Runtime & compile PSOs when SPI is available
                if (spiOpt.isPresent()) {
                    GlslSpirvTranspilerSpi spi = spiOpt.get();
                    irisPackHandle = ffm.irisPackCreate(
                            gpuDevice.nativeContext(),
                            renderW, renderH,
                            shadowRes, shadowDist, shadowBias, sunPathRot
                    );

                    if (irisPackHandle != null && !irisPackHandle.equals(MemorySegment.NULL)) {
                        configureColortexBuffers(
                                ffm, irisPackHandle, packConfig,
                                mergedColortexFormats, mergedColortexClear,
                                mergedColortexClearColors, mergedColortexMipmaps
                        );
                        Set<String> uploadedStageTexKeys = uploadCustomPackTextures(gpuDevice, ffm, irisPackHandle, archive, packConfig);

                        for (PreparedPass pp : preparedPasses) {
                            ProgramPassSpec spec = pp.spec;
                            boolean isShadow = spec.stageKind == MetalityFFM.IRIS_STAGE_SHADOW;
                            boolean isGbuf = spec.stageKind == MetalityFFM.IRIS_STAGE_GBUFFER;
                            int[] rts = effectiveRenderTargets(spec, pp.fsSolid.renderTargets(), hasDeferredPass);
                            int[] blendModes = buildBlendModes(packConfig, spec, rts);
                            int disabledMask = buildDisabledBlendMask(packConfig, spec.name, rts);
                            float vpScale = resolveProgramScale(packConfig, spec.name);
                            float alphaRef = resolveAlphaThreshold(packConfig, spec.name);
                            boolean flipTargets = !isGbuf && !isShadow && spec.stageKind != MetalityFFM.IRIS_STAGE_FINAL;
                            int flipMask = buildFlipTargetMask(packConfig, spec.name, rts, flipTargets);

                            // If gbuffers_* uses discard/alphaRef and isn't explicitly _solid, keep discard active when not terrain_solid
                            boolean useSolidHsr = isShadow
                                    || (spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID)
                                    || (isGbuf && pp.fsCutout != null)
                                    || (!isGbuf && !pp.fsSolid.usesDiscard());

                            PassCompileStats st = compileAndRegisterPass(
                                    gpuDevice, ffm, irisPackHandle, spi,
                                    spec.stageKind,
                                    spec.name,
                                    useSolidHsr && (isGbuf || isShadow) ? (spec.name + "_solid") : spec.name,
                                    spec.gbufferSlot,
                                    pp.vsSolid, pp.fsSolid,
                                    rts, blendModes, disabledMask, vpScale, isShadow ? -1.0f : alphaRef,
                                    flipMask, useSolidHsr, uploadedStageTexKeys,
                                    compiledHandles, passErrors
                            );
                            if (st.success) {
                                inlinedSamplersTotal += st.inlinedSamplers;
                                relaxedFp16Total += st.relaxedFp16Decorations;
                                switch (spec.stageKind) {
                                    case MetalityFFM.IRIS_STAGE_SHADOW -> ++compiledShadow;
                                    case MetalityFFM.IRIS_STAGE_GBUFFER -> ++compiledGbuf;
                                    case MetalityFFM.IRIS_STAGE_DEFERRED -> ++compiledDef;
                                    case MetalityFFM.IRIS_STAGE_COMPOSITE -> ++compiledComp;
                                    case MetalityFFM.IRIS_STAGE_FINAL -> ++compiledFinal;
                                }
                            } else {
                                ++failedCount;
                            }

                            if (pp.fsCutout != null && pp.vsCutout != null) {
                                int[] cutoutRts = effectiveRenderTargets(spec, pp.fsCutout.renderTargets(), hasDeferredPass);
                                int[] cutoutBlends = buildBlendModes(packConfig, spec, cutoutRts);
                                float cutAlpha = alphaRef >= 0.0f ? alphaRef : (isShadow ? 0.1f : 0.1f);
                                PassCompileStats stCut = compileAndRegisterPass(
                                        gpuDevice, ffm, irisPackHandle, spi,
                                        spec.stageKind,
                                        spec.name,
                                        spec.name + "_cutout",
                                        spec.gbufferSlot,
                                        pp.vsCutout, pp.fsCutout,
                                        cutoutRts, cutoutBlends, disabledMask, vpScale, cutAlpha,
                                        0, false, uploadedStageTexKeys,
                                        compiledHandles, passErrors
                                );
                                if (stCut.success) {
                                    inlinedSamplersTotal += stCut.inlinedSamplers;
                                    relaxedFp16Total += stCut.relaxedFp16Decorations;
                                    if (isShadow) ++compiledShadow;
                                    else ++compiledGbuf;
                                } else {
                                    ++failedCount;
                                }
                            }
                        }
                        gpuDevice.flushPipelineCache();
                    }
                }

                int totalCompiledPsos = compiledGbuf + compiledDef + compiledComp + compiledFinal + compiledShadow;
                LegacyIrisRuntimePack runtimePack = (irisPackHandle != null && !irisPackHandle.equals(MemorySegment.NULL))
                        ? new LegacyIrisRuntimePack(
                                gpuDevice, irisPackHandle, packConfig, exprEval, compiledHandles,
                                shadowRes, shadowDist, shadowBias, sunPathRot,
                                compiledGbuf, compiledDef, compiledComp, compiledFinal, compiledShadow,
                                failedCount, inlinedSamplersTotal, relaxedFp16Total, passErrors
                        )
                        : null;

                LOGGER.info(
                        "Loaded legacy Iris pack '{}': passes={} (shadow={}, gbuf={}, def={}, comp={}, final={}, failed={}), inlinedSamplers={}, fp16Ops={}",
                        archive.packDisplayName(), totalCompiledPsos,
                        compiledShadow, compiledGbuf, compiledDef, compiledComp, compiledFinal, failedCount,
                        inlinedSamplersTotal, relaxedFp16Total
                );
                if (!passErrors.isEmpty()) {
                    for (int i = 0; i < Math.min(8, passErrors.size()); ++i) {
                        LOGGER.warn("Legacy Iris pass diagnostic: {}", passErrors.get(i));
                    }
                }

                MetalityFFM.GraphPlanStats stats = ffm.graphCompileTbdr(graph);
                LOGGER.info(
                        "TBDR graph '{}' passes={} groups={} memoryless={}/{} savedDram={}B",
                        archive.packDisplayName(), stats.totalPasses(), stats.fusedEncoderGroups(),
                        stats.memorylessTextures(), stats.totalTextures(), stats.savedDramBytesPerFrame()
                );
                ComposerParams composerParams = deriveComposerParams(meta.effectiveDefines());
                boolean shadowEnabled = !"0".equals(meta.effectiveDefines().getOrDefault("SHADOW_QUALITY", "1"))
                        && !"false".equalsIgnoreCase(meta.effectiveDefines().getOrDefault("SHADOW", "true"));

                ActivePackInfo info = new ActivePackInfo(
                        archive.packDisplayName(),
                        stats.totalPasses(),
                        stats.fusedEncoderGroups(),
                        stats.memorylessTextures(),
                        stats.totalTextures(),
                        totalCompiledPsos,
                        stats.savedDramBytesPerFrame(),
                        gpuDevice.publicCapabilities().hardwareRayTracing() && shadowEnabled,
                        false,
                        ShaderPackFormat.LEGACY_IRIS_GLSL
                );
                return new LoadedLegacyPack(
                        info, meta.options(), meta.profiles(), composerParams, compiledHandles, runtimePack
                );
            } finally {
                ffm.graphDestroy(graph);
            }
        } catch (IOException e) {
            throw new RuntimeException("Failed to load legacy Iris shader pack: " + packRootOrZip, e);
        }
    }

    private record PassCompileStats(boolean success, int inlinedSamplers, int relaxedFp16Decorations) {}

    private static PassCompileStats compileAndRegisterPass(
            MetalGpuDevice gpuDevice,
            MetalityFFM ffm,
            MemorySegment irisPackHandle,
            GlslSpirvTranspilerSpi spi,
            int stageKind,
            String baseProgName,
            String label,
            int gbufferSlot,
            PreprocessResult vsPre,
            PreprocessResult fsPre,
            int[] renderTargets,
            int[] blendModes,
            int disabledBlendMask,
            float viewportScale,
            float alphaTestRef,
            int flipTargetMask,
            boolean solidHsr,
            Set<String> uploadedStageTexKeys,
            List<Long> outLibHandles,
            List<String> outErrors
    ) {
        try {
            var vertMsl = spi.transpileLegacyGlslToMsl(label + "_vs", ShaderStage.VERTEX, vsPre.preprocessedGlsl(), false, false);
            var fragMsl = spi.transpileLegacyGlslToMsl(label + "_fs", ShaderStage.FRAGMENT, fsPre.preprocessedGlsl(), solidHsr, false);

            long vLib = gpuDevice.compileMslLibrary(label + "_vs", vertMsl.mslSource(), true);
            outLibHandles.add(vLib);
            long fLib = gpuDevice.compileMslLibrary(label + "_fs", fragMsl.mslSource(), true);
            outLibHandles.add(fLib);

            List<IrisSamplerBinding> samplers = mergeStageSamplers(
                    stageKind, baseProgName, vsPre.samplerBindings(), fsPre.samplerBindings(), uploadedStageTexKeys
            );
            String regErr = ffm.irisPackRegisterPass(
                    gpuDevice.nativeContext(), irisPackHandle,
                    stageKind, label, gbufferSlot, vLib, fLib,
                    renderTargets, blendModes, disabledBlendMask,
                    viewportScale, alphaTestRef, samplers, flipTargetMask, solidHsr
            );
            if (regErr != null) {
                outErrors.add(label + ": " + regErr);
                return new PassCompileStats(false, 0, 0);
            }
            return new PassCompileStats(
                    true,
                    vertMsl.inlinedSamplers() + fragMsl.inlinedSamplers(),
                    vertMsl.relaxedFp16Decorations() + fragMsl.relaxedFp16Decorations()
            );
        } catch (Throwable ex) {
            outErrors.add(label + ": " + ex.getMessage());
            return new PassCompileStats(false, 0, 0);
        }
    }

    private static List<IrisSamplerBinding> mergeStageSamplers(
            int stageKind,
            String baseProgName,
            List<SamplerBindingSpec> vsSamplers,
            List<SamplerBindingSpec> fsSamplers,
            Set<String> uploadedStageTexKeys
    ) {
        List<IrisSamplerBinding> out = new ArrayList<>();
        if (vsSamplers != null) {
            for (SamplerBindingSpec s : vsSamplers) {
                int flags = (s.isShadowCompare() ? 1 : 0) | 2; // bit 1: vertex stage
                out.add(toBinding(stageKind, baseProgName, s, flags, uploadedStageTexKeys));
            }
        }
        if (fsSamplers != null) {
            for (SamplerBindingSpec s : fsSamplers) {
                int flags = (s.isShadowCompare() ? 1 : 0) | 4; // bit 2: fragment stage
                out.add(toBinding(stageKind, baseProgName, s, flags, uploadedStageTexKeys));
            }
        }
        return out;
    }

    private static IrisSamplerBinding toBinding(
            int stageKind,
            String baseProgName,
            SamplerBindingSpec s,
            int flags,
            Set<String> uploadedStageTexKeys
    ) {
        String n = s.canonicalName();
        if (uploadedStageTexKeys != null && !uploadedStageTexKeys.isEmpty()) {
            String overrideKey = resolveStageTextureOverride(stageKind, baseProgName, n, uploadedStageTexKeys);
            if (overrideKey != null) {
                return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_CUSTOM, 0, flags, overrideKey);
            }
        }
        if (n.startsWith("colortex")) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_COLORTEX, parseTrailingInt(n, "colortex", 0), flags, null);
        }
        if (n.startsWith("depthtex")) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_DEPTHTEX, parseTrailingInt(n, "depthtex", 0), flags, null);
        }
        if (n.startsWith("shadowtex")) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_SHADOWTEX, parseTrailingInt(n, "shadowtex", 0), flags, null);
        }
        if (n.startsWith("shadowcolor")) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_SHADOWCOLOR, parseTrailingInt(n, "shadowcolor", 0), flags, null);
        }
        if ("noisetex".equals(n)) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_NOISETEX, 0, flags, null);
        }
        if ("gtexture".equals(n)) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_GTEXTURE, 0, flags, null);
        }
        if ("lightmap".equals(n)) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_LIGHTMAP, 0, flags, null);
        }
        if ("normals".equals(n)) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_OVERLAY, 0, flags, null);
        }
        if ("specular".equals(n)) {
            return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_SPECULAR, 0, flags, null);
        }
        return new IrisSamplerBinding(s.slot(), MetalityFFM.IRIS_SAMP_CUSTOM, 0, flags, n);
    }

    private static int parseTrailingInt(String s, String prefix, int def) {
        if (s.length() <= prefix.length()) return def;
        try {
            return Integer.parseInt(s.substring(prefix.length()));
        } catch (NumberFormatException e) {
            return def;
        }
    }

    private static PreprocessResult preprocessStage(
            ShaderPackArchive archive,
            String pathOrNull,
            String syntheticSource,
            ShaderStage stage,
            IrisPropertiesAndOptionParser.ParsedMetadata meta,
            IrisExpressionEvaluator exprEval,
            String progDefine,
            PassKind passKind,
            boolean stripDiscardForSolidHsr,
            float alphaRef,
            LegacyGlslPreprocessor.VaryingLocationTable varyings,
            String syntheticLabel
    ) {
        if (pathOrNull != null) {
            return LegacyGlslPreprocessor.preprocess(
                    archive, pathOrNull, stage,
                    meta.effectiveDefines(), meta.optionKinds(), exprEval,
                    progDefine, passKind, stripDiscardForSolidHsr, alphaRef, varyings
            );
        }
        // Fallback when pack omits .vsh: preprocess inline source using a synthetic in-memory overlay?
        // Actually preprocess directly via IrisGlslPreprocessorEvaluator helper or temp wrapper?
        // Wait: LegacyGlslPreprocessor has no raw-String overload; use ShaderPackArchive or generate minimal GLSL?
        // Better: check syntheticSource — wait, let's check if archive has anything; if not, preprocess via a tiny synthetic entry!
        return LegacyGlslPreprocessor.preprocessSource(
                archive, syntheticLabel, syntheticSource, stage,
                meta.effectiveDefines(), meta.optionKinds(), exprEval,
                progDefine, passKind, stripDiscardForSolidHsr, alphaRef, varyings
        );
    }

    private static void configureColortexBuffers(
            MetalityFFM ffm,
            MemorySegment pack,
            IrisPropertiesAndOptionParser.IrisPackConfig cfg,
            Map<Integer, String> formats,
            Map<Integer, Boolean> clears,
            Map<Integer, float[]> clearColors,
            Map<Integer, Boolean> mipmaps
    ) {
        Set<Integer> indices = new LinkedHashSet<>();
        for (int i = 0; i < 8; ++i) indices.add(i);
        indices.addAll(formats.keySet());
        indices.addAll(cfg.colortexSizes().keySet());
        indices.addAll(clears.keySet());
        indices.addAll(mipmaps.keySet());

        for (int idx : indices) {
            if (idx < 0 || idx >= 20) continue;
            String fmtName = formats.get(idx);
            int metalFmt = mapIrisColortexFormat(fmtName, idx);
            var sizeSpec = cfg.colortexSizes().get(idx);
            float sx = sizeSpec != null ? sizeSpec.widthOrScale() : 1.0f;
            float sy = sizeSpec != null ? sizeSpec.heightOrScale() : 1.0f;
            boolean isFixed = sizeSpec != null && sizeSpec.isFixed();
            boolean clr = clears.getOrDefault(idx, Boolean.TRUE);
            float[] clrColor = clearColors.get(idx);
            boolean mip = mipmaps.getOrDefault(idx, Boolean.FALSE);
            boolean flip = idx <= 7 || isFlippedInAnyProgram(cfg, idx);
            ffm.irisPackConfigureColortex(pack, idx, metalFmt, sx, sy, isFixed, clr, clrColor, mip, flip);
        }
    }

    private static boolean isFlippedInAnyProgram(IrisPropertiesAndOptionParser.IrisPackConfig cfg, int colortexIdx) {
        for (Map<Integer, Boolean> m : cfg.bufferFlips().values()) {
            if (Boolean.TRUE.equals(m.get(colortexIdx))) {
                return true;
            }
        }
        return false;
    }

    private static int mapIrisColortexFormat(String glslFmt, int index) {
        if (glslFmt == null || glslFmt.isBlank()) {
            return (index == 0) ? MetalityFFM.FORMAT_RGBA16_FLOAT : MetalityFFM.FORMAT_RGBA8_UNORM;
        }
        return switch (glslFmt.trim().toUpperCase(Locale.ROOT)) {
            case "RGBA16F", "RGB16F", "RGBA16", "RGB16" -> MetalityFFM.FORMAT_RGBA16_FLOAT;
            case "RGBA32F", "RGB32F" -> MetalityFFM.FORMAT_RGBA32_FLOAT;
            case "R11F_G11F_B10F" -> MetalityFFM.FORMAT_RG11B10_FLOAT;
            case "RGB10_A2", "RGB10" -> MetalityFFM.FORMAT_RGB10A2_UNORM;
            case "RG16F", "RG16" -> MetalityFFM.FORMAT_RG16_FLOAT;
            case "R16F", "R16" -> MetalityFFM.FORMAT_R16_FLOAT;
            case "R32F" -> MetalityFFM.FORMAT_R32_FLOAT;
            case "R32I" -> MetalityFFM.FORMAT_R32_SINT;
            case "RGBA16I" -> MetalityFFM.FORMAT_RGBA16_SINT;
            case "RGBA8_SNORM", "RGB8_SNORM" -> MetalityFFM.FORMAT_RGBA8_SNORM;
            case "RG8" -> MetalityFFM.FORMAT_RG8_UNORM;
            case "R8" -> MetalityFFM.FORMAT_R8_UNORM;
            case "R8I" -> MetalityFFM.FORMAT_R8_SINT;
            default -> MetalityFFM.FORMAT_RGBA8_UNORM;
        };
    }

    private static Set<String> uploadCustomPackTextures(
            MetalGpuDevice gpuDevice,
            MetalityFFM ffm,
            MemorySegment pack,
            ShaderPackArchive archive,
            IrisPropertiesAndOptionParser.IrisPackConfig cfg
    ) {
        Set<String> stageKeys = new LinkedHashSet<>();
        if (cfg.noiseTexturePath() != null) {
            tryUploadPng(gpuDevice, ffm, pack, archive, "noisetex", cfg.noiseTexturePath(), true, true);
        }
        for (var e : cfg.customTextures().entrySet()) {
            tryUploadPng(gpuDevice, ffm, pack, archive, e.getKey(), e.getValue(), true, true);
        }
        for (var e : cfg.stageTextureBindings().entrySet()) {
            // Keys like "deferred.colortex3", "gbuffers.gaux4", "composite.colortex6", or "global.texName"
            String key = e.getKey();
            int dot = key.indexOf('.');
            if (dot > 0 && dot < key.length() - 1) {
                String stage = key.substring(0, dot).trim().toLowerCase(Locale.ROOT);
                String rawSampler = key.substring(dot + 1).trim();
                String canon = canonicalSamplerName(rawSampler);
                if ("global".equals(stage)) {
                    tryUploadPng(gpuDevice, ffm, pack, archive, canon, e.getValue(), true, true);
                } else {
                    String stageKey = "stage:" + stage + ":" + canon;
                    if (tryUploadPng(gpuDevice, ffm, pack, archive, stageKey, e.getValue(), true, true)) {
                        stageKeys.add(stageKey);
                    }
                }
            }
        }
        return stageKeys;
    }

    private static String resolveStageTextureOverride(
            int stageKind,
            String baseProgName,
            String canonicalSampler,
            Set<String> uploadedStageKeys
    ) {
        if (baseProgName != null) {
            String exact = "stage:" + baseProgName.toLowerCase(Locale.ROOT) + ":" + canonicalSampler;
            if (uploadedStageKeys.contains(exact)) return exact;
        }
        String[] candidates = switch (stageKind) {
            case MetalityFFM.IRIS_STAGE_SHADOW -> new String[]{"shadow", "gbuffers"};
            case MetalityFFM.IRIS_STAGE_GBUFFER -> new String[]{"gbuffers"};
            case MetalityFFM.IRIS_STAGE_DEFERRED -> new String[]{"deferred"};
            case MetalityFFM.IRIS_STAGE_FINAL -> new String[]{"final", "composite"};
            default -> new String[]{"composite"};
        };
        for (String st : candidates) {
            String k = "stage:" + st + ":" + canonicalSampler;
            if (uploadedStageKeys.contains(k)) {
                return k;
            }
        }
        return null;
    }

    private static String canonicalSamplerName(String rawName) {
        return switch (rawName) {
            case "tex", "texture", "gtexture" -> "gtexture";
            case "gcolor" -> "colortex0";
            case "gdepth" -> "colortex1";
            case "gnormal" -> "colortex2";
            case "composite" -> "colortex3";
            case "gaux1" -> "colortex4";
            case "gaux2" -> "colortex5";
            case "gaux3" -> "colortex6";
            case "gaux4" -> "colortex7";
            case "depthtex" -> "depthtex0";
            case "shadow" -> "shadowtex0";
            case "watershadow" -> "shadowtex1";
            case "shadowcolor" -> "shadowcolor0";
            default -> rawName;
        };
    }

    private static int buildFlipTargetMask(
            IrisPropertiesAndOptionParser.IrisPackConfig cfg,
            String progName,
            int[] rts,
            boolean defaultFlip
    ) {
        if (!defaultFlip || rts == null) return 0;
        Map<Integer, Boolean> progFlips = cfg.bufferFlips().get(progName);
        if (progFlips == null) progFlips = cfg.bufferFlips().get("world0/" + progName);
        int mask = 0;
        for (int i = 0; i < rts.length && i < 8; ++i) {
            Boolean explicit = progFlips != null ? progFlips.get(rts[i]) : null;
            if (explicit == null || explicit) {
                mask |= (1 << i);
            }
        }
        return mask;
    }

    private static boolean tryUploadPng(
            MetalGpuDevice gpuDevice,
            MetalityFFM ffm,
            MemorySegment pack,
            ShaderPackArchive archive,
            String name,
            String assetPath,
            boolean repeatWrap,
            boolean linearFilter
    ) {
        Optional<byte[]> bytesOpt = archive.readBytes(assetPath);
        if (bytesOpt.isEmpty()) {
            return false;
        }
        try {
            BufferedImage img = ImageIO.read(new ByteArrayInputStream(bytesOpt.get()));
            if (img == null) return false;
            int w = img.getWidth();
            int h = img.getHeight();
            int[] argb = img.getRGB(0, 0, w, h, null, 0, w);
            byte[] rgba = new byte[w * h * 4];
            for (int i = 0; i < argb.length; ++i) {
                int p = argb[i];
                int off = i * 4;
                rgba[off]     = (byte) ((p >>> 16) & 0xFF);
                rgba[off + 1] = (byte) ((p >>> 8) & 0xFF);
                rgba[off + 2] = (byte) (p & 0xFF);
                rgba[off + 3] = (byte) ((p >>> 24) & 0xFF);
            }
            return ffm.irisPackUploadCustomTexture(gpuDevice.nativeContext(), pack, name, w, h, rgba, repeatWrap, linearFilter);
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static List<ProgramPassSpec> discoverOrderedPasses(
            ShaderPackArchive archive,
            IrisPropertiesAndOptionParser.IrisPackConfig cfg
    ) {
        List<ProgramPassSpec> out = new ArrayList<>();

        findShaderFile(archive, "shadow.fsh").ifPresent(fsh -> {
            if (isProgramEnabled(cfg, "shadow")) {
                out.add(new ProgramPassSpec(
                        "shadow", MetalityFFM.IRIS_STAGE_SHADOW, -1, PassKind.SHADOW,
                        findShaderFile(archive, "shadow.vsh").orElse(null), fsh
                ));
            }
        });

        for (var entry : GBUFFER_SLOTS.entrySet()) {
            String prog = entry.getKey();
            int slot = entry.getValue();
            if (!isProgramEnabled(cfg, prog)) continue;
            Optional<String> fsh = findShaderFile(archive, prog + ".fsh");
            if (fsh.isPresent()) {
                PassKind kind = isTerrainOrAlphaTestedGbuffer(prog, slot)
                        ? PassKind.GBUFFER_TERRAIN
                        : PassKind.GBUFFER_GENERAL;
                out.add(new ProgramPassSpec(
                        prog, MetalityFFM.IRIS_STAGE_GBUFFER, slot, kind,
                        findShaderFile(archive, prog + ".vsh").orElse(null), fsh.get()
                ));
            }
        }

        addNumberedPasses(archive, cfg, "deferred", MetalityFFM.IRIS_STAGE_DEFERRED, out);
        addNumberedPasses(archive, cfg, "composite", MetalityFFM.IRIS_STAGE_COMPOSITE, out);

        if (isProgramEnabled(cfg, "final")) {
            findShaderFile(archive, "final.fsh").ifPresent(fsh -> out.add(new ProgramPassSpec(
                    "final", MetalityFFM.IRIS_STAGE_FINAL, -1, PassKind.FULLSCREEN,
                    findShaderFile(archive, "final.vsh").orElse(null), fsh
            )));
        }
        return out;
    }

    private static void addNumberedPasses(
            ShaderPackArchive archive,
            IrisPropertiesAndOptionParser.IrisPackConfig cfg,
            String baseName,
            int stageKind,
            List<ProgramPassSpec> out
    ) {
        for (int i = 0; i <= 99; ++i) {
            String prog = (i == 0) ? baseName : (baseName + i);
            if (!isProgramEnabled(cfg, prog)) continue;
            Optional<String> fsh = findShaderFile(archive, prog + ".fsh");
            if (fsh.isPresent()) {
                out.add(new ProgramPassSpec(
                        prog, stageKind, -1, PassKind.FULLSCREEN,
                        findShaderFile(archive, prog + ".vsh").orElse(null), fsh.get()
                ));
            }
        }
    }

    private static boolean isProgramEnabled(IrisPropertiesAndOptionParser.IrisPackConfig cfg, String prog) {
        Boolean b = cfg.programEnabled().get(prog);
        if (b != null) return b;
        Boolean w0 = cfg.programEnabled().get("world0/" + prog);
        return w0 == null || w0;
    }

    private static boolean isTerrainOrAlphaTestedGbuffer(String progName, int slot) {
        return slot == LegacyIrisRuntimePack.SLOT_TERRAIN
                || slot == LegacyIrisRuntimePack.SLOT_TERRAIN_SOLID
                || slot == LegacyIrisRuntimePack.SLOT_TERRAIN_CUTOUT
                || slot == LegacyIrisRuntimePack.SLOT_WATER
                || slot == LegacyIrisRuntimePack.SLOT_BLOCK
                || slot == LegacyIrisRuntimePack.SLOT_DAMAGEDBLOCK
                || progName.contains("terrain") || progName.contains("water");
    }

    private static int[] effectiveRenderTargets(ProgramPassSpec spec, int[] parsedRts, boolean hasDeferredPass) {
        int[] rts = (parsedRts != null && parsedRts.length > 0) ? parsedRts : new int[]{0};
        if (hasDeferredPass && spec.stageKind == MetalityFFM.IRIS_STAGE_GBUFFER && rts.length == 1 && rts[0] == 0
                && (spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_TERRAIN
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_TEXTURED
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_ENTITIES)) {
            return new int[]{0, 1, 2};
        }
        return rts;
    }

    private static int[] buildBlendModes(
            IrisPropertiesAndOptionParser.IrisPackConfig cfg,
            ProgramPassSpec spec,
            int[] rts
    ) {
        Integer progBlend = cfg.programBlendModes().get(spec.name);
        if (progBlend == null) {
            progBlend = cfg.programBlendModes().get("world0/" + spec.name);
        }
        int defaultMode;
        if (progBlend != null) {
            defaultMode = progBlend;
        } else if (spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_WATER
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_WEATHER
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_CLOUDS
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_ENTITIES_TRANS
                || spec.gbufferSlot == LegacyIrisRuntimePack.SLOT_BLOCK_TRANS) {
            defaultMode = MetalityFFM.BLEND_ALPHA;
        } else {
            defaultMode = MetalityFFM.BLEND_OPAQUE;
        }
        int[] modes = new int[rts.length];
        Arrays.fill(modes, defaultMode);
        if (progBlend == null && defaultMode != MetalityFFM.BLEND_OPAQUE) {
            // Only blend RT 0 unless explicit per-program blend specified
            for (int i = 1; i < modes.length; ++i) {
                modes[i] = MetalityFFM.BLEND_OPAQUE;
            }
        }
        return modes;
    }

    private static int buildDisabledBlendMask(
            IrisPropertiesAndOptionParser.IrisPackConfig cfg,
            String progName,
            int[] rts
    ) {
        int mask = 0;
        boolean hasExplicitBlend = cfg.programBlendModes().containsKey(progName)
                || cfg.programBlendModes().containsKey("world0/" + progName);
        if (hasExplicitBlend) {
            mask |= 0x80000000;
        }
        Set<Integer> disabled = cfg.disabledColorBlendTargets().get(progName);
        if (disabled == null) disabled = cfg.disabledColorBlendTargets().get("world0/" + progName);
        if (disabled == null || disabled.isEmpty()) return mask;
        for (int i = 0; i < rts.length && i < 8; ++i) {
            if (disabled.contains(rts[i])) {
                mask |= (1 << i);
            }
        }
        return mask;
    }

    private static float resolveProgramScale(IrisPropertiesAndOptionParser.IrisPackConfig cfg, String progName) {
        Float sc = cfg.programScale().get(progName);
        if (sc == null) sc = cfg.programScale().get("world0/" + progName);
        return sc != null ? sc : 1.0f;
    }

    private static float resolveAlphaThreshold(IrisPropertiesAndOptionParser.IrisPackConfig cfg, String progName) {
        Float t = cfg.alphaTestThresholds().get(progName);
        if (t == null) t = cfg.alphaTestThresholds().get("world0/" + progName);
        if (t != null) return t;
        if ("gbuffers_terrain_solid".equals(progName)) return -1.0f;
        if ("gbuffers_terrain_cutout".equals(progName) || "gbuffers_terrain".equals(progName)
                || "gbuffers_textured".equals(progName) || "gbuffers_textured_lit".equals(progName)
                || "gbuffers_entities".equals(progName) || "gbuffers_block".equals(progName)
                || "gbuffers_water".equals(progName) || "gbuffers_weather".equals(progName)) {
            return 0.1f;
        }
        return -1.0f;
    }

    private static String programDefineFor(String progName) {
        return "PROGRAM_" + progName.toUpperCase(Locale.ROOT);
    }

    private static String syntheticVshPath(boolean gbuffer) {
        return gbuffer ? "shaders/__metality_builtin_gbuffer.vsh" : "shaders/__metality_builtin_fullscreen.vsh";
    }

    private static ComposerParams deriveComposerParams(Map<String, String> defs) {
        float bloomEnabled = parseFloatOrBool(defs.getOrDefault("BLOOM_ENABLED", defs.getOrDefault("BLOOM", "1")), 1.0f);
        float bloomStrength = parseFloatOrBool(defs.getOrDefault("BLOOM_STRENGTH", "0.42"), 0.42f) * bloomEnabled;
        float ssaoSamples = parseFloatOrBool(defs.getOrDefault("SSAO_SAMPLES", "8"), 8.0f);
        float ssaoStrength = Math.min(0.85f, ssaoSamples <= 0.0f ? 0.0f : 0.45f + ssaoSamples * 0.025f);
        float godrayQuality = parseFloatOrBool(defs.getOrDefault("GODRAY_QUALITY", defs.getOrDefault("LIGHTSHAFT_QUALI", "1")), 1.0f);
        float godrayStrength = godrayQuality <= 0.0f ? 0.0f : Math.min(0.95f, 0.55f + godrayQuality * 0.15f);
        float exposure = parseFloatOrBool(defs.getOrDefault("TONEMAP_EXPOSURE", "1.12"), 1.12f);
        return new ComposerParams(true, bloomStrength, ssaoStrength, godrayStrength, exposure, 0.0f, 0);
    }

    private static float parseFloatOrBool(String val, float fallback) {
        if (val == null) return fallback;
        String t = val.trim();
        if ("true".equalsIgnoreCase(t) || "on".equalsIgnoreCase(t)) return 1.0f;
        if ("false".equalsIgnoreCase(t) || "off".equalsIgnoreCase(t)) return 0.0f;
        try {
            return Float.parseFloat(t);
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    private static Optional<String> findShaderFile(ShaderPackArchive archive, String fileName) {
        String rootPath = "shaders/" + fileName;
        if (archive.exists(rootPath)) {
            return Optional.of(rootPath);
        }
        String world0Path = "shaders/world0/" + fileName;
        if (archive.exists(world0Path)) {
            return Optional.of(world0Path);
        }
        return Optional.empty();
    }
}
