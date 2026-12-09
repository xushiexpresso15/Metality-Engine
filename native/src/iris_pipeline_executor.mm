#import "metality/metal_context.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kMaxColortex = 20u;
constexpr uint32_t kMaxRenderTargets = 8u;
constexpr uint32_t kMaxGbufferSlots = 24u;
constexpr uint32_t kIrisRingSlots = 3u;
constexpr size_t kIrisBlockGridVoxels = 256u * 128u * 256u;
constexpr size_t kIrisBlockGridBytes = kIrisBlockGridVoxels * sizeof(uint16_t);

constexpr const char* kIrisDepthSyncMsl = R"(
#include <metal_stdlib>
using namespace metal;

struct SyncVarying {
    float4 position [[position]];
    float2 uv;
};

vertex SyncVarying vs_iris_depth_sync(uint vid [[vertex_id]]) {
    constexpr float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    constexpr float2 uvs[3] = { float2(0.0, 1.0),   float2(2.0, 1.0),  float2(0.0, -1.0) };
    SyncVarying out;
    out.position = float4(pos[vid % 3], 0.0, 1.0);
    out.uv = uvs[vid % 3];
    return out;
}

struct DepthOut {
    float depth [[depth(any)]];
};

fragment DepthOut fs_iris_std_to_reversed_z(
    SyncVarying in [[stage_in]],
    texture2d<float> irisStdDepth [[texture(0)]]
) {
    constexpr sampler sPoint(coord::normalized, address::clamp_to_edge, filter::nearest);
    float stdZ = irisStdDepth.sample(sPoint, in.uv).r;
    DepthOut out;
    out.depth = clamp(1.0f - stdZ, 0.0f, 1.0f);
    return out;
}
)";

MTLPixelFormat iris_pixel_format(MetalityPixelFormat fmt) {
    switch (fmt) {
        case METALITY_FORMAT_RGBA8_UNORM:   return MTLPixelFormatRGBA8Unorm;
        case METALITY_FORMAT_RGBA8_SRGB:    return MTLPixelFormatRGBA8Unorm_sRGB;
        case METALITY_FORMAT_BGRA8_SRGB:    return MTLPixelFormatBGRA8Unorm_sRGB;
        case METALITY_FORMAT_RGB10A2_UNORM: return MTLPixelFormatRGB10A2Unorm;
        case METALITY_FORMAT_RG11B10_FLOAT: return MTLPixelFormatRG11B10Float;
        case METALITY_FORMAT_RGBA16_FLOAT:  return MTLPixelFormatRGBA16Float;
        case METALITY_FORMAT_R32_FLOAT:     return MTLPixelFormatR32Float;
        case METALITY_FORMAT_DEPTH32_FLOAT: return MTLPixelFormatDepth32Float;
        case METALITY_FORMAT_RG16_FLOAT:    return MTLPixelFormatRG16Float;
        case METALITY_FORMAT_R16_FLOAT:     return MTLPixelFormatR16Float;
        case METALITY_FORMAT_R8_UNORM:      return MTLPixelFormatR8Unorm;
        case METALITY_FORMAT_R8_SINT:       return MTLPixelFormatR8Sint;
        case METALITY_FORMAT_R32_SINT:      return MTLPixelFormatR32Sint;
        case METALITY_FORMAT_RGBA32_FLOAT:  return MTLPixelFormatRGBA32Float;
        case METALITY_FORMAT_RGBA16_SINT:   return MTLPixelFormatRGBA16Sint;
        case METALITY_FORMAT_RGBA8_SNORM:   return MTLPixelFormatRGBA8Snorm;
        case METALITY_FORMAT_RG8_UNORM:     return MTLPixelFormatRG8Unorm;
        default:                            return MTLPixelFormatRGBA8Unorm;
    }
}

MTLCompareFunction map_iris_std_z_compare(uint32_t mc_depth_compare) {
    switch (mc_depth_compare) {
        case METALITY_DEPTH_ALWAYS:   return MTLCompareFunctionAlways;
        case METALITY_DEPTH_GREATER:  return MTLCompareFunctionLess;        // Reversed-Z > == Std-Z <
        case METALITY_DEPTH_GEQUAL:   return MTLCompareFunctionLessEqual;   // Reversed-Z >= == Std-Z <=
        case METALITY_DEPTH_LESS:     return MTLCompareFunctionGreater;
        case METALITY_DEPTH_LEQUAL:   return MTLCompareFunctionGreaterEqual;
        case METALITY_DEPTH_EQUAL:    return MTLCompareFunctionEqual;
        case METALITY_DEPTH_NOTEQUAL: return MTLCompareFunctionNotEqual;
        case METALITY_DEPTH_NEVER:    return MTLCompareFunctionNever;
        default:                      return MTLCompareFunctionLessEqual;
    }
}

MTLCullMode map_iris_cull(uint32_t c) {
    switch (c) {
        case METALITY_CULL_BACK:  return MTLCullModeBack;
        case METALITY_CULL_FRONT: return MTLCullModeFront;
        default:                  return MTLCullModeNone;
    }
}

MTLBlendFactor map_iris_blend_factor(uint32_t code) {
    switch (code) {
        case 0:  return MTLBlendFactorZero;
        case 1:  return MTLBlendFactorOne;
        case 2:  return MTLBlendFactorSourceColor;
        case 3:  return MTLBlendFactorOneMinusSourceColor;
        case 4:  return MTLBlendFactorDestinationColor;
        case 5:  return MTLBlendFactorOneMinusDestinationColor;
        case 6:  return MTLBlendFactorSourceAlpha;
        case 7:  return MTLBlendFactorOneMinusSourceAlpha;
        case 8:  return MTLBlendFactorDestinationAlpha;
        case 9:  return MTLBlendFactorOneMinusDestinationAlpha;
        case 10: return MTLBlendFactorBlendColor;
        case 11: return MTLBlendFactorOneMinusBlendColor;
        case 12: return MTLBlendFactorBlendAlpha;
        case 13: return MTLBlendFactorOneMinusBlendAlpha;
        case 14: return MTLBlendFactorSourceAlphaSaturated;
        default: return MTLBlendFactorOne;
    }
}

MTLBlendOperation map_iris_blend_op(uint32_t code) {
    switch (code) {
        case 0:  return MTLBlendOperationAdd;
        case 1:  return MTLBlendOperationSubtract;
        case 2:  return MTLBlendOperationReverseSubtract;
        case 3:  return MTLBlendOperationMin;
        case 4:  return MTLBlendOperationMax;
        default: return MTLBlendOperationAdd;
    }
}

void apply_iris_blend(MTLRenderPipelineColorAttachmentDescriptor* att, uint32_t mode) {
    if (mode == METALITY_BLEND_OPAQUE) {
        att.blendingEnabled = NO;
        return;
    }
    if ((mode & 0x40000000u) != 0u) {
        att.blendingEnabled = YES;
        att.sourceRGBBlendFactor = map_iris_blend_factor(mode & 0xFu);
        att.destinationRGBBlendFactor = map_iris_blend_factor((mode >> 4) & 0xFu);
        att.sourceAlphaBlendFactor = map_iris_blend_factor((mode >> 8) & 0xFu);
        att.destinationAlphaBlendFactor = map_iris_blend_factor((mode >> 12) & 0xFu);
        att.rgbBlendOperation = map_iris_blend_op((mode >> 16) & 0x7u);
        att.alphaBlendOperation = map_iris_blend_op((mode >> 19) & 0x7u);
        return;
    }
    att.blendingEnabled = YES;
    att.rgbBlendOperation = MTLBlendOperationAdd;
    att.alphaBlendOperation = MTLBlendOperationAdd;
    if (mode == METALITY_BLEND_ADDITIVE) {
        att.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        att.destinationRGBBlendFactor = MTLBlendFactorOne;
        att.sourceAlphaBlendFactor = MTLBlendFactorOne;
        att.destinationAlphaBlendFactor = MTLBlendFactorOne;
    } else if (mode == METALITY_BLEND_PREMULTIPLIED) {
        att.sourceRGBBlendFactor = MTLBlendFactorOne;
        att.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        att.sourceAlphaBlendFactor = MTLBlendFactorOne;
        att.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    } else {
        att.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        att.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        att.sourceAlphaBlendFactor = MTLBlendFactorOne;
        att.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    }
}

struct SamplerBindingRecord {
    uint32_t slot = 0;
    uint32_t kind = 0;
    uint32_t index = 0;
    uint32_t flags = 0;
    std::string custom_name;
};

struct IrisColortexState {
    MTLPixelFormat format = MTLPixelFormatRGBA8Unorm;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    bool is_fixed = false;
    bool clear_enabled = true;
    float clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    bool mipmap_enabled = false;
    bool needs_flip = false;
    bool is_referenced = false;
    bool initial_cleared = false;
    bool mipmap_dirty = false;
    id<MTLTexture> tex[2] = {nil, nil};
    uint32_t flipped = 0;
    uint32_t alloc_w = 0;
    uint32_t alloc_h = 0;
};

struct IrisPassRecord {
    uint32_t stage_kind = 0;
    std::string name;
    int32_t gbuffer_slot = -1;
    bool solid_hsr = false;
    bool has_explicit_blend = false;
    uint32_t flip_target_mask = 0;
    float viewport_scale = 1.0f;
    float alpha_test_ref = -1.0f;
    std::vector<int32_t> render_targets;
    std::vector<uint32_t> blend_modes;
    uint32_t disabled_blend_mask = 0;
    std::vector<SamplerBindingRecord> samplers;
    id<MTLFunction> vfn = nil;
    id<MTLFunction> ffn = nil;
    id<MTLRenderPipelineState> pso = nil;
    std::unordered_map<uint32_t, id<MTLRenderPipelineState>> blend_pso_cache;
    id<MTLRenderPipelineState> pso_hdr = nil;
    MTLPixelFormat built_hdr_fmt = MTLPixelFormatInvalid;
};

