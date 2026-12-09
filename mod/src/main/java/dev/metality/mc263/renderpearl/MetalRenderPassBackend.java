package dev.metality.mc263.renderpearl;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.backend.api.RenderPassBackend;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.metality.backend.MetalGpuBuffer;
import dev.metality.backend.MetalGpuTexture;
import dev.metality.backend.MetalRenderPass;
import dev.metality.mc263.shader.Mc263EntityShadowRecorder;
import dev.metality.mc263.shader.Mc263IrisBridge;
import dev.metality.nativebridge.MetalityFFM;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.util.Arrays;
import java.util.function.Supplier;
import org.lwjgl.PointerBuffer;

/**
 * 將 RenderPearl RenderPass 指令即時錄製至原生 MTLRenderCommandEncoder。
 */
public final class MetalRenderPassBackend implements RenderPassBackend {

    private static final int[] EMPTY_INT_ARRAY = new int[0];
    private static final Arena SCRATCH_ARENA = Arena.ofAuto();
    private static final ThreadLocal<MemorySegment> PUSH_CONST_SCRATCH =
            ThreadLocal.withInitial(() -> SCRATCH_ARENA.allocate(4096L, 16L));
    private static final ThreadLocal<MemorySegment[]> MULTI_DRAW_SCRATCH =
            ThreadLocal.withInitial(() -> new MemorySegment[3]);

    private static MemorySegment ensureScratch(int slot, long minBytes) {
        MemorySegment[] arr = MULTI_DRAW_SCRATCH.get();
        MemorySegment seg = arr[slot];
        if (seg == null || seg.byteSize() < minBytes) {
            long alloc = Math.max(4096L, Long.highestOneBit(minBytes - 1L) << 1);
            seg = SCRATCH_ARENA.allocate(alloc, 16L);
            arr[slot] = seg;
        }
        return seg;
    }

    private static MemorySegment toNativeIntSegment(IntBuffer buf, int count, int scratchSlot) {
        if (buf == null) {
            return MemorySegment.NULL;
        }
        if (buf.isDirect()) {
            return MemorySegment.ofBuffer(buf);
        }
        MemorySegment seg = ensureScratch(scratchSlot, (long) count * 4L);
        if (buf.hasArray()) {
            MemorySegment.copy(buf.array(), buf.arrayOffset() + buf.position(), seg, ValueLayout.JAVA_INT, 0L, count);
        } else {
            int base = buf.position();
            for (int i = 0; i < count; ++i) {
                seg.setAtIndex(ValueLayout.JAVA_INT, i, buf.get(base + i));
            }
        }
        return seg;
    }

    private final MetalDeviceBackend deviceBackend;
    private final MetalRenderPass nativePass;
    private final int[] colorFormats;
    private final int depthFormat;
    private final int passWidth;
    private final int passHeight;
    private final boolean irisIntercept;
    private final boolean shadowCaptureOnly;

    private MetalRenderPipeline boundPipeline;
    private long lastPso = -1L;
    private float lastDepthBiasConst = 0.0f;
    private float lastDepthBiasSlope = 0.0f;
    private boolean hasDepthBias = false;
    private int drawCallCount = 0;
    private MetalPearlBuffer boundIndexBuffer;
    private IndexType boundIndexType = IndexType.INT;
    private MetalPearlBuffer boundVb0;
    private long boundVb0Off = 0L;
    private MetalPearlBuffer boundVb1;
    private long boundVb1Off = 0L;
    private MetalPearlTextureView irisTex0;
    private MetalPearlSampler irisSamp0;
    private MetalPearlTextureView irisTex1;
    private MetalPearlSampler irisSamp1;
    private MetalPearlTextureView irisTex2;
    private MetalPearlSampler irisSamp2;
    private MetalPearlBuffer dynTransformsBuf;
    private long dynTransformsOff = 0L;
    private final MetalPearlBuffer[] boundUbBuf = new MetalPearlBuffer[16];
    private final long[] boundUbOff = new long[16];
    private final MetalGpuTexture[] boundTex = new MetalGpuTexture[16];
    private MetalPearlBuffer terrainUniformBuf;
    private long terrainUniformOff = 0L;
    private MetalPearlBuffer chunkSectionBuf;
    private long chunkSectionOff = 0L;
    private boolean ended = false;
    private final long[] cachedUbHandle = new long[16];
    private final long[] cachedUbOffset = new long[16];
    private final long[] cachedTexHandle = new long[16];
    private final long[] cachedSampHandle = new long[16];
    private final long[] cachedVbHandle = new long[8];
    private final long[] cachedVbOffset = new long[8];

