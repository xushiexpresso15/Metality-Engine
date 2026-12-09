package dev.metality.mc263.bench;

import com.mojang.blaze3d.pipeline.RenderTarget;
import dev.metality.config.MetalitySettingsConfig;
import dev.metality.impl.DefaultMetalityEngine;
import dev.metality.mc263.renderpearl.MetalDeviceBackend;
import dev.metality.mc263.shader.Mc263ShaderRuntime;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import net.minecraft.client.CameraType;
import net.minecraft.client.CloudStatus;
import net.minecraft.client.GraphicsPreset;
import net.minecraft.client.InactivityFpsLimit;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Screenshot;
import net.minecraft.client.gui.screens.AccessibilityOnboardingScreen;
import net.minecraft.client.gui.screens.TitleScreen;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.server.IntegratedServer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.world.Difficulty;
import net.minecraft.world.level.GameType;
import net.minecraft.world.level.LevelSettings;
import net.minecraft.world.level.WorldDataConfiguration;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.LanternBlock;
import net.minecraft.world.level.block.RedstoneLampBlock;
import net.minecraft.world.level.block.StairBlock;
import net.minecraft.world.level.block.TrapDoorBlock;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Half;
import net.minecraft.world.level.gamerules.GameRules;
import net.minecraft.world.level.levelgen.Heightmap;
import net.minecraft.world.level.levelgen.WorldOptions;
import net.minecraft.world.level.levelgen.presets.WorldPresets;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Unattended real-Minecraft 26.3 benchmark sweep harness (enabled ONLY when {@code -Dmetality.autoBench=true}).
 * Enters a real Overworld save, builds a deterministic water + stained-glass + light + shadow showcase,
 * measures real FPS / CPU / GPU / RenderPearl / GC / per-pass timings across Vanilla, Dusk LOW/MEDIUM/HIGH/ULTRA,
 * Zenith HIGH, and 120Hz FIFO VSync, captures screenshots, writes summary log, and exits cleanly.
 */
public final class MetalityInGameBenchmark {

    private static final Logger LOGGER = LoggerFactory.getLogger("Metality/AutoBench");
    private static final String WORLD_NAME = "metality_bench";
    private static final String PHASE_TAG = System.getProperty("metality.benchPhase", "baseline");
    private static final boolean CAVE_BENCH_MODE = Boolean.getBoolean("metality.benchCave");
    private static final boolean REFL_BENCH_MODE = Boolean.getBoolean("metality.benchRefl");
    private static final boolean GLASS_BENCH_MODE = Boolean.getBoolean("metality.benchGlass");
    private static final boolean VISUAL_TOUR_MODE = Boolean.getBoolean("metality.benchVisualTour");
    private static final StageKind[] CAVE_STAGES = {
            StageKind.ZENITH_HIGH_STATIC,
            StageKind.DUSK_HIGH_STATIC
    };

    private record TourShot(
            String label,
            String packName,
            String profileName,
            boolean hwRt,
            long worldTime,
            CameraType cameraType,
            double relX,
            double relY,
            double relZ,
            float yaw,
            float pitch,
            boolean fixedWorldY
    ) {}

    private static final TourShot[] VISUAL_TOUR_SHOTS = {
            new TourShot("tour_dusk_1p_shadow", "meteor-dusk", "ULTRA", false, 2200L, CameraType.FIRST_PERSON, 2.5, 1.0, 0.5, 90.0f, 62.0f, false),
            new TourShot("tour_zenith_1p_shadow", "meteor-zenith", "ULTRA", true, 2200L, CameraType.FIRST_PERSON, 2.5, 1.0, 0.5, 90.0f, 62.0f, false),
            new TourShot("tour_dusk_3p_fly_shadow", "meteor-dusk", "ULTRA", false, 2200L, CameraType.THIRD_PERSON_BACK, 2.5, 6.0, 0.5, 90.0f, 58.0f, false),
            new TourShot("tour_dusk_indoor_hall", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, 20.5, 2.5, -4.5, -24.0f, 4.0f, false),
            new TourShot("tour_zenith_indoor_hall", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, 20.5, 2.5, -4.5, -24.0f, 4.0f, false),
            new TourShot("tour_dusk_outdoor_day", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, 5.5, 4.5, -7.5, 42.0f, 14.0f, false),
            new TourShot("tour_zenith_outdoor_day", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, 5.5, 4.5, -7.5, 42.0f, 14.0f, false),
            new TourShot("tour_dusk_sunset", "meteor-dusk", "ULTRA", false, 12550L, CameraType.FIRST_PERSON, 3.5, 2.8, 18.5, 90.0f, 6.0f, false),
            new TourShot("tour_zenith_sunset", "meteor-zenith", "ULTRA", true, 12550L, CameraType.FIRST_PERSON, 3.5, 2.8, 18.5, 90.0f, 6.0f, false),
            new TourShot("tour_dusk_night_lights", "meteor-dusk", "ULTRA", false, 18000L, CameraType.FIRST_PERSON, 6.5, 4.2, -7.5, 32.0f, 15.0f, false),
            new TourShot("tour_zenith_night_lights", "meteor-zenith", "ULTRA", true, 18000L, CameraType.FIRST_PERSON, 6.5, 4.2, -7.5, 32.0f, 15.0f, false),
            new TourShot("tour_dusk_cave", "meteor-dusk", "ULTRA", false, 6000L, CameraType.FIRST_PERSON, -8.5, 19.5, 0.5, -86.0f, 6.0f, true),
            new TourShot("tour_zenith_cave", "meteor-zenith", "ULTRA", true, 6000L, CameraType.FIRST_PERSON, -8.5, 19.5, 0.5, -86.0f, 6.0f, true),
            new TourShot("tour_dusk_overhang_bloom", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, -20.5, 3.2, 0.0, 90.0f, 2.0f, false),
            new TourShot("tour_dusk_refl_angleA", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, -26.0, 2.6, 8.2, -16.0f, 4.0f, false),
            new TourShot("tour_dusk_refl_angleB", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, -21.5, 2.6, 8.8, 16.0f, 4.0f, false),
            new TourShot("tour_zenith_overhang_bloom", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -20.5, 3.2, 0.0, 90.0f, 2.0f, false),
            new TourShot("tour_zenith_refl_angleA", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -26.0, 2.6, 8.2, -16.0f, 4.0f, false),
            new TourShot("tour_zenith_refl_angleB", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -21.5, 2.6, 8.8, 16.0f, 4.0f, false),
            new TourShot("tour_zenith_glass_floor_pillars", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -30.0, 11.0, 24.5, 18.0f, 12.0f, false),
            new TourShot("tour_zenith_glass_floor_far", "meteor-zenith", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -30.0, 11.0, 38.0, 0.0f, 10.0f, false),
            new TourShot("tour_dusk_glass_floor_pillars", "meteor-dusk", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -30.0, 11.0, 24.5, 18.0f, 12.0f, false),
            new TourShot("tour_dusk_glass_floor_far", "meteor-dusk", "ULTRA", true, 2600L, CameraType.FIRST_PERSON, -30.0, 11.0, 38.0, 0.0f, 10.0f, false),
            new TourShot("tour_zenith_3p_glass_player_refl", "meteor-zenith", "ULTRA", true, 2600L, CameraType.THIRD_PERSON_BACK, -30.0, 11.0, 42.0, 0.0f, 28.0f, false),
            new TourShot("tour_dusk_high_jump_shadow", "meteor-dusk", "ULTRA", false, 2600L, CameraType.THIRD_PERSON_BACK, -10.0, 32.0, -8.0, 35.0f, 52.0f, false),
            new TourShot("tour_dusk_glass_far_range", "meteor-dusk", "ULTRA", false, 2600L, CameraType.FIRST_PERSON, -30.0, 11.0, 26.0, 0.0f, 8.0f, false)
    };
    private static final int VISUAL_TOUR_WARMUP_FRAMES = 65;

    private static StageKind[] activeStages() {
        return (CAVE_BENCH_MODE || REFL_BENCH_MODE || GLASS_BENCH_MODE) ? CAVE_STAGES : StageKind.values();
    }

    private enum BenchState {
        INIT_WAIT_TITLE,
        LAUNCHING_WORLD,
        WAIT_IN_WORLD_CHUNKS,
        SETTLE_CHUNKS,
        NEXT_STAGE,
        STAGE_WARMUP,
        STAGE_MEASURE,
        STAGE_PASS_PROFILE,
        DONE
    }

    private enum StageKind {
        VANILLA_STATIC("Vanilla-Static", null, null, false, false, false, 180, false),
        DUSK_LOW_STATIC("Dusk-LOW-Static", "meteor-dusk", "LOW", false, false, false, 180, true),
        DUSK_LOW_MOVING("Dusk-LOW-Moving", "meteor-dusk", "LOW", true, false, false, 120, false),
        DUSK_MED_STATIC("Dusk-MEDIUM-Static", "meteor-dusk", "MEDIUM", false, false, false, 180, true),
        DUSK_MED_MOVING("Dusk-MEDIUM-Moving", "meteor-dusk", "MEDIUM", true, false, false, 120, false),
        DUSK_HIGH_STATIC("Dusk-HIGH-Static", "meteor-dusk", "HIGH", false, false, false, 180, true),
        DUSK_HIGH_MOVING("Dusk-HIGH-Moving", "meteor-dusk", "HIGH", true, false, false, 120, false),
        DUSK_ULTRA_STATIC("Dusk-ULTRA-Static", "meteor-dusk", "ULTRA", false, false, false, 150, false),
        ZENITH_HIGH_STATIC("Zenith-HIGH-Static", "meteor-zenith", "HIGH", false, true, false, 150, true),
        FIFO_DUSK_LOW("FIFO120Hz-Dusk-LOW", "meteor-dusk", "LOW", false, false, true, 120, false),
        FIFO_DUSK_MED("FIFO120Hz-Dusk-MEDIUM", "meteor-dusk", "MEDIUM", false, false, true, 120, false);