struct CustomUploadedTex {
    id<MTLTexture> tex = nil;
    id<MTLSamplerState> samp = nil;
};

} // namespace

struct MetalityIrisPackImpl {
    id<MTLDevice> device = nil;
    uint32_t screen_w = 1280;
    uint32_t screen_h = 720;
    uint32_t shadow_res = 2048;
    float shadow_dist = 128.0f;
    float shadow_bias = 0.85f;
    float sun_path_rot = -40.0f;

    IrisColortexState colortex[kMaxColortex];
    id<MTLTexture> depthtex[3] = {nil, nil, nil};
    id<MTLTexture> shadowtex[2] = {nil, nil};
    id<MTLTexture> shadowcolor[2] = {nil, nil};
    id<MTLTexture> fallback_black = nil;
    id<MTLTexture> fallback_white = nil;
    id<MTLTexture> fallback_normal = nil;
    id<MTLTexture> fallback_noise = nil;
    id<MTLTexture> fallback_depth = nil;
    uint32_t depth_w = 0;
    uint32_t depth_h = 0;

    id<MTLSamplerState> samp_linear_clamp = nil;
    id<MTLSamplerState> samp_linear_repeat = nil;
    id<MTLSamplerState> samp_nearest_clamp = nil;
    id<MTLSamplerState> samp_shadow_cmp = nil;
    id<MTLDepthStencilState> dss_cache[16] = {};

    id<MTLBuffer> frame_ubo_ring[kIrisRingSlots] = {nil, nil, nil};
    id<MTLBuffer> active_frame_ubo = nil;
    id<MTLBuffer> dummy_zero_buf = nil;
    id<MTLBuffer> block_id_grid_buf = nil;

    id<MTLRenderPipelineState> depth_sync_pso = nil;
    id<MTLDepthStencilState> depth_sync_dss = nil;

    id<MTLFXSpatialScaler> spatial_scaler = nil;
    id<MTLTexture> upscale_in_tex = nil;
    id<MTLTexture> upscale_out_tex = nil;
    uint32_t scaler_in_w = 0, scaler_in_h = 0, scaler_out_w = 0, scaler_out_h = 0;
    MTLPixelFormat scaler_fmt = MTLPixelFormatInvalid;

    std::unordered_map<std::string, CustomUploadedTex> custom_textures;
    id<MTLTexture> noisetex = nil;
    id<MTLSamplerState> noisetex_samp = nil;

    struct R8SwizzleEntry {
        __weak id<MTLTexture> source = nil;
        id<MTLTexture> view = nil;
    };
    std::unordered_map<MetalityTextureHandle, R8SwizzleEntry> r8_swizzle_cache;

    std::vector<IrisPassRecord> deferred_passes;
    std::vector<IrisPassRecord> composite_passes;
    std::vector<IrisPassRecord> final_passes;
    std::unique_ptr<IrisPassRecord> shadow_solid;
    std::unique_ptr<IrisPassRecord> shadow_cutout;
    IrisPassRecord* gbuffer_solid[kMaxGbufferSlots] = {};
    IrisPassRecord* gbuffer_cutout[kMaxGbufferSlots] = {};
    std::vector<std::unique_ptr<IrisPassRecord>> gbuffer_storage;

    // Active GBuffer / Shadow encoder state to coalesce consecutive draws into one TBDR pass
    int32_t active_gbuf_rt_ids[kMaxRenderTargets] = {};
    uint32_t active_gbuf_rt_count = 0;
    bool in_gbuffer_phase = false;
    bool in_shadow_phase = false;
    bool shadow_cleared_this_frame = false;
    bool depthtex1_captured = false;
};

namespace {

id<MTLTexture> make_1x1_tex(id<MTLDevice> dev, MTLPixelFormat fmt, uint32_t rgba8, bool depth) {
    (void)rgba8;
    (void)depth;
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:1 height:1 mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    return t;
}

id<MTLTexture> get_or_create_r8_rrrr_view(
    MetalityIrisPackImpl* pack,
    MetalityTextureHandle handle,
    id<MTLTexture> tex
) {
    if (!pack || !tex || handle == 0) return tex;
    if (tex.pixelFormat != MTLPixelFormatR8Unorm) return tex;
    if ((tex.usage & MTLTextureUsagePixelFormatView) == 0) return tex;
    auto it = pack->r8_swizzle_cache.find(handle);
    if (it != pack->r8_swizzle_cache.end()) {
        id<MTLTexture> cached_src = it->second.source;
        if (cached_src == tex && it->second.view != nil) {
            return it->second.view;
        }
    }
    if (pack->r8_swizzle_cache.size() >= 256u) {
        pack->r8_swizzle_cache.clear();
    }
    MTLTextureSwizzleChannels swiz = MTLTextureSwizzleChannelsMake(
        MTLTextureSwizzleRed, MTLTextureSwizzleRed, MTLTextureSwizzleRed, MTLTextureSwizzleRed
    );
    id<MTLTexture> view = [tex newTextureViewWithPixelFormat:MTLPixelFormatR8Unorm
                                               textureType:tex.textureType
                                                    levels:NSMakeRange(0, tex.mipmapLevelCount)
                                                    slices:NSMakeRange(0, tex.arrayLength)
                                                   swizzle:swiz];
    if (view != nil) {
        MetalityIrisPackImpl::R8SwizzleEntry entry;
        entry.source = tex;
        entry.view = view;
        pack->r8_swizzle_cache[handle] = entry;
        return view;
    }
    return tex;
}

void ensure_fallback_textures(MetalityContext* ctx, MetalityIrisPackImpl* p) {
    if (p->fallback_black) return;
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:1 height:1 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;

    uint32_t zero_px = 0x00000000u;
    p->fallback_black = [p->device newTextureWithDescriptor:td];
    [p->fallback_black replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&zero_px bytesPerRow:4];

    uint32_t white_px = 0xFFFFFFFFu;
    p->fallback_white = [p->device newTextureWithDescriptor:td];
    [p->fallback_white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&white_px bytesPerRow:4];

    uint32_t norm_px = 0xFFFF8080u; // ABGR -> (128,128,255,255) flat +Z normal
    p->fallback_normal = [p->device newTextureWithDescriptor:td];
    [p->fallback_normal replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&norm_px bytesPerRow:4];

    // 64x64 procedural noise fallback
    MTLTextureDescriptor* nd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:64 height:64 mipmapped:NO];
    nd.usage = MTLTextureUsageShaderRead;
    nd.storageMode = MTLStorageModeShared;
    std::vector<uint32_t> nbuf(64 * 64);
    uint32_t seed = 0x1234567u;
    for (size_t i = 0; i < nbuf.size(); ++i) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t r = (seed >> 24) & 0xFFu;
        seed = seed * 1664525u + 1013904223u;
        uint32_t g = (seed >> 24) & 0xFFu;
        seed = seed * 1664525u + 1013904223u;
        uint32_t b = (seed >> 24) & 0xFFu;
        seed = seed * 1664525u + 1013904223u;
        uint32_t a = (seed >> 24) & 0xFFu;
        nbuf[i] = r | (g << 8) | (b << 16) | (a << 24);
    }
    p->fallback_noise = [p->device newTextureWithDescriptor:nd];
    [p->fallback_noise replaceRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0 withBytes:nbuf.data() bytesPerRow:64 * 4];

    p->fallback_depth = make_1x1_tex(p->device, MTLPixelFormatDepth32Float, 0, true);
    if (ctx && ctx->active_command_buffer && p->fallback_depth) {
        MTLRenderPassDescriptor* dr = [MTLRenderPassDescriptor renderPassDescriptor];
        dr.depthAttachment.texture = p->fallback_depth;
        dr.depthAttachment.loadAction = MTLLoadActionClear;
        dr.depthAttachment.storeAction = MTLStoreActionStore;
        dr.depthAttachment.clearDepth = 1.0;
        [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:dr] endEncoding];
    }
}

void ensure_runtime_targets(MetalityContext* ctx, MetalityIrisPackImpl* p, uint32_t w, uint32_t h) {
    ensure_fallback_textures(ctx, p);
    const float rscale = std::clamp(ctx->shader_render_scale, 0.5f, 1.0f);
    const uint32_t scaled_w = std::max(16u, static_cast<uint32_t>(std::lround(w * rscale)));
    const uint32_t scaled_h = std::max(16u, static_cast<uint32_t>(std::lround(h * rscale)));

    if (p->depth_w != scaled_w || p->depth_h != scaled_h || !p->depthtex[0]) {
        p->depth_w = scaled_w;
        p->depth_h = scaled_h;
        for (int d = 0; d < 3; ++d) {
            MTLTextureDescriptor* dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                          width:scaled_w
                                                                                         height:scaled_h
                                                                                      mipmapped:NO];
            dd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            dd.storageMode = MTLStorageModePrivate;
            p->depthtex[d] = [p->device newTextureWithDescriptor:dd];
        }
    }

    if (!p->shadowtex[0] || p->shadowtex[0].width != p->shadow_res) {
        for (int s = 0; s < 2; ++s) {
            MTLTextureDescriptor* sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                          width:p->shadow_res
                                                                                         height:p->shadow_res
                                                                                      mipmapped:NO];
            sd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            sd.storageMode = MTLStorageModePrivate;
            p->shadowtex[s] = [p->device newTextureWithDescriptor:sd];

            MTLTextureDescriptor* cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                          width:p->shadow_res
                                                                                         height:p->shadow_res
                                                                                      mipmapped:NO];
            cd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            cd.storageMode = MTLStorageModePrivate;
            p->shadowcolor[s] = [p->device newTextureWithDescriptor:cd];
        }
    }

    for (uint32_t i = 0; i < kMaxColortex; ++i) {
        auto& ct = p->colortex[i];
        if (!ct.is_referenced && i > 7u) continue;
        const uint32_t cw = ct.is_fixed
                ? std::max(1u, static_cast<uint32_t>(std::lround(ct.scale_x)))
                : std::max(1u, static_cast<uint32_t>(std::lround(scaled_w * std::max(0.05f, ct.scale_x))));
        const uint32_t ch = ct.is_fixed
                ? std::max(1u, static_cast<uint32_t>(std::lround(ct.scale_y)))
                : std::max(1u, static_cast<uint32_t>(std::lround(scaled_h * std::max(0.05f, ct.scale_y))));
        if (!ct.tex[0] || ct.alloc_w != cw || ct.alloc_h != ch) {
            MTLTextureDescriptor* cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:ct.format
                                                                                          width:cw height:ch
                                                                                      mipmapped:ct.mipmap_enabled];
            cd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            cd.storageMode = MTLStorageModePrivate;
            ct.tex[0] = [p->device newTextureWithDescriptor:cd];
            ct.tex[1] = ct.needs_flip ? [p->device newTextureWithDescriptor:cd] : ct.tex[0];
            ct.alloc_w = cw;
            ct.alloc_h = ch;
            ct.flipped = 0;
            ct.initial_cleared = false;
        }
    }
}