    public MetalRenderPassBackend(
            MetalDeviceBackend deviceBackend,
            MetalRenderPass nativePass,
            int colorFormat,
            int depthFormat,
            int passWidth,
            int passHeight
    ) {
        this(
                deviceBackend,
                nativePass,
                colorFormat != 0 ? new int[]{colorFormat} : EMPTY_INT_ARRAY,
                depthFormat,
                passWidth,
                passHeight,
                false,
                false
        );
    }

    public MetalRenderPassBackend(
            MetalDeviceBackend deviceBackend,
            MetalRenderPass nativePass,
            int[] colorFormats,
            int depthFormat,
            int passWidth,
            int passHeight,
            boolean irisIntercept
    ) {
        this(
                deviceBackend,
                nativePass,
                colorFormats,
                depthFormat,
                passWidth,
                passHeight,
                irisIntercept,
                false
        );
    }

    public MetalRenderPassBackend(
            MetalDeviceBackend deviceBackend,
            MetalRenderPass nativePass,
            int[] colorFormats,
            int depthFormat,
            int passWidth,
            int passHeight,
            boolean irisIntercept,
            boolean shadowCaptureOnly
    ) {
        this.deviceBackend = deviceBackend;
        this.nativePass = nativePass;
        this.colorFormats = colorFormats != null ? colorFormats : EMPTY_INT_ARRAY;
        this.depthFormat = depthFormat;
        this.passWidth = Math.max(1, passWidth);
        this.passHeight = Math.max(1, passHeight);
        this.irisIntercept = irisIntercept;
        this.shadowCaptureOnly = shadowCaptureOnly;
        Arrays.fill(this.cachedUbOffset, -1L);
        Arrays.fill(this.cachedVbOffset, -1L);
        if (!irisIntercept && !shadowCaptureOnly && this.nativePass != null) {
            this.nativePass.setViewport(0.0f, 0.0f, this.passWidth, this.passHeight, 0.0f, 1.0f);
        }
    }

    @Override
    public void pushDebugGroup(Supplier<String> label) {
        // 保留低開銷：Apple Metal Frame Capture 標籤可透過 MTLCommandEncoder 除錯標記擴展
    }

    @Override
    public void popDebugGroup() {
    }

    @Override
    public void setPipeline(BackendRenderPipeline pipeline) {
        if (ended || !(pipeline instanceof MetalRenderPipeline metalPipeline)) {
            return;
        }
        if (this.boundPipeline == metalPipeline) {
            return;
        }
        this.boundPipeline = metalPipeline;
        this.irisTex0 = null;
        this.irisSamp0 = null;
        this.irisTex1 = null;
        this.irisSamp1 = null;
        this.irisTex2 = null;
        this.irisSamp2 = null;
        if (shadowCaptureOnly || (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive())) {
            return;
        }
        long pso = metalPipeline.getOrCreatePso(colorFormats, depthFormat);
        if (pso != lastPso) {
            lastPso = pso;
            nativePass.setPipeline(pso);
        }
        float dbc = metalPipeline.depthBiasConstant();
        float dbs = metalPipeline.depthBiasSlope();
        if (!hasDepthBias || dbc != lastDepthBiasConst || dbs != lastDepthBiasSlope) {
            hasDepthBias = true;
            lastDepthBiasConst = dbc;
            lastDepthBiasSlope = dbs;
            nativePass.setDepthBias(dbc, dbs);
        }
    }

    public int drawCallCount() {
        return drawCallCount;
    }

