package dev.metality.mc263.mixin;

import dev.metality.mc263.shader.Mc263EntityShadowRecorder;
import dev.metality.mc263.shader.Mc263ShaderRuntime;
import net.minecraft.client.Camera;
import net.minecraft.client.DeltaTracker;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * 第一人稱時原版 {@link LevelExtractor#extractVisibleEntities} 會略過本地玩家模型，
 * 導致第一人稱低頭看不到自己的真實 3D Skin 陰影；此 Mixin 額外擷取第一人稱相機實體狀態供陰影圖錄製。
 */
@Mixin(LevelExtractor.class)
public abstract class LevelExtractorMixin {

    @Shadow
    @Final
    private Minecraft minecraft;

    @Shadow
    protected abstract EntityRenderState extractEntity(Entity entity, float partialTick);

    @Inject(method = "extractVisibleEntities", at = @At("RETURN"))
    private void metality$captureFirstPersonEntityState(
            Camera camera,
            Frustum frustum,
            DeltaTracker deltaTracker,
            LevelRenderState levelRenderState,
            CallbackInfo ci
    ) {
        if (!Mc263ShaderRuntime.isApertureWorldShaderActive() || camera == null || camera.isDetached()) {
            Mc263EntityShadowRecorder.setFirstPersonPlayerState(null);
            return;
        }
        Entity camEntity = camera.entity();
        if (camEntity == null
                || !camEntity.isAlive()
                || camEntity.isSpectator()
                || camEntity.isInvisible()
                || (camEntity instanceof LivingEntity living && living.isSleeping())
                || this.minecraft == null
                || this.minecraft.level == null) {
            Mc263EntityShadowRecorder.setFirstPersonPlayerState(null);
            return;
        }
        boolean run = !this.minecraft.level.tickRateManager().isEntityFrozen(camEntity);
        float partialTick = deltaTracker.getGameTimeDeltaPartialTick(run);
        if (camEntity.tickCount == 0) {
            camEntity.xOld = camEntity.getX();
            camEntity.yOld = camEntity.getY();
            camEntity.zOld = camEntity.getZ();
        }
        EntityRenderState fpState = this.extractEntity(camEntity, partialTick);
        Mc263EntityShadowRecorder.setFirstPersonPlayerState(fpState);
    }
}