id<MTLRenderPipelineState> compile_pass_pso(
    MetalityContext* ctx,
    MetalityIrisPackImpl* p,
    const IrisPassRecord& rec,
    const MTLPixelFormat* override_color_fmts,
    uint32_t override_count,
    uint32_t override_rt0_blend,
    MTLPixelFormat depth_fmt,
    char* err_buf,
    uint32_t err_cap
) {
    if (!rec.vfn || !rec.ffn) return nil;
    MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = rec.vfn;
    rpd.fragmentFunction = rec.ffn;
    const uint32_t count = override_color_fmts
            ? std::min(kMaxRenderTargets, override_count)
            : std::min(kMaxRenderTargets, static_cast<uint32_t>(rec.render_targets.size()));
    for (uint32_t i = 0; i < count; ++i) {
        if (override_color_fmts) {
            rpd.colorAttachments[i].pixelFormat = override_color_fmts[i];
        } else {
            int32_t rt = rec.render_targets[i];
            if (rt >= 0 && rt < static_cast<int32_t>(kMaxColortex)) {
                rpd.colorAttachments[i].pixelFormat = p->colortex[rt].format;
            } else {
                rpd.colorAttachments[i].pixelFormat = MTLPixelFormatRGBA8Unorm;
            }
        }
        uint32_t bm = METALITY_BLEND_OPAQUE;
        if ((rec.disabled_blend_mask & (1u << i)) == 0u) {
            if (override_rt0_blend != UINT32_MAX && i == 0u) {
                bm = override_rt0_blend;
            } else if (i < rec.blend_modes.size()) {
                bm = rec.blend_modes[i];
            }
        }
        apply_iris_blend(rpd.colorAttachments[i], bm);
    }
    if (depth_fmt != MTLPixelFormatInvalid) {
        rpd.depthAttachmentPixelFormat = depth_fmt;
    }
    if (ctx->binary_archive) {
        rpd.binaryArchives = @[ ctx->binary_archive ];
    }
    NSError* err = nil;
    id<MTLRenderPipelineState> pso = [ctx->device newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) {
        if (err_buf && err_cap > 0) {
            const char* m = (err && err.localizedDescription) ? err.localizedDescription.UTF8String : "PSO compile failed";
            std::strncpy(err_buf, m, err_cap - 1);
            err_buf[err_cap - 1] = '\0';
        }
        return nil;
    }
    if (ctx->binary_archive) {
        NSError* aerr = nil;
        if ([ctx->binary_archive addRenderPipelineFunctionsWithDescriptor:rpd error:&aerr]) {
            ctx->archive_dirty = true;
        }
    }
    return pso;
}

IrisPassRecord* resolve_gbuffer_pass(MetalityIrisPackImpl* p, int32_t slot, bool solid_hsr) {
    if (slot < 0 || slot >= static_cast<int32_t>(kMaxGbufferSlots)) slot = 0;
    IrisPassRecord* direct = solid_hsr ? p->gbuffer_solid[slot] : p->gbuffer_cutout[slot];
    if (!direct) direct = solid_hsr ? p->gbuffer_cutout[slot] : p->gbuffer_solid[slot];
    if (direct) return direct;

    // Standard Iris program fallback hierarchy
    static constexpr int32_t kFallbacks[] = {
        /* 0:basic */       -1,
        /* 1:skybasic */     0,
        /* 2:skytextured */  5, // textured -> basic
        /* 3:clouds */       5, // textured -> basic
        /* 4:terrain */      6, // textured_lit -> textured -> basic
        /* 5:textured */     0,
        /* 6:textured_lit */ 5,
        /* 7:entities */     6,
        /* 8:block */        4,
        /* 9:hand */         4,
        /*10:water */        6,
        /*11:weather */      6,
        /*12:spidereyes */   5,
        /*13:armor_glint */  5,
        /*14:beaconbeam */   5,
        /*15:damagedblock */ 4,
        /*16:line */         0,
        /*17:terrain_solid */4,
        /*18:terrain_cutout*/4,
        /*19:entities_glow */7,
        /*20:entities_trans*/7,
        /*21:block_trans */  10
    };
    int32_t cur = slot;
    for (int hop = 0; hop < 5 && cur >= 0 && cur < 22; ++hop) {
        cur = kFallbacks[cur];
        if (cur < 0) break;
        IrisPassRecord* fb = solid_hsr ? p->gbuffer_solid[cur] : p->gbuffer_cutout[cur];
        if (!fb) fb = solid_hsr ? p->gbuffer_cutout[cur] : p->gbuffer_solid[cur];
        if (fb) return fb;
    }
    for (uint32_t i = 0; i < kMaxGbufferSlots; ++i) {
        IrisPassRecord* any_rec = solid_hsr ? p->gbuffer_solid[i] : p->gbuffer_cutout[i];
        if (any_rec) return any_rec;
    }
    for (uint32_t i = 0; i < kMaxGbufferSlots; ++i) {
        IrisPassRecord* any_rec = p->gbuffer_solid[i] ? p->gbuffer_solid[i] : p->gbuffer_cutout[i];
        if (any_rec) return any_rec;
    }
    return nullptr;
}

