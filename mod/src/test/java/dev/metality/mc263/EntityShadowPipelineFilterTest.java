package dev.metality.mc263;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.metality.mc263.renderpearl.MetalRenderPipeline;
import org.junit.jupiter.api.Test;

class EntityShadowPipelineFilterTest {

    @Test
    void acceptsRealEntityPipelinesWithPipelinePrefixAndRejectsNonEntityPipelines() {
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_solid"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_cutout"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_cutout_cull"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_translucent"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_translucent_cull"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/armor_cutout_no_cull"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/item_cutout"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/solid_block"));
        assertTrue(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/banner_pattern"));

        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_shadow"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/lines"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/lines_translucent"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/solid_terrain"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_solid_glint"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/entity_outline_blit"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/text"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/sky"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/clouds"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/weather"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/translucent_particle"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/translucent_block"));
        assertFalse(MetalRenderPipeline.isEntityShadowCasterName("minecraft:pipeline/gui"));
    }
}
