package dev.metality.mc263.shader;

import dev.metality.backend.MetalGpuBuffer;
import dev.metality.backend.MetalGpuTexture;
import dev.metality.mc263.renderpearl.MetalPearlBuffer;
import dev.metality.mc263.renderpearl.MetalRenderPipeline;
import dev.metality.nativebridge.MetalityFFM;
import dev.metality.raytracing.HardwareRayTracingScene;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteOrder;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * 零 GC 實體網格陰影錄製器：在主世界固體與半透明實體 Pass 期間捕捉真實 Minecraft 實體／玩家
 * 繪製參數（模型矩陣、頂點緩衝、索引緩衝、皮膚貼圖），於後處理前光柵化至專屬 1536x1536 實體陰影圖。
 */
public final class Mc263EntityShadowRecorder {

    private static final Logger LOGGER = LoggerFactory.getLogger("MetalityEntityShadow");
    public static final int MAX_ENTITY_DRAWS = 512;
    private static final int DRAW_BYTES = MetalityFFM.ENTITY_MESH_DRAW_BYTES; // 224 bytes
    private static final ValueLayout.OfFloat FLOAT_LE = ValueLayout.JAVA_FLOAT.withOrder(ByteOrder.LITTLE_ENDIAN);
    private static final ValueLayout.OfLong LONG_LE = ValueLayout.JAVA_LONG.withOrder(ByteOrder.LITTLE_ENDIAN);
    private static final ValueLayout.OfInt INT_LE = ValueLayout.JAVA_INT.withOrder(ByteOrder.LITTLE_ENDIAN);

    private static final Arena ARENA = Arena.ofAuto();
    private static final MemorySegment STAGING = ARENA.allocate((long) MAX_ENTITY_DRAWS * DRAW_BYTES, 16L);

    private static volatile boolean recording = false;
    private static volatile boolean shadowCaptureOnly = false;
    private static volatile boolean loggedFirstCapture = false;
    private static volatile boolean loggedFirstPersonCapture = false;
    private static String firstCapturedPipeline = "";
    private static int drawCount = 0;
    private static EntityRenderState firstPersonPlayerState = null;

    private Mc263EntityShadowRecorder() {}

    public static void beginFrame() {
        recording = false;
        shadowCaptureOnly = false;
        drawCount = 0;
    }

    public static void setRecording(boolean active) {
        recording = active;
    }

    public static boolean isRecording() {
        return recording;
    }

    public static void setShadowCaptureOnly(boolean active) {
        shadowCaptureOnly = active;
    }

    public static boolean isShadowCaptureOnly() {
        return shadowCaptureOnly;
    }

    public static void setFirstPersonPlayerState(EntityRenderState state) {
        firstPersonPlayerState = state;
    }

    public static EntityRenderState consumeFirstPersonPlayerState() {
        EntityRenderState state = firstPersonPlayerState;
        firstPersonPlayerState = null;
        return state;
    }

    public static void noteFirstPersonDrawsCaptured(int addedDraws) {
        if (addedDraws > 0 && !loggedFirstPersonCapture) {
            loggedFirstPersonCapture = true;
            LOGGER.info("[Metality] First-person player real 3D shadow capture active ({} draws)", addedDraws);
        }
    }

    public static int recordedCount() {
        return drawCount;
    }