void bind_iris_pass_samplers(
    MetalityIrisPackImpl* p,
    id<MTLRenderCommandEncoder> enc,
    const std::vector<SamplerBindingRecord>& samplers,
    id<MTLTexture> gtexture,
    id<MTLSamplerState> gtex_samp,
    id<MTLTexture> lightmap,
    id<MTLSamplerState> lm_samp,
    id<MTLTexture> overlay_tex,
    const id<MTLTexture>* snapshot_colortex
) {
    for (const auto& sb : samplers) {
        id<MTLTexture> tex = p->fallback_black;
        id<MTLSamplerState> samp = p->samp_linear_clamp;
        switch (sb.kind) {
            case METALITY_IRIS_SAMP_COLORTEX: {
                uint32_t ci = sb.index;
                if (ci < kMaxColortex) {
                    id<MTLTexture> cand = snapshot_colortex ? snapshot_colortex[ci] : p->colortex[ci].tex[p->colortex[ci].flipped];
                    if (cand) tex = cand;
                }
                break;
            }
            case METALITY_IRIS_SAMP_DEPTHTEX: {
                uint32_t di = std::min(sb.index, 2u);
                if (di == 1u && !p->depthtex1_captured) di = 0u;
                if (di == 2u && !p->depthtex1_captured) di = 0u;
                tex = p->depthtex[di] ? p->depthtex[di] : p->fallback_depth;
                samp = p->samp_nearest_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_SHADOWTEX: {
                uint32_t si = std::min(sb.index, 1u);
                tex = p->shadowtex[si] ? p->shadowtex[si] : p->fallback_depth;
                samp = (sb.flags & 1u) ? p->samp_shadow_cmp : p->samp_nearest_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_SHADOWCOLOR: {
                uint32_t sci = std::min(sb.index, 1u);
                tex = p->shadowcolor[sci] ? p->shadowcolor[sci] : p->fallback_white;
                break;
            }
            case METALITY_IRIS_SAMP_NOISETEX: {
                tex = p->noisetex ? p->noisetex : p->fallback_noise;
                samp = p->noisetex_samp ? p->noisetex_samp : p->samp_linear_repeat;
                break;
            }
            case METALITY_IRIS_SAMP_GTEXTURE: {
                tex = gtexture ? gtexture : p->fallback_white;
                samp = gtex_samp ? gtex_samp : p->samp_nearest_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_LIGHTMAP: {
                tex = lightmap ? lightmap : p->fallback_white;
                samp = lm_samp ? lm_samp : p->samp_linear_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_OVERLAY: {
                tex = p->fallback_normal;
                samp = p->samp_nearest_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_SPECULAR: {
                tex = p->fallback_black;
                samp = p->samp_nearest_clamp;
                break;
            }
            case METALITY_IRIS_SAMP_CUSTOM: {
                auto it = p->custom_textures.find(sb.custom_name);
                if (it != p->custom_textures.end() && it->second.tex) {
                    tex = it->second.tex;
                    samp = it->second.samp ? it->second.samp : p->samp_linear_clamp;
                } else {
                    tex = p->fallback_black;
                }
                break;
            }
            default: break;
        }
        const bool bind_vs = ((sb.flags & 6u) == 0u) || ((sb.flags & 2u) != 0u);
        const bool bind_fs = ((sb.flags & 6u) == 0u) || ((sb.flags & 4u) != 0u);
        if (bind_fs) {
            [enc setFragmentTexture:tex atIndex:sb.slot];
            if (sb.slot < 16u) {
                [enc setFragmentSamplerState:samp atIndex:sb.slot];
            }
        }
        if (bind_vs) {
            [enc setVertexTexture:tex atIndex:sb.slot];
            if (sb.slot < 16u) {
                [enc setVertexSamplerState:samp atIndex:sb.slot];
            }
        }
    }
}

void generate_pending_mipmaps(MetalityContext* ctx, MetalityIrisPackImpl* p) {
    bool any = false;
    for (uint32_t i = 0; i < kMaxColortex; ++i) {
        if (p->colortex[i].mipmap_enabled && p->colortex[i].mipmap_dirty && p->colortex[i].tex[p->colortex[i].flipped]) {
            any = true;
            break;
        }
    }
    if (!any) return;
    if (ctx->active_render_encoder) {
        [ctx->active_render_encoder endEncoding];
        ctx->active_render_encoder = nil;
        ctx->enc_state.reset();
        ctx->iris_draw_active = false;
        p->in_shadow_phase = false;
        p->active_gbuf_rt_count = 0;
    }
    id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
    if (!blit) return;
    for (uint32_t i = 0; i < kMaxColortex; ++i) {
        auto& ct = p->colortex[i];
        if (ct.mipmap_enabled && ct.mipmap_dirty) {
            id<MTLTexture> t = ct.tex[ct.flipped];
            if (t && t.mipmapLevelCount > 1) {
                [blit generateMipmapsForTexture:t];
            }
            ct.mipmap_dirty = false;
        }
    }
    [blit endEncoding];
}

void run_fullscreen_pass(
    MetalityContext* ctx,
    MetalityIrisPackImpl* p,
    IrisPassRecord& rec,
    id<MTLTexture> final_target
) {
    generate_pending_mipmaps(ctx, p);

    id<MTLTexture> snapshot_reads[kMaxColortex] = {};
    for (uint32_t i = 0; i < kMaxColortex; ++i) {
        snapshot_reads[i] = p->colortex[i].tex[p->colortex[i].flipped];
    }

    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLRenderPipelineState> chosen_pso = rec.pso;
    uint32_t vp_w = p->depth_w > 0 ? p->depth_w : p->screen_w;
    uint32_t vp_h = p->depth_h > 0 ? p->depth_h : p->screen_h;

    if (final_target) {
        if (rec.built_hdr_fmt != final_target.pixelFormat || !rec.pso_hdr) {
            MTLPixelFormat fmts[1] = {final_target.pixelFormat};
            char err_ignored[256];
            rec.pso_hdr = compile_pass_pso(ctx, p, rec, fmts, 1, UINT32_MAX, MTLPixelFormatInvalid, err_ignored, sizeof(err_ignored));
            rec.built_hdr_fmt = final_target.pixelFormat;
        }
        chosen_pso = rec.pso_hdr ? rec.pso_hdr : rec.pso;
        rpd.colorAttachments[0].texture = final_target;
        rpd.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
        vp_w = static_cast<uint32_t>(final_target.width);
        vp_h = static_cast<uint32_t>(final_target.height);
    } else {
        if (rec.render_targets.empty() || !chosen_pso) return;
        for (size_t i = 0; i < rec.render_targets.size() && i < kMaxRenderTargets; ++i) {
            int32_t rt = rec.render_targets[i];
            if (rt < 0 || rt >= static_cast<int32_t>(kMaxColortex)) continue;
            auto& ct = p->colortex[rt];
            bool flip_i = ct.needs_flip && ((rec.flip_target_mask & (1u << static_cast<uint32_t>(i))) != 0u);
            uint32_t write_idx = flip_i ? (1u - ct.flipped) : ct.flipped;
            id<MTLTexture> wt = ct.tex[write_idx];
            if (!wt) continue;
            uint32_t bm = METALITY_BLEND_OPAQUE;
            if (i < rec.blend_modes.size() && ((rec.disabled_blend_mask & (1u << i)) == 0u)) {
                bm = rec.blend_modes[i];
            }
            bool full_viewport = (rec.viewport_scale >= 0.999f || rec.viewport_scale <= 0.0f);
            bool need_load = (!full_viewport) || (bm != METALITY_BLEND_OPAQUE);
            rpd.colorAttachments[i].texture = wt;
            rpd.colorAttachments[i].loadAction = need_load ? MTLLoadActionLoad : MTLLoadActionDontCare;
            rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
            if (i == 0) {
                vp_w = static_cast<uint32_t>(wt.width);
                vp_h = static_cast<uint32_t>(wt.height);
            }
        }
        if (rec.viewport_scale > 0.05f && rec.viewport_scale < 0.999f) {
            vp_w = std::max(1u, static_cast<uint32_t>(std::lround(vp_w * rec.viewport_scale)));
            vp_h = std::max(1u, static_cast<uint32_t>(std::lround(vp_h * rec.viewport_scale)));
        }
    }

    if (!chosen_pso) return;

    id<MTLRenderCommandEncoder> enc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:rpd];
    if (!enc) return;
    enc.label = [NSString stringWithUTF8String:rec.name.c_str()];
    [enc setRenderPipelineState:chosen_pso];
    [enc setCullMode:MTLCullModeNone];
    [enc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(vp_w), static_cast<double>(vp_h), 0.0, 1.0}];
    [enc setScissorRect:MTLScissorRect{0, 0, vp_w, vp_h}];

    MetalityIrisDrawUniforms du{};
    for (int d = 0; d < 4; ++d) {
        du.model_view[d * 5] = 1.0f;
        du.projection[d * 5] = 1.0f;
        du.model_view_projection[d * 5] = 1.0f;
        du.model_view_inv[d * 5] = 1.0f;
        du.projection_inv[d * 5] = 1.0f;
        du.texture_matrix0[d * 5] = 1.0f;
        du.texture_matrix1[d * 5] = 1.0f;
    }
    du.color_modulator[0] = 1.0f;
    du.color_modulator[1] = 1.0f;
    du.color_modulator[2] = 1.0f;
    du.color_modulator[3] = 1.0f;
    du.chunk_offset_alpha_ref[3] = rec.alpha_test_ref;

    if (p->active_frame_ubo) {
        [enc setVertexBuffer:p->active_frame_ubo offset:0 atIndex:0];
        [enc setFragmentBuffer:p->active_frame_ubo offset:0 atIndex:0];
    }
    [enc setVertexBytes:&du length:sizeof(du) atIndex:1];
    [enc setFragmentBytes:&du length:sizeof(du) atIndex:1];

    bind_iris_pass_samplers(
            p, enc, rec.samplers,
            p->fallback_white, p->samp_linear_clamp,
            p->fallback_white, p->samp_linear_clamp,
            p->fallback_normal, snapshot_reads
    );

    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];

    if (!final_target) {
        for (size_t i = 0; i < rec.render_targets.size() && i < kMaxRenderTargets; ++i) {
            int32_t rt = rec.render_targets[i];
            if (rt >= 0 && rt < static_cast<int32_t>(kMaxColortex)) {
                auto& ct = p->colortex[rt];
                if (ct.needs_flip && ((rec.flip_target_mask & (1u << static_cast<uint32_t>(i))) != 0u)) {
                    ct.flipped ^= 1u;
                }
                if (ct.mipmap_enabled) {
                    ct.mipmap_dirty = true;
                }
            }
        }
    }
}

} // namespace

extern "C" {

MetalityIrisPackHandle metality_iris_pack_create(
    MetalityContext* ctx,
    uint32_t width,
    uint32_t height,
    uint32_t shadow_res,
    float shadow_dist,
    float shadow_bias,
    float sun_path_rot
) {
    if (!ctx || !ctx->device) return nullptr;
    @autoreleasepool {
        auto* p = new MetalityIrisPackImpl();
        p->device = ctx->device;
        p->screen_w = std::max(1u, width);
        p->screen_h = std::max(1u, height);
        p->shadow_res = std::clamp(shadow_res, 256u, 4096u);
        p->shadow_dist = std::max(16.0f, shadow_dist);
        p->shadow_bias = std::clamp(shadow_bias, 0.0f, 0.99f);
        p->sun_path_rot = sun_path_rot;

        for (uint32_t i = 0; i < kMaxColortex; ++i) {
            p->colortex[i].format = (i == 0u) ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm;
            p->colortex[i].needs_flip = (i <= 7u);
            p->colortex[i].is_referenced = (i <= 7u);
        }

        // Samplers
        auto make_samp = [&](MTLSamplerMinMagFilter f, MTLSamplerAddressMode a, bool mip, MTLCompareFunction cmp) {
            MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = f;
            sd.magFilter = f;
            sd.mipFilter = mip ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
            sd.sAddressMode = a;
            sd.tAddressMode = a;
            sd.rAddressMode = a;
            sd.compareFunction = cmp;
            return [ctx->device newSamplerStateWithDescriptor:sd];
        };
        p->samp_linear_clamp = make_samp(MTLSamplerMinMagFilterLinear, MTLSamplerAddressModeClampToEdge, true, MTLCompareFunctionNever);
        p->samp_linear_repeat = make_samp(MTLSamplerMinMagFilterLinear, MTLSamplerAddressModeRepeat, true, MTLCompareFunctionNever);
        p->samp_nearest_clamp = make_samp(MTLSamplerMinMagFilterNearest, MTLSamplerAddressModeClampToEdge, false, MTLCompareFunctionNever);
        p->samp_shadow_cmp = make_samp(MTLSamplerMinMagFilterLinear, MTLSamplerAddressModeClampToEdge, false, MTLCompareFunctionLessEqual);

        for (uint32_t dc = 0; dc < 8u; ++dc) {
            for (uint32_t dw = 0; dw < 2u; ++dw) {
                MTLDepthStencilDescriptor* dsd = [[MTLDepthStencilDescriptor alloc] init];
                dsd.depthCompareFunction = map_iris_std_z_compare(dc);
                dsd.depthWriteEnabled = (dw != 0u) ? YES : NO;
                p->dss_cache[dc * 2u + dw] = [ctx->device newDepthStencilStateWithDescriptor:dsd];
            }
        }

        const NSUInteger ubo_sz = (sizeof(MetalityIrisFrameUniforms) + 255u) & ~255u;
        for (uint32_t r = 0; r < kIrisRingSlots; ++r) {
            p->frame_ubo_ring[r] = [ctx->device newBufferWithLength:ubo_sz options:MTLResourceStorageModeShared];
        }
        p->active_frame_ubo = p->frame_ubo_ring[0];
        p->dummy_zero_buf = [ctx->device newBufferWithLength:65536 options:MTLResourceStorageModeShared];
        std::memset(p->dummy_zero_buf.contents, 0, 65536);

        p->block_id_grid_buf = [ctx->device newBufferWithLength:kIrisBlockGridBytes options:MTLResourceStorageModeShared];
        std::memset(p->block_id_grid_buf.contents, 0, kIrisBlockGridBytes);

        // Depth sync shader (Std-Z -> Reversed-Z)
        MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
        opts.languageVersion = MTLLanguageVersion3_1;
        opts.mathMode = MTLMathModeFast;
        NSError* err = nil;
        id<MTLLibrary> dlib = [ctx->device newLibraryWithSource:[NSString stringWithUTF8String:kIrisDepthSyncMsl]
                                                       options:opts error:&err];
        if (dlib) {
            MTLRenderPipelineDescriptor* dp = [[MTLRenderPipelineDescriptor alloc] init];
            dp.vertexFunction = [dlib newFunctionWithName:@"vs_iris_depth_sync"];
            dp.fragmentFunction = [dlib newFunctionWithName:@"fs_iris_std_to_reversed_z"];
            dp.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
            p->depth_sync_pso = [ctx->device newRenderPipelineStateWithDescriptor:dp error:&err];
        }
        MTLDepthStencilDescriptor* cds = [[MTLDepthStencilDescriptor alloc] init];
        cds.depthCompareFunction = MTLCompareFunctionAlways;
        cds.depthWriteEnabled = YES;
        p->depth_sync_dss = [ctx->device newDepthStencilStateWithDescriptor:cds];

        return p;
    }
}

void metality_iris_pack_destroy(MetalityIrisPackHandle pack) {
    delete pack;
}

void metality_iris_pack_configure_colortex(
    MetalityIrisPackHandle pack,
    uint32_t index,
    MetalityPixelFormat format,
    float scale_x,
    float scale_y,
    bool is_fixed_size,
    bool clear_enabled,
    const float clear_rgba[4],
    bool mipmap_enabled,
    bool needs_flip
) {
    if (!pack || index >= kMaxColortex) return;
    auto& ct = pack->colortex[index];
    ct.format = iris_pixel_format(format);
    ct.scale_x = scale_x > 0.0f ? scale_x : 1.0f;
    ct.scale_y = scale_y > 0.0f ? scale_y : 1.0f;
    ct.is_fixed = is_fixed_size;
    ct.clear_enabled = clear_enabled;
    if (clear_rgba) {
        std::memcpy(ct.clear_color, clear_rgba, sizeof(ct.clear_color));
    }
    ct.mipmap_enabled = mipmap_enabled;
    ct.needs_flip = needs_flip;
    ct.is_referenced = true;
}

bool metality_iris_pack_upload_custom_texture(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    const char* name_utf8,
    uint32_t width,
    uint32_t height,
    const void* rgba8_pixels,
    bool repeat_wrap,
    bool linear_filter
) {
    if (!ctx || !pack || !name_utf8 || !rgba8_pixels || width == 0 || height == 0) return false;
    @autoreleasepool {
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:width height:height mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [pack->device newTextureWithDescriptor:td];
        if (!tex) return false;
        [tex replaceRegion:MTLRegionMake2D(0, 0, width, height)
               mipmapLevel:0
                 withBytes:rgba8_pixels
               bytesPerRow:width * 4u];

        MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = linear_filter ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.magFilter = linear_filter ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
        sd.sAddressMode = repeat_wrap ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
        sd.tAddressMode = repeat_wrap ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
        id<MTLSamplerState> samp = [pack->device newSamplerStateWithDescriptor:sd];

        std::string key(name_utf8);
        if (key == "noisetex") {
            pack->noisetex = tex;
            pack->noisetex_samp = samp;
        } else {
            pack->custom_textures[key] = {tex, samp};
        }
        return true;
    }
}

bool metality_iris_pack_register_pass(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    uint32_t stage_kind,
    const char* pass_name,
    int32_t gbuffer_slot,
    MetalityShaderHandle vs_lib,
    MetalityShaderHandle fs_lib,
    const int32_t* render_targets,
    uint32_t rt_count,
    const uint32_t* blend_modes,
    uint32_t disabled_blend_mask,
    float viewport_scale,
    float alpha_test_ref,
    const MetalityIrisSamplerBinding* samplers,
    uint32_t sampler_count,
    uint32_t flip_target_mask,
    bool solid_hsr,
    char* err_buf,
    uint32_t err_buf_len
) {
    if (!ctx || !pack || vs_lib == 0 || fs_lib == 0) return false;
    @autoreleasepool {
        id<MTLLibrary> vl = metality::lookup_ctx_library(ctx, vs_lib);
        id<MTLLibrary> fl = metality::lookup_ctx_library(ctx, fs_lib);
        if (!vl || !fl) return false;
        id<MTLFunction> vfn = [vl newFunctionWithName:@"main0"];
        id<MTLFunction> ffn = [fl newFunctionWithName:@"main0"];
        if (!vfn || !ffn) return false;

        IrisPassRecord rec;
        rec.stage_kind = stage_kind;
        rec.name = pass_name ? pass_name : "iris_pass";
        rec.gbuffer_slot = gbuffer_slot;
        rec.solid_hsr = solid_hsr;
        rec.flip_target_mask = flip_target_mask;
        rec.viewport_scale = viewport_scale > 0.0f ? viewport_scale : 1.0f;
        rec.alpha_test_ref = alpha_test_ref;
        rec.has_explicit_blend = ((disabled_blend_mask & 0x80000000u) != 0u);
        rec.disabled_blend_mask = disabled_blend_mask & 0xFFu;
        rec.vfn = vfn;
        rec.ffn = ffn;

        const bool is_shadow = (stage_kind == METALITY_IRIS_STAGE_SHADOW);
        for (uint32_t i = 0; i < std::min(rt_count, kMaxRenderTargets); ++i) {
            int32_t rt = render_targets ? render_targets[i] : 0;
            if (!is_shadow && rt >= 0 && rt < static_cast<int32_t>(kMaxColortex)) {
                pack->colortex[rt].is_referenced = true;
                if ((flip_target_mask & (1u << i)) != 0u) pack->colortex[rt].needs_flip = true;
            }
            rec.render_targets.push_back(rt);
            rec.blend_modes.push_back(blend_modes ? blend_modes[i] : METALITY_BLEND_OPAQUE);
        }
        if (rec.render_targets.empty()) {
            rec.render_targets.push_back(0);
            rec.blend_modes.push_back(METALITY_BLEND_OPAQUE);
        }
        for (uint32_t s = 0; s < sampler_count && samplers; ++s) {
            SamplerBindingRecord sbr;
            sbr.slot = samplers[s].slot;
            sbr.kind = samplers[s].kind;
            sbr.index = samplers[s].index;
            sbr.flags = samplers[s].flags;
            if (samplers[s].custom_name_utf8) sbr.custom_name = samplers[s].custom_name_utf8;
            if (sbr.kind == METALITY_IRIS_SAMP_COLORTEX && sbr.index < kMaxColortex) {
                pack->colortex[sbr.index].is_referenced = true;
            }
            rec.samplers.push_back(std::move(sbr));
        }

        if (is_shadow) {
            MTLPixelFormat shadow_fmts[2] = {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm};
            uint32_t sc = std::min<uint32_t>(2u, static_cast<uint32_t>(rec.render_targets.size()));
            rec.pso = compile_pass_pso(ctx, pack, rec, shadow_fmts, sc, UINT32_MAX, MTLPixelFormatDepth32Float, err_buf, err_buf_len);
            if (!rec.pso) return false;
            auto ptr = std::make_unique<IrisPassRecord>(std::move(rec));
            if (solid_hsr) pack->shadow_solid = std::move(ptr);
            else pack->shadow_cutout = std::move(ptr);
            return true;
        }

        MTLPixelFormat depth_fmt = (stage_kind == METALITY_IRIS_STAGE_GBUFFER)
                ? MTLPixelFormatDepth32Float
                : MTLPixelFormatInvalid;
        rec.pso = compile_pass_pso(ctx, pack, rec, nullptr, 0, UINT32_MAX, depth_fmt, err_buf, err_buf_len);
        if (!rec.pso) return false;

        if (stage_kind == METALITY_IRIS_STAGE_GBUFFER) {
            if (!rec.has_explicit_blend) {
                id<MTLRenderPipelineState> alpha_pso = compile_pass_pso(
                        ctx, pack, rec, nullptr, 0, METALITY_BLEND_ALPHA, depth_fmt, err_buf, err_buf_len);
                if (alpha_pso) {
                    rec.blend_pso_cache.emplace(METALITY_BLEND_ALPHA, alpha_pso);
                }
            }
            auto ptr = std::make_unique<IrisPassRecord>(std::move(rec));
            if (gbuffer_slot >= 0 && gbuffer_slot < static_cast<int32_t>(kMaxGbufferSlots)) {
                if (solid_hsr) pack->gbuffer_solid[gbuffer_slot] = ptr.get();
                else pack->gbuffer_cutout[gbuffer_slot] = ptr.get();
            }
            pack->gbuffer_storage.push_back(std::move(ptr));
        } else if (stage_kind == METALITY_IRIS_STAGE_DEFERRED) {
            pack->deferred_passes.push_back(std::move(rec));
        } else if (stage_kind == METALITY_IRIS_STAGE_COMPOSITE) {
            pack->composite_passes.push_back(std::move(rec));
        } else if (stage_kind == METALITY_IRIS_STAGE_FINAL) {
            pack->final_passes.push_back(std::move(rec));
        }
        return true;
    }
}

void metality_iris_pack_upload_block_id_grid(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    int32_t /*origin_x*/,
    int32_t /*origin_y*/,
    int32_t /*origin_z*/,
    const uint16_t* ids_256x128x256
) {
    (void)ctx;
    if (!pack || !pack->block_id_grid_buf || !ids_256x128x256) return;
    std::memcpy(pack->block_id_grid_buf.contents, ids_256x128x256, kIrisBlockGridBytes);
}

bool metality_iris_pack_has_shadow_shader(MetalityIrisPackHandle pack) {
    return pack && (pack->shadow_solid != nullptr || pack->shadow_cutout != nullptr);
}

bool metality_iris_frame_begin(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    MetalityRtSceneHandle opt_rt_scene,
    uint32_t screen_w,
    uint32_t screen_h,
    const MetalityIrisFrameUniforms* frame_u
) {
    if (!ctx || !ctx->device || !ctx->active_command_buffer || !pack || !frame_u) return false;
    @autoreleasepool {
        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->iris_draw_active = false;
        }
        pack->screen_w = std::max(1u, screen_w);
        pack->screen_h = std::max(1u, screen_h);
        ensure_runtime_targets(ctx, pack, pack->screen_w, pack->screen_h);

        const uint32_t slot = static_cast<uint32_t>(ctx->current_frame_id % kIrisRingSlots);
        pack->active_frame_ubo = pack->frame_ubo_ring[slot] ? pack->frame_ubo_ring[slot] : pack->dummy_zero_buf;
        std::memcpy(pack->active_frame_ubo.contents, frame_u, sizeof(MetalityIrisFrameUniforms));

        pack->in_shadow_phase = false;
        pack->shadow_cleared_this_frame = false;

        if (pack->shadow_solid || pack->shadow_cutout) {
            // Real shadow.vsh / shadow.fsh will execute during geometry submission; pre-clear cleanly
            MTLRenderPassDescriptor* srpd = [MTLRenderPassDescriptor renderPassDescriptor];
            if (pack->shadowtex[0]) {
                srpd.depthAttachment.texture = pack->shadowtex[0];
                srpd.depthAttachment.loadAction = MTLLoadActionClear;
                srpd.depthAttachment.storeAction = MTLStoreActionStore;
                srpd.depthAttachment.clearDepth = 1.0;
            }
            for (int c = 0; c < 2; ++c) {
                if (pack->shadowcolor[c]) {
                    srpd.colorAttachments[c].texture = pack->shadowcolor[c];
                    srpd.colorAttachments[c].loadAction = MTLLoadActionClear;
                    srpd.colorAttachments[c].storeAction = MTLStoreActionStore;
                    srpd.colorAttachments[c].clearColor = MTLClearColorMake(1.0, 1.0, 1.0, 1.0);
                }
            }
            [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:srpd] endEncoding];
            if (pack->shadowtex[0] && pack->shadowtex[1]) {
                id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
                [blit copyFromTexture:pack->shadowtex[0]
                          sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(pack->shadowtex[0].width, pack->shadowtex[0].height, 1)
                            toTexture:pack->shadowtex[1]
                     destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];
            }
        } else {
            // Fallback for packs without shadow.fsh: native GPU shadow rasterizer
            metality::encode_rt_scene_iris_shadow_map(
                    ctx, opt_rt_scene, frame_u,
                    pack->shadowtex[0], pack->shadowtex[1], pack->shadowcolor[0], pack->shadow_bias
            );
        }

        // 2. Clear depthtex0 and clearable / first-init colortexes in batched passes (max 8 CAs per pass)
        uint32_t to_clear[kMaxColortex];
        uint32_t clear_count = 0;
        for (uint32_t i = 0; i < kMaxColortex; ++i) {
            auto& ct = pack->colortex[i];
            if (!ct.tex[0]) continue;
            if (ct.clear_enabled) {
                ct.flipped = 0;
                to_clear[clear_count++] = i;
            } else if (!ct.initial_cleared) {
                to_clear[clear_count++] = i;
            }
            ct.mipmap_dirty = false;
        }

        uint32_t offset = 0;
        bool depth_cleared = false;
        while (!depth_cleared || offset < clear_count) {
            MTLRenderPassDescriptor* crpd = [MTLRenderPassDescriptor renderPassDescriptor];
            if (!depth_cleared && pack->depthtex[0]) {
                crpd.depthAttachment.texture = pack->depthtex[0];
                crpd.depthAttachment.loadAction = MTLLoadActionClear;
                crpd.depthAttachment.storeAction = MTLStoreActionStore;
                crpd.depthAttachment.clearDepth = 1.0; // Standard-Z sky clear
                depth_cleared = true;
            }
            uint32_t batch = std::min(kMaxRenderTargets, clear_count - offset);
            for (uint32_t b = 0; b < batch; ++b) {
                uint32_t ci = to_clear[offset + b];
                auto& ct = pack->colortex[ci];
                id<MTLTexture> wt = ct.tex[ct.flipped];
                if (wt) {
                    crpd.colorAttachments[b].texture = wt;
                    crpd.colorAttachments[b].loadAction = MTLLoadActionClear;
                    crpd.colorAttachments[b].storeAction = MTLStoreActionStore;
                    crpd.colorAttachments[b].clearColor = MTLClearColorMake(
                            ct.clear_color[0], ct.clear_color[1], ct.clear_color[2], ct.clear_color[3]
                    );
                }
                if (!ct.initial_cleared) {
                    // Ensure both ping-pong buffers are clean on first allocation
                    ct.initial_cleared = true;
                    if (ct.tex[1] && ct.tex[1] != ct.tex[0]) {
                        MTLRenderPassDescriptor* br = [MTLRenderPassDescriptor renderPassDescriptor];
                        br.colorAttachments[0].texture = ct.tex[1];
                        br.colorAttachments[0].loadAction = MTLLoadActionClear;
                        br.colorAttachments[0].storeAction = MTLStoreActionStore;
                        br.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
                        [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:br] endEncoding];
                    }
                }
            }
            offset += batch;
            [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:crpd] endEncoding];
        }

        pack->in_gbuffer_phase = true;
        pack->depthtex1_captured = false;
        pack->active_gbuf_rt_count = 0;
        return true;
    }
}