    @Override
    public void setUniform(int index, Object value) {
        if (ended || value == null) {
            return;
        }
        if (!irisIntercept) {
            if (value instanceof TextureViewAndSampler tvs) {
                if (tvs.view() instanceof MetalPearlTextureView texView && tvs.sampler() instanceof MetalPearlSampler sampler) {
                    MetalGpuTexture nativeTex = texView.resolvedNativeTexture();
                    if (index >= 0 && index < 16) {
                        boundTex[index] = nativeTex;
                    }
                    if (shadowCaptureOnly) {
                        return;
                    }
                    long texH = nativeTex.handle();
                    long sampH = sampler.nativeHandle();
                    if (index >= 0 && index < 16) {
                        if (cachedTexHandle[index] == texH && cachedSampHandle[index] == sampH) {
                            return;
                        }
                        cachedTexHandle[index] = texH;
                        cachedSampHandle[index] = sampH;
                    }
                    nativePass.bindSampler(index, nativeTex, sampH);
                }
                return;
            }
            BindGroupLayout.UniformDescription desc = boundPipeline != null ? boundPipeline.uniformAt(index) : null;
            boolean isTexelBuffer = desc != null && desc.type() == UniformType.TEXEL_BUFFER;
            MetalPearlBuffer buf = null;
            long off = 0L;
            long len = 0L;
            if (value instanceof GpuBufferSlice slice && slice.buffer() instanceof MetalPearlBuffer sb) {
                buf = sb;
                off = slice.offset();
                len = slice.length();
            } else if (value instanceof MetalPearlBuffer mb) {
                buf = mb;
                off = 0L;
                len = mb.size();
            }
            if (buf != null) {
                if (isTexelBuffer) {
                    if (shadowCaptureOnly) {
                        return;
                    }
                    if (index >= 0 && index < 16) {
                        boundUbBuf[index] = null;
                        boundUbOff[index] = 0L;
                        cachedUbHandle[index] = 0L;
                        cachedUbOffset[index] = -1L;
                    }
                    nativePass.bindTexelBuffer(index, buf.nativeBuffer(), off, len,
                            MetalFormatMapper.mapPixelFormat(desc.gpuFormat()));
                } else {
                    if (index >= 0 && index < 16) {
                        boundUbBuf[index] = buf;
                        boundUbOff[index] = off;
                    }
                    if (boundPipeline != null && index == boundPipeline.dynTransformsIndex()) {
                        dynTransformsBuf = buf;
                        dynTransformsOff = off;
                    } else if (desc != null && "DynamicTransforms".equals(desc.name())) {
                        dynTransformsBuf = buf;
                        dynTransformsOff = off;
                    }
                    if (shadowCaptureOnly) {
                        return;
                    }
                    MetalGpuBuffer nativeBuf = buf.nativeBuffer();
                    long bufH = nativeBuf.handle();
                    if (index >= 0 && index < 16) {
                        if (cachedUbHandle[index] == bufH && cachedUbOffset[index] == off) {
                            return;
                        }
                        cachedUbHandle[index] = bufH;
                        cachedUbOffset[index] = off;
                    }
                    nativePass.bindUniformBuffer(index, nativeBuf, off);
                }
            }
            return;
        }
        BindGroupLayout.UniformDescription desc = boundPipeline != null ? boundPipeline.uniformAt(index) : null;
        String uName = desc != null ? desc.name() : null;
        if (value instanceof TextureViewAndSampler tvs) {
            if (tvs.view() instanceof MetalPearlTextureView texView && tvs.sampler() instanceof MetalPearlSampler sampler) {
                if ("Sampler2".equals(uName) || (uName == null && index == 2)) {
                    irisTex2 = texView;
                    irisSamp2 = sampler;
                } else if ("Sampler1".equals(uName) || (uName == null && index == 1)) {
                    irisTex1 = texView;
                    irisSamp1 = sampler;
                } else if ("Sampler0".equals(uName) || (uName == null && index == 0)) {
                    irisTex0 = texView;
                    irisSamp0 = sampler;
                }
                if (!Mc263IrisBridge.isMainPassInterceptActive()) {
                    nativePass.bindSampler(index, texView.resolvedNativeTexture(), sampler.nativeHandle());
                }
            }
            return;
        }
        boolean isTexelBuffer = desc != null && desc.type() == UniformType.TEXEL_BUFFER;
        MetalPearlBuffer buf = null;
        long off = 0L;
        long len = 0L;
        if (value instanceof GpuBufferSlice slice && slice.buffer() instanceof MetalPearlBuffer sb) {
            buf = sb;
            off = slice.offset();
            len = slice.length();
        } else if (value instanceof MetalPearlBuffer mb) {
            buf = mb;
            off = 0L;
            len = mb.size();
        }
        if (buf == null) {
            return;
        }
        if ("DynamicTransforms".equals(uName)) {
            dynTransformsBuf = buf;
            dynTransformsOff = off;
        } else if ("TerrainUniform".equals(uName)) {
            terrainUniformBuf = buf;
            terrainUniformOff = off;
        } else if ("ChunkSection".equals(uName)) {
            chunkSectionBuf = buf;
            chunkSectionOff = off;
        }
        if (Mc263IrisBridge.isMainPassInterceptActive()) {
            return;
        }
        if (isTexelBuffer) {
            int pixFmt = MetalFormatMapper.mapPixelFormat(desc.gpuFormat());
            nativePass.bindTexelBuffer(index, buf.nativeBuffer(), off, len, pixFmt);
        } else {
            nativePass.bindUniformBuffer(index, buf.nativeBuffer(), off);
        }
    }