        final String label;
        final String packName;
        final String profileName;
        final boolean movingCamera;
        final boolean hwRt;
        final boolean vsyncFifo;
        final int measureFrames;
        final boolean capturePassProfile;

        StageKind(
                String label,
                String packName,
                String profileName,
                boolean movingCamera,
                boolean hwRt,
                boolean vsyncFifo,
                int measureFrames,
                boolean capturePassProfile
        ) {
            this.label = label;
            this.packName = packName;
            this.profileName = profileName;
            this.movingCamera = movingCamera;
            this.hwRt = hwRt;
            this.vsyncFifo = vsyncFifo;
            this.measureFrames = measureFrames;
            this.capturePassProfile = capturePassProfile;
        }
    }

    private static BenchState state = BenchState.INIT_WAIT_TITLE;
    private static long stateStartNs = System.nanoTime();
    private static boolean optionsApplied = false;
    private static boolean worldSetupDone = false;
    private static boolean showcaseBuilt = false;
    private static int showcaseCenterX = 8;
    private static int showcaseSurfaceY = 72;
    private static int showcaseCenterZ = 8;
    private static double baseCamX = 8.5;
    private static double baseCamY = 79.0;
    private static double baseCamZ = -5.5;
    private static final float BASE_YAW = -12.0f;
    private static final float BASE_PITCH = 16.0f;

    private static int settleFrames = 0;
    private static int stageIndex = 0;
    private static int frameInStage = 0;
    private static final int WARMUP_FRAMES = 75;
    private static final int PASS_PROFILE_FRAMES = 16;

    private static String activeLoadedPack = null;

    // Sample storage for current stage
    private static final long[] WALL_SAMPLES = new long[512];
    private static final long[] GPU_SAMPLES = new long[512];
    private static long sumWallNs;
    private static long sumGpuNs;
    private static long sumLevelNs;
    private static long sumTranslucentNs;
    private static long sumEntityNs;
    private static long sumWorldSyncNs;
    private static long sumShaderNs;
    private static long sumPresentNs;
    private static long sumWaitNs;
    private static long sumAllocBytes;
    private static long sumCbs;
    private static long sumPasses;
    private static long sumDraws;
    private static long sumWriteBufs;
    private static long sumWriteBufBytes;
    private static long sumFenceAwaits;
    private static long sumJavaFenceNs;
    private static long sumTransientBytes;
    private static long sumOverflowSlabs;
    private static int sumMcFps;
    private static int sumTranslucentDraws;
    private static int sumEntities;
    private static int sumSections;
    private static boolean screenshotTakenThisStage = false;

    private static final List<String> REPORT_LINES = new ArrayList<>();

    private MetalityInGameBenchmark() {}

    public static void onClientTick(Minecraft mc) {
        if (!MetalityFrameProfiler.AUTO_BENCH || mc == null) {
            return;
        }
        // Prevent 60s AFK throttling or unfocused pause screen during automated run
        mc.options.pauseOnLostFocus = false;
        mc.getFramerateLimitTracker().onInputReceived();

        long now = System.nanoTime();
        // Watchdog: 120s max per state
        if ((now - stateStartNs) > 120_000_000_000L && state != BenchState.DONE) {
            LOGGER.error("[AutoBench] Watchdog timeout in state={} stageIndex={} — aborting cleanly.", state, stageIndex);
            finishAndExit(mc);
            return;
        }

        if (!optionsApplied) {
            applyBenchmarkOptions(mc);
            ensureShaderPacksLinked(mc.gameDirectory.toPath());
            optionsApplied = true;
        }

        switch (state) {
            case INIT_WAIT_TITLE -> {
                if (mc.level != null && mc.player != null) {
                    transition(BenchState.WAIT_IN_WORLD_CHUNKS);
                    break;
                }
                if (mc.gui.overlay() == null
                        && (mc.gui.screen() instanceof TitleScreen || mc.gui.screen() instanceof AccessibilityOnboardingScreen)) {
                    LOGGER.info("[AutoBench] Detected menu screen {}, launching benchmark world...",
                            mc.gui.screen().getClass().getSimpleName());
                    mc.options.onboardingAccessibilityFinished();
                    transition(BenchState.LAUNCHING_WORLD);
                    mc.execute(() -> launchOrCreateBenchWorld(mc));
                }
            }
            case LAUNCHING_WORLD -> {
                if (mc.level != null && mc.player != null) {
                    transition(BenchState.WAIT_IN_WORLD_CHUNKS);
                }
            }
            case WAIT_IN_WORLD_CHUNKS -> {
                if (mc.level == null || mc.player == null) {
                    break;
                }
                IntegratedServer server = mc.getSingleplayerServer();
                if (server == null) {
                    break;
                }
                if (!worldSetupDone) {
                    worldSetupDone = true;
                    server.execute(() -> configureBenchWorldOnServer(server));
                }
                if (showcaseBuilt) {
                    if (mc.gui.screen() != null) {
                        mc.gui.setScreen(null);
                    }
                    lockCameraOnClient(mc, 0.0f, 0.0f);
                    Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
                    int activeSecs = backendOpt.map(b -> b.publicEngine().telemetry().activeSectionCount()).orElse(0);
                    if (activeSecs >= 48 || (now - stateStartNs) > 15_000_000_000L) {
                        LOGGER.info("[AutoBench] World ready: activeSections={}, settling chunks...", activeSecs);
                        settleFrames = 0;
                        transition(BenchState.SETTLE_CHUNKS);
                    }
                }
            }
            case DONE -> mc.stop();
            default -> {
                if (mc.level != null && mc.player != null && mc.gui.screen() != null) {
                    mc.gui.setScreen(null);
                }
            }
        }
    }

    public static void onFrameEnd(Minecraft mc, MetalityFrameProfiler.FrameSample sample) {
        if (!MetalityFrameProfiler.AUTO_BENCH || mc == null || sample == null) {
            return;
        }
        if (mc.level == null || mc.player == null || !showcaseBuilt) {
            return;
        }
        if (mc.gui.screen() != null) {
            mc.gui.setScreen(null);
        }

        switch (state) {
                case SETTLE_CHUNKS -> {
                lockCameraOnClient(mc, 0.0f, 0.0f);
                settleFrames++;
                if (settleFrames >= 120) {
                    RenderTarget rt = mc.gameRenderer.mainRenderTarget();
                    int w = rt != null ? rt.width : mc.getWindow().getWidth();
                    int h = rt != null ? rt.height : mc.getWindow().getHeight();
                    String hdr = String.format(
                            "=== METALITY REAL IN-GAME BENCHMARK [%s] === Viewport=%dx%d Window=%dx%d Scale=%.2f RenderDist=%d",
                            PHASE_TAG, w, h, mc.getWindow().getScreenWidth(), mc.getWindow().getScreenHeight(),
                            mc.getWindow().getPixelDensity(), mc.options.renderDistance().get());
                    LOGGER.info(hdr);
                    REPORT_LINES.add(hdr);
                    stageIndex = 0;
                    transition(BenchState.NEXT_STAGE);
                }
            }
            case NEXT_STAGE -> {
                if (VISUAL_TOUR_MODE) {
                    if (stageIndex >= VISUAL_TOUR_SHOTS.length) {
                        mc.options.setCameraType(CameraType.FIRST_PERSON);
                        finishAndExit(mc);
                        return;
                    }
                    TourShot shot = VISUAL_TOUR_SHOTS[stageIndex];
                    applyTourShotConfiguration(mc, shot);
                    frameInStage = 0;
                    screenshotTakenThisStage = false;
                    transition(BenchState.STAGE_WARMUP);
                    break;
                }
                StageKind[] stages = activeStages();
                if (stageIndex >= stages.length) {
                    finishAndExit(mc);
                    return;
                }
                StageKind st = stages[stageIndex];
                applyStageConfiguration(mc, st);
                frameInStage = 0;
                screenshotTakenThisStage = false;
                transition(BenchState.STAGE_WARMUP);
            }
            case STAGE_WARMUP -> {
                if (VISUAL_TOUR_MODE) {
                    TourShot shot = VISUAL_TOUR_SHOTS[stageIndex];
                    lockCameraForTourShot(mc, shot);
                    frameInStage++;
                    if (frameInStage >= VISUAL_TOUR_WARMUP_FRAMES) {
                        String shotName = String.format("bench_%s_%s.png", PHASE_TAG, shot.label());
                        RenderTarget rt = mc.gameRenderer.mainRenderTarget();
                        if (rt != null) {
                            Screenshot.grab(mc.gameDirectory, shotName, rt, 1, msg -> {});
                        }
                        String line = String.format("[VisualTour] Captured %s (pack=%s time=%d cam=%s fps=%d)",
                                shotName, shot.packName(), shot.worldTime(), shot.cameraType(), mc.getFps());
                        LOGGER.info(line);
                        REPORT_LINES.add(line);
                        stageIndex++;
                        transition(BenchState.NEXT_STAGE);
                    }
                    break;
                }
                StageKind st = activeStages()[stageIndex];
                driveCameraForStage(mc, st, frameInStage);
                frameInStage++;
                if (frameInStage >= WARMUP_FRAMES) {
                    resetStageAccumulators();
                    frameInStage = 0;
                    transition(BenchState.STAGE_MEASURE);
                }
            }
            case STAGE_MEASURE -> {
                StageKind st = activeStages()[stageIndex];
                driveCameraForStage(mc, st, WARMUP_FRAMES + frameInStage);
                accumulateSample(mc, sample, frameInStage);
                frameInStage++;
                if (!screenshotTakenThisStage && frameInStage == Math.min(30, st.measureFrames / 2)) {
                    screenshotTakenThisStage = true;
                    String shotName = String.format("bench_%s_%s.png", PHASE_TAG, st.label);
                    RenderTarget rt = mc.gameRenderer.mainRenderTarget();
                    if (rt != null) {
                        Screenshot.grab(mc.gameDirectory, shotName, rt, 1, msg -> {});
                    }
                }
                if (frameInStage >= st.measureFrames) {
                    emitStageReport(st);
                    if (st.capturePassProfile && st.packName != null) {
                        Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
                        if (backendOpt.isPresent()) {
                            var dev = backendOpt.get().metalDevice();
                            dev.resetPassProfile();
                            dev.setPassProfileEnabled(true);
                            frameInStage = 0;
                            transition(BenchState.STAGE_PASS_PROFILE);
                            return;
                        }
                    }
                    stageIndex++;
                    transition(BenchState.NEXT_STAGE);
                }
            }
            case STAGE_PASS_PROFILE -> {
                StageKind st = activeStages()[stageIndex];
                driveCameraForStage(mc, st, frameInStage);
                frameInStage++;
                if (frameInStage >= PASS_PROFILE_FRAMES) {
                    Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
                    if (backendOpt.isPresent()) {
                        var dev = backendOpt.get().metalDevice();
                        dev.setPassProfileEnabled(false);
                        dev.dumpPassProfile(PHASE_TAG + ":" + st.label);
                    }
                    stageIndex++;
                    transition(BenchState.NEXT_STAGE);
                }
            }
            default -> {}
        }
    }