bool metality_iris_shadow_begin_draw(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    bool solid_hsr,
    uint32_t cull_mode,
    const MetalityIrisDrawUniforms* draw_u,
    MetalityBufferHandle vb0_buf,
    uint64_t vb0_off,
    MetalityBufferHandle vb1_buf,
    uint64_t vb1_off,
    MetalityTextureHandle gtexture,
    MetalitySamplerHandle gtex_samp,
    MetalityTextureHandle lightmap,
    MetalitySamplerHandle lm_samp
) {
    if (!ctx || !ctx->active_command_buffer || !pack || !draw_u) return false;
    IrisPassRecord* rec = solid_hsr
            ? (pack->shadow_solid ? pack->shadow_solid.get() : pack->shadow_cutout.get())
            : (pack->shadow_cutout ? pack->shadow_cutout.get() : pack->shadow_solid.get());
    if (!rec || !rec->pso) return false;

    @autoreleasepool {
        if (!pack->in_shadow_phase || !ctx->active_render_encoder) {
            if (ctx->active_render_encoder) {
                [ctx->active_render_encoder endEncoding];
                ctx->active_render_encoder = nil;
                ctx->enc_state.reset();
                ctx->iris_draw_active = false;
            }
            pack->active_gbuf_rt_count = 0;

            MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            const size_t sc = std::min<size_t>(2u, rec->render_targets.size());
            const MTLLoadAction load_act = pack->shadow_cleared_this_frame ? MTLLoadActionLoad : MTLLoadActionClear;
            for (size_t i = 0; i < sc; ++i) {
                if (pack->shadowcolor[i]) {
                    rpd.colorAttachments[i].texture = pack->shadowcolor[i];
                    rpd.colorAttachments[i].loadAction = load_act;
                    rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[i].clearColor = MTLClearColorMake(1.0, 1.0, 1.0, 1.0);
                }
            }
            if (pack->shadowtex[0]) {
                rpd.depthAttachment.texture = pack->shadowtex[0];
                rpd.depthAttachment.loadAction = load_act;
                rpd.depthAttachment.storeAction = MTLStoreActionStore;
                rpd.depthAttachment.clearDepth = 1.0;
            }
            id<MTLRenderCommandEncoder> enc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:rpd];
            if (!enc) return false;
            enc.label = @"MetalityIrisRealShadowPass";
            ctx->active_render_encoder = enc;
            ctx->active_pass_width = pack->shadow_res;
            ctx->active_pass_height = pack->shadow_res;
            ctx->enc_state.reset();
            ctx->enc_state.ensure_encoder((__bridge const void*)enc);
            [enc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(pack->shadow_res), static_cast<double>(pack->shadow_res), 0.0, 1.0}];
            [enc setScissorRect:MTLScissorRect{0, 0, pack->shadow_res, pack->shadow_res}];
            [enc setDepthClipMode:MTLDepthClipModeClamp];
            pack->shadow_cleared_this_frame = true;
            pack->in_shadow_phase = true;
        }

        id<MTLRenderCommandEncoder> enc = ctx->active_render_encoder;
        if (!enc) return false;

        [enc setRenderPipelineState:rec->pso];
        // METALITY_DEPTH_GEQUAL (Reversed-Z >=) maps to Std-Z MTLCompareFunctionLessEqual
        [enc setDepthStencilState:pack->dss_cache[METALITY_DEPTH_GEQUAL * 2u + 1u]];
        [enc setCullMode:map_iris_cull(cull_mode)];
        ctx->active_primitive_type = MTLPrimitiveTypeTriangle;
        ctx->enc_state.bound_pso = 0;

        if (pack->active_frame_ubo) {
            [enc setVertexBuffer:pack->active_frame_ubo offset:0 atIndex:0];
            [enc setFragmentBuffer:pack->active_frame_ubo offset:0 atIndex:0];
        }
        [enc setVertexBytes:draw_u length:sizeof(MetalityIrisDrawUniforms) atIndex:1];
        [enc setFragmentBytes:draw_u length:sizeof(MetalityIrisDrawUniforms) atIndex:1];
        ctx->iris_last_draw_u = *draw_u;
        ctx->iris_draw_active = true;

        id<MTLBuffer> grid_buf = pack->block_id_grid_buf ? pack->block_id_grid_buf : pack->dummy_zero_buf;
        [enc setVertexBuffer:grid_buf offset:0 atIndex:18];
        [enc setFragmentBuffer:grid_buf offset:0 atIndex:18];

        id<MTLBuffer> v0 = metality::lookup_ctx_buffer(ctx, vb0_buf);
        id<MTLBuffer> v1 = metality::lookup_ctx_buffer(ctx, vb1_buf);
        [enc setVertexBuffer:(v0 ? v0 : pack->dummy_zero_buf) offset:(v0 ? vb0_off : 0u) atIndex:20];
        [enc setVertexBuffer:(v1 ? v1 : pack->dummy_zero_buf) offset:(v1 ? vb1_off : 0u) atIndex:21];

        id<MTLTexture> gt = metality::lookup_ctx_texture(ctx, gtexture);
        id<MTLSamplerState> gs = metality::lookup_ctx_sampler(ctx, gtex_samp);
        id<MTLTexture> lt = metality::lookup_ctx_texture(ctx, lightmap);
        id<MTLSamplerState> ls = metality::lookup_ctx_sampler(ctx, lm_samp);

        bind_iris_pass_samplers(pack, enc, rec->samplers, gt, gs, lt, ls, nil, nullptr);
        return true;
    }
}

