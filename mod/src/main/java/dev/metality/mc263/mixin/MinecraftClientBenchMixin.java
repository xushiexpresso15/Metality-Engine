package dev.metality.mc263.mixin;

import dev.metality.mc263.bench.MetalityFrameProfiler;
import dev.metality.mc263.bench.MetalityInGameBenchmark;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * Opt-in frame/tick telemetry hook for {@code -Dmetality.profileFrames=true} / {@code -Dmetality.autoBench=true}.
 * Zero overhead when disabled (branches fold on static final booleans).
 */
@Mixin(Minecraft.class)
public abstract class MinecraftClientBenchMixin {

    @Shadow
    public abstract int getFps();

    @Inject(method = "renderFrame", at = @At("HEAD"))
    private void metality$onRenderFrameBegin(boolean renderLevel, CallbackInfo ci) {
        if (MetalityFrameProfiler.ENABLED) {
            MetalityFrameProfiler.onRenderFrameBegin();
        }
    }

    @Inject(method = "renderFrame", at = @At("RETURN"))
    private void metality$onRenderFrameEnd(boolean renderLevel, CallbackInfo ci) {
        if (MetalityFrameProfiler.ENABLED) {
            MetalityFrameProfiler.FrameSample sample = MetalityFrameProfiler.onRenderFrameEnd(this.getFps());
            if (MetalityFrameProfiler.AUTO_BENCH) {
                MetalityInGameBenchmark.onFrameEnd((Minecraft) (Object) this, sample);
            }
        }
    }

    @Inject(method = "runTick", at = @At("RETURN"))
    private void metality$onRunTickEnd(boolean renderLevel, CallbackInfo ci) {
        if (MetalityFrameProfiler.AUTO_BENCH) {
            MetalityInGameBenchmark.onClientTick((Minecraft) (Object) this);
        }
    }
}
