package dev.metality.mc263.mixin;

import dev.metality.mc263.shader.Mc263ShaderRuntime;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.particle.DripParticle;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.material.Fluids;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * 將滴水粒子（Fluids.WATER 的 DripParticle）轉移至半透明層並淡化為清透淺水青色，
 * 避免屋簷或溶洞鍾乳石滴落深藍色的原版不透明方塊粒子。
 */
@Mixin(DripParticle.class)
public abstract class DripParticleMixin extends SingleQuadParticle {

    @Shadow
    @Final
    private Fluid type;

    protected DripParticleMixin(ClientLevel level, double x, double y, double z, TextureAtlasSprite sprite) {
        super(level, x, y, z, sprite);
    }

    @Inject(method = "getLayer", at = @At("HEAD"), cancellable = true)
    private void metality$useTranslucentWaterDripLayer(CallbackInfoReturnable<SingleQuadParticle.Layer> cir) {
        if (this.type == Fluids.WATER && Mc263ShaderRuntime.shouldStylizeWaterParticles()) {
            this.rCol = 0.78f;
            this.gCol = 0.92f;
            this.bCol = 0.97f;
            this.alpha = 0.48f;
            cir.setReturnValue(SingleQuadParticle.Layer.TRANSLUCENT);
        }
    }
}