void metality_iris_shadow_snapshot_opaque(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack
) {
    if (!ctx || !ctx->active_command_buffer || !pack) return;
    @autoreleasepool {
        if (!pack->in_shadow_phase && !pack->shadow_cleared_this_frame) {
            return;
        }
        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->iris_draw_active = false;
        }
        pack->in_shadow_phase = false;
        pack->active_gbuf_rt_count = 0;
        if (pack->shadowtex[0] && pack->shadowtex[1] &&
            pack->shadowtex[0].width == pack->shadowtex[1].width &&
            pack->shadowtex[0].height == pack->shadowtex[1].height) {
            id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
            [blit copyFromTexture:pack->shadowtex[0]
                      sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(pack->shadowtex[0].width, pack->shadowtex[0].height, 1)
                        toTexture:pack->shadowtex[1]
                 destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
        }
    }
}

void metality_iris_shadow_end(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack
) {
    if (!ctx || !pack) return;
    @autoreleasepool {
        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->iris_draw_active = false;
        }
        pack->in_shadow_phase = false;
        pack->active_gbuf_rt_count = 0;
    }
}

bool metality_iris_gbuffer_begin_draw(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    int32_t gbuffer_slot,
    uint32_t depth_compare,
    bool depth_write,
    uint32_t cull_mode,
    bool solid_hsr,
    uint32_t draw_blend_mode,
    const MetalityIrisDrawUniforms* draw_u,
    MetalityBufferHandle vb0_buf,
    uint64_t vb0_off,
    MetalityBufferHandle vb1_buf,
    uint64_t vb1_off,
    MetalityTextureHandle gtexture,
    MetalitySamplerHandle gtex_samp,
    MetalityTextureHandle lightmap,
    MetalitySamplerHandle lm_samp,
    MetalityTextureHandle overlay_tex
) {
    if (!ctx || !ctx->active_command_buffer || !pack || !draw_u) return false;
    IrisPassRecord* rec = resolve_gbuffer_pass(pack, gbuffer_slot, solid_hsr);
    if (!rec || !rec->pso) return false;

    @autoreleasepool {
        // Check if active render encoder already targets the exact same MRT colortex list
        bool same_targets = (ctx->active_render_encoder != nil)
                && pack->in_gbuffer_phase
                && !pack->in_shadow_phase
                && (pack->active_gbuf_rt_count > 0u)
                && (pack->active_gbuf_rt_count == rec->render_targets.size());
        if (same_targets) {
            for (size_t i = 0; i < rec->render_targets.size(); ++i) {
                if (pack->active_gbuf_rt_ids[i] != rec->render_targets[i]) {
                    same_targets = false;
                    break;
                }
            }
        }

        if (!same_targets) {
            if (ctx->active_render_encoder) {
                [ctx->active_render_encoder endEncoding];
                ctx->active_render_encoder = nil;
                ctx->enc_state.reset();
                ctx->iris_draw_active = false;
            }
            MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            const size_t n = std::min<size_t>(kMaxRenderTargets, rec->render_targets.size());
            pack->active_gbuf_rt_count = static_cast<uint32_t>(n);
            for (size_t i = 0; i < n; ++i) {
                int32_t rt = rec->render_targets[i];
                pack->active_gbuf_rt_ids[i] = rt;
                id<MTLTexture> wt = (rt >= 0 && rt < static_cast<int32_t>(kMaxColortex))
                        ? pack->colortex[rt].tex[pack->colortex[rt].flipped]
                        : pack->colortex[0].tex[pack->colortex[0].flipped];
                if (wt) {
                    rpd.colorAttachments[i].texture = wt;
                    rpd.colorAttachments[i].loadAction = MTLLoadActionLoad;
                    rpd.colorAttachments[i].storeAction = MTLStoreActionStore;
                }
            }
            if (pack->depthtex[0]) {
                rpd.depthAttachment.texture = pack->depthtex[0];
                rpd.depthAttachment.loadAction = MTLLoadActionLoad;
                rpd.depthAttachment.storeAction = MTLStoreActionStore;
            }
            id<MTLRenderCommandEncoder> enc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:rpd];
            if (!enc) return false;
            ctx->active_render_encoder = enc;
            ctx->active_pass_width = pack->depth_w;
            ctx->active_pass_height = pack->depth_h;
            ctx->enc_state.reset();
            ctx->enc_state.ensure_encoder((__bridge const void*)enc);
            [enc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(pack->depth_w), static_cast<double>(pack->depth_h), 0.0, 1.0}];
            [enc setScissorRect:MTLScissorRect{0, 0, pack->depth_w, pack->depth_h}];
        }

        id<MTLRenderCommandEncoder> enc = ctx->active_render_encoder;
        if (!enc) return false;

        id<MTLRenderPipelineState> chosen_pso = rec->pso;
        if (!rec->has_explicit_blend && draw_blend_mode != METALITY_BLEND_OPAQUE) {
            auto bit = rec->blend_pso_cache.find(draw_blend_mode);
            if (bit != rec->blend_pso_cache.end() && bit->second) {
                chosen_pso = bit->second;
            } else {
                char err_ignored[256];
                id<MTLRenderPipelineState> compiled = compile_pass_pso(
                        ctx, pack, *rec, nullptr, 0, draw_blend_mode,
                        MTLPixelFormatDepth32Float, err_ignored, sizeof(err_ignored));
                if (compiled) {
                    rec->blend_pso_cache.emplace(draw_blend_mode, compiled);
                    chosen_pso = compiled;
                }
            }
        }
        [enc setRenderPipelineState:chosen_pso];
        uint32_t dc = std::min(depth_compare, 7u);
        uint32_t dw = depth_write ? 1u : 0u;
        [enc setDepthStencilState:pack->dss_cache[dc * 2u + dw]];
        [enc setCullMode:map_iris_cull(cull_mode)];
        ctx->active_primitive_type = (gbuffer_slot == 16) ? MTLPrimitiveTypeLine : MTLPrimitiveTypeTriangle;
        ctx->enc_state.bound_pso = 0;

        if (pack->active_frame_ubo) {
            [enc setVertexBuffer:pack->active_frame_ubo offset:0 atIndex:0];
            [enc setFragmentBuffer:pack->active_frame_ubo offset:0 atIndex:0];
        }
        [enc setVertexBytes:draw_u length:sizeof(MetalityIrisDrawUniforms) atIndex:1];
        [enc setFragmentBytes:draw_u length:sizeof(MetalityIrisDrawUniforms) atIndex:1];
        ctx->iris_last_draw_u = *draw_u;
        ctx->iris_draw_active = true;

        id<MTLBuffer> grid_buf = pack->block_id_grid_buf ? pack->block_id_grid_buf : pack->dummy_zero_buf;
        [enc setVertexBuffer:grid_buf offset:0 atIndex:18];
        [enc setFragmentBuffer:grid_buf offset:0 atIndex:18];

        id<MTLBuffer> v0 = metality::lookup_ctx_buffer(ctx, vb0_buf);
        id<MTLBuffer> v1 = metality::lookup_ctx_buffer(ctx, vb1_buf);
        [enc setVertexBuffer:(v0 ? v0 : pack->dummy_zero_buf) offset:(v0 ? vb0_off : 0u) atIndex:20];
        [enc setVertexBuffer:(v1 ? v1 : pack->dummy_zero_buf) offset:(v1 ? vb1_off : 0u) atIndex:21];

        id<MTLTexture> gt = metality::lookup_ctx_texture(ctx, gtexture);
        gt = get_or_create_r8_rrrr_view(pack, gtexture, gt);
        id<MTLSamplerState> gs = metality::lookup_ctx_sampler(ctx, gtex_samp);
        id<MTLTexture> lt = metality::lookup_ctx_texture(ctx, lightmap);
        id<MTLSamplerState> ls = metality::lookup_ctx_sampler(ctx, lm_samp);
        id<MTLTexture> ot = metality::lookup_ctx_texture(ctx, overlay_tex);

        bind_iris_pass_samplers(pack, enc, rec->samplers, gt, gs, lt, ls, ot, nullptr);

        for (int32_t rt : rec->render_targets) {
            if (rt >= 0 && rt < static_cast<int32_t>(kMaxColortex) && pack->colortex[rt].mipmap_enabled) {
                pack->colortex[rt].mipmap_dirty = true;
            }
        }
        return true;
    }
}