    private static void transition(BenchState next) {
        state = next;
        stateStartNs = System.nanoTime();
    }

    private static void applyBenchmarkOptions(Minecraft mc) {
        mc.options.onboardingAccessibilityFinished();
        mc.options.renderDistance().set(12);
        mc.options.simulationDistance().set(8);
        mc.options.enableVsync().set(false);
        mc.options.framerateLimit().set(260);
        mc.getFramerateLimitTracker().setFramerateLimit(260);
        mc.options.inactivityFpsLimit().set(InactivityFpsLimit.MINIMIZED);
        mc.options.pauseOnLostFocus = false;
        mc.options.graphicsPreset().set(GraphicsPreset.FANCY);
        mc.options.cloudStatus().set(CloudStatus.FANCY);
        mc.options.entityShadows().set(true);
        mc.options.bobView().set(false);
        mc.getWindow().setWindowed(1512, 921);
        mc.options.save();
        MetalDeviceBackend.activeInstance().ifPresent(b -> {
            MetalitySettingsConfig cfg = b.settingsConfig();
            cfg.setMaxFramesInFlight(2);
            cfg.setShaderRenderScale(1.0f);
            cfg.setThermalAdaptiveScaling(true);
            cfg.setSuppressVanillaWater(true);
            cfg.setConnectedGlass(true);
            cfg.setDynamicLightsEnabled(true);
            cfg.setInteractiveRipplesEnabled(true);
            cfg.setTelemetryHudMode(VISUAL_TOUR_MODE
                    ? MetalitySettingsConfig.TelemetryHudMode.OFF
                    : MetalitySettingsConfig.TelemetryHudMode.DETAILED);
            Mc263ShaderRuntime.applyEngineSettingsLive(cfg);
            b.metalDevice().setDisplaySync(false);
        });
    }

    private static void ensureShaderPacksLinked(Path gameDir) {
        Path destPacks = gameDir.resolve("shaderpacks");
        try {
            Files.createDirectories(destPacks);
            Path repoPacks = findRepoShaderpacksDir(gameDir);
            if (repoPacks == null) {
                LOGGER.warn("[AutoBench] Could not locate repo shaderpacks directory from {}", gameDir);
                return;
            }
            for (String pack : List.of("meteor-dusk", "meteor-zenith")) {
                Path src = repoPacks.resolve(pack);
                Path dst = destPacks.resolve(pack);
                if (Files.isDirectory(src) && !Files.exists(dst)) {
                    Files.createSymbolicLink(dst, src.toAbsolutePath());
                    LOGGER.info("[AutoBench] Linked {} -> {}", dst, src);
                }
            }
        } catch (IOException ex) {
            LOGGER.warn("[AutoBench] Failed linking shaderpacks: {}", ex.getMessage());
        }
    }

    private static Path findRepoShaderpacksDir(Path gameDir) {
        Path cur = gameDir.toAbsolutePath().normalize();
        for (int i = 0; i < 6 && cur != null; ++i) {
            Path cand = cur.resolve("shaderpacks");
            if (Files.isDirectory(cand.resolve("meteor-dusk")) && Files.isDirectory(cand.resolve("meteor-zenith"))) {
                return cand;
            }
            cur = cur.getParent();
        }
        return null;
    }

    private static void launchOrCreateBenchWorld(Minecraft mc) {
        try {
            var flows = mc.createWorldOpenFlows();
            if (mc.getLevelSource().levelExists(WORLD_NAME)) {
                LOGGER.info("[AutoBench] Opening existing world '{}'", WORLD_NAME);
                flows.openWorld(WORLD_NAME, () -> mc.gui.setScreen(new TitleScreen()));
            } else {
                LOGGER.info("[AutoBench] Creating fresh deterministic world '{}'", WORLD_NAME);
                LevelSettings settings = new LevelSettings(
                        WORLD_NAME,
                        GameType.CREATIVE,
                        new LevelSettings.DifficultySettings(Difficulty.PEACEFUL, false, false),
                        true,
                        WorldDataConfiguration.DEFAULT
                );
                WorldOptions worldOpts = new WorldOptions(12345678L, true, false);
                flows.createFreshLevel(
                        WORLD_NAME,
                        settings,
                        worldOpts,
                        WorldPresets::createNormalWorldDimensions,
                        new TitleScreen()
                );
            }
        } catch (Throwable t) {
            LOGGER.error("[AutoBench] Failed launching world", t);
            finishAndExit(mc);
        }
    }

