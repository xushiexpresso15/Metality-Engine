package dev.metality.mc263.mixin;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.metality.mc263.bench.MetalityFrameProfiler;
import dev.metality.mc263.shader.Mc263EntityShadowRecorder;
import dev.metality.mc263.shader.Mc263IrisBridge;
import dev.metality.mc263.shader.Mc263ShaderRuntime;
import dev.metality.mc263.world.Mc263ChunkAdapter;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.WeatherEffectRenderer;
import net.minecraft.client.renderer.WorldBorderRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayerGroup;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.entity.EntityRenderDispatcher;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.state.OptionsRenderState;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureManager;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4fStack;
import org.joml.Vector4f;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * 攔截 Minecraft 26.3 {@link LevelRenderer#render} 返回點，在繪製 HUD 與 Benchmark Readback 前
 * 執行 Metality Apple Silicon 即時多通道 HDR 世界光影合成。
 */
@Mixin(LevelRenderer.class)
public abstract class LevelRendererMixin {

    @Shadow
    @Final
    private GameRenderer gameRenderer;

    @Shadow
    @Final
    private LevelRenderState levelRenderState;

    @Shadow
    @Final
    private OptionsRenderState optionsRenderState;

    @Shadow
    @Final
    private WeatherEffectRenderer weatherEffectRenderer;

    @Shadow
    @Final
    private WorldBorderRenderer worldBorderRenderer;

    @Shadow
    @Final
    private TextureManager textureManager;

    @Shadow
    @Final
    private EntityRenderDispatcher entityRenderDispatcher;

    @Shadow
    @Final
    private FeatureRenderDispatcher featureRenderDispatcher;

    @Unique
    private final SubmitNodeStorage metality$fpShadowStorage = new SubmitNodeStorage();

    @Shadow
    private GpuSampler chunkLayerSampler;

    @Inject(method = "resetLevelRenderData", at = @At("HEAD"))
    private void metality$onResetLevelRenderData(CallbackInfo ci) {
        Mc263ChunkAdapter.invalidateAllSections();
        Mc263ShaderRuntime.resetTemporalHistory();
    }

    @Inject(method = "render", at = @At("HEAD"))
    private void metality$beginWorldShaders(
            GraphicsResourceAllocator allocator,
            boolean renderBlockOutline,
            CameraRenderState cameraRenderState,
            GpuBufferSlice fogBuffer,
            Vector4f fogColor,
            boolean shouldRenderSky,
            boolean shouldRenderHudEffects,
            CallbackInfo ci
    ) {
        if (MetalityFrameProfiler.ENABLED) {
            MetalityFrameProfiler.onLevelRenderBegin();
        }
        Mc263ShaderRuntime.onLevelRenderBegin(
                this.gameRenderer,
                this.levelRenderState,
                cameraRenderState,
                fogColor
        );
    }

    @Inject(method = "executeSolid", at = @At("HEAD"))
    private void metality$beforeSolidWorldPass(
            ChunkSectionsToRender chunkSections,
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            RenderPass renderPass,
            CallbackInfo ci
    ) {
        if (chunkSections != null && renderPass != null && Mc263IrisBridge.beginRealShadowPass()) {
            try {
                GpuTextureView blockAtlas = this.textureManager.getTexture(TextureAtlas.LOCATION_BLOCKS).getTextureView();
                chunkSections.renderGroup(ChunkSectionLayerGroup.OPAQUE, renderPass, this.chunkLayerSampler, blockAtlas, false);
                Mc263IrisBridge.snapshotOpaqueShadowDepth();
                chunkSections.renderGroup(ChunkSectionLayerGroup.TRANSLUCENT, renderPass, this.chunkLayerSampler, blockAtlas, false);
            } finally {
                Mc263IrisBridge.endRealShadowPass();
            }
        }
        if (Mc263ShaderRuntime.isApertureWorldShaderActive() && !Mc263IrisBridge.isMainPassInterceptActive()) {
            Mc263EntityShadowRecorder.setRecording(true);
        }
    }

    @Inject(method = "executeSolid", at = @At("RETURN"))
    private void metality$afterSolidWorldPass(
            ChunkSectionsToRender chunkSections,
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            RenderPass renderPass,
            CallbackInfo ci
    ) {
        Mc263EntityShadowRecorder.setRecording(false);
        Mc263IrisBridge.onOpaqueComplete();
    }

    @Inject(method = "executeClassicTransparency", at = @At("HEAD"), cancellable = true)
    private void metality$splitTranslucentPassForShaders(
            ChunkSectionsToRender chunkSections,
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            RenderPass renderPass,
            CallbackInfo ci
    ) {
        if (Mc263ShaderRuntime.isApertureWorldShaderActive() && !Mc263IrisBridge.isMainPassInterceptActive()) {
            Mc263ShaderRuntime.deferClassicTransparency(chunkSections, preparedFrame);
            ci.cancel();
        }
    }

    @Inject(method = "executeOutline", at = @At("HEAD"))
    private void metality$flushDeferredTranslucentPass(
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            CallbackInfo ci
    ) {
        Mc263ShaderRuntime.flushDeferredClassicTransparency(
                this.gameRenderer,
                this.textureManager,
                this.chunkLayerSampler,
                this.optionsRenderState,
                this.levelRenderState,
                this.weatherEffectRenderer,
                this.worldBorderRenderer
        );
    }

    @Inject(method = "executeOit", at = @At("HEAD"))
    private void metality$beforeOitWorldPass(
            ChunkSectionsToRender chunkSections,
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            CallbackInfo ci
    ) {
        if (Mc263ShaderRuntime.isApertureWorldShaderActive() && !Mc263IrisBridge.isMainPassInterceptActive()) {
            Mc263EntityShadowRecorder.setRecording(true);
        }
    }

    @Inject(method = "executeOit", at = @At("RETURN"))
    private void metality$afterOitWorldPass(
            ChunkSectionsToRender chunkSections,
            FeatureRenderDispatcher.PreparedFrame preparedFrame,
            CallbackInfo ci
    ) {
        Mc263EntityShadowRecorder.setRecording(false);
    }

    @Inject(method = "render", at = @At("RETURN"))
    private void metality$composeWorldShaders(
            GraphicsResourceAllocator allocator,
            boolean renderBlockOutline,
            CameraRenderState cameraRenderState,
            GpuBufferSlice fogBuffer,
            Vector4f fogColor,
            boolean shouldRenderSky,
            boolean shouldRenderHudEffects,
            CallbackInfo ci
    ) {
        metality$captureFirstPersonPlayerShadow(cameraRenderState);
        Mc263ShaderRuntime.executeWorldPostComposition(
                this.gameRenderer,
                this.levelRenderState,
                cameraRenderState,
                fogColor
        );
        if (MetalityFrameProfiler.ENABLED) {
            MetalityFrameProfiler.onLevelRenderEnd();
        }
    }

    @Unique
    private void metality$captureFirstPersonPlayerShadow(CameraRenderState cameraRenderState) {
        EntityRenderState fpState = Mc263EntityShadowRecorder.consumeFirstPersonPlayerState();
        if (fpState == null
                || cameraRenderState == null
                || !Mc263ShaderRuntime.isApertureWorldShaderActive()
                || Mc263IrisBridge.isMainPassInterceptActive()) {
            return;
        }
        RenderTarget mainTarget = this.gameRenderer.mainRenderTarget();
        if (mainTarget == null || mainTarget.getColorTextureView() == null || mainTarget.getDepthTextureView() == null) {
            return;
        }
        int beforeCount = Mc263EntityShadowRecorder.recordedCount();
        Vec3 camPos = cameraRenderState.pos;
        Matrix4fStack mvStack = RenderSystem.getModelViewStack();
        mvStack.pushMatrix();
        mvStack.mul(cameraRenderState.viewRotationMatrix);
        try {
            this.entityRenderDispatcher.submit(
                    fpState,
                    cameraRenderState,
                    fpState.x - camPos.x,
                    fpState.y - camPos.y,
                    fpState.z - camPos.z,
                    new PoseStack(),
                    this.metality$fpShadowStorage
            );
            try (FeatureRenderDispatcher.PreparedFrame fpFrame = this.featureRenderDispatcher.prepareFrame(this.metality$fpShadowStorage)) {
                Mc263EntityShadowRecorder.setShadowCaptureOnly(true);
                Mc263EntityShadowRecorder.setRecording(true);
                try (RenderPass shadowPass = RenderSystem.getDevice().createCommandEncoder().createRenderPass(
                        () -> "MetalityFirstPersonEntityShadow",
                        mainTarget.getColorTextureView(),
                        Optional.empty(),
                        mainTarget.getDepthTextureView(),
                        OptionalDouble.empty()
                )) {
                    RenderSystem.bindDefaultUniforms(shadowPass);
                    FeatureRenderDispatcher.renderAllFeatures(shadowPass, fpFrame);
                } finally {
                    Mc263EntityShadowRecorder.setRecording(false);
                    Mc263EntityShadowRecorder.setShadowCaptureOnly(false);
                }
            }
        } finally {
            mvStack.popMatrix();
        }
        Mc263EntityShadowRecorder.noteFirstPersonDrawsCaptured(
                Mc263EntityShadowRecorder.recordedCount() - beforeCount
        );
    }
}
