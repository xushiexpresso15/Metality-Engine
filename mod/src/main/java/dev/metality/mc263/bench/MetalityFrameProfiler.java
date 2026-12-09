package dev.metality.mc263.bench;

import dev.metality.backend.MetalGpuDevice;
import dev.metality.mc263.renderpearl.MetalDeviceBackend;
import java.lang.management.ManagementFactory;
import java.lang.management.ThreadMXBean;
import java.util.Arrays;
import java.util.Optional;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * Strictly opt-in per-frame CPU + GPU + RenderPearl + GC allocation profiler.
 * Activated only when {@code -Dmetality.profileFrames=true} or {@code -Dmetality.autoBench=true};
 * otherwise every hook folds to a single static final boolean check.
 */
public final class MetalityFrameProfiler {

    private static final Logger LOGGER = LoggerFactory.getLogger("Metality/Profiler");

    public static final boolean PROFILE_FRAMES = Boolean.getBoolean("metality.profileFrames");
    public static final boolean AUTO_BENCH = Boolean.getBoolean("metality.autoBench");
    public static final boolean ENABLED = PROFILE_FRAMES || AUTO_BENCH;

    private static final com.sun.management.ThreadMXBean ALLOC_BEAN = resolveAllocBean();

    private static com.sun.management.ThreadMXBean resolveAllocBean() {
        if (!ENABLED) {
            return null;
        }
        try {
            ThreadMXBean base = ManagementFactory.getThreadMXBean();
            if (base instanceof com.sun.management.ThreadMXBean sunBean && sunBean.isThreadAllocatedMemorySupported()) {
                if (!sunBean.isThreadAllocatedMemoryEnabled()) {
                    sunBean.setThreadAllocatedMemoryEnabled(true);
                }
                return sunBean;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    public static final class FrameSample {
        public long frameWallNs;
        public long gpuNs;
        public long beginWaitNs;
        public long drawableWaitNs;
        public long fenceWaitNs;
        public int cbCount;

        public long levelRenderTotalNs;
        public long translucentOffscreenNs;
        public long entitySyncNs;
        public long worldDataSyncNs;
        public long shaderExecNs;
        public long presentBlitNs;
        public long presentSubmitNs;

        public int translucentDrawCount;
        public boolean translucentDidCopy;
        public int entityScannedCount;
        public int activeSectionsCount;

        public int rpSubmitCount;
        public int rpPassCount;
        public int rpDrawCallCount;
        public int rpWriteBufCount;
        public long rpWriteBufBytes;
        public int rpTexUploadCount;
        public int rpTexCopyCount;
        public int fenceAwaitCount;
        public long javaFenceAwaitNs;
        public long transientAllocBytes;
        public int transientOverflowSlabs;
        public long threadAllocBytes;
    }

    // Per-frame transient accumulators (render thread only)
    private static long frameStartNs = 0L;
    private static long lastFrameEndNs = 0L;
    private static long frameStartAllocBytes = -1L;

    private static long curLevelBeginNs = 0L;
    private static long curLevelTotalNs = 0L;
    private static long curTranslucentNs = 0L;
    private static int curTranslucentDraws = 0;
    private static boolean curTranslucentCopied = false;
    private static long curEntitySyncNs = 0L;
    private static int curEntitiesScanned = 0;
    private static long curWorldSyncNs = 0L;
    private static int curActiveSections = 0;
    private static long curShaderExecNs = 0L;
    private static long curPresentBlitNs = 0L;
    private static long curPresentSubmitNs = 0L;

    private static int curRpSubmitCount = 0;
    private static int curRpPassCount = 0;
    private static int curRpDrawCallCount = 0;
    private static int curRpWriteBufCount = 0;
    private static long curRpWriteBufBytes = 0L;
    private static int curRpTexUploadCount = 0;
    private static int curRpTexCopyCount = 0;
    private static int curFenceAwaitCount = 0;
    private static long curJavaFenceAwaitNs = 0L;
    private static long curTransientAllocBytes = 0L;
    private static int curTransientOverflowSlabs = 0;

    // Monotonic native stats snapshot from previous frame
    private static final long[] NATIVE_STATS_BUF = new long[7];
    private static boolean hasPrevNativeStats = false;
    private static long prevBeginWaitNs = 0L;
    private static long prevDrawableWaitNs = 0L;
    private static long prevFenceWaitNs = 0L;
    private static long prevCmdBuffers = 0L;

    private static final FrameSample LAST_SAMPLE = new FrameSample();

    // 1-second rolling log accumulators
    private static long winStartNs = System.nanoTime();
    private static int winFrames = 0;
    private static long winWallNsSum = 0L;
    private static long winGpuNsSum = 0L;
    private static long winLevelNsSum = 0L;
    private static long winTranslucentNsSum = 0L;
    private static long winEntityNsSum = 0L;
    private static long winWorldSyncNsSum = 0L;
    private static long winShaderNsSum = 0L;
    private static long winPresentNsSum = 0L;
    private static long winWaitNsSum = 0L;
    private static long winAllocBytesSum = 0L;
    private static int winCbSum = 0;
    private static int winPassSum = 0;
    private static int winDrawSum = 0;
    private static int winWriteBufSum = 0;

    private MetalityFrameProfiler() {}

    public static void onRenderFrameBegin() {
        if (!ENABLED) {
            return;
        }
        long now = System.nanoTime();
        frameStartNs = (lastFrameEndNs != 0L) ? lastFrameEndNs : now;
        frameStartAllocBytes = ALLOC_BEAN != null ? ALLOC_BEAN.getCurrentThreadAllocatedBytes() : -1L;

        curLevelBeginNs = 0L;
        curLevelTotalNs = 0L;
        curTranslucentNs = 0L;
        curTranslucentDraws = 0;
        curTranslucentCopied = false;
        curEntitySyncNs = 0L;
        curEntitiesScanned = 0;
        curWorldSyncNs = 0L;
        curActiveSections = 0;
        curShaderExecNs = 0L;
        curPresentBlitNs = 0L;
        curPresentSubmitNs = 0L;

        curRpSubmitCount = 0;
        curRpPassCount = 0;
        curRpDrawCallCount = 0;
        curRpWriteBufCount = 0;
        curRpWriteBufBytes = 0L;
        curRpTexUploadCount = 0;
        curRpTexCopyCount = 0;
        curFenceAwaitCount = 0;
        curJavaFenceAwaitNs = 0L;
        curTransientAllocBytes = 0L;
        curTransientOverflowSlabs = 0;
    }

    public static void onLevelRenderBegin() {
        if (ENABLED) {
            curLevelBeginNs = System.nanoTime();
        }
    }

    public static void onLevelRenderEnd() {
        if (ENABLED && curLevelBeginNs != 0L) {
            curLevelTotalNs += Math.max(0L, System.nanoTime() - curLevelBeginNs);
            curLevelBeginNs = 0L;
        }
    }

    public static void recordTranslucentOffscreen(long ns, int drawCount, boolean didDepthCopy) {
        if (ENABLED) {
            curTranslucentNs += ns;
            curTranslucentDraws += drawCount;
            curTranslucentCopied |= didDepthCopy;
        }
    }

    public static void recordEntitySync(long ns, int entityCount) {
        if (ENABLED) {
            curEntitySyncNs += ns;
            curEntitiesScanned = entityCount;
        }
    }

    public static void recordWorldDataSync(long ns, int activeSections) {
        if (ENABLED) {
            curWorldSyncNs += ns;
            curActiveSections = activeSections;
        }
    }

    public static void recordShaderExec(long ns) {
        if (ENABLED) {
            curShaderExecNs += ns;
        }
    }

    public static void recordPresentBlit(long ns) {
        if (ENABLED) {
            curPresentBlitNs += ns;
        }
    }

    public static void recordPresentSubmit(long ns) {
        if (ENABLED) {
            curPresentSubmitNs += ns;
        }
    }

    public static void recordRpSubmit() {
        if (ENABLED) curRpSubmitCount++;
    }

    public static void recordRpPassCreate() {
        if (ENABLED) curRpPassCount++;
    }

    public static void recordRpDrawCalls(int count) {
        if (ENABLED) curRpDrawCallCount += count;
    }

    public static void recordRpWriteBuffer(long bytes) {
        if (ENABLED) {
            curRpWriteBufCount++;
            curRpWriteBufBytes += bytes;
        }
    }

    public static void recordRpTexUpload() {
        if (ENABLED) curRpTexUploadCount++;
    }

    public static void recordRpTexCopy() {
        if (ENABLED) curRpTexCopyCount++;
    }

    public static void recordFenceAwait(long ns) {
        if (ENABLED) {
            curFenceAwaitCount++;
            curJavaFenceAwaitNs += ns;
        }
    }

    public static void recordTransientAlloc(long bytes, boolean overflowSlab) {
        if (ENABLED) {
            curTransientAllocBytes += bytes;
            if (overflowSlab) curTransientOverflowSlabs++;
        }
    }

    public static FrameSample onRenderFrameEnd(int mcFps) {
        if (!ENABLED) {
            return null;
        }
        long now = System.nanoTime();
        long wallNs = (frameStartNs != 0L) ? Math.max(1L, now - frameStartNs) : 1L;
        lastFrameEndNs = now;

        long allocEnd = ALLOC_BEAN != null ? ALLOC_BEAN.getCurrentThreadAllocatedBytes() : -1L;
        long allocDelta = (frameStartAllocBytes >= 0L && allocEnd >= frameStartAllocBytes)
                ? (allocEnd - frameStartAllocBytes)
                : 0L;

        long gpuNs = 0L;
        long dBeginWait = 0L;
        long dDrawableWait = 0L;
        long dFenceWait = 0L;
        int cbCount = 0;

        Optional<MetalDeviceBackend> backendOpt = MetalDeviceBackend.activeInstance();
        if (backendOpt.isPresent()) {
            MetalGpuDevice dev = backendOpt.get().metalDevice();
            dev.pollNativeFrameStats(NATIVE_STATS_BUF);
            gpuNs = NATIVE_STATS_BUF[0];
            long totBeginWait = NATIVE_STATS_BUF[1];
            long totDrawWait = NATIVE_STATS_BUF[2];
            long totFenceWait = NATIVE_STATS_BUF[3];
            long totCbs = NATIVE_STATS_BUF[4];
            if (hasPrevNativeStats) {
                dBeginWait = Math.max(0L, totBeginWait - prevBeginWaitNs);
                dDrawableWait = Math.max(0L, totDrawWait - prevDrawableWaitNs);
                dFenceWait = Math.max(0L, totFenceWait - prevFenceWaitNs);
                cbCount = (int) Math.max(0L, totCbs - prevCmdBuffers);
            }
            prevBeginWaitNs = totBeginWait;
            prevDrawableWaitNs = totDrawWait;
            prevFenceWaitNs = totFenceWait;
            prevCmdBuffers = totCbs;
            hasPrevNativeStats = true;
        }

        LAST_SAMPLE.frameWallNs = wallNs;
        LAST_SAMPLE.gpuNs = gpuNs;
        LAST_SAMPLE.beginWaitNs = dBeginWait;
        LAST_SAMPLE.drawableWaitNs = dDrawableWait;
        LAST_SAMPLE.fenceWaitNs = dFenceWait;
        LAST_SAMPLE.cbCount = cbCount;
        LAST_SAMPLE.levelRenderTotalNs = curLevelTotalNs;
        LAST_SAMPLE.translucentOffscreenNs = curTranslucentNs;
        LAST_SAMPLE.entitySyncNs = curEntitySyncNs;
        LAST_SAMPLE.worldDataSyncNs = curWorldSyncNs;
        LAST_SAMPLE.shaderExecNs = curShaderExecNs;
        LAST_SAMPLE.presentBlitNs = curPresentBlitNs;
        LAST_SAMPLE.presentSubmitNs = curPresentSubmitNs;
        LAST_SAMPLE.translucentDrawCount = curTranslucentDraws;
        LAST_SAMPLE.translucentDidCopy = curTranslucentCopied;
        LAST_SAMPLE.entityScannedCount = curEntitiesScanned;
        LAST_SAMPLE.activeSectionsCount = curActiveSections;
        LAST_SAMPLE.rpSubmitCount = curRpSubmitCount;
        LAST_SAMPLE.rpPassCount = curRpPassCount;
        LAST_SAMPLE.rpDrawCallCount = curRpDrawCallCount;
        LAST_SAMPLE.rpWriteBufCount = curRpWriteBufCount;
        LAST_SAMPLE.rpWriteBufBytes = curRpWriteBufBytes;
        LAST_SAMPLE.rpTexUploadCount = curRpTexUploadCount;
        LAST_SAMPLE.rpTexCopyCount = curRpTexCopyCount;
        LAST_SAMPLE.fenceAwaitCount = curFenceAwaitCount;
        LAST_SAMPLE.javaFenceAwaitNs = curJavaFenceAwaitNs;
        LAST_SAMPLE.transientAllocBytes = curTransientAllocBytes;
        LAST_SAMPLE.transientOverflowSlabs = curTransientOverflowSlabs;
        LAST_SAMPLE.threadAllocBytes = allocDelta;

        if (PROFILE_FRAMES && !AUTO_BENCH) {
            winFrames++;
            winWallNsSum += wallNs;
            winGpuNsSum += gpuNs;
            winLevelNsSum += curLevelTotalNs;
            winTranslucentNsSum += curTranslucentNs;
            winEntityNsSum += curEntitySyncNs;
            winWorldSyncNsSum += curWorldSyncNs;
            winShaderNsSum += curShaderExecNs;
            winPresentNsSum += curPresentBlitNs + curPresentSubmitNs;
            winWaitNsSum += dBeginWait + dDrawableWait + dFenceWait;
            winAllocBytesSum += allocDelta;
            winCbSum += cbCount;
            winPassSum += curRpPassCount;
            winDrawSum += curRpDrawCallCount;
            winWriteBufSum += curRpWriteBufCount;

            long elapsed = now - winStartNs;
            if (elapsed >= 1_000_000_000L && winFrames > 0) {
                double n = winFrames;
                double avgWallMs = (winWallNsSum / n) / 1e6;
                double avgGpuMs = (winGpuNsSum / n) / 1e6;
                double avgLevelMs = (winLevelNsSum / n) / 1e6;
                double avgTrMs = (winTranslucentNsSum / n) / 1e6;
                double avgEntMs = (winEntityNsSum / n) / 1e6;
                double avgSyncMs = (winWorldSyncNsSum / n) / 1e6;
                double avgShMs = (winShaderNsSum / n) / 1e6;
                double avgPresMs = (winPresentNsSum / n) / 1e6;
                double avgWaitMs = (winWaitNsSum / n) / 1e6;
                double allocMiBps = (winAllocBytesSum / (1024.0 * 1024.0)) / (elapsed / 1e9);
                LOGGER.info(String.format(
                        "[Profile] mcFps=%d realFps=%.1f wall=%.2fms gpu=%.2fms | level=%.2fms (tr=%.2fms ent=%.2fms sync=%.2fms shader=%.2fms) pres=%.2fms nativeWait=%.2fms | cbs=%.1f pass=%.1f draws=%.0f wbuf=%.1f | alloc=%.0fMiB/s",
                        mcFps, 1000.0 / avgWallMs, avgWallMs, avgGpuMs,
                        avgLevelMs, avgTrMs, avgEntMs, avgSyncMs, avgShMs, avgPresMs, avgWaitMs,
                        winCbSum / n, winPassSum / n, winDrawSum / n, winWriteBufSum / n,
                        allocMiBps));
                winStartNs = now;
                winFrames = 0;
                winWallNsSum = winGpuNsSum = winLevelNsSum = winTranslucentNsSum = 0L;
                winEntityNsSum = winWorldSyncNsSum = winShaderNsSum = winPresentNsSum = winWaitNsSum = 0L;
                winAllocBytesSum = 0L;
                winCbSum = winPassSum = winDrawSum = winWriteBufSum = 0;
            }
        }
        return LAST_SAMPLE;
    }

    public static double percentileMs(long[] sortedNs, double pct) {
        if (sortedNs.length == 0) {
            return 0.0;
        }
        int idx = Math.clamp((int) Math.round((pct / 100.0) * (sortedNs.length - 1)), 0, sortedNs.length - 1);
        return sortedNs[idx] / 1e6;
    }

    public static long[] sortedCopy(long[] raw, int count) {
        long[] copy = Arrays.copyOf(raw, count);
        Arrays.sort(copy);
        return copy;
    }
}