    public static void recordDraw(
            MetalRenderPipeline pipeline,
            MetalPearlBuffer vb0,
            long vb0Off,
            MetalGpuBuffer indexBuffer,
            long ibOff,
            int indexCount,
            int baseVertex,
            int instanceCount,
            boolean isU16,
            MetalPearlBuffer dynBuf,
            long dynOff,
            MetalGpuTexture tex0
    ) {
        if (!recording || drawCount >= MAX_ENTITY_DRAWS || pipeline == null || !pipeline.isEntityShadowCaster()) {
            return;
        }
        if (vb0 == null || vb0.isClosed() || dynBuf == null || dynBuf.isClosed()
                || indexCount <= 0 || instanceCount <= 0) {
            return;
        }
        int stride = pipeline.vb0Stride();
        int posOff = pipeline.entityPosOffset();
        if (stride < 12 || posOff < 0 || (posOff + 12) > stride) {
            return;
        }
        MetalGpuBuffer nativeVb0 = vb0.nativeBuffer();
        if (nativeVb0 == null || nativeVb0.handle() == 0L) {
            return;
        }
        MetalGpuBuffer nativeDyn = dynBuf.nativeBuffer();
        if (nativeDyn == null || dynOff < 0L || (dynOff + 128L) > nativeDyn.sizeBytes()) {
            return;
        }

        long base = (long) drawCount * DRAW_BYTES;
        MemorySegment dynSeg = nativeDyn.cpuSegment();
        // [0..63] model_view, [64..127] tex_mat
        MemorySegment.copy(dynSeg, dynOff, STAGING, base, 128L);

        // [128..143] model_offset[3] + alpha_ref
        if (dynOff + 156L <= nativeDyn.sizeBytes()) {
            STAGING.set(FLOAT_LE, base + 128L, dynSeg.get(FLOAT_LE, dynOff + 144L));
            STAGING.set(FLOAT_LE, base + 132L, dynSeg.get(FLOAT_LE, dynOff + 148L));
            STAGING.set(FLOAT_LE, base + 136L, dynSeg.get(FLOAT_LE, dynOff + 152L));
        } else {
            STAGING.set(FLOAT_LE, base + 128L, 0.0f);
            STAGING.set(FLOAT_LE, base + 132L, 0.0f);
            STAGING.set(FLOAT_LE, base + 136L, 0.0f);
        }
        STAGING.set(FLOAT_LE, base + 140L, pipeline.entityShadowAlphaRef());

        // [144..183] buffer & texture handles + byte offsets
        STAGING.set(LONG_LE, base + 144L, nativeVb0.handle());
        STAGING.set(LONG_LE, base + 152L, Math.max(0L, vb0Off));
        long ibHandle = (indexBuffer != null) ? indexBuffer.handle() : 0L;
        STAGING.set(LONG_LE, base + 160L, ibHandle);
        STAGING.set(LONG_LE, base + 168L, ibHandle != 0L ? Math.max(0L, ibOff) : 0L);
        STAGING.set(LONG_LE, base + 176L, (tex0 != null) ? tex0.handle() : 0L);

        // [184..223] draw counts, vertex offsets & flags
        STAGING.set(INT_LE, base + 184L, indexCount);
        STAGING.set(INT_LE, base + 188L, baseVertex);
        STAGING.set(INT_LE, base + 192L, instanceCount);
        STAGING.set(INT_LE, base + 196L, stride);
        STAGING.set(INT_LE, base + 200L, posOff);
        int uvOff = pipeline.entityUvOffset();
        STAGING.set(INT_LE, base + 204L, (uvOff >= 0 && (uvOff + 8) <= stride) ? uvOff : 0xFFFFFFFF);
        STAGING.set(INT_LE, base + 208L, isU16 ? 1 : 0);
        STAGING.set(INT_LE, base + 212L, 0);
        STAGING.set(LONG_LE, base + 216L, 0L);

        if (drawCount == 0) {
            firstCapturedPipeline = pipeline.name() != null ? pipeline.name() : "<unnamed>";
        }
        drawCount++;
    }

    public static void uploadToScene(HardwareRayTracingScene scene) {
        recording = false;
        if (drawCount > 0 && !loggedFirstCapture) {
            loggedFirstCapture = true;
            LOGGER.info("[Metality] Real entity shadow capture active ({} draws, first pipeline={})",
                    drawCount, firstCapturedPipeline);
        }
        if (scene != null) {
            scene.setEntityMeshDraws(drawCount > 0 ? STAGING : MemorySegment.NULL, drawCount);
        }
    }
}
