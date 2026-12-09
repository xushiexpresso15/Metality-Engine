package dev.metality.mc263.mixin;

import com.mojang.blaze3d.vertex.UberGpuBuffer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

/**
 * Ensures 28-byte chunk block vertex buffers in {@link UberGpuBuffer} align allocations to a multiple of
 * 4 vertices (112 bytes) so {@code baseVertex % 4 == 0} holds for Iris quad-pulling vertex shaders.
 */
@Mixin(UberGpuBuffer.class)
public abstract class UberGpuBufferMixin {

    @ModifyVariable(method = "<init>", at = @At("HEAD"), argsOnly = true, ordinal = 2)
    private static int metality$alignVertexQuads(int alignSize) {
        return (alignSize == 28) ? 112 : alignSize;
    }
}