bool metality_iris_execute_deferred(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack
) {
    if (!ctx || !ctx->active_command_buffer || !pack) return false;
    @autoreleasepool {
        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->iris_draw_active = false;
        }
        pack->active_gbuf_rt_count = 0;

        // Snapshot opaque-only depthtex0 -> depthtex1
        if (pack->depthtex[0] && pack->depthtex[1]) {
            id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
            [blit copyFromTexture:pack->depthtex[0]
                      sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(pack->depthtex[0].width, pack->depthtex[0].height, 1)
                        toTexture:pack->depthtex[1]
                 destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            pack->depthtex1_captured = true;
        }

        for (auto& rec : pack->deferred_passes) {
            run_fullscreen_pass(ctx, pack, rec, nil);
        }
        return true;
    }
}

bool metality_iris_execute_composite_and_final(
    MetalityContext* ctx,
    MetalityIrisPackHandle pack,
    MetalityTextureHandle inout_main_color,
    MetalityTextureHandle opt_main_depth
) {
    if (!ctx || !ctx->active_command_buffer || !pack) return false;
    @autoreleasepool {
        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->iris_draw_active = false;
        }
        pack->in_gbuffer_phase = false;
        pack->active_gbuf_rt_count = 0;

        id<MTLTexture> main_color = metality::lookup_ctx_texture(ctx, inout_main_color);
        if (!main_color) return false;

        if (!pack->depthtex1_captured && pack->depthtex[0] && pack->depthtex[1]) {
            id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
            [blit copyFromTexture:pack->depthtex[0]
                      sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(pack->depthtex[0].width, pack->depthtex[0].height, 1)
                        toTexture:pack->depthtex[1]
                 destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            pack->depthtex1_captured = true;
        }
        if (pack->depthtex[0] && pack->depthtex[2]) {
            id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
            [blit copyFromTexture:pack->depthtex[0]
                      sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(pack->depthtex[0].width, pack->depthtex[0].height, 1)
                        toTexture:pack->depthtex[2]
                 destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
        }

        for (auto& rec : pack->composite_passes) {
            run_fullscreen_pass(ctx, pack, rec, nil);
        }

        // Optional MetalFX Spatial Upscaling when shader_render_scale < 0.99
        const float rscale = std::clamp(ctx->shader_render_scale, 0.5f, 1.0f);
        const uint32_t out_w = static_cast<uint32_t>(main_color.width);
        const uint32_t out_h = static_cast<uint32_t>(main_color.height);
        const bool use_mfx = (rscale < 0.99f) && (pack->depth_w > 0 && pack->depth_h > 0)
                && (pack->depth_w < out_w || pack->depth_h < out_h)
                && [MTLFXSpatialScalerDescriptor supportsDevice:ctx->device];
        id<MTLTexture> final_write_tex = main_color;

        if (use_mfx) {
            if (!pack->spatial_scaler
                    || pack->scaler_in_w != pack->depth_w || pack->scaler_in_h != pack->depth_h
                    || pack->scaler_out_w != out_w || pack->scaler_out_h != out_h
                    || pack->scaler_fmt != main_color.pixelFormat) {
                MTLFXSpatialScalerDescriptor* sd = [[MTLFXSpatialScalerDescriptor alloc] init];
                sd.colorTextureFormat = main_color.pixelFormat;
                sd.outputTextureFormat = main_color.pixelFormat;
                sd.inputWidth = pack->depth_w;
                sd.inputHeight = pack->depth_h;
                sd.outputWidth = out_w;
                sd.outputHeight = out_h;
                sd.colorProcessingMode = (main_color.pixelFormat == MTLPixelFormatRGBA16Float)
                        ? MTLFXSpatialScalerColorProcessingModeHDR
                        : MTLFXSpatialScalerColorProcessingModePerceptual;
                pack->spatial_scaler = [sd newSpatialScalerWithDevice:ctx->device];
                pack->scaler_in_w = pack->depth_w;
                pack->scaler_in_h = pack->depth_h;
                pack->scaler_out_w = out_w;
                pack->scaler_out_h = out_h;
                pack->scaler_fmt = main_color.pixelFormat;
            }
            if (pack->spatial_scaler) {
                const MTLTextureUsage req_in = pack->spatial_scaler.colorTextureUsage;
                if (!pack->upscale_in_tex || pack->upscale_in_tex.width != pack->depth_w
                        || pack->upscale_in_tex.height != pack->depth_h
                        || pack->upscale_in_tex.pixelFormat != main_color.pixelFormat) {
                    MTLTextureDescriptor* idd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:main_color.pixelFormat
                                                                                                   width:pack->depth_w
                                                                                                  height:pack->depth_h
                                                                                               mipmapped:NO];
                    idd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | req_in;
                    idd.storageMode = MTLStorageModePrivate;
                    pack->upscale_in_tex = [ctx->device newTextureWithDescriptor:idd];
                }
                if (pack->upscale_in_tex) {
                    final_write_tex = pack->upscale_in_tex;
                }
            }
        }

        if (!pack->final_passes.empty()) {
            run_fullscreen_pass(ctx, pack, pack->final_passes.back(), final_write_tex);
        }

        if (final_write_tex != main_color && pack->spatial_scaler) {
            const MTLTextureUsage req_out = pack->spatial_scaler.outputTextureUsage;
            id<MTLTexture> scale_dst = main_color;
            if ((main_color.usage & req_out) != req_out) {
                if (!pack->upscale_out_tex || pack->upscale_out_tex.width != out_w
                        || pack->upscale_out_tex.height != out_h
                        || pack->upscale_out_tex.pixelFormat != main_color.pixelFormat) {
                    MTLTextureDescriptor* od = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:main_color.pixelFormat
                                                                                                  width:out_w
                                                                                                 height:out_h
                                                                                              mipmapped:NO];
                    od.usage = req_out | MTLTextureUsageShaderRead;
                    od.storageMode = MTLStorageModePrivate;
                    pack->upscale_out_tex = [ctx->device newTextureWithDescriptor:od];
                }
                scale_dst = pack->upscale_out_tex;
            }
            if (scale_dst) {
                pack->spatial_scaler.colorTexture = final_write_tex;
                pack->spatial_scaler.outputTexture = scale_dst;
                pack->spatial_scaler.inputContentWidth = pack->depth_w;
                pack->spatial_scaler.inputContentHeight = pack->depth_h;
                [pack->spatial_scaler encodeToCommandBuffer:ctx->active_command_buffer];
                if (scale_dst != main_color) {
                    id<MTLBlitCommandEncoder> cp = [ctx->active_command_buffer blitCommandEncoder];
                    [cp copyFromTexture:scale_dst
                            sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                             sourceSize:MTLSizeMake(out_w, out_h, 1)
                              toTexture:main_color
                       destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
                    [cp endEncoding];
                }
            }
        }

        // Convert Standard-Z depthtex0 -> Reversed-Z opt_main_depth for MC 3D HUD / overlay depth testing
        id<MTLTexture> main_depth = metality::lookup_ctx_texture(ctx, opt_main_depth);
        if (main_depth && pack->depthtex[0] && pack->depth_sync_pso && pack->depth_sync_dss) {
            MTLRenderPassDescriptor* drpd = [MTLRenderPassDescriptor renderPassDescriptor];
            drpd.depthAttachment.texture = main_depth;
            drpd.depthAttachment.loadAction = MTLLoadActionDontCare;
            drpd.depthAttachment.storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> denc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:drpd];
            if (denc) {
                denc.label = @"MetalityIrisDepthSync";
                [denc setRenderPipelineState:pack->depth_sync_pso];
                [denc setDepthStencilState:pack->depth_sync_dss];
                [denc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(main_depth.width), static_cast<double>(main_depth.height), 0.0, 1.0}];
                [denc setFragmentTexture:pack->depthtex[0] atIndex:0];
                [denc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [denc endEncoding];
            }
        }
        return true;
    }
}

} // extern "C"
