package dev.metality.mc263.mixin;

import dev.metality.mc263.shader.Mc263IrisBridge;
import dev.metality.mc263.shader.Mc263ShaderRuntime;
import net.minecraft.client.renderer.GameRenderer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * 啟用 Legacy Iris / OptiFine 光影管線時停用原版 Fabulous 分離透明目標，
 * 確保所有半透明與固態繪製統一經由 mainRenderTarget 進入 Iris GBuffer / Composite 管線。
 */
@Mixin(GameRenderer.class)
public abstract class GameRendererMixin {

    @Inject(method = "useImprovedTransparency", at = @At("HEAD"), cancellable = true)
    private void metality$disableImprovedTransparencyForIris(CallbackInfoReturnable<Boolean> cir) {
        if (Mc263IrisBridge.isLegacyIrisActive() || Mc263ShaderRuntime.isApertureWorldShaderActive()) {
            cir.setReturnValue(false);
        }
    }
}
