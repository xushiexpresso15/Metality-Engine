package dev.metality.mc263.mixin;

import dev.metality.mc263.shader.Mc263ShaderRuntime;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.particle.SingleQuadParticle;
import net.minecraft.client.particle.WaterDropParticle;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * 將下雨落地水花與飛濺水滴粒子（WaterDropParticle 與子類 SplashParticle）轉移至半透明層，
 * 讓 Aperture 光影能以清透淺水藍與柔和透明度著色，避免呈現原版深藍色不透明像素點。
 */
@Mixin(WaterDropParticle.class)
public abstract class WaterDropParticleMixin extends SingleQuadParticle {

    protected WaterDropParticleMixin(ClientLevel level, double x, double y, double z, TextureAtlasSprite sprite) {
        super(level, x, y, z, sprite);
    }

    @Inject(method = "getLayer", at = @At("HEAD"), cancellable = true)
    private void metality$useTranslucentRainSplashLayer(CallbackInfoReturnable<SingleQuadParticle.Layer> cir) {
        if (Mc263ShaderRuntime.shouldStylizeWaterParticles()) {
            this.rCol = 1.0f;
            this.gCol = 1.0f;
            this.bCol = 1.0f;
            this.alpha = 0.46f;
            cir.setReturnValue(SingleQuadParticle.Layer.TRANSLUCENT);
        }
    }
}