    @Override
    public void pushConstants(ByteBuffer value) {
        if (ended || shadowCaptureOnly || value == null || value.remaining() == 0) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive()) {
            return;
        }
        if (MetalityFFM.PUSH_CONSTANT_SLOT >= 0 && MetalityFFM.PUSH_CONSTANT_SLOT < 16) {
            cachedUbHandle[MetalityFFM.PUSH_CONSTANT_SLOT] = 0L;
            cachedUbOffset[MetalityFFM.PUSH_CONSTANT_SLOT] = -1L;
        }
        int len = Math.min(4096, value.remaining());
        if (value.isDirect()) {
            nativePass.bindUniformInline(MetalityFFM.PUSH_CONSTANT_SLOT, MemorySegment.ofBuffer(value), len);
        } else {
            MemorySegment seg = PUSH_CONST_SCRATCH.get();
            if (value.hasArray()) {
                MemorySegment.copy(value.array(), value.arrayOffset() + value.position(), seg, ValueLayout.JAVA_BYTE, 0L, len);
            } else {
                ByteBuffer dup = value.duplicate();
                dup.limit(dup.position() + len);
                seg.asSlice(0L, len).asByteBuffer().put(dup);
            }
            nativePass.bindUniformInline(MetalityFFM.PUSH_CONSTANT_SLOT, seg, len);
        }
    }

    @Override
    public void enableScissor(int x, int y, int width, int height) {
        if (ended || shadowCaptureOnly) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive()) {
            return;
        }
        int sx = Math.max(0, Math.min(x, passWidth));
        int sy = Math.max(0, Math.min(y, passHeight));
        int sw = Math.max(0, Math.min(width, passWidth - sx));
        int sh = Math.max(0, Math.min(height, passHeight - sy));
        if (sw > 0 && sh > 0) {
            nativePass.enableScissor(sx, sy, sw, sh);
        }
    }

    @Override
    public void disableScissor() {
        if (!ended && !shadowCaptureOnly && !(irisIntercept && Mc263IrisBridge.isMainPassInterceptActive())) {
            nativePass.enableScissor(0, 0, passWidth, passHeight);
        }
    }

    @Override
    public void setVertexBuffer(int slot, GpuBufferSlice vertexBuffer) {
        if (ended || vertexBuffer == null || !(vertexBuffer.buffer() instanceof MetalPearlBuffer buf)) {
            return;
        }
        if (slot == 0) {
            boundVb0 = buf;
            boundVb0Off = vertexBuffer.offset();
        } else if (slot == 1) {
            boundVb1 = buf;
            boundVb1Off = vertexBuffer.offset();
        }
        if (shadowCaptureOnly || (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive())) {
            return;
        }
        MetalGpuBuffer nativeVb = buf.nativeBuffer();
        long vbOff = vertexBuffer.offset();
        if (!irisIntercept && slot >= 0 && slot < 8) {
            long vbH = nativeVb.handle();
            if (cachedVbHandle[slot] == vbH && cachedVbOffset[slot] == vbOff) {
                return;
            }
            cachedVbHandle[slot] = vbH;
            cachedVbOffset[slot] = vbOff;
        }
        nativePass.bindVertexBuffer(MetalityFFM.VERTEX_BUFFER_SLOT_BASE + slot, nativeVb, vbOff);
    }

    private boolean prepareIrisIfActive(boolean isIndexed, int instanceCount) {
        if (!irisIntercept || !Mc263IrisBridge.isMainPassInterceptActive()) {
            return false;
        }
        MetalPearlBuffer effDyn = (boundPipeline != null && boundPipeline.usesDynamicTransforms()) ? dynTransformsBuf : null;
        MetalPearlBuffer effTerr = (boundPipeline != null && boundPipeline.usesTerrainUniform()) ? terrainUniformBuf : null;
        MetalPearlBuffer effChunk = (boundPipeline != null && boundPipeline.usesChunkSection()) ? chunkSectionBuf : null;
        MetalPearlBuffer effVb1 = (boundPipeline != null && boundPipeline.hasVb1()) ? boundVb1 : null;
        long effVb1Off = effVb1 != null ? boundVb1Off : 0L;
        long effChunkOff = effChunk != null ? chunkSectionOff : 0L;
        if (Mc263IrisBridge.isShadowPassActive()) {
            return Mc263IrisBridge.prepareAndBeginIrisShadowDraw(
                    boundPipeline,
                    boundVb0, boundVb0Off,
                    effVb1, effVb1Off,
                    irisTex0, irisSamp0,
                    irisTex2, irisSamp2,
                    effTerr, terrainUniformOff,
                    effChunk, effChunkOff
            );
        }
        return Mc263IrisBridge.prepareAndBeginIrisDraw(
                boundPipeline,
                boundVb0, boundVb0Off,
                effVb1, effVb1Off,
                irisTex0, irisSamp0,
                irisTex1, irisSamp1,
                irisTex2, irisSamp2,
                effDyn, dynTransformsOff,
                effTerr, terrainUniformOff,
                effChunk, effChunkOff,
                isIndexed,
                instanceCount
        );
    }

    @Override
    public void setIndexBuffer(GpuBuffer indexBuffer, IndexType indexType) {
        if (indexBuffer instanceof MetalPearlBuffer buf) {
            this.boundIndexBuffer = buf;
            this.boundIndexType = indexType != null ? indexType : IndexType.INT;
        } else {
            this.boundIndexBuffer = null;
        }
    }

    private void recordEntityShadowDraw(
            MetalGpuBuffer indexBuffer,
            long ibOff,
            int indexCount,
            int baseVertex,
            int instanceCount,
            boolean isU16
    ) {
        if (irisIntercept || !Mc263EntityShadowRecorder.isRecording()
                || boundPipeline == null || !boundPipeline.isEntityShadowCaster()) {
            return;
        }
        int dynIdx = boundPipeline.dynTransformsIndex();
        MetalPearlBuffer dBuf = (dynIdx >= 0 && dynIdx < 16 && boundUbBuf[dynIdx] != null)
                ? boundUbBuf[dynIdx]
                : dynTransformsBuf;
        long dOff = (dynIdx >= 0 && dynIdx < 16 && boundUbBuf[dynIdx] != null)
                ? boundUbOff[dynIdx]
                : dynTransformsOff;
        int sampIdx = boundPipeline.sampler0Index();
        MetalGpuTexture t0 = (sampIdx >= 0 && sampIdx < 16) ? boundTex[sampIdx] : boundTex[0];
        Mc263EntityShadowRecorder.recordDraw(
                boundPipeline, boundVb0, boundVb0Off,
                indexBuffer, ibOff, indexCount, baseVertex, instanceCount, isU16,
                dBuf, dOff, t0
        );
    }

    @Override
    public void drawIndexed(int indexCount, int instanceCount, int firstIndex, int vertexOffset, int firstInstance) {
        if (ended || boundIndexBuffer == null || indexCount <= 0 || instanceCount <= 0) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive() && !prepareIrisIfActive(true, instanceCount)) {
            return;
        }
        long byteOffset = (long) firstIndex * boundIndexType.bytes;
        boolean isU16 = boundIndexType == IndexType.SHORT;
        recordEntityShadowDraw(boundIndexBuffer.nativeBuffer(), byteOffset, indexCount, vertexOffset, instanceCount, isU16);
        if (shadowCaptureOnly) {
            return;
        }
        drawCallCount++;
        nativePass.drawIndexedInstanced(
                boundIndexBuffer.nativeBuffer(),
                byteOffset,
                indexCount,
                isU16,
                instanceCount,
                vertexOffset,
                firstInstance
        );
    }

    @Override
    public void multiDrawIndexed(IntBuffer drawParameters, int instanceCount, int firstInstance, int drawCount) {
        if (ended || boundIndexBuffer == null || drawParameters == null || drawCount <= 0 || instanceCount <= 0) {
            return;
        }
        int effDrawCount = Math.min(drawCount, drawParameters.remaining() / 3);
        if (effDrawCount <= 0) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive() && !prepareIrisIfActive(true, instanceCount)) {
            return;
        }
        boolean isU16 = boundIndexType == IndexType.SHORT;
        if (effDrawCount == 1) {
            int pos = drawParameters.position();
            int indexCount = drawParameters.get(pos);
            if (indexCount > 0) {
                int firstIndex = drawParameters.get(pos + 1);
                int vertexOffset = drawParameters.get(pos + 2);
                long byteOffset = (long) firstIndex * boundIndexType.bytes;
                recordEntityShadowDraw(boundIndexBuffer.nativeBuffer(), byteOffset, indexCount, vertexOffset, instanceCount, isU16);
                if (shadowCaptureOnly) {
                    return;
                }
                drawCallCount++;
                nativePass.drawIndexedInstanced(
                        boundIndexBuffer.nativeBuffer(), byteOffset, indexCount, isU16,
                        instanceCount, vertexOffset, firstInstance
                );
            }
            return;
        }
        int countInts = effDrawCount * 3;
        if (!irisIntercept && Mc263EntityShadowRecorder.isRecording()) {
            int pos = drawParameters.position();
            for (int di = 0; di < effDrawCount; ++di) {
                int idxCnt = drawParameters.get(pos + di * 3);
                if (idxCnt > 0) {
                    int fIdx = drawParameters.get(pos + di * 3 + 1);
                    int vOff = drawParameters.get(pos + di * 3 + 2);
                    recordEntityShadowDraw(
                            boundIndexBuffer.nativeBuffer(), (long) fIdx * boundIndexType.bytes,
                            idxCnt, vOff, instanceCount, isU16
                    );
                }
            }
        }
        if (shadowCaptureOnly) {
            return;
        }
        MemorySegment paramsSeg = toNativeIntSegment(drawParameters, countInts, 0);
        drawCallCount += effDrawCount;
        nativePass.multiDrawIndexedPacked(
                boundIndexBuffer.nativeBuffer(), isU16, paramsSeg, instanceCount, firstInstance, effDrawCount
        );
    }

    @Override
    public void multiDrawIndexed(PointerBuffer firstIndexOffsets, IntBuffer indexCounts, IntBuffer vertexOffsets, int drawCount) {
        if (ended || boundIndexBuffer == null || drawCount <= 0) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive() && !prepareIrisIfActive(true, 1)) {
            return;
        }
        boolean isU16 = boundIndexType == IndexType.SHORT;
        if (drawCount == 1) {
            int count = indexCounts.get(indexCounts.position());
            if (count > 0) {
                long byteOffset = firstIndexOffsets.get(firstIndexOffsets.position());
                int baseVertex = vertexOffsets != null ? vertexOffsets.get(vertexOffsets.position()) : 0;
                recordEntityShadowDraw(boundIndexBuffer.nativeBuffer(), byteOffset, count, baseVertex, 1, isU16);
                if (shadowCaptureOnly) {
                    return;
                }
                drawCallCount++;
                nativePass.drawIndexedInstanced(
                        boundIndexBuffer.nativeBuffer(), byteOffset, count, isU16, 1, baseVertex, 0
                );
            }
            return;
        }
        if (!irisIntercept && Mc263EntityShadowRecorder.isRecording()) {
            int fBase = firstIndexOffsets.position();
            int cBase = indexCounts.position();
            int vBase = vertexOffsets != null ? vertexOffsets.position() : 0;
            for (int di = 0; di < drawCount; ++di) {
                int cnt = indexCounts.get(cBase + di);
                if (cnt > 0) {
                    long off = firstIndexOffsets.get(fBase + di);
                    int bv = vertexOffsets != null ? vertexOffsets.get(vBase + di) : 0;
                    recordEntityShadowDraw(boundIndexBuffer.nativeBuffer(), off, cnt, bv, 1, isU16);
                }
            }
        }
        if (shadowCaptureOnly) {
            return;
        }
        MemorySegment offsetsSeg = MemorySegment.ofAddress(firstIndexOffsets.address()).reinterpret((long) drawCount * 8L);
        MemorySegment countsSeg = toNativeIntSegment(indexCounts, drawCount, 1);
        MemorySegment vtxSeg = toNativeIntSegment(vertexOffsets, drawCount, 2);
        drawCallCount += drawCount;
        nativePass.multiDrawIndexedArrays(
                boundIndexBuffer.nativeBuffer(), isU16, offsetsSeg, countsSeg, vtxSeg, drawCount
        );
    }

    @Override
    public void drawIndexedIndirect(GpuBufferSlice commands, int drawCount) {
        if (ended || shadowCaptureOnly || boundIndexBuffer == null || commands == null || drawCount <= 0
                || !(commands.buffer() instanceof MetalPearlBuffer cmdBuf)) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive() && !prepareIrisIfActive(true, 1)) {
            return;
        }
        boolean isU16 = boundIndexType == IndexType.SHORT;
        drawCallCount += drawCount;
        nativePass.drawIndexedIndirect(
                boundIndexBuffer.nativeBuffer(),
                isU16,
                cmdBuf.nativeBuffer(),
                commands.offset(),
                drawCount
        );
    }

    @Override
    public void draw(int vertexCount, int instanceCount, int firstVertex, int firstInstance) {
        if (ended || vertexCount <= 0 || instanceCount <= 0) {
            return;
        }
        if (irisIntercept && Mc263IrisBridge.isMainPassInterceptActive() && !prepareIrisIfActive(false, instanceCount)) {
            return;
        }
        if (boundPipeline != null && boundPipeline.isQuads()) {
            int quadCount = vertexCount / 4;
            int indexCount = quadCount * 6;
            if (indexCount > 0) {
                MetalGpuBuffer quadIdx = deviceBackend.ensureSequentialQuadIndexBuffer(indexCount);
                recordEntityShadowDraw(quadIdx, 0L, indexCount, firstVertex, instanceCount, false);
                if (shadowCaptureOnly) {
                    return;
                }
                drawCallCount++;
                nativePass.drawIndexedInstanced(quadIdx, 0L, indexCount, false, instanceCount, firstVertex, firstInstance);
            }
            return;
        }
        if (boundPipeline != null && boundPipeline.isTriangleFan()) {
            if (shadowCaptureOnly) {
                return;
            }
            if (vertexCount >= 3) {
                int triCount = vertexCount - 2;
                int indexCount = triCount * 3;
                MetalGpuBuffer fanIdx = deviceBackend.ensureSequentialFanIndexBuffer(indexCount);
                drawCallCount++;
                nativePass.drawIndexedInstanced(fanIdx, 0L, indexCount, false, instanceCount, firstVertex, firstInstance);
            }
            return;
        }
        recordEntityShadowDraw(null, 0L, vertexCount, firstVertex, instanceCount, false);
        if (shadowCaptureOnly) {
            return;
        }
        drawCallCount++;
        nativePass.draw(firstVertex, vertexCount);
    }

    @Override
    public void multiDraw(IntBuffer drawParameters, int instanceCount, int firstInstance, int drawCount) {
        if (ended || drawParameters == null || drawCount <= 0) {
            return;
        }
        IntBuffer dup = drawParameters.duplicate();
        for (int i = 0; i < drawCount && dup.remaining() >= 2; ++i) {
            int count = dup.get();
            int firstVertex = dup.get();
            draw(count, instanceCount, firstVertex, firstInstance);
        }
    }

    @Override
    public void multiDraw(IntBuffer firstVertices, IntBuffer vertexCounts, int drawCount) {
        if (ended || drawCount <= 0) {
            return;
        }
        int fvBase = firstVertices.position();
        int vcBase = vertexCounts.position();
        for (int i = 0; i < drawCount; ++i) {
            draw(vertexCounts.get(vcBase + i), 1, firstVertices.get(fvBase + i), 0);
        }
    }

    @Override
    public void drawIndirect(GpuBufferSlice commands, int drawCount) {
        if (ended || commands == null || drawCount <= 0
                || !(commands.buffer() instanceof MetalPearlBuffer cmdBuf)) {
            return;
        }
        ByteBuffer view = cmdBuf.nativeBuffer().cpuSegment()
                .asSlice(commands.offset(), (long) drawCount * 16L)
                .asByteBuffer()
                .order(ByteOrder.nativeOrder());
        for (int i = 0; i < drawCount; ++i) {
            int vertexCount = view.getInt();
            int instanceCount = view.getInt();
            int firstVertex = view.getInt();
            int firstInstance = view.getInt();
            draw(vertexCount, instanceCount, firstVertex, firstInstance);
        }
    }

    @Override
    public void writeTimestamp(GpuQueryPool pool, int index) {
        if (!shadowCaptureOnly && pool instanceof MetalQueryPool metalPool) {
            metalPool.record(index, System.nanoTime());
        }
    }

    public void finish() {
        if (!ended) {
            ended = true;
            if (nativePass != null) {
                nativePass.close();
            }
        }
    }
}