    private static void configureBenchWorldOnServer(IntegratedServer server) {
        ServerLevel level = server.overworld();
        GameRules rules = server.getGameRules();
        rules.set(GameRules.ADVANCE_TIME, false, server);
        rules.set(GameRules.ADVANCE_WEATHER, false, server);
        rules.set(GameRules.SPAWN_MOBS, false, server);
        rules.set(GameRules.SPAWN_MONSTERS, false, server);
        level.resetWeatherCycle();
        var cmdSrc = server.createCommandSourceStack().withSuppressedOutput();
        server.getCommands().performPrefixedCommand(cmdSrc, "time set 3000");
        server.getCommands().performPrefixedCommand(cmdSrc, "weather clear 100000");

        int cx = 8;
        int cz = 8;
        int topY = level.getHeight(Heightmap.Types.MOTION_BLOCKING_NO_LEAVES, cx, cz);
        if (topY < 62) {
            topY = 66;
        }
        showcaseCenterX = cx;
        showcaseSurfaceY = topY;
        showcaseCenterZ = cz;

        // Build deterministic pool + stained glass + stone pavilion + sea lantern showcase
        int y0 = topY;
        BlockState stone = Blocks.POLISHED_ANDESITE.defaultBlockState();
        BlockState sand = Blocks.SAND.defaultBlockState();
        BlockState water = Blocks.WATER.defaultBlockState();
        BlockState glassBlue = Blocks.STAINED_GLASS.lightBlue().defaultBlockState();
        BlockState glassPink = Blocks.STAINED_GLASS.pink().defaultBlockState();
        BlockState glassClear = Blocks.GLASS.defaultBlockState();
        BlockState paneBlue = Blocks.STAINED_GLASS_PANE.lightBlue().defaultBlockState();
        BlockState seaLantern = Blocks.SEA_LANTERN.defaultBlockState();
        BlockState glowstone = Blocks.GLOWSTONE.defaultBlockState();
        BlockState air = Blocks.AIR.defaultBlockState();

        BlockPos.MutableBlockPos mPos = new BlockPos.MutableBlockPos();
        if (VISUAL_TOUR_MODE) {
            buildVisualTourShowcase(level, mPos, cx, y0, cz);
        } else if (CAVE_BENCH_MODE) {
            BlockState deepslate = Blocks.DEEPSLATE.defaultBlockState();
            BlockState diamondOre = Blocks.DEEPSLATE_DIAMOND_ORE.defaultBlockState();
            BlockState rawStone = Blocks.STONE.defaultBlockState();
            BlockState lava = Blocks.LAVA.defaultBlockState();
            BlockState torch = Blocks.TORCH.defaultBlockState();
            BlockState lichenDown = Blocks.GLOW_LICHEN.defaultBlockState()
                    .setValue(net.minecraft.world.level.block.MultifaceBlock.getFaceProperty(net.minecraft.core.Direction.UP), true);
            // Carve a realistic 65m stepped cavern (dx=-20..44, dz=-18..18, wy=10..34) under intact Overworld roof
            for (int dx = -20; dx <= 44; ++dx) {
                for (int dz = -18; dz <= 18; ++dz) {
                    int wx = cx + dx;
                    int wz = cz + dz;
                    int surfY = level.getHeight(Heightmap.Types.MOTION_BLOCKING_NO_LEAVES, wx, wz);
                    if (surfY < 52) {
                        for (int sy = Math.max(35, surfY - 2); sy <= 58; ++sy) {
                            level.setBlockAndUpdate(mPos.set(wx, sy, wz), rawStone);
                        }
                    }
                    // Stepped floor (lower basin toward +Z for water pool, stepped terraces toward -Z and +X)
                    int floorTop = 14 - Math.max(0, Math.min(3, (dz + 2) / 3)) + (dx < -4 ? 1 : 0);
                    if (dz >= 4 && dz <= 13 && dx >= -4 && dx <= 16) {
                        floorTop = 10;
                    }
                    // Stepped ceiling overhang ribs at dx=-2..0 and dx=12..14
                    int ceilBottom = 31;
                    if ((dx >= -2 && dx <= 0) || (dx >= 12 && dx <= 14)) {
                        ceilBottom = 26 + ((dz & 1) == 0 ? 0 : 1);
                    }
                    boolean outerShell = (dx <= -19 || dx >= 43 || Math.abs(dz) >= 17);
                    for (int wy = 9; wy <= 34; ++wy) {
                        mPos.set(wx, wy, wz);
                        if (outerShell || wy <= floorTop || wy >= ceilBottom) {
                            level.setBlockAndUpdate(mPos, (wy <= 19) ? deepslate : rawStone);
                        } else if (dz >= 4 && dz <= 13 && dx >= -4 && dx <= 16 && wy <= 13) {
                            level.setBlockAndUpdate(mPos, water);
                        } else {
                            level.setBlockAndUpdate(mPos, air);
                        }
                    }
                }
            }
            // 1-block solid stone partition wall at dx=4 (dz=-12..-2, wy=12..27) facing camera, with sealed hidden
            // chamber directly behind it packed with glowstone + torch + glow_lichen + lava (zero leaks allowed)
            for (int dx = 4; dx <= 9; ++dx) {
                for (int dz = -12; dz <= -1; ++dz) {
                    for (int wy = 12; wy <= 28; ++wy) {
                        boolean isSeal = (dx == 4 || dx == 9 || dz == -12 || dz == -1 || wy == 12 || wy == 28);
                        mPos.set(cx + dx, wy, cz + dz);
                        if (isSeal) {
                            level.setBlockAndUpdate(mPos, rawStone);
                        } else {
                            level.setBlockAndUpdate(mPos, air);
                        }
                    }
                }
            }
            // Hidden emitters packed directly behind the 1-block stone partition (dx=5..7)
            for (int wy = 18; wy <= 21; ++wy) {
                for (int dz = -8; dz <= -5; ++dz) {
                    level.setBlockAndUpdate(mPos.set(cx + 5, wy, cz + dz), lichenDown);
                }
            }
            level.setBlockAndUpdate(mPos.set(cx + 6, 16, cz - 7), glowstone);
            level.setBlockAndUpdate(mPos.set(cx + 5, 17, cz - 5), torch);
            level.setBlockAndUpdate(mPos.set(cx + 6, 13, cz - 6), lava);
            level.setBlockAndUpdate(mPos.set(cx + 7, 13, cz - 6), lava);

            // Visible subtle glow_lichen patch on far-right ceiling overhang + diamond ore veins on left terraces
            for (int dz = 7; dz <= 8; ++dz) {
                for (int dx = 13; dx <= 14; ++dx) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, 25, cz + dz), lichenDown);
                }
            }
            level.setBlockAndUpdate(mPos.set(cx - 10, 16, cz - 4), diamondOre);
            level.setBlockAndUpdate(mPos.set(cx - 9, 16, cz - 4), diamondOre);
            level.setBlockAndUpdate(mPos.set(cx + 16, 20, cz - 14), diamondOre);

            baseCamX = cx - 16.0;
            baseCamY = 18.5;
            baseCamZ = cz + 0.5;
        } else if (REFL_BENCH_MODE) {
            BlockState oxidizedCopper = Blocks.CUT_COPPER.waxed().oxidized().defaultBlockState();
            BlockState weatheredCopper = Blocks.CUT_COPPER.waxed().weathered().defaultBlockState();
            BlockState froglight = Blocks.PEARLESCENT_FROGLIGHT.defaultBlockState();
            // Sealed copper room matching user screenshot (flush inlaid Froglight strip in front of vertical copper wall)
            for (int dx = -4; dx <= 4; ++dx) {
                for (int dz = -3; dz <= 6; ++dz) {
                    boolean isSideWall = (dx <= -3 || dx >= 3 || dz <= -2 || dz >= 5);
                    for (int wy = 16; wy <= 22; ++wy) {
                        mPos.set(cx + dx, wy, cz + dz);
                        if (isSideWall || wy == 16 || wy >= 21) {
                            level.setBlockAndUpdate(mPos, ((dx + dz + wy) & 1) == 0 ? weatheredCopper : oxidizedCopper);
                        } else if ((wy == 17) && (dx == -3 || dx == 3)) {
                            level.setBlockAndUpdate(mPos, oxidizedCopper);
                        } else {
                            level.setBlockAndUpdate(mPos, air);
                        }
                    }
                }
            }
            // Side copper benches matching Trial Chamber geometry + flush inlaid Froglight on floor (top Y=17.0)
            for (int dz = 0; dz <= 4; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx - 2, 17, cz + dz), oxidizedCopper);
                level.setBlockAndUpdate(mPos.set(cx + 2, 17, cz + dz), oxidizedCopper);
            }
            level.setBlockAndUpdate(mPos.set(cx, 16, cz + 2), froglight);
            level.setBlockAndUpdate(mPos.set(cx, 16, cz + 3), froglight);

            baseCamX = cx + 0.5;
            baseCamY = 18.2;
            baseCamZ = cz - 0.5;
        } else if (GLASS_BENCH_MODE) {
            BlockState glassWhite = Blocks.STAINED_GLASS.white().defaultBlockState();
            BlockState deepslateBricks = Blocks.DEEPSLATE_BRICKS.defaultBlockState();
            // Clear volume around elevated showcase terrace (y0 + 9 .. y0 + 20)
            for (int dx = -6; dx <= 6; ++dx) {
                for (int dz = -5; dz <= 16; ++dz) {
                    for (int dy = 9; dy <= 20; ++dy) {
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + dz), air);
                    }
                }
            }
            // Elevated terrace base: polished andesite floor at dy=10, air underneath (dy=9) under glass arena
            for (int dx = -6; dx <= 6; ++dx) {
                for (int dz = -5; dz <= 16; ++dz) {
                    if (dx >= -5 && dx <= 5 && dz >= 5 && dz <= 14) {
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 9, cz + dz), deepslateBricks);
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 10, cz + dz), glassWhite);
                    } else {
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 10, cz + dz), stone);
                    }
                }
            }
            // Dark shadow-casting pillars & overhead lintel casting crisp sun shadows onto floor and glass arena
            for (int dx = -5; dx <= -3; ++dx) {
                for (int dz = 1; dz <= 5; ++dz) {
                    for (int dy = 11; dy <= 19; ++dy) {
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + dz), deepslateBricks);
                    }
                }
            }
            for (int dx = -3; dx <= 4; ++dx) {
                for (int dz = 0; dz <= 2; ++dz) {
                    for (int dy = 16; dy <= 18; ++dy) {
                        level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + dz), deepslateBricks);
                    }
                }
            }
            // Vertical white stained glass left corridor wall
            for (int dz = 0; dz <= 4; ++dz) {
                for (int dy = 11; dy <= 16; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx - 2, y0 + dy, cz + dz), glassWhite);
                }
            }
            // Tall light-blue stained glass L-corner (single + double-pane overlap) looking toward shadowed floor & pavilion
            for (int dx = 0; dx <= 3; ++dx) {
                for (int dy = 11; dy <= 18; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + 3), glassBlue);
                }
            }
            for (int dz = 1; dz <= 3; ++dz) {
                for (int dy = 11; dy <= 18; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx, y0 + dy, cz + dz), glassBlue);
                }
            }
            // Distant pavilion/colonnade (dz=13..15) for clean 6m-15m reflections
            for (int dz = 13; dz <= 15; ++dz) {
                for (int dy = 11; dy <= 16; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx - 4, y0 + dy, cz + dz), stone);
                    level.setBlockAndUpdate(mPos.set(cx + 4, y0 + dy, cz + dz), stone);
                }
            }
            for (int dx = -4; dx <= 4; ++dx) {
                for (int dz = 13; dz <= 15; ++dz) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 16, cz + dz), stone);
                }
            }
            level.setBlockAndUpdate(mPos.set(cx - 3, y0 + 11, cz + 13), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx + 3, y0 + 11, cz + 13), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx - 3, y0 + 11, cz + 1), seaLantern);

            baseCamX = cx + 0.4;
            baseCamY = y0 + 12.2;
            baseCamZ = cz - 2.6;
        } else {
            // Basin and stone platform
            for (int dx = -8; dx <= 8; ++dx) {
                for (int dz = -6; dz <= 10; ++dz) {
                    for (int dy = -2; dy <= 8; ++dy) {
                        mPos.set(cx + dx, y0 + dy, cz + dz);
                        if (dy <= 0 && Math.abs(dx) <= 6 && dz >= -2 && dz <= 8) {
                            if (dy == 0 && Math.abs(dx) <= 5 && dz >= -1 && dz <= 7) {
                                level.setBlockAndUpdate(mPos, water);
                            } else if (dy == -1 && Math.abs(dx) <= 5 && dz >= -1 && dz <= 7) {
                                level.setBlockAndUpdate(mPos, water);
                            } else {
                                level.setBlockAndUpdate(mPos, (dy == -2) ? sand : stone);
                            }
                        } else if (dy > 0) {
                            level.setBlockAndUpdate(mPos, air);
                        } else {
                            level.setBlockAndUpdate(mPos, stone);
                        }
                    }
                }
            }
            // Columns + roof arch (casts shadows across stone & water)
            for (int dy = 1; dy <= 5; ++dy) {
                for (int px : new int[]{-6, 0, 6}) {
                    level.setBlockAndUpdate(mPos.set(cx + px, y0 + dy, cz + 8), stone);
                }
            }
            for (int dx = -6; dx <= 6; ++dx) {
                for (int dz = 6; dz <= 9; ++dz) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 6, cz + dz), stone);
                }
            }
            // Stained glass wall + panes + sea lanterns / glowstone
            for (int dy = 1; dy <= 4; ++dy) {
                for (int dx = -5; dx <= -1; ++dx) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + 4), (dy % 2 == 0) ? glassBlue : glassClear);
                }
                for (int dx = 2; dx <= 5; ++dx) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + 6), (dy == 2) ? glassPink : paneBlue);
                }
            }
            level.setBlockAndUpdate(mPos.set(cx - 5, y0 + 1, cz + 7), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx + 5, y0 + 1, cz + 7), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx - 3, y0 + 5, cz + 7), glowstone);
            level.setBlockAndUpdate(mPos.set(cx + 3, y0 + 5, cz + 7), glowstone);

            baseCamX = cx + 0.5;
            baseCamY = y0 + 6.5;
            baseCamZ = cz - 7.5;
        }

        float initYaw = VISUAL_TOUR_MODE
                ? VISUAL_TOUR_SHOTS[0].yaw()
                : (CAVE_BENCH_MODE ? -82.0f : (REFL_BENCH_MODE ? 0.0f : (GLASS_BENCH_MODE ? -16.0f : BASE_YAW)));
        float initPitch = VISUAL_TOUR_MODE
                ? VISUAL_TOUR_SHOTS[0].pitch()
                : (CAVE_BENCH_MODE ? 2.0f : (REFL_BENCH_MODE ? 11.0f : (GLASS_BENCH_MODE ? 6.0f : BASE_PITCH)));
        if (VISUAL_TOUR_MODE) {
            baseCamX = cx + VISUAL_TOUR_SHOTS[0].relX();
            baseCamY = y0 + VISUAL_TOUR_SHOTS[0].relY();
            baseCamZ = cz + VISUAL_TOUR_SHOTS[0].relZ();
        }
        for (ServerPlayer sp : server.getPlayerList().getPlayers()) {
            sp.setGameMode(GameType.CREATIVE);
            sp.getAbilities().flying = true;
            sp.onUpdateAbilities();
            sp.teleportTo(baseCamX, baseCamY, baseCamZ);
            sp.setYRot(initYaw);
            sp.setXRot(initPitch);
        }
        showcaseBuilt = true;
    }

    private static void buildVisualTourShowcase(ServerLevel level, BlockPos.MutableBlockPos mPos, int cx, int y0, int cz) {
        BlockState air = Blocks.AIR.defaultBlockState();
        BlockState snow = Blocks.SNOW_BLOCK.defaultBlockState();
        BlockState andesite = Blocks.POLISHED_ANDESITE.defaultBlockState();
        BlockState sprucePlanks = Blocks.SPRUCE_PLANKS.defaultBlockState();
        BlockState spruceStairsWest = Blocks.SPRUCE_STAIRS.defaultBlockState()
                .setValue(StairBlock.FACING, Direction.WEST)
                .setValue(StairBlock.HALF, Half.BOTTOM);
        BlockState deepslateBricks = Blocks.DEEPSLATE_BRICKS.defaultBlockState();
        BlockState deepslate = Blocks.DEEPSLATE.defaultBlockState();
        BlockState rawStone = Blocks.STONE.defaultBlockState();
        BlockState blueWool = Blocks.WOOL.blue().defaultBlockState();
        BlockState blackWool = Blocks.WOOL.black().defaultBlockState();
        BlockState stoneBricks = Blocks.STONE_BRICKS.defaultBlockState();
        BlockState quartz = Blocks.QUARTZ_BLOCK.defaultBlockState();
        BlockState gold = Blocks.GOLD_BLOCK.defaultBlockState();
        BlockState glassClear = Blocks.GLASS.defaultBlockState();
        BlockState glassBlue = Blocks.STAINED_GLASS.lightBlue().defaultBlockState();
        BlockState glassLightGray = Blocks.STAINED_GLASS.lightGray().defaultBlockState();
        BlockState glassPink = Blocks.STAINED_GLASS.pink().defaultBlockState();
        BlockState woolRed = Blocks.WOOL.red().defaultBlockState();
        BlockState seaLantern = Blocks.SEA_LANTERN.defaultBlockState();
        BlockState glowstone = Blocks.GLOWSTONE.defaultBlockState();
        BlockState shroomlight = Blocks.SHROOMLIGHT.defaultBlockState();
        BlockState ochreFrog = Blocks.OCHRE_FROGLIGHT.defaultBlockState();
        BlockState verdantFrog = Blocks.VERDANT_FROGLIGHT.defaultBlockState();
        BlockState redstoneLampLit = Blocks.REDSTONE_LAMP.defaultBlockState().setValue(RedstoneLampBlock.LIT, true);
        BlockState torch = Blocks.TORCH.defaultBlockState();
        BlockState lanternStand = Blocks.LANTERN.defaultBlockState().setValue(LanternBlock.HANGING, false);
        BlockState soulLanternStand = Blocks.SOUL_LANTERN.defaultBlockState().setValue(LanternBlock.HANGING, false);
        BlockState chain = Blocks.IRON_CHAIN.defaultBlockState();
        BlockState water = Blocks.WATER.defaultBlockState();
        BlockState lava = Blocks.LAVA.defaultBlockState();
        BlockState diamondOre = Blocks.DEEPSLATE_DIAMOND_ORE.defaultBlockState();
        BlockState goldOre = Blocks.DEEPSLATE_GOLD_ORE.defaultBlockState();
        BlockState redstoneOre = Blocks.DEEPSLATE_REDSTONE_ORE.defaultBlockState();

        // Zone 6 Clearing: clear elevated glass-arena volume (-46..-14, +22..+72, y0+1..y0+24)
        for (int dx = -46; dx <= -14; ++dx) {
            for (int dz = 22; dz <= 72; ++dz) {
                for (int dy = 1; dy <= 24; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + dz), Blocks.AIR.defaultBlockState());
                }
            }
        }

        // Zone 1, Zone 5 & Sunset Clearing: clear sky & terrain around snow plazas (-46..34, -14..28)
        for (int dx = -46; dx <= 34; ++dx) {
            for (int dz = -14; dz <= 28; ++dz) {
                for (int dy = 1; dy <= 22; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + dz), air);
                }
            }
        }
        // Flat snow plaza + shadowed spruce stairs & walkway (-12..12, -10..10)
        for (int dx = -12; dx <= 12; ++dx) {
            for (int dz = -10; dz <= 10; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx + dx, y0 - 1, cz + dz), deepslateBricks);
                level.setBlockAndUpdate(mPos.set(cx + dx, y0, cz + dz), (dx >= -3 && dx <= -1) ? sprucePlanks : snow);
            }
        }
        // West shadowed spruce stairs + overhang roof casting sharp diagonal shadow onto snow & spruce
        for (int s = 0; s < 4; ++s) {
            for (int dz = -2; dz <= 4; ++dz) {
                for (int sy = 1; sy <= s + 1; ++sy) {
                    level.setBlockAndUpdate(
                            mPos.set(cx - 6 - s, y0 + sy, cz + dz),
                            (sy == s + 1) ? spruceStairsWest : sprucePlanks
                    );
                }
            }
        }
        for (int dz = -2; dz <= 4; ++dz) {
            for (int dy = 1; dy <= 7; ++dy) {
                level.setBlockAndUpdate(mPos.set(cx - 10, y0 + dy, cz + dz), deepslateBricks);
            }
            for (int dx = -10; dx <= -5; ++dx) {
                level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 7, cz + dz), deepslateBricks);
            }
        }
        // Glowing doorway + gold + glass + varied light pedestals in Zone 1 (for day + night shots)
        for (int dy = 1; dy <= 4; ++dy) {
            level.setBlockAndUpdate(mPos.set(cx + 6, y0 + dy, cz + 5), gold);
            level.setBlockAndUpdate(mPos.set(cx + 9, y0 + dy, cz + 5), gold);
        }
        for (int dx = 6; dx <= 9; ++dx) {
            level.setBlockAndUpdate(mPos.set(cx + dx, y0 + 4, cz + 5), deepslateBricks);
        }
        level.setBlockAndUpdate(mPos.set(cx + 7, y0 + 1, cz + 6), seaLantern);
        level.setBlockAndUpdate(mPos.set(cx + 8, y0 + 1, cz + 6), seaLantern);
        level.setBlockAndUpdate(mPos.set(cx - 5, y0 + 1, cz - 5), deepslateBricks);
        level.setBlockAndUpdate(mPos.set(cx - 5, y0 + 2, cz - 5), torch);
        level.setBlockAndUpdate(mPos.set(cx - 2, y0 + 1, cz + 6), deepslateBricks);
        level.setBlockAndUpdate(mPos.set(cx - 2, y0 + 2, cz + 6), lanternStand);
        level.setBlockAndUpdate(mPos.set(cx + 2, y0 + 1, cz + 6), soulLanternStand);
        level.setBlockAndUpdate(mPos.set(cx - 4, y0 + 1, cz + 3), glowstone);
        level.setBlockAndUpdate(mPos.set(cx + 1, y0 + 1, cz + 7), ochreFrog);
        level.setBlockAndUpdate(mPos.set(cx + 3, y0 + 1, cz + 7), verdantFrog);
        level.setBlockAndUpdate(mPos.set(cx - 4, y0 + 1, cz + 7), redstoneLampLit);
        level.setBlockAndUpdate(mPos.set(cx + 5, y0 + 1, cz + 7), shroomlight);

        // Zone 2: HYKIA-like Indoor Hall (dx=14..32, dz=-8..8, y0..y0+9)
        for (int dx = 14; dx <= 32; ++dx) {
            for (int dz = -8; dz <= 8; ++dz) {
                boolean isWall = (dx == 14 || dx == 32 || dz == -8 || dz == 8);
                for (int dy = 0; dy <= 9; ++dy) {
                    mPos.set(cx + dx, y0 + dy, cz + dz);
                    if (dy == 0) {
                        level.setBlockAndUpdate(mPos, andesite);
                    } else if (dy == 9) {
                        level.setBlockAndUpdate(mPos, quartz);
                    } else if (dy == 8 && ((dx % 4 == 0) || (dz % 4 == 0))) {
                        level.setBlockAndUpdate(mPos, quartz);
                    } else if (isWall) {
                        boolean isWindow = (dx == 14 && dz >= -5 && dz <= -1 && dy >= 2 && dy <= 6);
                        level.setBlockAndUpdate(mPos, isWindow ? glassClear : blueWool);
                    } else {
                        level.setBlockAndUpdate(mPos, air);
                    }
                }
            }
        }
        // Gold accent wall + glowing doorway sign inside hall (dx=23..27, dz=6, dy=1..5)
        for (int dx = 22; dx <= 27; ++dx) {
            for (int dy = 1; dy <= 5; ++dy) {
                boolean inner = (dx >= 23 && dx <= 26 && dy >= 2 && dy <= 4);
                level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + 6), inner ? andesite : gold);
            }
        }
        // Hanging sea lanterns wrapped in open iron trapdoors + warm lanterns in HYKIA hall
        for (int lx : new int[]{18, 25}) {
            level.setBlockAndUpdate(mPos.set(cx + lx, y0 + 8, cz), chain);
            level.setBlockAndUpdate(mPos.set(cx + lx, y0 + 7, cz), chain);
            level.setBlockAndUpdate(mPos.set(cx + lx, y0 + 6, cz), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx + lx, y0 + 6, cz - 1), Blocks.IRON_TRAPDOOR.defaultBlockState()
                    .setValue(TrapDoorBlock.FACING, Direction.NORTH).setValue(TrapDoorBlock.OPEN, true));
            level.setBlockAndUpdate(mPos.set(cx + lx, y0 + 6, cz + 1), Blocks.IRON_TRAPDOOR.defaultBlockState()
                    .setValue(TrapDoorBlock.FACING, Direction.SOUTH).setValue(TrapDoorBlock.OPEN, true));
            level.setBlockAndUpdate(mPos.set(cx + lx - 1, y0 + 6, cz), Blocks.IRON_TRAPDOOR.defaultBlockState()
                    .setValue(TrapDoorBlock.FACING, Direction.WEST).setValue(TrapDoorBlock.OPEN, true));
            level.setBlockAndUpdate(mPos.set(cx + lx + 1, y0 + 6, cz), Blocks.IRON_TRAPDOOR.defaultBlockState()
                    .setValue(TrapDoorBlock.FACING, Direction.EAST).setValue(TrapDoorBlock.OPEN, true));
        }
        level.setBlockAndUpdate(mPos.set(cx + 21, y0 + 1, cz + 5), andesite);
        level.setBlockAndUpdate(mPos.set(cx + 21, y0 + 2, cz + 5), lanternStand);
        level.setBlockAndUpdate(mPos.set(cx + 28, y0 + 1, cz + 5), andesite);
        level.setBlockAndUpdate(mPos.set(cx + 28, y0 + 2, cz + 5), torch);

        // Zone 3: Sunset Water & Stained-Glass Overlook (dx=-10..10, dz=12..26)
        for (int dx = -10; dx <= 10; ++dx) {
            for (int dz = 12; dz <= 26; ++dz) {
                for (int dy = -2; dy <= 0; ++dy) {
                    mPos.set(cx + dx, y0 + dy, cz + dz);
                    if (dy >= -1 && dx >= -8 && dx <= 2 && dz >= 14 && dz <= 24) {
                        level.setBlockAndUpdate(mPos, water);
                    } else {
                        level.setBlockAndUpdate(mPos, andesite);
                    }
                }
            }
        }
        for (int dy = 1; dy <= 5; ++dy) {
            level.setBlockAndUpdate(mPos.set(cx - 4, y0 + dy, cz + 16), (dy % 2 == 0) ? glassBlue : glassPink);
            level.setBlockAndUpdate(mPos.set(cx - 4, y0 + dy, cz + 17), gold);
            level.setBlockAndUpdate(mPos.set(cx - 4, y0 + dy, cz + 21), gold);
        }
        level.setBlockAndUpdate(mPos.set(cx - 1, y0 + 1, cz + 16), lanternStand);
        level.setBlockAndUpdate(mPos.set(cx - 1, y0 + 1, cz + 21), torch);

        // Zone 4: Underground Deepslate Cave (wy=16..28 under Zone 1, solid sealed roof up to wy=42)
        for (int dx = -12; dx <= 14; ++dx) {
            for (int dz = -10; dz <= 10; ++dz) {
                for (int wy = 15; wy <= 42; ++wy) {
                    boolean shell = (dx <= -11 || dx >= 13 || Math.abs(dz) >= 9 || wy <= 16 || wy >= 28);
                    mPos.set(cx + dx, wy, cz + dz);
                    if (shell) {
                        level.setBlockAndUpdate(mPos, (wy <= 21) ? deepslate : rawStone);
                    } else if (dx >= 4 && dx <= 9 && dz >= 3 && dz <= 6 && wy == 17) {
                        level.setBlockAndUpdate(mPos, lava);
                    } else {
                        level.setBlockAndUpdate(mPos, air);
                    }
                }
            }
        }
        level.setBlockAndUpdate(mPos.set(cx - 2, 17, cz - 2), deepslateBricks);
        level.setBlockAndUpdate(mPos.set(cx - 2, 18, cz - 2), torch);
        level.setBlockAndUpdate(mPos.set(cx + 2, 17, cz - 3), lanternStand);
        level.setBlockAndUpdate(mPos.set(cx + 6, 20, cz - 4), glowstone);
        level.setBlockAndUpdate(mPos.set(cx + 3, 19, cz - 8), diamondOre);
        level.setBlockAndUpdate(mPos.set(cx + 4, 19, cz - 8), goldOre);
        level.setBlockAndUpdate(mPos.set(cx + 5, 19, cz - 8), redstoneOre);

        // Zone 5: Overhang + Black Wool + Horizontal Light Strip + Reflection Stability Wall (dx=-42..-16, dz=-12..18)
        for (int dx = -42; dx <= -16; ++dx) {
            for (int dz = -12; dz <= 18; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx + dx, y0 - 1, cz + dz), deepslateBricks);
                boolean walkway = (dx >= -23 && dx <= -21) || (dz == 3 && dx >= -32 && dx <= -21);
                level.setBlockAndUpdate(mPos.set(cx + dx, y0, cz + dz), walkway ? sprucePlanks : snow);
            }
        }
        // Main shaded facade at dx=-38 (dy=1..10, dz=-8..8) with 3-block overhang roof & horizontal light strip
        for (int dz = -8; dz <= 8; ++dz) {
            for (int dy = 1; dy <= 10; ++dy) {
                level.setBlockAndUpdate(mPos.set(cx - 38, y0 + dy, cz + dz), (dy >= 7) ? sprucePlanks : andesite);
            }
            for (int odx = -38; odx <= -34; ++odx) {
                level.setBlockAndUpdate(mPos.set(cx + odx, y0 + 10, cz + dz), sprucePlanks);
                if (odx >= -36) {
                    level.setBlockAndUpdate(mPos.set(cx + odx, y0 + 9, cz + dz), sprucePlanks);
                }
            }
        }
        // Black wool cross blocks + stonebrick header under deep overhang (tests overhang dark-albedo legibility)
        for (int ddz : new int[]{-6, -4}) {
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 4, cz + ddz), blackWool);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 5, cz + ddz), blackWool);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 4, cz + ddz - 1), blackWool);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 4, cz + ddz + 1), blackWool);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 3, cz + ddz), blackWool);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 2, cz + ddz), blackWool);
        }
        for (int dz = -3; dz <= 3; ++dz) {
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 6, cz + dz), stoneBricks);
            level.setBlockAndUpdate(mPos.set(cx - 38, y0 + 5, cz + dz), seaLantern);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 5, cz + dz), air);
            level.setBlockAndUpdate(mPos.set(cx - 37, y0 + 7, cz + dz), quartz);
        }
        // Recessed glowing doorway right beside light strip (dx=-38..-36, dz=5..7, dy=1..3)
        for (int dy = 1; dy <= 4; ++dy) {
            for (int dz = 4; dz <= 8; ++dz) {
                boolean archEdge = (dy == 4 || dz == 4 || dz == 8);
                level.setBlockAndUpdate(mPos.set(cx - 36, y0 + dy, cz + dz), archEdge ? blueWool : air);
                level.setBlockAndUpdate(mPos.set(cx - 37, y0 + dy, cz + dz), archEdge ? blueWool : air);
                level.setBlockAndUpdate(mPos.set(cx - 38, y0 + dy, cz + dz), archEdge ? blueWool : seaLantern);
            }
        }
        // Reflection stability test wall along dz=16 (dx=-30..-18, dy=1..6): clear glass + stained glass + gold + blue wool
        for (int dx = -30; dx <= -18; ++dx) {
            for (int dy = 1; dy <= 6; ++dy) {
                BlockState b;
                if (dx == -30 || dx == -24 || dx == -18 || dy == 6) {
                    b = gold;
                } else if (dx <= -26) {
                    b = glassClear;
                } else if (dx == -25 || dx == -23) {
                    b = andesite;
                } else {
                    b = (dy % 2 == 0) ? glassBlue : glassPink;
                }
                level.setBlockAndUpdate(mPos.set(cx + dx, y0 + dy, cz + 16), b);
            }
        }
        level.setBlockAndUpdate(mPos.set(cx - 27, y0 + 1, cz + 12), deepslateBricks);
        level.setBlockAndUpdate(mPos.set(cx - 27, y0 + 2, cz + 12), lanternStand);
        level.setBlockAndUpdate(mPos.set(cx - 21, y0 + 1, cz + 12), deepslateBricks);
        level.setBlockAndUpdate(mPos.set(cx - 21, y0 + 2, cz + 12), seaLantern);

        // =========================================================================
        // Zone 6: Elevated Stained-Glass Sky Arena + Pillars + Floating Platform
        // Reproduces Hypixel Housing glass-floor reflections (both close pillars
        // and ~26-30m distant structure) for Zenith and Dusk visual verification.
        // =========================================================================
        final int z6BaseY = y0 + 10;
        final BlockState z6Stone = Blocks.STONE_BRICKS.defaultBlockState();
        final BlockState z6Planks = Blocks.OAK_PLANKS.defaultBlockState();
        final BlockState z6Snow = Blocks.SNOW_BLOCK.defaultBlockState();

        // 1. Wide light-gray stained-glass floor (dx=-42..-18, dz=24..64)
        for (int dx = -42; dx <= -18; ++dx) {
            for (int dz = 24; dz <= 64; ++dz) {
                boolean rim = (dx == -42 || dx == -18 || dz == 64);
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY, cz + dz), rim ? z6Stone : glassLightGray);
            }
        }
        // Central stone-brick runner near dz=35..41 for grazing-angle comparison
        for (int dx = -33; dx <= -27; ++dx) {
            for (int dz = 35; dz <= 39; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY, cz + dz), z6Stone);
            }
        }

        // 2. Pavilion & Pillars (dx=-40..-20, dz=26..36, y=z6BaseY+1..z6BaseY+8)
        int[] z6PillarX = { -40, -35, -25, -20 };
        int[] z6PillarZ = { 28, 35 };
        for (int px : z6PillarX) {
            for (int pz : z6PillarZ) {
                for (int dy = 1; dy <= 7; ++dy) {
                    level.setBlockAndUpdate(mPos.set(cx + px, z6BaseY + dy, cz + pz), z6Stone);
                }
            }
        }
        // Clear-glass curtain walls & upper bridge between pillars
        for (int dx = -39; dx <= -36; ++dx) {
            for (int dy = 1; dy <= 5; ++dy) {
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + dy, cz + 28), glassClear);
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + dy, cz + 35), glassClear);
            }
        }
        for (int dx = -24; dx <= -21; ++dx) {
            for (int dy = 1; dy <= 5; ++dy) {
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + dy, cz + 28), glassClear);
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + dy, cz + 35), glassClear);
            }
        }
        for (int dz = 29; dz <= 34; ++dz) {
            for (int dy = 1; dy <= 5; ++dy) {
                level.setBlockAndUpdate(mPos.set(cx - 40, z6BaseY + dy, cz + dz), glassClear);
                level.setBlockAndUpdate(mPos.set(cx - 20, z6BaseY + dy, cz + dz), glassClear);
            }
        }
        // Overhead roof slabs + embedded sea lanterns
        for (int dx = -41; dx <= -19; ++dx) {
            for (int dz = 27; dz <= 36; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 7, cz + dz), z6Planks);
                if (dx == -41 || dx == -19 || dz == 27 || dz == 36) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 8, cz + dz), z6Stone);
                }
            }
        }
        level.setBlockAndUpdate(mPos.set(cx - 37, z6BaseY + 7, cz + 31), seaLantern);
        level.setBlockAndUpdate(mPos.set(cx - 30, z6BaseY + 7, cz + 31), seaLantern);
        level.setBlockAndUpdate(mPos.set(cx - 23, z6BaseY + 7, cz + 31), seaLantern);

        // 3. Distant Floating Platform & Sea-Lantern Doorway (~25m ahead at dz=61..64)
        for (int dx = -36; dx <= -24; ++dx) {
            level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 1, cz + 62), z6Stone);
            for (int dy = 2; dy <= 4; ++dy) {
                boolean isCorner = (dx == -36 || dx == -24);
                boolean isDoor = (dx >= -31 && dx <= -29 && dy <= 3);
                BlockState b = isCorner ? z6Stone : (isDoor ? seaLantern : glassClear);
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + dy, cz + 62), b);
            }
        }
        for (int dy = 1; dy <= 6; ++dy) {
            level.setBlockAndUpdate(mPos.set(cx - 36, z6BaseY + dy, cz + 62), z6Stone);
            level.setBlockAndUpdate(mPos.set(cx - 24, z6BaseY + dy, cz + 62), z6Stone);
        }
        // Floating red & white roof above the distant platform
        for (int dx = -34; dx <= -26; ++dx) {
            for (int dz = 60; dz <= 63; ++dz) {
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 7, cz + dz), z6Snow);
                level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 8, cz + dz), woolRed);
                if (dx >= -32 && dx <= -28 && dz >= 61 && dz <= 62) {
                    level.setBlockAndUpdate(mPos.set(cx + dx, z6BaseY + 9, cz + dz), woolRed);
                }
            }
        }
    }

    private static void applyTourShotConfiguration(Minecraft mc, TourShot shot) {
        mc.options.enableVsync().set(false);
        mc.options.framerateLimit().set(260);
        mc.getFramerateLimitTracker().setFramerateLimit(260);
        mc.options.setCameraType(shot.cameraType());

        IntegratedServer server = mc.getSingleplayerServer();
        if (server != null) {
            long targetTime = shot.worldTime();
            double tx = showcaseCenterX + shot.relX();
            double ty = shot.fixedWorldY() ? shot.relY() : (showcaseSurfaceY + shot.relY());
            double tz = showcaseCenterZ + shot.relZ();
            float tYaw = shot.yaw();
            float tPitch = shot.pitch();
            server.execute(() -> {
                var cmdSrc = server.createCommandSourceStack().withSuppressedOutput();
                server.getCommands().performPrefixedCommand(cmdSrc, "time set " + targetTime);
                for (ServerPlayer sp : server.getPlayerList().getPlayers()) {
                    sp.setGameMode(GameType.CREATIVE);
                    sp.getAbilities().flying = true;
                    sp.onUpdateAbilities();
                    sp.teleportTo(tx, ty, tz);
                    sp.setYRot(tYaw);
                    sp.setXRot(tPitch);
                }
            });
        }

        Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
        if (backendOpt.isEmpty()) {
            return;
        }
        MetalDeviceBackend backend = backendOpt.get();
        DefaultMetalityEngine engine = backend.publicEngine();
        MetalitySettingsConfig cfg = backend.settingsConfig();
        backend.metalDevice().setDisplaySync(false);
        cfg.setHardwareRayTracing(shot.hwRt() && backend.metalDevice().capabilities().hardwareRayTracing());
        Path packDir = Mc263ShaderRuntime.shaderPacksDirectory().resolve(shot.packName());
        if (!shot.packName().equals(activeLoadedPack) || engine.shaders().activePackInfo().isEmpty()) {
            Mc263ShaderRuntime.applyShaderPackSelection(true, packDir);
            activeLoadedPack = shot.packName();
        }
        if (shot.profileName() != null && engine.shaders().activePackInfo().isPresent()) {
            engine.shaders().applyProfile(shot.profileName());
        }
        engine.rayTracing().setEnabled(cfg.isHardwareRayTracing());
        LOGGER.info("[VisualTour] Shot {}: pack={} profile={} time={} cam={}",
                shot.label(), shot.packName(), shot.profileName(), shot.worldTime(), shot.cameraType());
    }

    private static void lockCameraForTourShot(Minecraft mc, TourShot shot) {
        LocalPlayer p = mc.player;
        if (p == null) {
            return;
        }
        mc.options.setCameraType(shot.cameraType());
        p.getAbilities().flying = true;
        p.setNoGravity(true);
        double tx = showcaseCenterX + shot.relX();
        double ty = shot.fixedWorldY() ? shot.relY() : (showcaseSurfaceY + shot.relY());
        double tz = showcaseCenterZ + shot.relZ();
        p.absSnapTo(tx, ty, tz, shot.yaw(), shot.pitch());
        p.setYHeadRot(shot.yaw());
        p.setDeltaMovement(0.0, 0.0, 0.0);
    }

    private static void lockCameraOnClient(Minecraft mc, float yawOffset, float posWave) {
        LocalPlayer p = mc.player;
        if (p == null) {
            return;
        }
        p.getAbilities().flying = true;
        p.setNoGravity(true);
        double x = baseCamX + posWave * 1.5;
        double y = baseCamY;
        double z = baseCamZ;
        float yaw = (CAVE_BENCH_MODE ? -82.0f : (REFL_BENCH_MODE ? 0.0f : (GLASS_BENCH_MODE ? -16.0f : BASE_YAW))) + yawOffset;
        float pitch = CAVE_BENCH_MODE ? 2.0f : (REFL_BENCH_MODE ? 11.0f : (GLASS_BENCH_MODE ? 6.0f : BASE_PITCH));
        p.absSnapTo(x, y, z, yaw, pitch);
        p.setYHeadRot(yaw);
        p.setDeltaMovement(0.0, 0.0, 0.0);
    }

    private static void driveCameraForStage(Minecraft mc, StageKind st, int frameIdx) {
        if (!st.movingCamera) {
            lockCameraOnClient(mc, 0.0f, 0.0f);
            return;
        }
        float phase = frameIdx * 0.055f;
        float yawOff = (float) Math.sin(phase) * 24.0f;
        float wave = (float) Math.cos(phase * 0.7f);
        lockCameraOnClient(mc, yawOff, wave);
    }

    private static void applyStageConfiguration(Minecraft mc, StageKind st) {
        mc.options.enableVsync().set(st.vsyncFifo);
        int limit = st.vsyncFifo ? 120 : 260;
        mc.options.framerateLimit().set(limit);
        mc.getFramerateLimitTracker().setFramerateLimit(limit);

        Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
        if (backendOpt.isEmpty()) {
            return;
        }
        MetalDeviceBackend backend = backendOpt.get();
        DefaultMetalityEngine engine = backend.publicEngine();
        MetalitySettingsConfig cfg = backend.settingsConfig();
        backend.metalDevice().setDisplaySync(st.vsyncFifo);
        cfg.setHardwareRayTracing(st.hwRt && backend.metalDevice().capabilities().hardwareRayTracing());

        if (st.packName == null) {
            Mc263ShaderRuntime.applyShaderPackSelection(false, null);
            activeLoadedPack = null;
        } else {
            Path packDir = Mc263ShaderRuntime.shaderPacksDirectory().resolve(st.packName);
            if (!st.packName.equals(activeLoadedPack) || engine.shaders().activePackInfo().isEmpty()) {
                Mc263ShaderRuntime.applyShaderPackSelection(true, packDir);
                activeLoadedPack = st.packName;
            }
            if (st.profileName != null && engine.shaders().activePackInfo().isPresent()) {
                engine.shaders().applyProfile(st.profileName);
            }
            engine.rayTracing().setEnabled(cfg.isHardwareRayTracing());
        }
        LOGGER.info("[AutoBench] Starting stage: {} (pack={}, profile={}, hwRT={}, vsync={})",
                st.label, st.packName, st.profileName, cfg.isHardwareRayTracing(), st.vsyncFifo);
    }

    private static void resetStageAccumulators() {
        sumWallNs = 0L;
        sumGpuNs = 0L;
        sumLevelNs = 0L;
        sumTranslucentNs = 0L;
        sumEntityNs = 0L;
        sumWorldSyncNs = 0L;
        sumShaderNs = 0L;
        sumPresentNs = 0L;
        sumWaitNs = 0L;
        sumAllocBytes = 0L;
        sumCbs = 0L;
        sumPasses = 0L;
        sumDraws = 0L;
        sumWriteBufs = 0L;
        sumWriteBufBytes = 0L;
        sumFenceAwaits = 0L;
        sumJavaFenceNs = 0L;
        sumTransientBytes = 0L;
        sumOverflowSlabs = 0L;
        sumMcFps = 0;
        sumTranslucentDraws = 0;
        sumEntities = 0;
        sumSections = 0;
    }

    private static void accumulateSample(Minecraft mc, MetalityFrameProfiler.FrameSample s, int idx) {
        if (idx < WALL_SAMPLES.length) {
            WALL_SAMPLES[idx] = s.frameWallNs;
            GPU_SAMPLES[idx] = s.gpuNs;
        }
        sumWallNs += s.frameWallNs;
        sumGpuNs += s.gpuNs;
        sumLevelNs += s.levelRenderTotalNs;
        sumTranslucentNs += s.translucentOffscreenNs;
        sumEntityNs += s.entitySyncNs;
        sumWorldSyncNs += s.worldDataSyncNs;
        sumShaderNs += s.shaderExecNs;
        sumPresentNs += s.presentBlitNs + s.presentSubmitNs;
        sumWaitNs += s.beginWaitNs + s.drawableWaitNs + s.fenceWaitNs;
        sumAllocBytes += s.threadAllocBytes;
        sumCbs += s.cbCount;
        sumPasses += s.rpPassCount;
        sumDraws += s.rpDrawCallCount;
        sumWriteBufs += s.rpWriteBufCount;
        sumWriteBufBytes += s.rpWriteBufBytes;
        sumFenceAwaits += s.fenceAwaitCount;
        sumJavaFenceNs += s.javaFenceAwaitNs;
        sumTransientBytes += s.transientAllocBytes;
        sumOverflowSlabs += s.transientOverflowSlabs;
        sumMcFps += mc.getFps();
        sumTranslucentDraws += s.translucentDrawCount;
        sumEntities += s.entityScannedCount;
        sumSections += s.activeSectionsCount;
    }

    private static void emitStageReport(StageKind st) {
        int n = st.measureFrames;
        double dN = n;
        double avgWallMs = (sumWallNs / dN) / 1e6;
        double realFps = avgWallMs > 0.0 ? (1000.0 / avgWallMs) : 0.0;
        double avgMcFps = sumMcFps / dN;
        double avgGpuMs = (sumGpuNs / dN) / 1e6;

        long[] sortedWall = MetalityFrameProfiler.sortedCopy(WALL_SAMPLES, Math.min(n, WALL_SAMPLES.length));
        double p50Ms = MetalityFrameProfiler.percentileMs(sortedWall, 50.0);
        double p95Ms = MetalityFrameProfiler.percentileMs(sortedWall, 95.0);
        double p99Ms = MetalityFrameProfiler.percentileMs(sortedWall, 99.0);

        double totalSec = sumWallNs / 1e9;
        double allocMiBps = totalSec > 0.0 ? (sumAllocBytes / (1024.0 * 1024.0)) / totalSec : 0.0;

        String line = String.format(
                "[BenchResult] %-20s | realFPS=%6.1f mcFPS=%5.1f | wall=%5.2fms (p50=%5.2f p95=%5.2f p99=%5.2f) | gpu=%5.2fms | level=%5.2fms tr=%4.2fms(%dd) ent=%4.2fms(%de) sync=%4.2fms(%ds) shader=%5.2fms pres=%4.2fms wait=%4.2fms | cbs=%.1f pass=%.1f draws=%.0f wbuf=%.1f(%.0fKB) trans=%.0fKB(ovf=%.2f) fence=%d(%.2fms) | alloc=%.0fMiB/s",
                st.label, realFps, avgMcFps,
                avgWallMs, p50Ms, p95Ms, p99Ms,
                avgGpuMs,
                (sumLevelNs / dN) / 1e6,
                (sumTranslucentNs / dN) / 1e6, (int) Math.round(sumTranslucentDraws / dN),
                (sumEntityNs / dN) / 1e6, (int) Math.round(sumEntities / dN),
                (sumWorldSyncNs / dN) / 1e6, (int) Math.round(sumSections / dN),
                (sumShaderNs / dN) / 1e6,
                (sumPresentNs / dN) / 1e6,
                (sumWaitNs / dN) / 1e6,
                sumCbs / dN,
                sumPasses / dN,
                sumDraws / dN,
                sumWriteBufs / dN, (sumWriteBufBytes / dN) / 1024.0,
                (sumTransientBytes / dN) / 1024.0, sumOverflowSlabs / dN,
                Math.round(sumFenceAwaits / dN), (sumJavaFenceNs / dN) / 1e6,
                allocMiBps);
        LOGGER.info(line);
        System.out.println(line);
        System.out.flush();
        REPORT_LINES.add(line);
    }

    private static void finishAndExit(Minecraft mc) {
        if (state == BenchState.DONE) {
            return;
        }
        state = BenchState.DONE;
        Path outFile = mc.gameDirectory.toPath().resolve("metality_bench_" + PHASE_TAG + ".log");
        try {
            Files.write(outFile, REPORT_LINES);
            LOGGER.info("[AutoBench] Wrote report to {}", outFile.toAbsolutePath());
        } catch (IOException ex) {
            LOGGER.warn("[AutoBench] Failed writing report: {}", ex.getMessage());
        }
        mc.stop();
    }
}
