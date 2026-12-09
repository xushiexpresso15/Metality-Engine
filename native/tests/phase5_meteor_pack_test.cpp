#include "metality/metality_c_api.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#define REQUIRE(cond, msg)                                                        \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            std::exit(1);                                                         \
        }                                                                         \
    } while (0)

namespace {

float decode_fp16(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h >> 15u) & 1u;
    const uint32_t exp  = static_cast<uint32_t>(h >> 10u) & 0x1Fu;
    const uint32_t mant = static_cast<uint32_t>(h) & 0x3FFu;
    uint32_t fbits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            fbits = sign << 31u;
        } else {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x400u) == 0u) {
                m <<= 1u;
                --e;
            }
            m &= 0x3FFu;
            fbits = (sign << 31u) | (static_cast<uint32_t>(e + 127) << 23u) | (m << 13u);
        }
    } else if (exp == 31u) {
        fbits = (sign << 31u) | 0x7F800000u | (mant << 13u);
    } else {
        fbits = (sign << 31u) | ((exp + 112u) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &fbits, sizeof(float));
    return out;
}

uint16_t encode_fp16(float v) {
    uint32_t fbits = 0u;
    std::memcpy(&fbits, &v, sizeof(float));
    const uint32_t sign = (fbits >> 16u) & 0x8000u;
    const int exp = static_cast<int>((fbits >> 23u) & 0xFFu) - 127;
    const uint32_t mant = fbits & 0x7FFFFFu;
    if (exp > 15) {
        return static_cast<uint16_t>(sign | 0x7BFFu);
    }
    if (exp >= -14) {
        return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp + 15) << 10u) | (mant >> 13u));
    }
    if (exp >= -24) {
        const uint32_t m = (mant | 0x800000u) >> static_cast<uint32_t>(-14 - exp + 13);
        return static_cast<uint16_t>(sign | (m & 0x3FFu));
    }
    return static_cast<uint16_t>(sign);
}

struct TestAabbBox {
    float x0, y0, z0, x1, y1, z1;
    float r, g, b;
    int tag;
};

void rasterize_aabb_scene(
    uint32_t w,
    uint32_t h,
    float fov_rad,
    float z_near,
    float cam_x,
    float cam_y,
    float cam_z,
    const std::vector<TestAabbBox>& boxes,
    std::vector<uint16_t>& out_color_fp16,
    std::vector<float>& out_depth,
    std::vector<int>& out_tag,
    float sky_r = 0.25f,
    float sky_g = 0.45f,
    float sky_b = 0.90f
) {
    out_color_fp16.resize(static_cast<size_t>(w) * h * 4u);
    out_depth.resize(static_cast<size_t>(w) * h);
    out_tag.assign(static_cast<size_t>(w) * h, -1);

    const float f = 1.0f / std::tan(fov_rad * 0.5f);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const uint16_t sky_rh = encode_fp16(sky_r);
    const uint16_t sky_gh = encode_fp16(sky_g);
    const uint16_t sky_bh = encode_fp16(sky_b);
    const uint16_t one_h = encode_fp16(1.0f);

    for (uint32_t py = 0; py < h; ++py) {
        const float uv_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h);
        const float dy = (uv_y * 2.0f - 1.0f) / f;
        for (uint32_t px = 0; px < w; ++px) {
            const float uv_x = (static_cast<float>(px) + 0.5f) / static_cast<float>(w);
            const float dx = (uv_x * 2.0f - 1.0f) * (aspect / f);
            const float dz = -1.0f;

            float best_t = 1e9f;
            int best_idx = -1;
            for (size_t bi = 0; bi < boxes.size(); ++bi) {
                const TestAabbBox& b = boxes[bi];
                float tmin = z_near;
                float tmax = best_t;
                auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                    if (std::fabs(dir) < 1e-8f) {
                        return orig >= bmin && orig <= bmax;
                    }
                    const float inv_d = 1.0f / dir;
                    float t0 = (bmin - orig) * inv_d;
                    float t1 = (bmax - orig) * inv_d;
                    if (t0 > t1) std::swap(t0, t1);
                    tmin = std::max(tmin, t0);
                    tmax = std::min(tmax, t1);
                    return tmax >= tmin;
                };
                if (slab(cam_x, dx, b.x0, b.x1) &&
                    slab(cam_y, dy, b.y0, b.y1) &&
                    slab(cam_z, dz, b.z0, b.z1)) {
                    if (tmin < best_t) {
                        best_t = tmin;
                        best_idx = static_cast<int>(bi);
                    }
                }
            }

            const size_t pidx = static_cast<size_t>(py) * w + px;
            if (best_idx >= 0) {
                const TestAabbBox& b = boxes[static_cast<size_t>(best_idx)];
                out_depth[pidx] = z_near / best_t;
                out_tag[pidx] = b.tag;
                out_color_fp16[pidx * 4u + 0u] = encode_fp16(b.r);
                out_color_fp16[pidx * 4u + 1u] = encode_fp16(b.g);
                out_color_fp16[pidx * 4u + 2u] = encode_fp16(b.b);
                out_color_fp16[pidx * 4u + 3u] = one_h;
            } else {
                out_depth[pidx] = 0.0f;
                out_tag[pidx] = -1;
                out_color_fp16[pidx * 4u + 0u] = sky_rh;
                out_color_fp16[pidx * 4u + 1u] = sky_gh;
                out_color_fp16[pidx * 4u + 2u] = sky_bh;
                out_color_fp16[pidx * 4u + 3u] = one_h;
            }
        }
    }
}

struct FrameHealthStats {
    float roi_avg_luma = 0.0f;
    float roi_min_luma = 0.0f;
    float roi_max_luma = 0.0f;
    float roi_avg_r = 0.0f;
    float roi_avg_g = 0.0f;
    float roi_avg_b = 0.0f;
    float roi_black_ratio = 0.0f;
};

FrameHealthStats assert_frame_healthy(
    const void* fp16_rgba_ptr,
    uint32_t w,
    uint32_t h,
    const char* label,
    uint32_t rx,
    uint32_t ry,
    uint32_t rw,
    uint32_t rh,
    float min_expected_roi_luma,
    float max_allowed_black_ratio = 0.01f
) {
    const uint16_t* p16 = static_cast<const uint16_t*>(fp16_rgba_ptr);
    uint32_t nan_inf_count = 0u;
    uint32_t neg_count = 0u;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t base = (static_cast<size_t>(y) * w + x) * 4u;
            const float r = decode_fp16(p16[base + 0]);
            const float g = decode_fp16(p16[base + 1]);
            const float b = decode_fp16(p16[base + 2]);
            const float a = decode_fp16(p16[base + 3]);
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(a)) {
                ++nan_inf_count;
            }
            if (r < -1e-4f || g < -1e-4f || b < -1e-4f) {
                ++neg_count;
            }
        }
    }
    if (nan_inf_count != 0u || neg_count != 0u) {
        std::fprintf(stderr, "[FAIL] %s produced NaN/Inf=%u or negative=%u pixels\n", label, nan_inf_count, neg_count);
        std::exit(1);
    }

    FrameHealthStats st{};
    st.roi_min_luma = 1e9f;
    st.roi_max_luma = 0.0f;
    double sum_l = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
    uint32_t roi_cnt = 0u, black_cnt = 0u;
    const uint32_t x_end = std::min(w, rx + rw);
    const uint32_t y_end = std::min(h, ry + rh);
    for (uint32_t y = ry; y < y_end; ++y) {
        for (uint32_t x = rx; x < x_end; ++x) {
            const size_t base = (static_cast<size_t>(y) * w + x) * 4u;
            const float r = decode_fp16(p16[base + 0]);
            const float g = decode_fp16(p16[base + 1]);
            const float b = decode_fp16(p16[base + 2]);
            const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            sum_l += l;
            sum_r += r;
            sum_g += g;
            sum_b += b;
            st.roi_min_luma = std::min(st.roi_min_luma, l);
            st.roi_max_luma = std::max(st.roi_max_luma, l);
            if (std::max({r, g, b}) < 1e-4f) {
                ++black_cnt;
            }
            ++roi_cnt;
        }
    }
    if (roi_cnt > 0u) {
        const float inv = 1.0f / static_cast<float>(roi_cnt);
        st.roi_avg_luma = static_cast<float>(sum_l) * inv;
        st.roi_avg_r = static_cast<float>(sum_r) * inv;
        st.roi_avg_g = static_cast<float>(sum_g) * inv;
        st.roi_avg_b = static_cast<float>(sum_b) * inv;
        st.roi_black_ratio = static_cast<float>(black_cnt) * inv;
    } else {
        st.roi_min_luma = 0.0f;
    }
    if (st.roi_avg_luma < min_expected_roi_luma) {
        std::fprintf(stderr, "[FAIL] %s ROI avg_luma=%.4f < min_expected=%.4f\n",
                     label, st.roi_avg_luma, min_expected_roi_luma);
        std::exit(1);
    }
    if (st.roi_black_ratio > max_allowed_black_ratio) {
        std::fprintf(stderr, "[FAIL] %s ROI black_ratio=%.4f > max_allowed=%.4f\n",
                     label, st.roi_black_ratio, max_allowed_black_ratio);
        std::exit(1);
    }
    return st;
}

void fill_perspective_reversed_z(float fov_rad, float aspect, float z_near, float proj[16], float inv_proj[16]) {
    const float f = 1.0f / std::tan(fov_rad * 0.5f);
    std::memset(proj, 0, sizeof(float) * 16);
    // Column-major infinite Reversed-Z projection: z_ndc = z_near / (-z_view)
    proj[0] = f / aspect;
    proj[5] = f;
    proj[10] = 0.0f;
    proj[11] = -1.0f;
    proj[14] = z_near;
    proj[15] = 0.0f;

    std::memset(inv_proj, 0, sizeof(float) * 16);
    inv_proj[0] = aspect / f;
    inv_proj[5] = 1.0f / f;
    inv_proj[11] = 1.0f / z_near;
    inv_proj[14] = -1.0f;
}

void fill_identity(float m[16]) {
    std::memset(m, 0, sizeof(float) * 16);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

} // namespace

int main() {
    std::printf("=== Metality Phase 5: Meteor Zenith (RT) & Meteor Dusk (Non-RT) Verification ===\n");

    MetalityConfig cfg{};
    cfg.cache_directory_utf8 = "/tmp/metality_phase5_test_cache";
    cfg.frames_in_flight = 3;
    cfg.enable_validation = 1;
    cfg.enable_edr_hdr = 1;

    MetalityContext* ctx = metality_context_create(&cfg);
    REQUIRE(ctx != nullptr, "Failed to create Metal context");

    const uint32_t w = 256;
    const uint32_t h = 144;

    MetalityPackManifestSummary sum_zenith{};
    char err_buf[1024]{};
    MetalityPackHandle pack_zenith = metality_pack_load_directory(
        ctx, METALITY_METEOR_ZENITH_DIR, w, h, 1.0f, &sum_zenith, err_buf, sizeof(err_buf));
    if (!pack_zenith) {
        std::fprintf(stderr, "meteor-zenith load error: %s\n", err_buf);
    }
    REQUIRE(pack_zenith != nullptr, "Failed to load meteor-zenith pack");
    REQUIRE(sum_zenith.enable_hw_raytracing != 0u, "Expected HWRT enabled in meteor-zenith");
    REQUIRE(sum_zenith.compiled_pso_count >= 14u, "Expected >=14 compiled PSOs in meteor-zenith");

    MetalityPackManifestSummary sum_dusk{};
    std::memset(err_buf, 0, sizeof(err_buf));
    MetalityPackHandle pack_dusk = metality_pack_load_directory(
        ctx, METALITY_METEOR_DUSK_DIR, w, h, 1.0f, &sum_dusk, err_buf, sizeof(err_buf));
    if (!pack_dusk) {
        std::fprintf(stderr, "meteor-dusk load error: %s\n", err_buf);
    }
    REQUIRE(pack_dusk != nullptr, "Failed to load meteor-dusk pack");
    REQUIRE(sum_dusk.enable_hw_raytracing == 0u, "Expected HWRT disabled in meteor-dusk (Non-RT)");
    REQUIRE(sum_dusk.shadow_enabled != 0u && sum_dusk.shadow_cascades == 2u, "Expected 2-cascade shadow config in meteor-dusk");
    REQUIRE(sum_dusk.compiled_pso_count == 12u, "Expected 12 Non-RT compiled PSOs in meteor-dusk");

    std::printf("[Load] meteor-zenith PSOs=%u (HWRT=%u) | meteor-dusk PSOs=%u (HWRT=%u, Cascades=%u@%u)\n",
                sum_zenith.compiled_pso_count, sum_zenith.enable_hw_raytracing,
                sum_dusk.compiled_pso_count, sum_dusk.enable_hw_raytracing,
                sum_dusk.shadow_cascades, sum_dusk.shadow_resolution);

    MetalityTextureDesc cd{
        w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
        METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE
    };
    MetalityTextureHandle ctex = metality_texture_create(ctx, &cd);
    REQUIRE(ctex != 0, "Failed to create color texture");

    MetalityTextureDesc dd{
        w, h, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
        METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
    };
    MetalityTextureHandle dtex = metality_texture_create(ctx, &dd);
    REQUIRE(dtex != 0, "Failed to create depth texture");

    void* rb_ptr = nullptr;
    MetalityBufferHandle rb_buf = metality_buffer_alloc_shared(ctx, w * h * 4u, false, &rb_ptr, nullptr);
    REQUIRE(rb_buf != 0 && rb_ptr != nullptr, "Failed to alloc readback buffer");

    // Populate RT & Non-RT World Scene in section (0, 3, -1) -> world Y=[48..63], Z=[-16..-1]
    // Stone floor at y=53 (py=6 in padded section), tall opaque wall/pillar on right half x=[11..15], y=[54..63], z=[-16..-1]
    // Casting an angled shadow leftward when sun shines from +X (+0.65, +0.72, -0.24)
    MetalityRtSceneHandle rt_scene = metality_rt_scene_create(ctx, 64, false);
    REQUIRE(rt_scene != nullptr, "Failed to create scene");

    std::vector<MetalityBlockMaterialEntry> palette(3);
    palette[0].layer = METALITY_LAYER_EMPTY;
    palette[0].is_opaque_full_cube = 0;

    for (int f = 0; f < 6; ++f) palette[1].face_sprites[f] = 1;
    palette[1].layer = METALITY_LAYER_SOLID;
    palette[1].is_opaque_full_cube = 1;
    palette[1].alpha = 255;

    for (int f = 0; f < 6; ++f) palette[2].face_sprites[f] = 2;
    palette[2].layer = METALITY_LAYER_SOLID;
    palette[2].is_opaque_full_cube = 1;
    palette[2].wave_tag = 5;
    palette[2].emissive_level = 15;
    palette[2].alpha = 255;

    std::vector<uint16_t> blocks(METALITY_PADDED_VOLUME, 0u);
    std::vector<uint8_t> light(METALITY_PADDED_VOLUME, 0xF0u);
    std::vector<uint32_t> tint(16u * 16u * 16u, 0x809080u);
    auto pad_idx = [](int px, int py, int pz) -> size_t {
        return static_cast<size_t>((py * 18 + pz) * 18 + px);
    };
    for (int pz = 1; pz <= 16; ++pz) {
        for (int px = 1; px <= 16; ++px) {
            blocks[pad_idx(px, 6, pz)] = 1u; // floor at world y=53..54
            if (px >= 10 && px <= 12) {
                for (int py = 7; py <= 16; ++py) {
                    blocks[pad_idx(px, py, pz)] = 1u; // tall shadow wall casting toward -X
                }
            }
        }
    }

    MetalityChunkSectionInput minput{};
    minput.block_material_ids = blocks.data();
    minput.packed_light = light.data();
    minput.biome_tint_rgb = tint.data();
    minput.palette_table = palette.data();
    minput.palette_size = static_cast<uint32_t>(palette.size());
    minput.enable_greedy_merge = 1;

    std::vector<MetalityPackedQuad> q_solid(4096), q_cutout(512), q_trans(512);
    MetalityMeshedSectionOutput mout{};
    mout.solid_quads = q_solid.data(); mout.solid_quad_capacity = 4096;
    mout.cutout_quads = q_cutout.data(); mout.cutout_quad_capacity = 512;
    mout.translucent_quads = q_trans.data(); mout.translucent_quad_capacity = 512;
    REQUIRE(metality_mesh_chunk_section_neon(&minput, &mout), "Chunk meshing failed");
    REQUIRE(metality_rt_scene_update_section_v2(
                ctx, rt_scene, 0, 3, -1,
                q_solid.data(), mout.solid_quad_count,
                q_cutout.data(), mout.cutout_quad_count,
                q_trans.data(), mout.translucent_quad_count),
            "Scene update v2 failed");

    // 1. Verify Non-RT world sync without BLAS/TLAS first
    REQUIRE(metality_rt_scene_sync_world_data(ctx, rt_scene, 8.0f, 58.0f, -8.0f),
            "Non-RT sync_world_data failed");

    // Verify Dusk real GPU rasterized 2-cascade shadow map produces sunlit vs shadowed floor contrast
    {
        // Camera at (8.0, 58.0, 10.0) looking toward -Z; world floor y=54 is ~4m below eye.
        // Projection z_near = 0.05 -> floor at view_z = -18m (world z = -8) has reversed-Z = 0.05 / 18 = 0.00278.
        // At pixel uv=(0.25, 0.25): clip=( -0.5, -0.5 ), at z_view=-18 => relPos ~ (-10, -5, -18) (outside wall shadow -> sunlit)
        // Wait: better to choose floor depth directly behind wall at relPos = (0, -4, -15) -> world (8, 54, -5), which is JUST left of wall x=[9..11]!
        // Let sun shine from (+0.7, +0.6, 0.0) so wall at x=[9..11], y=[54..63] casts shadow across x=[2..9], y=54!
        // Meanwhile sunlit floor on far right x=[14..15] has uv.x ~ 0.65 (at y=54, d = 0.05 / 15 = 0.00333).
        const float cam_y = 58.0f;
        const float cam_x = 8.0f;
        const float cam_z = 7.0f; // view_z = -15 => world z = -8 (center of wall!)
        const float depth_floor_z15 = 0.05f / 15.0f;
        metality_rt_scene_sync_world_data(ctx, rt_scene, cam_x, cam_y, cam_z);

        const uint64_t fid = metality_begin_frame(ctx);
        // Entire bottom band (y < h/2) sits at flat grey albedo (0.55, 0.55, 0.55) and floor height (view_z = -15 => d = 0.003333)
        // uv.x=0.35 (center-left) -> view_x = -0.3 * 15 * aspect -> world x = ~0 (left/shadowed!) vs
        // Wait: with f = 1/tan(FOV/2) where proj[0]=1, view_x = rel_x = ndc_x * 15.
        // So wall x in [9..11] (rel_x in [1..3]) casts shadow leftward when sun comes from +X onto rel_x in [-4..+1] (ndc_x in [-0.26 .. +0.06], uv.x in [0.37 .. 0.53]),
        // while far-right floor at rel_x = +5.5 (ndc_x = +0.37, uv.x = 0.68 -> world x = 13.5, RIGHT of wall x=[9..11]) is sunlit!
        metality_cmd_clear_color_depth(ctx, ctex, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
        // Set floor rectangle at y=[0..h/3], giving view_y around -4..-5 -> floor around world y=53..54!
        // With FOV proj[5] = 1/tan(fov/2) = 1.60 => at uv.y=0.32, ndc_y=-0.36 => view_y = -0.36 / 1.60 * 15 = -3.38m -> y = 54.6m (just hitting floor/shadow volume!)
        // Even cleaner: proj[5] = 1.60, at uv.y = 0.25 (ndc_y = -0.5), view_y = -0.5 / 1.60 * 15 = -4.69 => world y = 53.3m (right on floor top!).
        metality_cmd_clear_color_depth_rect(ctx, ctex, 0.55f, 0.55f, 0.55f, 1.0f, dtex, depth_floor_z15, 0, 0, 0, w, h / 2u);

        MetalityWorldFrameUniforms fu{};
        fill_perspective_reversed_z(1.12f, static_cast<float>(w) / static_cast<float>(h), 0.05f, fu.proj, fu.inv_proj);
        fill_identity(fu.view_rot);
        fill_identity(fu.inv_view_rot);
        std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
        std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
        fu.cam_world_pos[0] = cam_x; fu.cam_world_pos[1] = cam_y; fu.cam_world_pos[2] = cam_z; fu.cam_world_pos[3] = 1.0f;
        const float sdx = 0.65f, sdy = 0.58f, sdz = 0.49f;
        const float sl = std::sqrt(sdx*sdx + sdy*sdy + sdz*sdz);
        fu.sun_world_dir[0] = sdx / sl; fu.sun_world_dir[1] = sdy / sl; fu.sun_world_dir[2] = sdz / sl; fu.sun_world_dir[3] = 1.0f;
        fu.moon_world_dir[0] = -fu.sun_world_dir[0]; fu.moon_world_dir[1] = -fu.sun_world_dir[1]; fu.moon_world_dir[2] = -fu.sun_world_dir[2]; fu.moon_world_dir[3] = 0.0f;
        fu.sky_color[0] = 0.5f; fu.sky_color[1] = 0.7f; fu.sky_color[2] = 1.0f; fu.sky_color[3] = 0.1f;
        fu.fog_color[0] = 0.6f; fu.fog_color[1] = 0.75f; fu.fog_color[2] = 0.9f; fu.fog_color[3] = 0.3f;
        fu.width = w; fu.height = h; fu.time_seconds = 10.0f; fu.sea_level = 40.0f; fu.edr_headroom = 1.0f;
        fu.user_params[0] = 0.85f; fu.user_params[1] = 1.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;

        REQUIRE(metality_pack_execute(ctx, pack_dusk, rt_scene, ctex, dtex, &fu), "Dusk shadow contrast pass failed");
        metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
        metality_end_frame(ctx, false);
        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Dusk GPU frame timeout");

        const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
        const uint32_t row = (h * 3u) / 8u; // uv.y = 0.375 -> world_y ~ 55.65 (squarely behind wall [54..63])
        const uint32_t x_shadow = static_cast<uint32_t>(w * 0.45f); // uv.x=0.45 -> world x ~ 6.30 (inside wall shadow!)
        const uint32_t x_sunlit = static_cast<uint32_t>(w * 0.68f); // uv.x=0.68 -> world x ~ 14.0 (right of wall -> sunlit!)
        auto luma_at = [&](uint32_t xx) {
            const size_t idx = (static_cast<size_t>(row) * w + xx) * 4u;
            return 0.2126f * px[idx] + 0.7152f * px[idx + 1] + 0.0722f * px[idx + 2];
        };
        const float lum_sh = luma_at(x_shadow);
        const float lum_lit = luma_at(x_sunlit);
        std::printf("[Dusk RasterShadow] ShadowFloorLuma=%.1f | SunlitFloorLuma=%.1f (ratio=%.2fx)\n",
                    lum_sh, lum_lit, lum_lit / std::max(lum_sh, 1.0f));
        REQUIRE(lum_lit > lum_sh * 1.35f, "Dusk GPU raster shadow map must darken shadowed floor relative to sunlit floor");
    }

    // Re-populate with warm emissive froglight for Zenith/Dusk scene runs
    blocks[pad_idx(3, 7, 10)] = 2u;
    tint[(6 * 16 + 9) * 16 + 2] = 0x3296FFu;
    REQUIRE(metality_mesh_chunk_section_neon(&minput, &mout), "Chunk meshing with emissive failed");
    REQUIRE(metality_rt_scene_update_section_v2(
                ctx, rt_scene, 0, 3, -1,
                q_solid.data(), mout.solid_quad_count,
                q_cutout.data(), mout.cutout_quad_count,
                q_trans.data(), mout.translucent_quad_count),
            "Scene update v2 with emissive failed");

    // 2. Build full HWRT TLAS for Zenith comparison
    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, rt_scene, 8.0f, 58.0f, 10.0f), "RT rebuild TLAS failed");

    auto run_scenario = [&](MetalityPackHandle pack, bool use_rt, int dim_id,
                            float sun_y, float fog_r, float fog_g, float fog_b,
                            uint8_t out_sky[3], uint8_t out_water[3]) {
        const uint64_t fid = metality_begin_frame(ctx);
        metality_cmd_clear_color_depth(ctx, ctex, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
        metality_cmd_clear_color_depth_rect(ctx, ctex, 0.35f, 0.55f, 0.28f, 1.0f, dtex, 0.008, 0, 0, 0, w / 2u, h / 2u);
        metality_cmd_clear_color_depth_rect(ctx, ctex, 0.16f, 0.44f, 0.88f, 1.0f, dtex, 0.006, 0, w / 2u, 0, w / 2u, h / 2u);

        MetalityWorldFrameUniforms fu{};
        fill_perspective_reversed_z(1.22f, static_cast<float>(w) / static_cast<float>(h), 0.05f, fu.proj, fu.inv_proj);
        fill_identity(fu.view_rot);
        fill_identity(fu.inv_view_rot);
        std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
        std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));

        fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 65.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
        const float slen = std::sqrt(sun_y * sun_y + 0.92f * 0.92f);
        fu.sun_world_dir[0] = 0.28f / slen; fu.sun_world_dir[1] = sun_y / slen; fu.sun_world_dir[2] = -0.88f / slen; fu.sun_world_dir[3] = 1.0f;
        fu.moon_world_dir[0] = -fu.sun_world_dir[0]; fu.moon_world_dir[1] = -fu.sun_world_dir[1]; fu.moon_world_dir[2] = -fu.sun_world_dir[2]; fu.moon_world_dir[3] = 1.0f;
        fu.sky_color[0] = 0.5f; fu.sky_color[1] = 0.7f; fu.sky_color[2] = 1.0f; fu.sky_color[3] = 0.2f;
        fu.fog_color[0] = fog_r; fu.fog_color[1] = fog_g; fu.fog_color[2] = fog_b; fu.fog_color[3] = 1.0f;
        fu.sunrise_color[0] = 0.9f; fu.sunrise_color[1] = 0.45f; fu.sunrise_color[2] = 0.25f; fu.sunrise_color[3] = 0.8f;
        fu.width = w; fu.height = h;
        fu.time_seconds = 12.5f;
        fu.sea_level = 63.0f;
        fu.edr_headroom = 1.0f;
        fu.dimension_id = dim_id;
        fu.submerged_mode = 0;
        fu.user_params[0] = 1.0f; fu.user_params[1] = 1.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;

        REQUIRE(metality_pack_execute(ctx, pack, use_rt ? rt_scene : nullptr, ctex, dtex, &fu),
                "metality_pack_execute failed");
        metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
        metality_end_frame(ctx, false);
        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "GPU frame timeout");

        const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
        const size_t sky_off = (static_cast<size_t>(h * 3u / 4u) * w + (w / 2u)) * 4u;
        const size_t wat_off = (static_cast<size_t>(h / 4u) * w + (w * 3u / 4u)) * 4u;
        out_sky[0] = px[sky_off]; out_sky[1] = px[sky_off + 1]; out_sky[2] = px[sky_off + 2];
        out_water[0] = px[wat_off]; out_water[1] = px[wat_off + 1]; out_water[2] = px[wat_off + 2];
    };

    uint8_t dsky_ow[3]{}, dwat_ow[3]{}, dsky_soul[3]{}, dwat_soul[3]{}, dsky_end[3]{}, dwat_end[3]{};
    uint8_t zsky_ow[3]{}, zwat_ow[3]{}, zsky_end[3]{}, zwat_end[3]{};

    run_scenario(pack_dusk, true, 0, 0.08f, 0.7f, 0.6f, 0.8f, dsky_ow, dwat_ow);
    run_scenario(pack_dusk, true, -1, 0.5f, 0.09f, 0.34f, 0.40f, dsky_soul, dwat_soul);
    run_scenario(pack_dusk, true, 1, 0.5f, 0.3f, 0.1f, 0.5f, dsky_end, dwat_end);

    run_scenario(pack_zenith, true, 0, 0.08f, 0.7f, 0.6f, 0.8f, zsky_ow, zwat_ow);
    run_scenario(pack_zenith, true, 1, 0.5f, 0.3f, 0.1f, 0.5f, zsky_end, zwat_end);

    std::printf("[Meteor Dusk  ] SunsetSky=(%u,%u,%u) Water=(%u,%u,%u) | SoulMist=(%u,%u,%u) | EndGargantua=(%u,%u,%u)\n",
                dsky_ow[0], dsky_ow[1], dsky_ow[2], dwat_ow[0], dwat_ow[1], dwat_ow[2],
                dsky_soul[0], dsky_soul[1], dsky_soul[2], dsky_end[0], dsky_end[1], dsky_end[2]);
    std::printf("[Meteor Zenith] SunsetSky=(%u,%u,%u) Water=(%u,%u,%u) | EndGargantua=(%u,%u,%u)\n",
                zsky_ow[0], zsky_ow[1], zsky_ow[2], zwat_ow[0], zwat_ow[1], zwat_ow[2],
                zsky_end[0], zsky_end[1], zsky_end[2]);

    REQUIRE(dsky_ow[0] > 40u || dsky_ow[1] > 40u, "Dusk sunset sky too dark");
    REQUIRE(dsky_soul[1] > dsky_soul[0] && dsky_soul[2] > dsky_soul[0], "Dusk Soul Sand Valley mist should be teal/cyan");
    REQUIRE(zsky_ow[0] > 40u || zsky_ow[1] > 40u, "Zenith sunset sky too dark");
    REQUIRE(zsky_end[2] >= zsky_end[1], "Zenith End sky should retain violet/blue spectrum");

    // -------------------------------------------------------------------------
    // Regression Test A: 16 Point Lights (Front + Behind Opaque Wall + Smooth Profile)
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_a = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_a != nullptr, "Failed to create Test A scene");

        std::vector<uint16_t> blocks_a(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 14; pz <= 15; ++pz) {
            for (int py = 1; py <= 16; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    blocks_a[pad_idx(px, py, pz)] = 1u; // full opaque dividing wall at world z=[-3..-1]
                }
            }
        }
        MetalityChunkSectionInput in_a{};
        in_a.block_material_ids = blocks_a.data();
        in_a.packed_light = light.data();
        in_a.biome_tint_rgb = tint.data();
        in_a.palette_table = palette.data();
        in_a.palette_size = static_cast<uint32_t>(palette.size());
        in_a.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_a, &mout), "Test A meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_a, 0, 3, -1,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test A scene update failed");

        // 1 front warm light on left (x=4, z=+1.5), 15 bright behind-wall cyan lights on right (z=-6.0)
        std::vector<float> lights_a(16u * 8u, 0.0f);
        lights_a[0] = 4.0f; lights_a[1] = 56.0f; lights_a[2] = 1.5f; lights_a[3] = 22.0f;
        lights_a[4] = 1.0f; lights_a[5] = 0.65f; lights_a[6] = 0.25f; lights_a[7] = 0.5f;
        for (uint32_t i = 1u; i < 16u; ++i) {
            lights_a[i * 8u + 0] = 10.5f + 0.15f * static_cast<float>(i % 5u);
            lights_a[i * 8u + 1] = 55.0f + 0.20f * static_cast<float>(i / 5u);
            lights_a[i * 8u + 2] = -6.0f;
            lights_a[i * 8u + 3] = 45.0f;
            lights_a[i * 8u + 4] = 0.10f;
            lights_a[i * 8u + 5] = 0.85f;
            lights_a[i * 8u + 6] = 1.00f;
            lights_a[i * 8u + 7] = 0.6f;
        }
        metality_rt_scene_set_dynamic_lights(scene_a, lights_a.data(), 16u);
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_a, 8.0f, 56.0f, 10.0f), "Test A TLAS failed");

        auto eval_test_a_occl = [&](MetalityPackHandle pack, const char* tag_name) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_wall = 0.05f / 10.5f; // z = +10 - 10.5 = -0.5 (front face of stone barrier)
            metality_cmd_clear_color_depth(ctx, ctex, 0.45f, 0.45f, 0.45f, 1.0f, dtex, d_wall);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 56.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.0f; fu.sun_world_dir[1] = -0.8f; fu.sun_world_dir[2] = -0.6f; fu.sun_world_dir[3] = 0.0f;
            fu.moon_world_dir[0] = 0.0f; fu.moon_world_dir[1] = -0.5f; fu.moon_world_dir[2] = 0.86f; fu.moon_world_dir[3] = 0.0f;
            fu.width = w; fu.height = h; fu.sea_level = 20.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 0.0f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            REQUIRE(metality_pack_execute(ctx, pack, scene_a, ctex, dtex, &fu), "Test A execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test A timeout");

            const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
            const uint32_t mid_y = h / 2u;
            const size_t left_off = (static_cast<size_t>(mid_y) * w + (w / 4u)) * 4u;
            const size_t right_off = (static_cast<size_t>(mid_y) * w + (w * 3u / 4u)) * 4u;
            const float lum_left = 0.2126f * px[left_off] + 0.7152f * px[left_off + 1] + 0.0722f * px[left_off + 2];
            const float lum_right = 0.2126f * px[right_off] + 0.7152f * px[right_off + 1] + 0.0722f * px[right_off + 2];
            std::printf("[Test A Occl %-6s] FrontLitLeft=%.1f | BehindWallRight=%.1f | R_blue=%u\n",
                        tag_name, lum_left, lum_right, px[right_off + 2]);
            REQUIRE(lum_left > lum_right * 1.45f, "Front visible light must clearly exceed behind-wall blocked lights");
            REQUIRE(px[right_off + 2] <= px[left_off + 0] + 15u, "Behind-wall cyan lights must not bleed through opaque wall");
        };
        eval_test_a_occl(pack_dusk, "Dusk");
        eval_test_a_occl(pack_zenith, "Zenith");

        // All 16 lights visible in front of wall: check smooth lateral profile without Top-K eviction cliff
        for (uint32_t i = 0u; i < 16u; ++i) {
            lights_a[i * 8u + 0] = 3.5f + 0.65f * static_cast<float>(i);
            lights_a[i * 8u + 1] = 56.0f;
            lights_a[i * 8u + 2] = 1.5f;
            lights_a[i * 8u + 3] = 14.0f;
            lights_a[i * 8u + 4] = 1.0f; lights_a[i * 8u + 5] = 0.80f; lights_a[i * 8u + 6] = 0.45f; lights_a[i * 8u + 7] = 0.5f;
        }
        metality_rt_scene_set_dynamic_lights(scene_a, lights_a.data(), 16u);
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_a, 8.0f, 56.0f, 10.0f), "Test A smooth TLAS failed");
        auto eval_test_a_smooth = [&](MetalityPackHandle pack, const char* tag_name) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_wall = 0.05f / 10.5f;
            metality_cmd_clear_color_depth(ctx, ctex, 0.45f, 0.45f, 0.45f, 1.0f, dtex, d_wall);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 56.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.0f; fu.sun_world_dir[1] = -0.8f; fu.sun_world_dir[2] = -0.6f; fu.sun_world_dir[3] = 0.0f;
            fu.moon_world_dir[0] = 0.0f; fu.moon_world_dir[1] = -0.5f; fu.moon_world_dir[2] = 0.86f; fu.moon_world_dir[3] = 0.0f;
            fu.width = w; fu.height = h; fu.sea_level = 20.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 0.0f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            REQUIRE(metality_pack_execute(ctx, pack, scene_a, ctex, dtex, &fu), "Test A smooth failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test A smooth timeout");

            const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
            const uint32_t mid_y = h / 2u;
            float max_step = 0.0f;
            float prev_l = -1.0f;
            for (uint32_t xx = w / 6u; xx <= (w * 5u) / 6u; ++xx) {
                const size_t off = (static_cast<size_t>(mid_y) * w + xx) * 4u;
                const float l = 0.2126f * px[off] + 0.7152f * px[off + 1] + 0.0722f * px[off + 2];
                if (prev_l >= 0.0f) {
                    max_step = std::max(max_step, std::abs(l - prev_l));
                }
                prev_l = l;
            }
            std::printf("[Test A Smooth %-5s] MaxAdjacentPixelDelta=%.2f luma (no cliff)\n", tag_name, max_step);
            REQUIRE(max_step < 18.0f, "16 visible lights must transition smoothly without Apollonius ring cliff");
        };
        eval_test_a_smooth(pack_dusk, "Dusk");
        eval_test_a_smooth(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_a);
    }

    // -------------------------------------------------------------------------
    // Regression Test B: Sunlit Roof Over Sealed Room Must Not Leak Outdoors in Dusk
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_b = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_b != nullptr, "Failed to create Test B scene");
        std::vector<uint16_t> blocks_b(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_b[pad_idx(px, 2, pz)] = 1u;  // floor y=49
                blocks_b[pad_idx(px, 14, pz)] = 1u; // solid roof y=61
                blocks_b[pad_idx(px, 15, pz)] = 1u; // solid roof y=62
                if (px == 1 || px == 16 || pz == 1 || pz == 16) {
                    for (int py = 3; py <= 13; ++py) {
                        blocks_b[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }
        }
        MetalityChunkSectionInput in_b{};
        in_b.block_material_ids = blocks_b.data();
        in_b.packed_light = light.data();
        in_b.biome_tint_rgb = tint.data();
        in_b.palette_table = palette.data();
        in_b.palette_size = static_cast<uint32_t>(palette.size());
        in_b.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout), "Test B meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_b, 0, 3, -1,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test B update failed");
        REQUIRE(metality_rt_scene_sync_world_data(ctx, scene_b, 8.0f, 54.0f, -2.0f), "Test B sync failed");

        const uint64_t fid = metality_begin_frame(ctx);
        const float d_in = 0.05f / 6.0f; // indoor point (8, 54, -8) well beneath roof y=61..62
        metality_cmd_clear_color_depth(ctx, ctex, 0.55f, 0.55f, 0.55f, 1.0f, dtex, d_in);
        MetalityWorldFrameUniforms fu{};
        fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
        fill_identity(fu.view_rot);
        fill_identity(fu.inv_view_rot);
        std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
        std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
        fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 54.0f; fu.cam_world_pos[2] = -2.0f; fu.cam_world_pos[3] = 1.0f;
        fu.sun_world_dir[0] = 0.10f; fu.sun_world_dir[1] = 0.98f; fu.sun_world_dir[2] = -0.17f; fu.sun_world_dir[3] = 1.0f;
        fu.moon_world_dir[0] = -0.10f; fu.moon_world_dir[1] = -0.98f; fu.moon_world_dir[2] = 0.17f; fu.moon_world_dir[3] = 0.0f;
        fu.width = w; fu.height = h; fu.sea_level = 20.0f; fu.edr_headroom = 1.0f;
        fu.user_params[0] = 0.0f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
        REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_b, ctex, dtex, &fu), "Test B execute failed");
        metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
        metality_end_frame(ctx, false);
        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test B timeout");

        const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
        const size_t c_off = (static_cast<size_t>(h / 2u) * w + (w / 2u)) * 4u;
        const float lum_sealed = 0.2126f * px[c_off] + 0.7152f * px[c_off + 1] + 0.0722f * px[c_off + 2];
        std::printf("[Test B SealedRoom] IndoorLuma=%.1f (RGB=%u,%u,%u)\n", lum_sealed, px[c_off], px[c_off + 1], px[c_off + 2]);
        REQUIRE(lum_sealed < 55.0f, "Sealed indoor room under sunlit roof must stay genuinely dark in Dusk");
        metality_rt_scene_destroy(scene_b);
    }

    // -------------------------------------------------------------------------
    // Regression Test C: Stained Glass Tints Point Light in Meteor Dusk
    // -------------------------------------------------------------------------
    {
        auto run_glass_test = [&](bool with_glass, uint8_t out_rgb[3]) {
            MetalityRtSceneHandle scene_c = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_c != nullptr, "Failed to create Test C scene");
            std::vector<MetalityBlockMaterialEntry> pal_c = palette;
            pal_c.resize(4);
            for (int f = 0; f < 6; ++f) pal_c[3].face_sprites[f] = 3;
            pal_c[3].layer = METALITY_LAYER_TRANSLUCENT;
            pal_c[3].is_opaque_full_cube = 0;
            pal_c[3].wave_tag = 8;      // glass tag
            pal_c[3].emissive_level = 2; // vivid red stained glass sub=2 (>= 2)
            pal_c[3].alpha = 160;

            std::vector<uint16_t> blocks_c(METALITY_PADDED_VOLUME, 0u);
            blocks_c[pad_idx(8, 1, 2)] = 1u; // floor anchor well below camera ray y=55.5 in section (0,3,0)
            if (with_glass) {
                for (int py = 5; py <= 11; ++py) {
                    for (int px = 5; px <= 11; ++px) {
                        blocks_c[pad_idx(px, py, 2)] = 3u; // stained glass pane at world z=+1
                    }
                }
            }
            MetalityChunkSectionInput in_c{};
            in_c.block_material_ids = blocks_c.data();
            in_c.packed_light = light.data();
            in_c.biome_tint_rgb = tint.data();
            in_c.palette_table = pal_c.data();
            in_c.palette_size = static_cast<uint32_t>(pal_c.size());
            in_c.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_c, &mout), "Test C meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_c, 0, 3, 0,
                        q_solid.data(), mout.solid_quad_count,
                        q_cutout.data(), mout.cutout_quad_count,
                        q_trans.data(), mout.translucent_quad_count),
                    "Test C update failed");

            // Pure white bright point light at z=+3.5 (in front of stained glass at z=+1.0, shining onto -Z wall at z=-1.0)
            const float white_light[8] = {7.5f, 55.5f, 3.5f, 36.0f, 1.0f, 1.0f, 1.0f, 0.5f};
            metality_rt_scene_set_dynamic_lights(scene_c, white_light, 1u);
            REQUIRE(metality_rt_scene_sync_world_data(ctx, scene_c, 7.5f, 55.5f, 9.0f), "Test C sync failed");

            const uint64_t fid = metality_begin_frame(ctx);
            const float d_surf = 0.05f / 10.0f; // cam_z=+9 -> world z=-1 (in front of stained glass at z=-4)
            metality_cmd_clear_color_depth(ctx, ctex, 0.55f, 0.55f, 0.55f, 1.0f, dtex, d_surf);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 7.5f; fu.cam_world_pos[1] = 55.5f; fu.cam_world_pos[2] = 9.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.0f; fu.sun_world_dir[1] = -0.8f; fu.sun_world_dir[2] = -0.6f; fu.sun_world_dir[3] = 0.0f;
            fu.moon_world_dir[0] = 0.0f; fu.moon_world_dir[1] = -0.5f; fu.moon_world_dir[2] = 0.86f; fu.moon_world_dir[3] = 0.0f;
            fu.width = w; fu.height = h; fu.sea_level = 20.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 0.0f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_c, ctex, dtex, &fu), "Test C execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test C timeout");

            const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
            const size_t off = (static_cast<size_t>(h / 2u) * w + (w / 2u)) * 4u;
            out_rgb[0] = px[off]; out_rgb[1] = px[off + 1]; out_rgb[2] = px[off + 2];
            metality_rt_scene_destroy(scene_c);
        };
        uint8_t clear_rgb[3]{}, glass_rgb[3]{};
        run_glass_test(false, clear_rgb);
        run_glass_test(true, glass_rgb);
        const int shift_from_clear = std::abs(int(glass_rgb[0]) - int(clear_rgb[0])) +
                                     std::abs(int(glass_rgb[1]) - int(clear_rgb[1])) +
                                     std::abs(int(glass_rgb[2]) - int(clear_rgb[2]));
        std::printf("[Test C GlassTint] Clear=(%u,%u,%u) | StainedGlass=(%u,%u,%u) | ShiftFromClear=%d\n",
                    clear_rgb[0], clear_rgb[1], clear_rgb[2], glass_rgb[0], glass_rgb[1], glass_rgb[2], shift_from_clear);
        REQUIRE(shift_from_clear >= 15, "Stained glass must shift downstream wall lighting relative to clear air");
    }

    // -------------------------------------------------------------------------
    // Regression Test D: MetalFX Spatial Upscale at 0.75x (Both STORAGE_WRITE and RT-Only Target)
    // -------------------------------------------------------------------------
    {
        MetalityTextureDesc td_no_write{
            w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
            METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
        };
        MetalityTextureHandle ctex_rt_only = metality_texture_create(ctx, &td_no_write);
        REQUIRE(ctex_rt_only != 0, "Failed to create RT-only color target for MetalFX test");

        metality_set_shader_render_scale(ctx, 0.75f);
        auto run_scale_check = [&](MetalityTextureHandle target_tex, const char* label) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, target_tex, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
            metality_cmd_clear_color_depth_rect(ctx, target_tex, 0.35f, 0.55f, 0.28f, 1.0f, dtex, 0.008, 0, 0, 0, w / 2u, h / 2u);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 65.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.28f; fu.sun_world_dir[1] = 0.45f; fu.sun_world_dir[2] = -0.85f; fu.sun_world_dir[3] = 1.0f;
            fu.width = w; fu.height = h; fu.sea_level = 63.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 1.0f; fu.user_params[1] = 1.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            REQUIRE(metality_pack_execute(ctx, pack_dusk, rt_scene, target_tex, dtex, &fu), "MetalFX scaled execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, target_tex, rb_buf, 0, w * 4u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "MetalFX scaled timeout");

            const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
            const size_t sky_off = (static_cast<size_t>(h * 3u / 4u) * w + (w / 2u)) * 4u;
            const uint32_t sum_rgb = uint32_t(px[sky_off]) + uint32_t(px[sky_off + 1]) + uint32_t(px[sky_off + 2]);
            std::printf("[Test D MetalFX 0.75x %-12s] SkyRGB=(%u,%u,%u)\n", label, px[sky_off], px[sky_off + 1], px[sky_off + 2]);
            REQUIRE(sum_rgb > 20u, "MetalFX 0.75x upscaled output must be non-black");
        };
        run_scale_check(ctex, "STORAGE_WRITE");
        run_scale_check(ctex_rt_only, "RT_ONLY");
        metality_set_shader_render_scale(ctx, 1.0f);
        metality_texture_destroy(ctx, ctex_rt_only);
    }

    // -------------------------------------------------------------------------
    // Regression Test E: Odd-Resolution Hairline Stripe Prevention (Dusk & Zenith)
    // -------------------------------------------------------------------------
    {
        const uint32_t ow = 513u;
        const uint32_t oh = 307u;
        MetalityTextureDesc ocd{ow, oh, 1u, METALITY_FORMAT_RGBA8_UNORM, METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
        MetalityTextureDesc odd{ow, oh, 1u, METALITY_FORMAT_DEPTH32_FLOAT, METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle octex = metality_texture_create(ctx, &ocd);
        MetalityTextureHandle odtex = metality_texture_create(ctx, &odd);
        void* orb_ptr = nullptr;
        MetalityBufferHandle orb = metality_buffer_alloc_shared(ctx, static_cast<size_t>(ow) * oh * 4u, false, &orb_ptr, nullptr);
        REQUIRE(octex != 0 && odtex != 0 && orb != 0 && orb_ptr != nullptr, "Failed odd-res buffers");

        auto check_no_hairlines = [&](MetalityPackHandle pk, const char* tag) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_wall = 0.05f / 6.0f;
            metality_cmd_clear_color_depth(ctx, octex, 0.45f, 0.42f, 0.38f, 1.0f, odtex, d_wall);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(ow) / oh, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 65.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.25f; fu.sun_world_dir[1] = 0.85f; fu.sun_world_dir[2] = 0.46f; fu.sun_world_dir[3] = 1.0f;
            fu.width = ow; fu.height = oh; fu.sea_level = 63.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 0.5f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            fu.tonemap_mode = 0x1FF00u | (2u << 17) | 1u;
            REQUIRE(metality_pack_execute(ctx, pk, rt_scene, octex, odtex, &fu), "Test E execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, octex, orb, 0, ow * 4u, ow, oh);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test E timeout");

            const uint8_t* px = static_cast<const uint8_t*>(orb_ptr);
            float max_dx = 0.0f, max_dy = 0.0f;
            const uint32_t mid_y = oh / 2u;
            const uint32_t mid_x = ow / 2u;
            for (uint32_t x = 16u; x < ow - 16u; ++x) {
                const size_t o0 = (static_cast<size_t>(mid_y) * ow + x - 1u) * 4u;
                const size_t o1 = (static_cast<size_t>(mid_y) * ow + x) * 4u;
                const float l0 = 0.2126f * px[o0] + 0.7152f * px[o0 + 1] + 0.0722f * px[o0 + 2];
                const float l1 = 0.2126f * px[o1] + 0.7152f * px[o1 + 1] + 0.0722f * px[o1 + 2];
                max_dx = std::max(max_dx, std::abs(l1 - l0));
            }
            for (uint32_t y = 16u; y < oh - 16u; ++y) {
                const size_t o0 = (static_cast<size_t>(y - 1u) * ow + mid_x) * 4u;
                const size_t o1 = (static_cast<size_t>(y) * ow + mid_x) * 4u;
                const float l0 = 0.2126f * px[o0] + 0.7152f * px[o0 + 1] + 0.0722f * px[o0 + 2];
                const float l1 = 0.2126f * px[o1] + 0.7152f * px[o1 + 1] + 0.0722f * px[o1 + 2];
                max_dy = std::max(max_dy, std::abs(l1 - l0));
            }
            std::printf("[Test E OddRes 513x307 %-6s] MaxDx=%.2f MaxDy=%.2f\n", tag, max_dx, max_dy);
            REQUIRE(max_dx < 14.0f && max_dy < 14.0f, "Odd resolution wall must have zero hairline normal stripes");
        };
        check_no_hairlines(pack_dusk, "Dusk");
        check_no_hairlines(pack_zenith, "Zenith");
        metality_buffer_retire(ctx, orb);
        metality_texture_destroy(ctx, octex);
        metality_texture_destroy(ctx, odtex);
    }

    // -------------------------------------------------------------------------
    // Regression Test F: Zenith 16m BVH/DDA Continuity With Occluded Lights Present
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_f = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_f != nullptr, "Failed to create Test F scene");
        std::vector<uint16_t> blocks_f(METALITY_PADDED_VOLUME, 0u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_f[pad_idx(px, py, 2)] = 1u; // solid back wall at world z=1
            }
        }
        MetalityChunkSectionInput in_f{};
        in_f.block_material_ids = blocks_f.data();
        in_f.packed_light = light.data();
        in_f.biome_tint_rgb = tint.data();
        in_f.palette_table = palette.data();
        in_f.palette_size = static_cast<uint32_t>(palette.size());
        in_f.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_f, &mout), "Test F meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_f, 0, 4, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test F update failed");

        std::vector<float> lights_f(12u * 8u, 0.0f);
        for (uint32_t i = 0u; i < 10u; ++i) { // 10 occluded lights behind wall at z=-2
            lights_f[i * 8u + 0] = -4.0f + float(i);
            lights_f[i * 8u + 1] = 0.0f;
            lights_f[i * 8u + 2] = -2.0f;
            lights_f[i * 8u + 3] = 28.0f;
            lights_f[i * 8u + 4] = 1.0f; lights_f[i * 8u + 5] = 0.2f; lights_f[i * 8u + 6] = 0.1f; lights_f[i * 8u + 7] = 0.5f;
        }
        // Visible light straddling 16m boundary relative to wall points (-8..+8 at z=-16)
        lights_f[10u * 8u + 0] = -7.5f; lights_f[10u * 8u + 1] = 0.0f; lights_f[10u * 8u + 2] = -14.0f;
        lights_f[10u * 8u + 3] = 24.0f;
        lights_f[10u * 8u + 4] = 1.0f; lights_f[10u * 8u + 5] = 0.72f; lights_f[10u * 8u + 6] = 0.35f; lights_f[10u * 8u + 7] = 0.5f;
        lights_f[11u * 8u + 0] = 7.5f; lights_f[11u * 8u + 1] = 0.0f; lights_f[11u * 8u + 2] = -14.0f;
        lights_f[11u * 8u + 3] = 24.0f;
        lights_f[11u * 8u + 4] = 0.45f; lights_f[11u * 8u + 5] = 0.85f; lights_f[11u * 8u + 6] = 1.0f; lights_f[11u * 8u + 7] = 0.5f;
        metality_rt_scene_set_dynamic_lights(scene_f, lights_f.data(), 12u);
        REQUIRE(metality_rt_scene_sync_world_data(ctx, scene_f, 8.0f, 65.0f, 16.0f), "Test F sync failed");

        const uint64_t fid = metality_begin_frame(ctx);
        const float d_wall = 0.05f / 16.0f;
        metality_cmd_clear_color_depth(ctx, ctex, 0.50f, 0.50f, 0.50f, 1.0f, dtex, d_wall);
        MetalityWorldFrameUniforms fu{};
        fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
        fill_identity(fu.view_rot);
        fill_identity(fu.inv_view_rot);
        std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
        std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
        fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 65.0f; fu.cam_world_pos[2] = 16.0f; fu.cam_world_pos[3] = 1.0f;
        fu.sun_world_dir[1] = -0.8f;
        fu.width = w; fu.height = h; fu.sea_level = 20.0f; fu.edr_headroom = 1.0f;
        fu.user_params[0] = 0.0f; fu.user_params[1] = 0.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
        fu.tonemap_mode = 0x1FF00u | (2u << 17) | 1u;
        REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_f, ctex, dtex, &fu), "Test F execute failed");
        metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
        metality_end_frame(ctx, false);
        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test F timeout");

        const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
        const uint32_t mid_y = h / 2u;
        float max_step = 0.0f, prev_l = -1.0f;
        for (uint32_t xx = 24u; xx < w - 24u; ++xx) {
            const size_t off = (static_cast<size_t>(mid_y) * w + xx) * 4u;
            const float l = 0.2126f * px[off] + 0.7152f * px[off + 1] + 0.0722f * px[off + 2];
            if (prev_l >= 0.0f) max_step = std::max(max_step, std::abs(l - prev_l));
            prev_l = l;
        }
        std::printf("[Test F Zenith 16m Seam] MaxStep=%.2f (smooth across 16m BVH/DDA transition)\n", max_step);
        REQUIRE(max_step < 14.0f, "Zenith 16m BVH/DDA boundary must not produce circular shadow cliff");
        metality_rt_scene_destroy(scene_f);
    }

    // -------------------------------------------------------------------------
    // Regression Test G: Structural Feature Bitmask & Pass Skipping (LOW vs HIGH)
    // -------------------------------------------------------------------------
    {
        auto run_profile_frame = [&](uint32_t flags, uint32_t& out_sky_sum, uint32_t& out_terr_sum) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
            metality_cmd_clear_color_depth_rect(ctx, ctex, 0.35f, 0.55f, 0.28f, 1.0f, dtex, 0.008, 0, 0, 0, w, h / 2u);
            MetalityWorldFrameUniforms fu{};
            fill_perspective_reversed_z(1.22f, static_cast<float>(w) / h, 0.05f, fu.proj, fu.inv_proj);
            fill_identity(fu.view_rot);
            fill_identity(fu.inv_view_rot);
            std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
            std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
            fu.cam_world_pos[0] = 8.0f; fu.cam_world_pos[1] = 65.0f; fu.cam_world_pos[2] = 10.0f; fu.cam_world_pos[3] = 1.0f;
            fu.sun_world_dir[0] = 0.28f; fu.sun_world_dir[1] = 0.45f; fu.sun_world_dir[2] = -0.85f; fu.sun_world_dir[3] = 1.0f;
            fu.width = w; fu.height = h; fu.sea_level = 63.0f; fu.edr_headroom = 1.0f;
            fu.user_params[0] = 1.0f; fu.user_params[1] = 1.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
            fu.tonemap_mode = flags;
            REQUIRE(metality_pack_execute(ctx, pack_dusk, rt_scene, ctex, dtex, &fu), "Test G execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex, rb_buf, 0, w * 4u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test G timeout");
            const uint8_t* px = static_cast<const uint8_t*>(rb_ptr);
            const size_t sOff = (static_cast<size_t>(h * 3u / 4u) * w + (w / 2u)) * 4u;
            const size_t tOff = (static_cast<size_t>(h / 4u) * w + (w / 2u)) * 4u;
            out_sky_sum = uint32_t(px[sOff]) + uint32_t(px[sOff + 1]) + uint32_t(px[sOff + 2]);
            out_terr_sum = uint32_t(px[tOff]) + uint32_t(px[tOff + 1]) + uint32_t(px[tOff + 2]);
        };
        uint32_t sky_low = 0u, terr_low = 0u, sky_hi = 0u, terr_hi = 0u;
        run_profile_frame(0x100u, sky_low, terr_low);
        run_profile_frame(0x1FF00u | (2u << 17), sky_hi, terr_hi);
        std::printf("[Test G FeatureMask] LOW=(sky=%u,terr=%u) | HIGH=(sky=%u,terr=%u)\n", sky_low, terr_low, sky_hi, terr_hi);
        REQUIRE(sky_low > 20u && terr_low > 10u, "Dusk LOW with skipped passes must remain visible and valid");
        REQUIRE(sky_hi > 20u && terr_hi > 10u, "Dusk HIGH must render cleanly");
    }

    // Shared FP16 HDR render target & readback buffer for full-frame NaN/Inf/Negative/Dropout audits (Tests H..P)
    MetalityTextureDesc cd_hdr{
        w, h, 1u, METALITY_FORMAT_RGBA16_FLOAT,
        METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE
    };
    MetalityTextureHandle ctex_hdr = metality_texture_create(ctx, &cd_hdr);
    REQUIRE(ctex_hdr != 0, "Failed to create RGBA16_FLOAT test target");
    void* rb_hdr_ptr = nullptr;
    MetalityBufferHandle rb_hdr_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w) * h * 8u, false, &rb_hdr_ptr, nullptr);
    REQUIRE(rb_hdr_buf != 0 && rb_hdr_ptr != nullptr, "Failed to alloc RGBA16_FLOAT readback buffer");

    auto make_high_uniforms = [&](float cam_x, float cam_y, float cam_z, float sun_x, float sun_y, float sun_z) {
        MetalityWorldFrameUniforms fu{};
        fill_perspective_reversed_z(1.22f, static_cast<float>(w) / static_cast<float>(h), 0.05f, fu.proj, fu.inv_proj);
        fill_identity(fu.view_rot);
        fill_identity(fu.inv_view_rot);
        std::memcpy(fu.inv_view_proj, fu.inv_proj, sizeof(fu.inv_view_proj));
        std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
        fu.cam_world_pos[0] = cam_x; fu.cam_world_pos[1] = cam_y; fu.cam_world_pos[2] = cam_z; fu.cam_world_pos[3] = 1.0f;
        const float sl = std::max(std::sqrt(sun_x * sun_x + sun_y * sun_y + sun_z * sun_z), 1e-5f);
        fu.sun_world_dir[0] = sun_x / sl; fu.sun_world_dir[1] = sun_y / sl; fu.sun_world_dir[2] = sun_z / sl;
        fu.sun_world_dir[3] = (fu.sun_world_dir[1] > 0.0f) ? 1.0f : 0.0f;
        fu.moon_world_dir[0] = -fu.sun_world_dir[0]; fu.moon_world_dir[1] = -fu.sun_world_dir[1]; fu.moon_world_dir[2] = -fu.sun_world_dir[2];
        fu.moon_world_dir[3] = (fu.moon_world_dir[1] > 0.0f) ? 1.0f : 0.0f;
        fu.sky_color[0] = 0.45f; fu.sky_color[1] = 0.68f; fu.sky_color[2] = 1.0f; fu.sky_color[3] = (fu.sun_world_dir[1] < 0.0f) ? 1.0f : 0.0f;
        fu.fog_color[0] = 0.62f; fu.fog_color[1] = 0.74f; fu.fog_color[2] = 0.88f; fu.fog_color[3] = 0.25f;
        fu.sunrise_color[0] = 0.90f; fu.sunrise_color[1] = 0.45f; fu.sunrise_color[2] = 0.22f; fu.sunrise_color[3] = 0.0f;
        fu.width = w; fu.height = h; fu.time_seconds = 14.0f; fu.sea_level = 63.0f; fu.edr_headroom = 1.0f;
        fu.dimension_id = 0; fu.submerged_mode = 0;
        fu.tonemap_mode = 0x1FF00u | (2u << 17) | 1u;
        fu.user_params[0] = 0.85f; fu.user_params[1] = 1.0f; fu.user_params[2] = 1.0f; fu.user_params[3] = 1.0f;
        fu.tonemap_params[0] = 0.95f; fu.tonemap_params[1] = 1.16f; fu.tonemap_params[2] = 1.16f; fu.tonemap_params[3] = 1.25f;
        fu.lighting_params[0] = 1.20f; fu.lighting_params[1] = 1.15f; fu.lighting_params[2] = 1.15f; fu.lighting_params[3] = 0.65f;
        fu.surface_params[0] = 1.15f; fu.surface_params[1] = 1.15f; fu.surface_params[2] = 1.15f; fu.surface_params[3] = 1.10f;
        return fu;
    };

    // -------------------------------------------------------------------------
    // Regression Test H: glow_lichen Flat Cutout Decal (6.25mm Offset) — Zero Black Pixels & No Soul-Fire Cyan Bleed
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_h = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_h != nullptr, "Failed to create Test H scene");
        std::vector<MetalityBlockMaterialEntry> pal_h = palette;
        pal_h.resize(4);
        for (int f = 0; f < 6; ++f) pal_h[3].face_sprites[f] = 3;
        pal_h[3].layer = METALITY_LAYER_CUTOUT;
        pal_h[3].is_opaque_full_cube = 0;
        pal_h[3].wave_tag = 10;     // TAG_EMISSIVE_AQUA_SCULK (shared with glow_lichen)
        pal_h[3].emissive_level = 7; // glow_lichen emission == 7
        pal_h[3].alpha = 255;

        std::vector<uint16_t> blocks_h(METALITY_PADDED_VOLUME, 0u);
        std::vector<uint32_t> tint_h(4096u, 0x808080u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_h[pad_idx(px, py, 3)] = 1u; // solid stone wall at world z=[2..3], front face at z=3.0
                if (px >= 4 && px <= 13 && py >= 4 && py <= 13) {
                    blocks_h[pad_idx(px, py, 4)] = 3u; // glow_lichen in adjacent cell z=[3..4]
                    tint_h[((py - 1) * 16 + 3) * 16 + (px - 1)] = 0x6A8268u;
                }
            }
        }
        MetalityChunkSectionInput in_h{};
        in_h.block_material_ids = blocks_h.data();
        in_h.packed_light = light.data();
        in_h.biome_tint_rgb = tint_h.data();
        in_h.palette_table = pal_h.data();
        in_h.palette_size = static_cast<uint32_t>(pal_h.size());
        in_h.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_h, &mout), "Test H meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_h, 0, 3, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test H scene update failed");

        const float torch_h[8] = {8.0f, 56.0f, 5.5f, 22.0f, 1.0f, 0.80f, 0.48f, 0.35f};
        metality_rt_scene_set_dynamic_lights(scene_h, torch_h, 1u);
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_h, 8.0f, 56.0f, 8.0f), "Test H TLAS failed");

        auto eval_lichen_wall = [&](MetalityPackHandle pk, const char* tag) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_wall = 0.05f / 5.0f;         // stone wall face at z = 3.00000m (view_z = -5.00000m)
            const float d_decal = 0.05f / 4.99375f;    // glow_lichen decal at z = 3.00625m (6.25mm offset!)
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.42f, 0.43f, 0.42f, 1.0f, dtex, d_wall);
            // Interleave 2px-wide vertical & horizontal decal tendrils (+0.00625m step) across center ROI
            for (uint32_t strip = 0; strip < 8u; ++strip) {
                const uint32_t sx = (w / 4u) + strip * 14u;
                metality_cmd_clear_color_depth_rect(ctx, ctex_hdr, 0.50f, 0.58f, 0.48f, 1.0f, dtex, d_decal, 0, sx, h / 4u, 3u, h / 2u);
            }
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 8.0f, 0.0f, -0.85f, -0.52f);
            fu.user_params[0] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pk, scene_h, ctex_hdr, dtex, &fu), "Test H execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test H timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 4u, h / 4u, w / 2u, h / 2u, 0.12f, 0.0f);
            std::printf("[Test H GlowLichen %-6s] AvgLuma=%.3f MinLuma=%.3f RGB=(%.3f,%.3f,%.3f) BlackRatio=%.4f\n",
                        tag, st.roi_avg_luma, st.roi_min_luma, st.roi_avg_r, st.roi_avg_g, st.roi_avg_b, st.roi_black_ratio);
            REQUIRE(st.roi_min_luma >= 0.06f, "glow_lichen 6.25mm decal tendrils and cutout holes must never collapse to black pixels");
            REQUIRE(st.roi_avg_b <= st.roi_avg_r * 1.45f + 0.05f, "glow_lichen must emit warm sage, never Soul-Fire cyan");
        };
        eval_lichen_wall(pack_dusk, "Dusk");
        eval_lichen_wall(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_h);
    }

    // -------------------------------------------------------------------------
    // Regression Test I: Water Shoreline Overhang Bank Edge (Zero Black Slits, Zero Waterfall-Seam Grid, View-Bob Sync)
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_i = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_i != nullptr, "Failed to create Test I scene");
        std::vector<MetalityBlockMaterialEntry> pal_i = palette;
        pal_i.resize(5);
        for (int f = 0; f < 6; ++f) pal_i[4].face_sprites[f] = 4;
        pal_i[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_i[4].is_opaque_full_cube = 0;
        pal_i[4].wave_tag = 3;       // water
        pal_i[4].emissive_level = 8; // still source water height 8/9
        pal_i[4].alpha = 180;

        std::vector<uint16_t> blocks_i(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_i[pad_idx(px, 13, pz)] = 1u; // riverbed stone y=60
                blocks_i[pad_idx(px, 14, pz)] = 1u; // riverbed stone y=61
                blocks_i[pad_idx(px, 15, pz)] = 4u; // water at y=62..62.889 across entire river AND under bank overhang
                if (pz <= 8) {
                    blocks_i[pad_idx(px, 16, pz)] = 1u; // overhanging dirt bank at y=63..64 directly above water y=62!
                }
            }
        }
        MetalityChunkSectionInput in_i{};
        in_i.block_material_ids = blocks_i.data();
        in_i.packed_light = light.data();
        in_i.biome_tint_rgb = tint.data();
        in_i.palette_table = pal_i.data();
        in_i.palette_size = static_cast<uint32_t>(pal_i.size());
        in_i.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_i, &mout), "Test I meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_i, 0, 3, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test I scene update failed");

        const float ripple_i[8] = {8.0f, 63.0f, 10.5f, 0.35f, 0.8f, 0.6f, 1.0f, 0.0f};
        metality_rt_scene_set_water_ripples(scene_i, ripple_i, 1u);

        auto eval_shoreline = [&](MetalityPackHandle pk, const char* tag, float bob_dx, float bob_dy) {
            const float cx = 8.0f + bob_dx;
            const float cy = 64.5f + bob_dy;
            const float cz = 15.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cx, cy, cz), "Test I TLAS rebuild failed");

            const uint64_t fid = metality_begin_frame(ctx);
            const float d_bed = 0.05f / 7.8f; // background bank/riverbed geometry behind overhang water surface
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
            metality_cmd_clear_color_depth_rect(ctx, ctex_hdr, 0.46f, 0.42f, 0.34f, 1.0f, dtex, d_bed, 0, 0, 0, w, h / 2u);

            MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.32f, 0.76f, -0.56f);
            REQUIRE(metality_pack_execute(ctx, pk, scene_i, ctex_hdr, dtex, &fu), "Test I execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test I timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 4u, h / 8u, w / 2u, h / 4u, 0.10f, 0.0f);
            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            float max_step_x = 0.0f;
            const uint32_t water_row = h / 4u;
            float prev_l = -1.0f;
            for (uint32_t x = w / 4u; x < (w * 3u) / 4u; ++x) {
                const size_t base = (static_cast<size_t>(water_row) * w + x) * 4u;
                const float l = 0.2126f * decode_fp16(p16[base]) + 0.7152f * decode_fp16(p16[base + 1]) + 0.0722f * decode_fp16(p16[base + 2]);
                if (prev_l >= 0.0f) max_step_x = std::max(max_step_x, std::abs(l - prev_l));
                prev_l = l;
            }
            std::printf("[Test I Shoreline %-10s] MinLuma=%.3f AvgLuma=%.3f MaxStepX=%.3f RGB=(%.3f,%.3f,%.3f)\n",
                        tag, st.roi_min_luma, st.roi_avg_luma, max_step_x, st.roi_avg_r, st.roi_avg_g, st.roi_avg_b);
            REQUIRE(st.roi_min_luma >= 0.05f, "Overhanging river bank shoreline must have zero pitch-black slit pixels");
            REQUIRE(st.roi_avg_b > st.roi_avg_r, "River water surface must retain blue/turquoise chroma");
            REQUIRE(max_step_x < 0.22f, "Water surface near overhanging bank must not exhibit 1-block grid seam spikes");
        };
        eval_shoreline(pack_dusk, "Dusk", 0.0f, 0.0f);
        eval_shoreline(pack_dusk, "Dusk-Bob", 0.08f, -0.06f);
        eval_shoreline(pack_zenith, "Zenith", 0.0f, 0.0f);
        eval_shoreline(pack_zenith, "Zenith-Bob", 0.08f, -0.06f);
        metality_rt_scene_destroy(scene_i);
    }

    // -------------------------------------------------------------------------
    // Regression Test J: Thin 1-Block Wall & 90-Degree Inner-Corner Block-Edge Light-Leak Guard
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_j = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_j != nullptr, "Failed to create Test J scene");
        std::vector<uint16_t> blocks_j(METALITY_PADDED_VOLUME, 0u);
        // Sealed dark room in x=[7..15], y=[49..62], z=[4..15] (px=[8..16], py=[2..15], pz=[5..16])
        // Front wall pz=5 (world z=[4..5]) and left wall px=8 (world x=[7..8]) are strictly 1-block thick!
        for (int pz = 5; pz <= 16; ++pz) {
            for (int px = 8; px <= 16; ++px) {
                blocks_j[pad_idx(px, 2, pz)] = 1u;  // floor y=49
                blocks_j[pad_idx(px, 15, pz)] = 1u; // roof y=62
                for (int py = 3; py <= 14; ++py) {
                    if (px == 8 || px == 16 || pz == 5 || pz == 16) {
                        blocks_j[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }
        }
        MetalityChunkSectionInput in_j{};
        in_j.block_material_ids = blocks_j.data();
        in_j.packed_light = light.data();
        in_j.biome_tint_rgb = tint.data();
        in_j.palette_table = palette.data();
        in_j.palette_size = static_cast<uint32_t>(palette.size());
        in_j.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_j, &mout), "Test J meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_j, 0, 3, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test J scene update failed");

        // 3 intense warm point lights placed 0.45m outside the 1-block walls and right outside the (7,4) corner!
        const float lights_j[3 * 8] = {
            11.0f, 55.0f, 3.55f, 48.0f, 1.0f, 0.85f, 0.45f, 0.45f,
            6.55f, 55.0f, 8.00f, 48.0f, 1.0f, 0.85f, 0.45f, 0.45f,
            6.55f, 55.0f, 3.55f, 48.0f, 1.0f, 0.85f, 0.45f, 0.45f
        };
        metality_rt_scene_set_dynamic_lights(scene_j, lights_j, 3u);
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_j, 11.0f, 55.0f, 10.5f), "Test J TLAS failed");

        auto eval_corner_leak = [&](MetalityPackHandle pk, const char* tag) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_back_wall = 0.05f / 5.5f; // cam_z=10.5 -> world z=5.0 (interior face of 1-block wall z=[4..5]!)
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.50f, 0.50f, 0.50f, 1.0f, dtex, d_back_wall);
            MetalityWorldFrameUniforms fu = make_high_uniforms(11.0f, 55.0f, 10.5f, -0.52f, 0.72f, -0.45f);
            fu.user_params[0] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pk, scene_j, ctex_hdr, dtex, &fu), "Test J execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test J timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, 74u, h / 4u, 96u, h / 2u, 0.002f, 0.0f);
            std::printf("[Test J 1BlockWall+Corner %-6s] AvgLuma=%.3f MaxPixelLuma=%.3f\n",
                        tag, st.roi_avg_luma, st.roi_max_luma);
            REQUIRE(st.roi_avg_luma < 0.22f && st.roi_max_luma < 0.32f,
                    "1-block wall and inner corner must block exterior sun and 0.45m-adjacent point lights without edge leaks");
        };
        // Dusk uses natural-light-only shadows (point lights render smoothly without perpendicular wall DDA); Zenith guards 1-block walls
        eval_corner_leak(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_j);
    }

    // -------------------------------------------------------------------------
    // Regression Test K: Distant 124m & 170m Point-Light Visibility & Smooth 160m-192m Fade
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_k = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_k != nullptr, "Failed to create Test K scene");
        std::vector<uint16_t> blocks_k(METALITY_PADDED_VOLUME, 0u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_k[pad_idx(px, py, 5)] = 1u; // solid back wall at local z=4
            }
        }
        MetalityChunkSectionInput in_k{};
        in_k.block_material_ids = blocks_k.data();
        in_k.packed_light = light.data();
        in_k.biome_tint_rgb = tint.data();
        in_k.palette_table = palette.data();
        in_k.palette_size = static_cast<uint32_t>(palette.size());
        in_k.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_k, &mout), "Test K meshing failed");
        // Section (0, 3, -8) -> wall at world z = -128 + 4..5 = -123m; Section (0, 3, -11) -> wall at world z = -176 + 4..5 = -171m
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_k, 0, 3, -8,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test K sec -8 failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_k, 0, 3, -11,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test K sec -11 failed");

        auto eval_distant_light = [&](MetalityPackHandle pk, const char* tag, float wall_dist, bool enable_light, float& out_r, float& out_b) {
            if (enable_light) {
                const float dl[8] = {8.0f, 56.0f, -(wall_dist - 2.0f), 95.0f, 1.0f, 0.78f, 0.35f, 0.6f};
                metality_rt_scene_set_dynamic_lights(scene_k, dl, 1u);
            } else {
                metality_rt_scene_set_dynamic_lights(scene_k, nullptr, 0u);
            }
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_k, 8.0f, 56.0f, 0.0f), "Test K TLAS failed");

            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.50f, 0.50f, 0.50f, 1.0f, dtex, 0.05f / wall_dist);
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 0.0f, 0.0f, -0.80f, -0.60f);
            fu.user_params[0] = 0.0f;
            fu.lighting_params[3] = 0.0f; // disable distance haze so pure point-light contribution is isolated
            REQUIRE(metality_pack_execute(ctx, pk, scene_k, ctex_hdr, dtex, &fu), "Test K execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test K timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w / 2u) - 8u, (h / 2u) - 8u, 16u, 16u, 0.002f, 0.0f);
            out_r = st.roi_avg_r;
            out_b = st.roi_avg_b;
            return st.roi_avg_luma;
        };

        auto check_pack_distant = [&](MetalityPackHandle pk, const char* tag) {
            float r0 = 0, b0 = 0, r123 = 0, b123 = 0, r171 = 0, b171 = 0;
            const float lum_dark = eval_distant_light(pk, tag, 123.0f, false, r0, b0);
            const float lum_123  = eval_distant_light(pk, tag, 123.0f, true, r123, b123);
            const float lum_171  = eval_distant_light(pk, tag, 171.0f, true, r171, b171);
            std::printf("[Test K DistantLight %-6s] Dark123m=%.4f | Lit123m=%.4f (R=%.3f,B=%.3f) | Lit171m=%.4f\n",
                        tag, lum_dark, lum_123, r123, b123, lum_171);
            REQUIRE(lum_123 > lum_dark + 0.03f && r123 > b123,
                    "Distant 123m point light must remain clearly visible and warm-tinted beyond 120m");
            REQUIRE(lum_171 > lum_dark + 0.005f && lum_171 < lum_123,
                    "Very distant 171m point light inside 160m-192m fade band must attenuate smoothly without hard cutoff");
        };
        check_pack_distant(pack_dusk, "Dusk");
        check_pack_distant(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_k);
    }

    // -------------------------------------------------------------------------
    // Regression Test L: Multi-Section Sealed Dark Cave Dusk vs Zenith Luma Parity
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_l = metality_rt_scene_create(ctx, 32u, false);
        REQUIRE(scene_l != nullptr, "Failed to create Test L scene");
        // Build 3x1x3 (9-section, 48x16x48m) thick-roofed sealed cavern around camera so all 20m sky-openness probes stay under roof
        for (int sz = -1; sz <= 1; ++sz) {
            for (int sx = -1; sx <= 1; ++sx) {
                std::vector<uint16_t> blocks_l(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        blocks_l[pad_idx(px, 1, pz)] = 1u;
                        blocks_l[pad_idx(px, 2, pz)] = 1u;  // floor y=49
                        blocks_l[pad_idx(px, 13, pz)] = 1u; // 4-block thick roof y=60..63
                        blocks_l[pad_idx(px, 14, pz)] = 1u;
                        blocks_l[pad_idx(px, 15, pz)] = 1u;
                        blocks_l[pad_idx(px, 16, pz)] = 1u;
                        if ((sx == -1 && px <= 2) || (sx == 1 && px >= 15) ||
                            (sz == -1 && pz <= 2) || (sz == 1 && pz >= 15)) {
                            for (int py = 3; py <= 12; ++py) {
                                blocks_l[pad_idx(px, py, pz)] = 1u;
                            }
                        }
                    }
                }
                MetalityChunkSectionInput in_l{};
                in_l.block_material_ids = blocks_l.data();
                in_l.packed_light = light.data();
                in_l.biome_tint_rgb = tint.data();
                in_l.palette_table = palette.data();
                in_l.palette_size = static_cast<uint32_t>(palette.size());
                in_l.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_l, &mout), "Test L meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_l, sx, 3, sz,
                            q_solid.data(), mout.solid_quad_count,
                            q_cutout.data(), mout.cutout_quad_count,
                            q_trans.data(), mout.translucent_quad_count),
                        "Test L update failed");
            }
        }
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_l, 8.0f, 54.0f, 4.0f), "Test L TLAS failed");

        auto eval_sealed_cavern = [&](MetalityPackHandle pk, const char* tag) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.50f, 0.50f, 0.50f, 1.0f, dtex, 0.05f / 18.0f);
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 54.0f, 4.0f, 0.15f, 0.96f, -0.22f);
            fu.user_params[0] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pk, scene_l, ctex_hdr, dtex, &fu), "Test L execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test L timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 4u, h / 4u, w / 2u, h / 2u, 0.002f, 0.0f);
            return st.roi_avg_luma;
        };
        const float cave_dusk = eval_sealed_cavern(pack_dusk, "Dusk-Cavern");
        const float cave_zenith = eval_sealed_cavern(pack_zenith, "Zenith-Cavern");
        std::printf("[Test L SealedCave Parity] DuskLuma=%.4f | ZenithLuma=%.4f | Delta=%.4f\n",
                    cave_dusk, cave_zenith, std::abs(cave_dusk - cave_zenith));
        REQUIRE(cave_dusk < 0.18f && cave_zenith < 0.18f, "Sealed underground cavern under midday sun must stay genuinely dark in both packs");
        REQUIRE(std::abs(cave_dusk - cave_zenith) < 0.08f, "Dusk and Zenith sealed dark cave ambient luma must match within tight parity");
        metality_rt_scene_destroy(scene_l);
    }

    // -------------------------------------------------------------------------
    // Regression Test M: Double-Height Stained-Glass Sunbeam Tint & Vertical Block-Seam Uniformity
    // -------------------------------------------------------------------------
    {
        auto eval_double_glass_beam = [&](MetalityPackHandle pk, const char* tag, bool with_glass, float& out_r, float& out_b, float& out_max_vstep) {
            MetalityRtSceneHandle scene_m = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_m != nullptr, "Failed to create Test M scene");
            std::vector<MetalityBlockMaterialEntry> pal_m = palette;
            pal_m.resize(4);
            for (int f = 0; f < 6; ++f) pal_m[3].face_sprites[f] = 3;
            pal_m[3].layer = METALITY_LAYER_TRANSLUCENT;
            pal_m[3].is_opaque_full_cube = 0;
            pal_m[3].wave_tag = 8;       // glass tag
            pal_m[3].emissive_level = 2; // red stained glass (sub=2)
            pal_m[3].alpha = 165;

            std::vector<uint16_t> blocks_m(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                blocks_m[pad_idx(px, 2, 6)] = 1u; // floor anchor
            }
            if (with_glass) {
                // Double-height (py=7..10 -> world y=54..58) red stained-glass window at pz=10 (world z=9..10)
                for (int py = 7; py <= 10; ++py) {
                    for (int px = 4; px <= 13; ++px) {
                        blocks_m[pad_idx(px, py, 10)] = 3u;
                    }
                }
            }
            MetalityChunkSectionInput in_m{};
            in_m.block_material_ids = blocks_m.data();
            in_m.packed_light = light.data();
            in_m.biome_tint_rgb = tint.data();
            in_m.palette_table = pal_m.data();
            in_m.palette_size = static_cast<uint32_t>(pal_m.size());
            in_m.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_m, &mout), "Test M meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_m, 0, 3, 0,
                        q_solid.data(), mout.solid_quad_count,
                        q_cutout.data(), mout.cutout_quad_count,
                        q_trans.data(), mout.translucent_quad_count),
                    "Test M update failed");
            // Camera at (8.0, 56.0, 8.2) looking -Z at receiving wall z=5.5 (Z_dist=2.7m); sun shines from +Z (0.04, 0.18, 0.98) through glass at z=9.5!
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_m, 8.0f, 56.0f, 8.2f), "Test M TLAS failed");

            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.58f, 0.58f, 0.58f, 1.0f, dtex, 0.05f / 2.7f);
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 8.2f, 0.04f, 0.18f, 0.98f);
            fu.user_params[0] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pk, scene_m, ctex_hdr, dtex, &fu), "Test M execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test M timeout");

            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w * 3u / 8u, h * 3u / 8u, w / 4u, h / 4u, 0.08f, 0.0f);
            out_r = st.roi_avg_r;
            out_b = st.roi_avg_b;

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            const uint32_t mid_x = w / 2u;
            float max_vy = 0.0f, prev_l = -1.0f;
            for (uint32_t y = (h * 3u) / 8u; y <= (h * 5u) / 8u; ++y) {
                const size_t base = (static_cast<size_t>(y) * w + mid_x) * 4u;
                const float l = 0.2126f * decode_fp16(p16[base]) + 0.7152f * decode_fp16(p16[base + 1]) + 0.0722f * decode_fp16(p16[base + 2]);
                if (prev_l >= 0.0f) max_vy = std::max(max_vy, std::abs(l - prev_l));
                prev_l = l;
            }
            out_max_vstep = max_vy;
            metality_rt_scene_destroy(scene_m);
        };

        for (int pk_i = 1; pk_i < 2; ++pk_i) { // Dusk fast raster omits 3D stained-glass voxel DDA sunbeam tracing
            MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
            const char* tag = (pk_i == 0) ? "Dusk" : "Zenith";
            float cr = 0, cb = 0, cv = 0, gr = 0, gb = 0, gv = 0;
            eval_double_glass_beam(pk, tag, false, cr, cb, cv);
            eval_double_glass_beam(pk, tag, true, gr, gb, gv);
            std::printf("[Test M DoubleGlassBeam %-6s] Clear=(R=%.3f,B=%.3f) | RedGlass=(R=%.3f,B=%.3f) MaxVertStep=%.4f\n",
                        tag, cr, cb, gr, gb, gv);
            REQUIRE(gr > gb * 1.25f && (gr - gb) > (cr - cb) + 0.08f,
                    "Double-height red stained glass must tint downstream sunbeam crimson");
            REQUIRE(gv < 0.08f, "Double-height stained glass beam must be vertically uniform across stacked block boundary");
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test N: High-Altitude Ocean & Dry Island From cam_y = 145 (Outside 3D Voxel Y-Slice)
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_n = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_n != nullptr, "Failed to create Test N scene");
        std::vector<MetalityBlockMaterialEntry> pal_n = palette;
        pal_n.resize(5);
        for (int f = 0; f < 6; ++f) pal_n[4].face_sprites[f] = 4;
        pal_n[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_n[4].is_opaque_full_cube = 0;
        pal_n[4].wave_tag = 3;
        pal_n[4].emissive_level = 8;
        pal_n[4].alpha = 180;

        std::vector<uint16_t> blocks_ocean(METALITY_PADDED_VOLUME, 0u);
        std::vector<uint16_t> blocks_island(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_ocean[pad_idx(px, 13, pz)] = 1u;  // seabed y=60
                blocks_ocean[pad_idx(px, 15, pz)] = 4u;  // sea-level ocean water y=62
                blocks_island[pad_idx(px, 13, pz)] = 1u;
                blocks_island[pad_idx(px, 15, pz)] = 1u;
                blocks_island[pad_idx(px, 16, pz)] = 1u; // dry island above sea level y=63..64
            }
        }
        // Populate ocean in sec_x in [-2..-1], dry island in sec_x in [0..1], across sec_z in [-2..0] (world z=[-32..16])
        for (int sz = -2; sz <= 0; ++sz) {
            for (int sx = -2; sx <= 1; ++sx) {
                MetalityChunkSectionInput in_n{};
                in_n.block_material_ids = (sx < 0) ? blocks_ocean.data() : blocks_island.data();
                in_n.packed_light = light.data();
                in_n.biome_tint_rgb = tint.data();
                in_n.palette_table = pal_n.data();
                in_n.palette_size = static_cast<uint32_t>(pal_n.size());
                in_n.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_n, &mout), "Test N meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_n, sx, 3, sz,
                            q_solid.data(), mout.solid_quad_count,
                            q_cutout.data(), mout.cutout_quad_count,
                            q_trans.data(), mout.translucent_quad_count),
                        "Test N update failed");
            }
        }
        // Camera at (0, 145, 180): y=62 is outside the 128-tall 3D voxel slice [81..208] centered on cam_y=145!
        // At row = 3*h/16 (uv.y=0.1875, vy/(-vz)=-0.4375), rays hit y=62.889 at dz=187.7m -> world z=-7.7m (inside sec_z=-1)!
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_n, 0.0f, 145.0f, 180.0f), "Test N TLAS failed");

        auto eval_high_alt_ocean = [&](MetalityPackHandle pk, const char* tag) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
            // Left lower half (world x < 0): seabed below sea plane (Z_view=220m > dz_sea=187.7m -> hits ocean plane)
            metality_cmd_clear_color_depth_rect(ctx, ctex_hdr, 0.18f, 0.36f, 0.48f, 1.0f, dtex, 0.05f / 220.0f, 0, 0, 0, w / 2u, h / 2u);
            // Right lower half (world x > 0): dry grass island above sea level (Z_view=184m -> y=64.5 > sea_level=63)
            metality_cmd_clear_color_depth_rect(ctx, ctex_hdr, 0.24f, 0.68f, 0.18f, 1.0f, dtex, 0.05f / 184.0f, 0, w / 2u, 0, w / 2u, h / 2u);

            MetalityWorldFrameUniforms fu = make_high_uniforms(0.0f, 145.0f, 180.0f, 0.28f, 0.78f, -0.56f);
            REQUIRE(metality_pack_execute(ctx, pk, scene_n, ctex_hdr, dtex, &fu), "Test N execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test N timeout");

            const FrameHealthStats st_ocean = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w / 2u) - 12u, (h * 3u) / 16u - 4u, 8u, 8u, 0.08f, 0.0f);
            const FrameHealthStats st_island = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w / 2u) + 4u, (h * 3u) / 16u - 4u, 8u, 8u, 0.08f, 0.0f);
            std::printf("[Test N HighAltOcean %-6s] OceanRGB=(%.3f,%.3f,%.3f) | IslandRGB=(%.3f,%.3f,%.3f)\n",
                        tag, st_ocean.roi_avg_r, st_ocean.roi_avg_g, st_ocean.roi_avg_b,
                        st_island.roi_avg_r, st_island.roi_avg_g, st_island.roi_avg_b);
            REQUIRE(st_ocean.roi_avg_b > st_ocean.roi_avg_r, "High-altitude ocean at cam_y=145 must render blue water");
            REQUIRE(st_island.roi_avg_g > st_island.roi_avg_b && st_island.roi_avg_g > st_island.roi_avg_r,
                    "Dry island above sea level must remain grass-green and not be flooded by sea-plane water");
        };
        eval_high_alt_ocean(pack_dusk, "Dusk");
        eval_high_alt_ocean(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_n);
    }

    // -------------------------------------------------------------------------
    // Regression Test O: Dusk & Zenith Point-Light Articulated Entity OBB Soft Shadow
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_o = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_o != nullptr, "Failed to create Test O scene");
        std::vector<uint16_t> blocks_o(METALITY_PADDED_VOLUME, 0u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_o[pad_idx(px, py, 5)] = 1u; // receiving back wall at world z=-11.0 (in section (0,3,-1))
            }
        }
        MetalityChunkSectionInput in_o{};
        in_o.block_material_ids = blocks_o.data();
        in_o.packed_light = light.data();
        in_o.biome_tint_rgb = tint.data();
        in_o.palette_table = palette.data();
        in_o.palette_size = static_cast<uint32_t>(palette.size());
        in_o.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_o, &mout), "Test O meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_o, 0, 3, -1,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test O update failed");

        const float light_o[8] = {8.0f, 56.0f, -5.0f, 42.0f, 1.0f, 0.84f, 0.52f, 0.30f};
        metality_rt_scene_set_dynamic_lights(scene_o, light_o, 1u);
        const float caster_o[8] = {8.0f, 56.0f, -8.0f, 1.15f, 1.35f, 0.45f, 0.0f, 0.0f};

        auto eval_entity_point_shadow = [&](MetalityPackHandle pk, const char* tag, bool with_caster, float& out_center, float& out_side) {
            if (with_caster) {
                metality_rt_scene_set_entity_shadows(scene_o, caster_o, 1u);
            } else {
                metality_rt_scene_set_entity_shadows(scene_o, nullptr, 0u);
            }
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_o, 8.0f, 56.0f, 0.0f), "Test O TLAS failed");

            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.52f, 0.52f, 0.52f, 1.0f, dtex, 0.05f / 11.0f);
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 0.0f, 0.0f, -0.85f, -0.52f);
            fu.user_params[0] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pk, scene_o, ctex_hdr, dtex, &fu), "Test O execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test O timeout");

            const FrameHealthStats st_c = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w * 15u) / 32u, (h * 15u) / 32u, w / 16u, h / 16u, 0.02f, 0.0f);
            const FrameHealthStats st_s = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w * 11u) / 32u, (h * 15u) / 32u, w / 16u, h / 16u, 0.05f, 0.0f);
            out_center = st_c.roi_avg_luma;
            out_side = st_s.roi_avg_luma;
        };

        for (int pk_i = 1; pk_i < 2; ++pk_i) { // Dusk fast raster omits per-point-light entity OBB raytracing
            MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
            const char* tag = (pk_i == 0) ? "Dusk" : "Zenith";
            float c_no = 0, s_no = 0, c_ent = 0, s_ent = 0;
            eval_entity_point_shadow(pk, tag, false, c_no, s_no);
            eval_entity_point_shadow(pk, tag, true, c_ent, s_ent);
            std::printf("[Test O EntityPointShadow %-6s] NoEntityCenter=%.3f | WithEntityCenter=%.3f | UnoccludedSide=%.3f\n",
                        tag, c_no, c_ent, s_ent);
            REQUIRE(c_ent < c_no * 0.78f && s_ent > c_ent * 1.20f,
                    "Entity shadow caster OBB must cast soft shadow from point light onto wall in both Dusk and Zenith");
        }
        metality_rt_scene_destroy(scene_o);
    }

    // -------------------------------------------------------------------------
    // Regression Test P: Full Environment & Submersion Matrix (Night, Rain, Sunset, Nether 3-Biomes, End, Underwater TIR, Lava Sky+Terrain)
    // -------------------------------------------------------------------------
    {
        auto eval_env_mode = [&](MetalityPackHandle pk, const char* label, const MetalityWorldFrameUniforms& fu_in,
                                 FrameHealthStats& out_sky, FrameHealthStats& out_terr) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.25f, 0.45f, 0.90f, 1.0f, dtex, 0.0);
            metality_cmd_clear_color_depth_rect(ctx, ctex_hdr, 0.42f, 0.46f, 0.38f, 1.0f, dtex, 0.008, 0, 0, 0, w, h / 2u);
            MetalityWorldFrameUniforms fu = fu_in;
            REQUIRE(metality_pack_execute(ctx, pk, rt_scene, ctex_hdr, dtex, &fu), "Test P execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test P timeout");

            out_sky  = assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, (h * 9u) / 16u, w / 2u, h / 3u, 0.003f, 0.0f);
            out_terr = assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 8u, w / 2u, h / 4u, 0.003f, 0.0f);
        };

        for (int pk_i = 0; pk_i < 2; ++pk_i) {
            MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
            const char* ptag = (pk_i == 0) ? "Dusk" : "Zenith";
            FrameHealthStats s_sky{}, s_terr{};

            auto log_env = [&](const char* mode_name) {
                std::printf("[Test P %-6s %-13s] Sky=(%.3f,%.3f,%.3f L=%.3f min=%.3f) | Terr=(%.3f,%.3f,%.3f L=%.3f)\n",
                            ptag, mode_name,
                            s_sky.roi_avg_r, s_sky.roi_avg_g, s_sky.roi_avg_b, s_sky.roi_avg_luma, s_sky.roi_min_luma,
                            s_terr.roi_avg_r, s_terr.roi_avg_g, s_terr.roi_avg_b, s_terr.roi_avg_luma);
            };

            // 0. Clear Day reference (for Night darkness comparison)
            MetalityWorldFrameUniforms u_day = make_high_uniforms(8.0f, 65.0f, 10.0f, 0.35f, 0.65f, -0.67f);
            eval_env_mode(pk, ptag, u_day, s_sky, s_terr);
            log_env("ClearDay");
            const float day_sky_luma = s_sky.roi_avg_luma;
            const float day_terr_luma = s_terr.roi_avg_luma;

            // 1. Night (Moon + Stars + Aurora + Milky Way; note ctex_hdr stores sRGB-encoded final_tonemap output)
            MetalityWorldFrameUniforms u_night = make_high_uniforms(8.0f, 65.0f, 10.0f, -0.25f, -0.68f, 0.68f);
            u_night.sky_color[0] = 0.02f; u_night.sky_color[1] = 0.03f; u_night.sky_color[2] = 0.08f; u_night.sky_color[3] = 1.0f;
            u_night.fog_color[0] = 0.04f; u_night.fog_color[1] = 0.06f; u_night.fog_color[2] = 0.12f; u_night.fog_color[3] = 0.25f;
            eval_env_mode(pk, ptag, u_night, s_sky, s_terr);
            log_env("Night");
            REQUIRE(s_sky.roi_avg_b >= s_sky.roi_avg_r && s_sky.roi_avg_luma < day_sky_luma && s_terr.roi_avg_luma < day_terr_luma,
                    "Night sky and terrain must be cooler and darker than Clear Day");

            // 2. Rain Storm (Puddles + Ripples + Storm Clouds)
            MetalityWorldFrameUniforms u_rain = make_high_uniforms(8.0f, 65.0f, 10.0f, 0.25f, 0.42f, -0.87f);
            u_rain.rain_strength = 1.0f;
            u_rain.thunder_strength = 0.6f;
            eval_env_mode(pk, ptag, u_rain, s_sky, s_terr);
            log_env("RainStorm");

            // 3. Golden Sunset (Godrays + Mie Horizon)
            MetalityWorldFrameUniforms u_set = make_high_uniforms(8.0f, 65.0f, 10.0f, 0.24f, 0.06f, -0.96f);
            u_set.sunrise_color[3] = 0.85f;
            eval_env_mode(pk, ptag, u_set, s_sky, s_terr);
            log_env("Sunset");
            REQUIRE(s_sky.roi_avg_r > s_sky.roi_avg_b, "Sunset sky must be warm amber-tinted");

            // 4. Nether Biomes: Crimson Wastes, Soul Sand Valley, Warped Forest
            MetalityWorldFrameUniforms u_crim = make_high_uniforms(8.0f, 65.0f, 10.0f, 0.2f, 0.5f, -0.8f);
            u_crim.dimension_id = -1;
            u_crim.fog_color[0] = 0.45f; u_crim.fog_color[1] = 0.08f; u_crim.fog_color[2] = 0.04f;
            eval_env_mode(pk, ptag, u_crim, s_sky, s_terr);
            log_env("NetherCrimson");
            REQUIRE(s_sky.roi_avg_r > s_sky.roi_avg_g && s_sky.roi_avg_r > s_sky.roi_avg_b, "Nether Crimson must be red-dominant");

            MetalityWorldFrameUniforms u_soul = u_crim;
            u_soul.fog_color[0] = 0.08f; u_soul.fog_color[1] = 0.36f; u_soul.fog_color[2] = 0.42f;
            eval_env_mode(pk, ptag, u_soul, s_sky, s_terr);
            log_env("NetherSoul");
            REQUIRE(s_sky.roi_avg_b > s_sky.roi_avg_r && s_sky.roi_avg_g > s_sky.roi_avg_r, "Nether Soul Sand Valley must be cyan/teal");

            MetalityWorldFrameUniforms u_warp = u_crim;
            u_warp.fog_color[0] = 0.28f; u_warp.fog_color[1] = 0.06f; u_warp.fog_color[2] = 0.34f;
            eval_env_mode(pk, ptag, u_warp, s_sky, s_terr);
            log_env("NetherWarped");
            REQUIRE(s_sky.roi_avg_b > s_sky.roi_avg_g, "Nether Warped Forest must retain violet-teal spectrum");

            // 5. The End (Gargantua Black Hole)
            MetalityWorldFrameUniforms u_end = make_high_uniforms(8.0f, 65.0f, 10.0f, 0.2f, 0.5f, -0.8f);
            u_end.dimension_id = 1;
            u_end.fog_color[0] = 0.14f; u_end.fog_color[1] = 0.06f; u_end.fog_color[2] = 0.24f;
            eval_env_mode(pk, ptag, u_end, s_sky, s_terr);
            log_env("TheEnd");
            REQUIRE(s_sky.roi_avg_b >= s_sky.roi_avg_g, "The End Gargantua sky must retain violet-blue spectrum");

            // 6. Underwater (submerged_mode == 1) — Snell's Window + Grazing TIR Ceiling Ring (cosU < 0.67 NaN Regression Guard!)
            // Also verify zero synchronous Metal PSO stall when transitioning into water/lava after clear air.
            MetalityWorldFrameUniforms u_uw = make_high_uniforms(8.0f, 61.2f, 10.0f, 0.28f, 0.78f, -0.56f);
            u_uw.submerged_mode = 1;
            const auto t_uw_0 = std::chrono::steady_clock::now();
            eval_env_mode(pk, ptag, u_uw, s_sky, s_terr);
            const double uw_trans_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_uw_0).count();
            log_env("UnderwaterTIR");
            const float uw_tir_min_luma = s_sky.roi_min_luma;
            REQUIRE(uw_tir_min_luma >= 0.02f && s_sky.roi_avg_b > s_sky.roi_avg_r,
                    "Underwater TIR ceiling and Snell window must have zero NaN/black pixels and teal-blue chroma");
            REQUIRE(s_terr.roi_avg_b > s_terr.roi_avg_r, "Underwater terrain must receive teal-blue absorption fog");
            REQUIRE(uw_trans_ms < 150.0, "Entering water (submergedMode==1) must NOT trigger synchronous PSO recompilation stall");

            // 7. Lava Submersion (submerged_mode == 2) — Both Sky and Terrain Pixels Must Receive Dense Orange-Red Lava Fog
            MetalityWorldFrameUniforms u_lava = make_high_uniforms(8.0f, 61.2f, 10.0f, 0.28f, 0.78f, -0.56f);
            u_lava.submerged_mode = 2;
            const auto t_lava_0 = std::chrono::steady_clock::now();
            eval_env_mode(pk, ptag, u_lava, s_sky, s_terr);
            const double lava_trans_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_lava_0).count();
            log_env("LavaSubmerged");
            std::printf("[Test P FluidSwitch %s] WaterTrans=%.2fms | LavaTrans=%.2fms\n", ptag, uw_trans_ms, lava_trans_ms);
            REQUIRE(s_sky.roi_avg_r > s_sky.roi_avg_g * 1.25f && s_sky.roi_avg_g > s_sky.roi_avg_b,
                    "Lava submersion (submergedMode==2) must apply fiery orange-red lava fog to sky pixels too");
            REQUIRE(s_terr.roi_avg_r > s_terr.roi_avg_g * 1.25f && s_terr.roi_avg_g > s_terr.roi_avg_b,
                    "Lava submersion (submergedMode==2) must apply fiery orange-red lava fog to terrain pixels");
            REQUIRE(lava_trans_ms < 150.0, "Entering lava (submergedMode==2) must NOT trigger synchronous PSO recompilation stall");
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test Q: 300-Light Dense Lush Cave Tile-Cull Stress Test
    // 297 occluded cave lights (indices 0..296) + 3 local wall lights at worst-case tail indices (297..299).
    // Verifies deterministic Top-32 per-tile priority sorting yields ZERO black tile dropouts across Dusk & Zenith.
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_q = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_q != nullptr, "Failed to create Test Q scene");

        std::vector<MetalityBlockMaterialEntry> pal_q = palette;
        pal_q[2].emissive_level = 13; // each isolated 6-face cube -> pwr ~47.9, maxR ~27.4m, higher cam-dist score than tail wall lights

        // 1. Sealed cave chamber in sec_z=0 (world z=[0..15]), sec_y=3 (world y=[48..63]), sec_x in [-1..1]:
        //    Visible front stone wall at pz=4 (world z=[3..4], front face z=4.0),
        //    solid occluder wall behind camera at pz=16 (world z=[15..16]) blocking all 297 lights in sec_z=1,
        //    plus roof at py=16 (world y=63) and floor at py=1 (world y=48).
        std::vector<uint16_t> blocks_chamber(METALITY_PADDED_VOLUME, 0u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_chamber[pad_idx(px, py, 4)] = 1u;  // visible wall facing +Z at world z=4.0
                blocks_chamber[pad_idx(px, py, 16)] = 1u; // solid occluder behind camera at world z=15..16
            }
        }
        for (int pz = 4; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_chamber[pad_idx(px, 1, pz)] = 1u;  // cave floor y=48
                blocks_chamber[pad_idx(px, 16, pz)] = 1u; // cave roof y=63 (pixelUnderRoof == true)
            }
        }
        MetalityChunkSectionInput in_ch{};
        in_ch.block_material_ids = blocks_chamber.data();
        in_ch.packed_light = light.data();
        in_ch.biome_tint_rgb = tint.data();
        in_ch.palette_table = pal_q.data();
        in_ch.palette_size = static_cast<uint32_t>(pal_q.size());
        in_ch.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_ch, &mout), "Test Q chamber meshing failed");
        for (int sx = -1; sx <= 1; ++sx) {
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_q, sx, 3, 0,
                        q_solid.data(), mout.solid_quad_count,
                        q_cutout.data(), mout.cutout_quad_count,
                        q_trans.data(), mout.translucent_quad_count),
                    "Test Q chamber update failed");
        }

        // 2. Exactly 297 isolated emissive cubes in sec_z=1 (world z=[17.5..25.5]), each in its own 2x2x2 cluster bucket,
        //    within maxR (~27.4m) of every tile on the visible wall z=4.0, yet 100% occluded by the z=15..16 stone wall.
        std::vector<uint16_t> blocks_emit(METALITY_PADDED_VOLUME, 0u);
        uint32_t placed_emit = 0u;
        for (int lz = 1; lz <= 9 && placed_emit < 297u; lz += 2) {
            for (int ly = 0; ly <= 14 && placed_emit < 297u; ly += 2) {
                for (int lx = 0; lx <= 14 && placed_emit < 297u; lx += 2) {
                    blocks_emit[pad_idx(lx + 1, ly + 1, lz + 1)] = 2u;
                    ++placed_emit;
                }
            }
        }
        REQUIRE(placed_emit == 297u, "Expected exactly 297 occluded emissive blocks in Test Q");
        MetalityChunkSectionInput in_em{};
        in_em.block_material_ids = blocks_emit.data();
        in_em.packed_light = light.data();
        in_em.biome_tint_rgb = tint.data();
        in_em.palette_table = pal_q.data();
        in_em.palette_size = static_cast<uint32_t>(pal_q.size());
        in_em.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_em, &mout), "Test Q emissive meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_q, 0, 3, 1,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test Q emissive section update failed");

        // 3. 3 visible warm local wall lights at z=5.5 (1.5m in front of wall z=4.0, 8.5m from cam z=14.0).
        //    Their camera-distance score (~0.46..0.68) is strictly below all 297 occluded blocks (>=0.76),
        //    forcing them into worst-case tail indices 297, 298, 299 of emissiveLights[300],
        //    while their per-tile irradiance priority on z=4.0 ranks Top-3 in every wall tile!
        const float wall_lights_q[3 * 8] = {
            2.0f,  56.0f, 5.5f, 13.0f, 1.0f, 0.85f, 0.55f, 0.45f,
            8.0f,  56.0f, 5.5f, 13.0f, 1.0f, 0.85f, 0.55f, 0.45f,
            14.0f, 56.0f, 5.5f, 13.0f, 1.0f, 0.85f, 0.55f, 0.45f
        };
        metality_rt_scene_set_dynamic_lights(scene_q, wall_lights_q, 3u);
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_q, 8.0f, 56.0f, 14.0f), "Test Q TLAS failed");

        auto eval_300_light_cave = [&](MetalityPackHandle pk, const char* tag, float shadow_q) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                const float d_wall = 0.05f / 10.0f; // cam_z=14.0 -> world z=4.0 (front face of visible stone wall)
                metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.55f, 0.55f, 0.55f, 1.0f, dtex, d_wall);
                MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 14.0f, 0.0f, -0.80f, -0.60f);
                fu.user_params[0] = shadow_q;
                fu.lighting_params[3] = 0.0f; // disable distance haze to isolate point lights
                REQUIRE(metality_pack_execute(ctx, pk, scene_q, ctex_hdr, dtex, &fu), "Test Q execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test Q timeout");
            }

            // ROI spans 170x72 px across 18 distinct 32x32 screen tiles on the lit cave wall
            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 6u, h / 4u, (w * 2u) / 3u, h / 2u, 0.10f, 0.0f);
            std::printf("[Test Q 300LightCave %-6s] MinLuma=%.3f AvgLuma=%.3f RGB=(%.3f,%.3f,%.3f) BlackRatio=%.4f\n",
                        tag, st.roi_min_luma, st.roi_avg_luma, st.roi_avg_r, st.roi_avg_g, st.roi_avg_b, st.roi_black_ratio);
            REQUIRE(st.roi_min_luma >= 0.08f,
                    "300-light dense cave must have ZERO black tile dropouts across the entire wall ROI");
            REQUIRE(st.roi_avg_r > st.roi_avg_b,
                    "Warm local wall lights at tail indices 297..299 must not be evicted by 297 occluded cave lights");
        };
        eval_300_light_cave(pack_dusk, "Dusk", 0.85f);
        eval_300_light_cave(pack_zenith, "Zenith", 1.0f);
        metality_rt_scene_destroy(scene_q);
    }

    // -------------------------------------------------------------------------
    // Regression Test Q2: Dense Recessed-Ceiling Overhang & Beam Tile-Cull Stress Test
    // Flat -Y wooden overhang/ceiling underside (y=57.0, normal=(0,-1,0)) directly below
    // 48 closer (2.5..8m) back-facing/occluded recessed ceiling lamps (y=59.5) +
    // 2 farther (6.5..11m) visible warm lower lights (y=50.5).
    // Verifies normal-aware soft-demotion + Top-63 + cheap-reject decoupled scan yields
    // ZERO 32x32 screen-tile black dropouts or tile-boundary staircases across Dusk & Zenith.
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_q2 = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_q2 != nullptr, "Failed to create Test Q2 scene");

        std::vector<MetalityBlockMaterialEntry> pal_q2 = palette;
        pal_q2[2].emissive_level = 15; // bright recessed ceiling lamps directly above the overhang

        std::vector<uint16_t> blocks_q2_wing(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_q2_wing[pad_idx(px, 1, pz)] = 1u;  // floor y=48 (top y=49.0)
                blocks_q2_wing[pad_idx(px, 10, pz)] = 1u; // overhang slab y=57 (bottom face y=57.0, normal -Y)
                blocks_q2_wing[pad_idx(px, 16, pz)] = 1u; // outer sealed roof y=63
            }
        }
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_q2_wing[pad_idx(px, py, 2)] = 1u;  // back wall z=1 (front face z=2.0)
                blocks_q2_wing[pad_idx(px, py, 16)] = 1u; // rear wall behind camera
            }
        }

        std::vector<uint16_t> blocks_q2_center = blocks_q2_wing;
        uint32_t placed_recessed = 0u;
        for (int pz = 3; pz <= 13; pz += 2) {
            for (int px = 1; px <= 15; px += 2) {
                blocks_q2_center[pad_idx(px, 12, pz)] = 2u; // world y=59.5 (2.5m above overhang y=57.0)
                ++placed_recessed;
            }
        }
        REQUIRE(placed_recessed == 48u, "Expected exactly 48 recessed ceiling lamps in Test Q2");

        auto upload_q2_sec = [&](int sx, const std::vector<uint16_t>& blks) {
            MetalityChunkSectionInput in_s{};
            in_s.block_material_ids = blks.data();
            in_s.packed_light = light.data();
            in_s.biome_tint_rgb = tint.data();
            in_s.palette_table = pal_q2.data();
            in_s.palette_size = static_cast<uint32_t>(pal_q2.size());
            in_s.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_s, &mout), "Test Q2 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_q2, sx, 3, 0,
                        q_solid.data(), mout.solid_quad_count,
                        q_cutout.data(), mout.cutout_quad_count,
                        q_trans.data(), mout.translucent_quad_count),
                    "Test Q2 section update failed");
        };
        upload_q2_sec(-1, blocks_q2_wing);
        upload_q2_sec(0, blocks_q2_center);
        upload_q2_sec(1, blocks_q2_wing);

        // 2 farther visible warm lower lights below the overhang (y=50.5, 6.5..11m from overhang tiles)
        const float lower_lights_q2[2 * 8] = {
            2.5f,  50.5f, 7.0f, 38.0f, 1.0f, 0.84f, 0.54f, 0.55f,
            13.5f, 50.5f, 7.0f, 38.0f, 1.0f, 0.84f, 0.54f, 0.55f
        };
        metality_rt_scene_set_dynamic_lights(scene_q2, lower_lights_q2, 2u);

        // Camera 1.5m below y=57.0 overhang places the 90-degree back-wall crease at py~85,
        // keeping ty=2 (py=64..95) a true mixed-normal (+Z & -Y) tile row while moving py=96 11px away from the corner gradient.
        const float cam_q2x = 8.0f, cam_q2y = 55.5f, cam_q2z = 14.0f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_q2, cam_q2x, cam_q2y, cam_q2z), "Test Q2 TLAS failed");

        const std::vector<TestAabbBox> boxes_q2 = {
            {-16.0f, 57.0f, 1.0f, 32.0f, 58.0f, 15.0f, 0.55f, 0.45f, 0.34f, 1}, // -Y wooden overhang underside (y=57.0)
            {-16.0f, 48.0f, 1.0f, 32.0f, 49.0f, 15.0f, 0.45f, 0.45f, 0.45f, 2}, // floor (y=49.0)
            {-16.0f, 49.0f, 1.0f, 32.0f, 57.0f,  2.0f, 0.48f, 0.48f, 0.48f, 3}, // back wall (z=2.0)
        };
        std::vector<uint16_t> color_q2;
        std::vector<float> depth_q2;
        std::vector<int> tag_q2;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_q2x, cam_q2y, cam_q2z, boxes_q2, color_q2, depth_q2, tag_q2);

        auto eval_q2_overhang = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_q2.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_q2.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_q2x, cam_q2y, cam_q2z, 0.0f, -0.80f, -0.60f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f; // disable bloom to isolate pure tile-culled lighting
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_q2, ctex_hdr, dtex, &fu), "Test Q2 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test Q2 timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, tag, w / 8u, (h * 3u) / 4u, (w * 3u) / 4u, h / 6u, 0.12f, 0.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            auto px_luma = [&](uint32_t x, uint32_t y) -> float {
                const size_t i = static_cast<size_t>(y) * w + x;
                return 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                       0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                       0.0722f * decode_fp16(p16[i * 4u + 2u]);
            };
            double l_sum = 0.0, r_sum = 0.0, b_sum = 0.0;
            float l_min = 1e9f, max_tile_step_x = 0.0f, max_tile_step_y = 0.0f;
            uint32_t cnt = 0u, blk = 0u;
            for (uint32_t py = 2; py + 2 < h; ++py) {
                for (uint32_t px = 2; px + 2 < w; ++px) {
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (tag_q2[pidx] != 1) continue;
                    if (tag_q2[pidx - 2u] != 1 || tag_q2[pidx + 2u] != 1 ||
                        tag_q2[pidx - 2u * w] != 1 || tag_q2[pidx + 2u * w] != 1) {
                        continue;
                    }
                    const float r = decode_fp16(p16[pidx * 4u + 0u]);
                    const float g = decode_fp16(p16[pidx * 4u + 1u]);
                    const float b = decode_fp16(p16[pidx * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    l_sum += l;
                    r_sum += r;
                    b_sum += b;
                    l_min = std::min(l_min, l);
                    if (l < 0.03f) ++blk;
                    ++cnt;
                    if ((px & 31u) == 0u) {
                        max_tile_step_x = std::max(max_tile_step_x, std::fabs(px_luma(px + 1u, py) - px_luma(px - 1u, py)));
                    }
                    if ((py & 31u) == 0u) {
                        max_tile_step_y = std::max(max_tile_step_y, std::fabs(px_luma(px, py + 1u) - px_luma(px, py - 1u)));
                    }
                }
            }
            const float avg_l = (cnt > 0u) ? static_cast<float>(l_sum / cnt) : 0.0f;
            const float blk_ratio = (cnt > 0u) ? (static_cast<float>(blk) / static_cast<float>(cnt)) : 1.0f;
            const float max_tile_step = std::max(max_tile_step_x, max_tile_step_y);
            std::printf("[Test Q2 Overhang48L %-6s] MinLuma=%.3f AvgLuma=%.3f BlackRatio=%.4f TileStepX=%.4f TileStepY=%.4f (n=%u)\n",
                        tag, l_min, avg_l, blk_ratio, max_tile_step_x, max_tile_step_y, cnt);
            REQUIRE(cnt >= 4000u, "Test Q2 must resolve multi-tile -Y overhang ROI");
            REQUIRE(blk == 0u && l_min >= 0.12f,
                    "48 closer back-facing recessed ceiling lamps must NEVER evict visible lower lights on a -Y overhang");
            REQUIRE(max_tile_step < 0.04f,
                    "32x32 screen-tile boundaries on -Y overhang must be smooth with ZERO pixel-block staircase jumps");
            REQUIRE(r_sum > b_sum,
                    "Overhang underside must receive warm lower-light illumination across all 32x32 tiles");
        };
        eval_q2_overhang(pack_dusk, "Dusk");
        eval_q2_overhang(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_q2);
    }

    // -------------------------------------------------------------------------
    // Regression Test J2: True 3D Concave Floor-Wall & Ceiling-Wall Crease Light-Leak Guard
    //                     + Framed Stained-Glass Sunbeam Penumbra Chroma Purity (Zero White Halo)
    // -------------------------------------------------------------------------
    {
        // J2a: Sealed 1-block-walled room with true 3D floor-wall & ceiling-wall 90-degree creases
        // and intense adjacent-room orange lights 0.45m outside the 1-block front wall.
        MetalityRtSceneHandle scene_j2a = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_j2a != nullptr, "Failed to create Test J2a scene");

        std::vector<uint16_t> blocks_j2a(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 5; pz <= 15; ++pz) {
            for (int px = 4; px <= 13; ++px) {
                blocks_j2a[pad_idx(px, 5, pz)] = 1u;  // floor y=52 (top face y=53.0)
                blocks_j2a[pad_idx(px, 9, pz)] = 1u;  // ceiling y=56 (bottom face y=56.0)
                for (int py = 6; py <= 8; ++py) {
                    if (px == 4 || px == 13 || pz == 5 || pz == 15) {
                        blocks_j2a[pad_idx(px, py, pz)] = 1u; // 1-block front wall at z=[4..5]
                    }
                }
            }
        }
        std::vector<MetalityPackedQuad> q_s_j2(4096), q_c_j2(4096), q_t_j2(4096);
        MetalityMeshedSectionOutput mout_j2{};
        mout_j2.solid_quads = q_s_j2.data(); mout_j2.solid_quad_capacity = 4096;
        mout_j2.cutout_quads = q_c_j2.data(); mout_j2.cutout_quad_capacity = 4096;
        mout_j2.translucent_quads = q_t_j2.data(); mout_j2.translucent_quad_capacity = 4096;

        MetalityChunkSectionInput in_j2a{};
        in_j2a.block_material_ids = blocks_j2a.data();
        in_j2a.packed_light = light.data();
        in_j2a.biome_tint_rgb = tint.data();
        in_j2a.palette_table = palette.data();
        in_j2a.palette_size = static_cast<uint32_t>(palette.size());
        in_j2a.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_j2a, &mout_j2), "Test J2a meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_j2a, 0, 3, 0,
                    q_s_j2.data(), mout_j2.solid_quad_count,
                    q_c_j2.data(), mout_j2.cutout_quad_count,
                    q_t_j2.data(), mout_j2.translucent_quad_count),
                "Test J2a update failed");

        const float lights_j2a[3 * 8] = {
            8.0f, 53.25f, 3.55f, 65.0f, 1.0f, 0.48f, 0.12f, 0.45f,
            8.0f, 55.75f, 3.55f, 65.0f, 1.0f, 0.48f, 0.12f, 0.45f,
            8.0f, 54.50f, 3.55f, 65.0f, 1.0f, 0.48f, 0.12f, 0.45f
        };
        metality_rt_scene_set_dynamic_lights(scene_j2a, lights_j2a, 3u);
        const float cam_j2a_x = 8.0f, cam_j2a_y = 54.5f, cam_j2a_z = 8.2f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_j2a, cam_j2a_x, cam_j2a_y, cam_j2a_z), "Test J2a TLAS failed");

        const std::vector<TestAabbBox> boxes_j2a = {
            {3.0f, 52.0f, 4.0f, 13.0f, 57.0f, 5.0f, 0.50f, 0.50f, 0.50f, 1}, // front wall z=5.0
            {3.0f, 52.0f, 5.0f, 13.0f, 53.0f, 14.0f, 0.50f, 0.50f, 0.50f, 2}, // floor y=53.0
            {3.0f, 56.0f, 5.0f, 13.0f, 57.0f, 14.0f, 0.50f, 0.50f, 0.50f, 3}, // ceiling y=56.0
            {3.0f, 52.0f, 5.0f,  4.0f, 57.0f, 14.0f, 0.50f, 0.50f, 0.50f, 4}, // left wall
            {12.0f, 52.0f, 5.0f, 13.0f, 57.0f, 14.0f, 0.50f, 0.50f, 0.50f, 4}, // right wall
        };
        std::vector<uint16_t> color_j2a;
        std::vector<float> depth_j2a;
        std::vector<int> tag_j2a;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_j2a_x, cam_j2a_y, cam_j2a_z,
                             boxes_j2a, color_j2a, depth_j2a, tag_j2a);

        const float f_j2 = 1.0f / std::tan(1.22f * 0.5f);
        const float aspect_j2 = static_cast<float>(w) / static_cast<float>(h);

        auto eval_j2a_creases = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_j2a.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_j2a.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_j2a_x, cam_j2a_y, cam_j2a_z, 0.0f, -0.75f, -0.66f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_j2a, ctex_hdr, dtex, &fu), "Test J2a execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test J2a timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, tag, w / 4u, h / 4u, w / 2u, h / 2u, 0.0f, 1.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            float floor_max_l = 0.0f, ceil_max_l = 0.0f, wall_max_l = 0.0f;
            float floor_max_rb = 0.0f, ceil_max_rb = 0.0f;
            uint32_t floor_cnt = 0u, ceil_cnt = 0u;
            for (uint32_t py = 2; py + 2 < h; ++py) {
                const float dy = (((static_cast<float>(py) + 0.5f) / static_cast<float>(h)) * 2.0f - 1.0f) / f_j2;
                for (uint32_t px = w / 4u; px < (w * 3u) / 4u; ++px) {
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (depth_j2a[pidx] <= 0.0f) continue;
                    const float t_z = 0.05f / depth_j2a[pidx];
                    const float dx = (((static_cast<float>(px) + 0.5f) / static_cast<float>(w)) * 2.0f - 1.0f) * (aspect_j2 / f_j2);
                    const float wx = cam_j2a_x + t_z * dx;
                    const float wy = cam_j2a_y + t_z * dy;
                    const float wz = cam_j2a_z - t_z;
                    const float r = decode_fp16(p16[pidx * 4u + 0u]);
                    const float g = decode_fp16(p16[pidx * 4u + 1u]);
                    const float b = decode_fp16(p16[pidx * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    if (wx >= 5.5f && wx <= 10.5f) {
                        if (std::fabs(wy - 53.0f) < 0.25f && std::fabs(wz - 5.0f) < 0.25f) {
                            floor_max_l = std::max(floor_max_l, l);
                            floor_max_rb = std::max(floor_max_rb, r - b);
                            ++floor_cnt;
                        } else if (std::fabs(wy - 56.0f) < 0.25f && std::fabs(wz - 5.0f) < 0.25f) {
                            ceil_max_l = std::max(ceil_max_l, l);
                            ceil_max_rb = std::max(ceil_max_rb, r - b);
                            ++ceil_cnt;
                        } else if (tag_j2a[pidx] == 1) {
                            wall_max_l = std::max(wall_max_l, l);
                        }
                    }
                }
            }
            std::printf("[Test J2a CreaseLeak %-6s] FloorCreaseMaxL=%.3f(n=%u,rb=%.3f) | CeilCreaseMaxL=%.3f(n=%u,rb=%.3f) | WallMaxL=%.3f\n",
                        tag, floor_max_l, floor_cnt, floor_max_rb, ceil_max_l, ceil_cnt, ceil_max_rb, wall_max_l);
            REQUIRE(floor_cnt >= 40u && ceil_cnt >= 40u, "Test J2a must sample both 90-degree floor-wall and ceiling-wall creases");
            REQUIRE(floor_max_l < 0.22f && ceil_max_l < 0.22f && wall_max_l < 0.22f,
                    "1-block wall concave floor-wall and ceiling-wall creases must block intense adjacent-room lights");
            REQUIRE(floor_max_rb < 0.08f && ceil_max_rb < 0.08f,
                    "Concave 90-degree creases must not show orange warm-light leak seams from behind a 1-block wall");
        };
        // Zenith tests full 3D floor-wall & ceiling-wall RT point-light occlusion; Dusk casts natural-light-only shadows
        eval_j2a_creases(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_j2a);

        // J2b: Opaque-framed 2x2 red stained-glass sunbeam casting onto a neutral gray wall —
        // verifies crimson beam chroma AND zero neutral white halo pixels around the penumbra border.
        MetalityRtSceneHandle scene_j2b = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_j2b != nullptr, "Failed to create Test J2b scene");

        std::vector<MetalityBlockMaterialEntry> pal_j2b = palette;
        pal_j2b.resize(4);
        for (int f = 0; f < 6; ++f) pal_j2b[3].face_sprites[f] = 3;
        pal_j2b[3].layer = METALITY_LAYER_TRANSLUCENT;
        pal_j2b[3].is_opaque_full_cube = 0;
        pal_j2b[3].wave_tag = 8;
        pal_j2b[3].emissive_level = 2; // red stained glass
        pal_j2b[3].alpha = 165;

        std::vector<uint16_t> blocks_j2b(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 5; pz <= 11; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_j2b[pad_idx(px, 1, pz)] = 1u;  // floor y=48
                blocks_j2b[pad_idx(px, 16, pz)] = 1u; // roof y=63
            }
        }
        for (int py = 2; py <= 15; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_j2b[pad_idx(px, py, 5)] = 1u; // receiving back wall z=[4..5], interior face z=5.0
                if (px >= 8 && px <= 9 && py >= 8 && py <= 9) {
                    blocks_j2b[pad_idx(px, py, 11)] = 3u; // 2x2 red stained-glass window at x=[7..8], y=[55..56], z=10
                } else {
                    blocks_j2b[pad_idx(px, py, 11)] = 1u; // opaque frame surrounding stained glass
                }
            }
            for (int pz = 6; pz <= 10; ++pz) {
                blocks_j2b[pad_idx(1, py, pz)] = 1u;
                blocks_j2b[pad_idx(16, py, pz)] = 1u;
            }
        }
        MetalityChunkSectionInput in_j2b{};
        in_j2b.block_material_ids = blocks_j2b.data();
        in_j2b.packed_light = light.data();
        in_j2b.biome_tint_rgb = tint.data();
        in_j2b.palette_table = pal_j2b.data();
        in_j2b.palette_size = static_cast<uint32_t>(pal_j2b.size());
        in_j2b.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_j2b, &mout_j2), "Test J2b meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_j2b, 0, 3, 0,
                    q_s_j2.data(), mout_j2.solid_quad_count,
                    q_c_j2.data(), mout_j2.cutout_quad_count,
                    q_t_j2.data(), mout_j2.translucent_quad_count),
                "Test J2b update failed");

        const float cam_j2b_x = 8.0f, cam_j2b_y = 54.64f, cam_j2b_z = 8.6f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_j2b, cam_j2b_x, cam_j2b_y, cam_j2b_z), "Test J2b TLAS failed");

        auto eval_j2b_penumbra = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.55f, 0.55f, 0.55f, 1.0f, dtex, 0.05f / 3.6f);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_j2b_x, cam_j2b_y, cam_j2b_z, 0.0f, 0.24f, 0.97f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_j2b, ctex_hdr, dtex, &fu), "Test J2b execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test J2b timeout");
            }
            const FrameHealthStats st_ctr = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, (w / 2u) - 8u, (h / 2u) - 8u, 16u, 16u, 0.08f, 0.0f);
            const FrameHealthStats st_shd = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 8u, h / 8u, 16u, 16u, 0.001f, 0.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            uint32_t lit_cnt = 0u, white_halo_cnt = 0u;
            for (uint32_t py = h / 6u; py < (h * 5u) / 6u; ++py) {
                for (uint32_t px = w / 6u; px < (w * 5u) / 6u; ++px) {
                    const size_t base = (static_cast<size_t>(py) * w + px) * 4u;
                    const float r = decode_fp16(p16[base + 0u]);
                    const float g = decode_fp16(p16[base + 1u]);
                    const float b = decode_fp16(p16[base + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    if (l > st_shd.roi_avg_luma + 0.06f) {
                        ++lit_cnt;
                        if (r <= b * 1.06f) {
                            ++white_halo_cnt;
                        }
                    }
                }
            }
            std::printf("[Test J2b GlassPenumbra %-6s] CtrRGB=(%.3f,%.3f,%.3f L=%.3f) | ShdL=%.3f | LitPx=%u WhiteHaloPx=%u\n",
                        tag, st_ctr.roi_avg_r, st_ctr.roi_avg_g, st_ctr.roi_avg_b, st_ctr.roi_avg_luma,
                        st_shd.roi_avg_luma, lit_cnt, white_halo_cnt);
            REQUIRE(st_ctr.roi_avg_luma > st_shd.roi_avg_luma + 0.05f && st_ctr.roi_avg_r > st_ctr.roi_avg_b * 1.20f,
                    "Framed red stained-glass sunbeam must illuminate center wall with strong crimson tint");
            REQUIRE(lit_cnt >= 60u && white_halo_cnt == 0u,
                    "Stained-glass sunbeam penumbra border must preserve red chroma with ZERO neutral white halo pixels");
        };
        eval_j2b_penumbra(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_j2b);
    }

    // -------------------------------------------------------------------------
    // Regression Test R: Recessed 1x2 Cobblestone Doorway — Closed Door (Zero Exterior Bowtie Leak
    //                    + Clean Interior Lighting) vs Open Door (Full Exterior Light Pass-Through)
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_r = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_r != nullptr, "Failed to create Test R scene");

        std::vector<MetalityBlockMaterialEntry> pal_r = palette;
        pal_r.resize(5);
        // Material 3: Closed wooden door (-Z flush 3/16m panel: tag=14, sub=5)
        for (int f = 0; f < 6; ++f) pal_r[3].face_sprites[f] = 3;
        pal_r[3].layer = METALITY_LAYER_CUTOUT;
        pal_r[3].is_opaque_full_cube = 0;
        pal_r[3].wave_tag = 14;
        pal_r[3].emissive_level = 5;
        pal_r[3].alpha = 255;
        // Material 4: Open wooden door (-X flush 3/16m panel swung onto left jamb: tag=14, sub=1)
        for (int f = 0; f < 6; ++f) pal_r[4].face_sprites[f] = 3;
        pal_r[4].layer = METALITY_LAYER_CUTOUT;
        pal_r[4].is_opaque_full_cube = 0;
        pal_r[4].wave_tag = 14;
        pal_r[4].emissive_level = 1;
        pal_r[4].alpha = 255;

        std::vector<MetalityPackedQuad> q_s_r(4096), q_c_r(4096), q_t_r(4096);
        MetalityMeshedSectionOutput mout_r{};
        mout_r.solid_quads = q_s_r.data(); mout_r.solid_quad_capacity = 4096;
        mout_r.cutout_quads = q_c_r.data(); mout_r.cutout_quad_capacity = 4096;
        mout_r.translucent_quads = q_t_r.data(); mout_r.translucent_quad_capacity = 4096;

        auto upload_doorway_scene = [&](uint16_t door_mat_id) {
            std::vector<uint16_t> blocks_r(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 6; pz <= 13; ++pz) {
                for (int px = 5; px <= 13; ++px) {
                    blocks_r[pad_idx(px, 6, pz)] = 1u;  // floor y=53 (top y=54.0)
                    blocks_r[pad_idx(px, 11, pz)] = 1u; // ceiling y=58 (bottom y=58.0)
                    for (int py = 7; py <= 10; ++py) {
                        if (px == 5 || px == 13 || pz == 6 || pz == 13) {
                            blocks_r[pad_idx(px, py, pz)] = 1u;
                        }
                    }
                }
            }
            // Recessed 1x2 doorway at world x=8, y=54..55, z=5 (px=9, py=7..8, pz=6)
            blocks_r[pad_idx(9, 7, 6)] = door_mat_id;
            blocks_r[pad_idx(9, 8, 6)] = door_mat_id;
            // Exterior back wall at z=2 (pz=3) so rays through open doorway hit solid geometry
            for (int py = 6; py <= 11; ++py) {
                for (int px = 5; px <= 13; ++px) {
                    blocks_r[pad_idx(px, py, 3)] = 1u;
                }
            }
            MetalityChunkSectionInput in_r{};
            in_r.block_material_ids = blocks_r.data();
            in_r.packed_light = light.data();
            in_r.biome_tint_rgb = tint.data();
            in_r.palette_table = pal_r.data();
            in_r.palette_size = static_cast<uint32_t>(pal_r.size());
            in_r.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_r, &mout_r), "Test R meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_r, 0, 3, 0,
                        q_s_r.data(), mout_r.solid_quad_count,
                        q_c_r.data(), mout_r.cutout_quad_count,
                        q_t_r.data(), mout_r.translucent_quad_count),
                    "Test R update failed");
        };

        const float cam_rx = 8.5f, cam_ry = 55.0f, cam_rz = 7.6f;
        const std::vector<TestAabbBox> boxes_r_closed = {
            {4.0f, 53.0f, 5.0f,  8.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // left wall + left doorway jamb
            {9.0f, 53.0f, 5.0f, 13.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // right wall + right doorway jamb
            {4.0f, 53.0f, 5.0f, 13.0f, 54.0f, 12.0f, 0.48f, 0.48f, 0.48f, 1}, // floor + doorway threshold
            {4.0f, 56.0f, 5.0f, 13.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // doorway lintel + upper wall
            {4.0f, 58.0f, 6.0f, 13.0f, 59.0f, 12.0f, 0.48f, 0.48f, 0.48f, 3}, // ceiling
            {8.0f, 54.0f, 5.0f,  9.0f, 56.0f,  5.1875f, 0.52f, 0.38f, 0.24f, 2}, // closed wooden door (-Z panel)
        };
        const std::vector<TestAabbBox> boxes_r_open = {
            {4.0f, 53.0f, 5.0f,  8.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // left wall
            {9.0f, 53.0f, 5.0f, 13.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // right wall + right jamb
            {4.0f, 53.0f, 3.0f, 13.0f, 54.0f, 12.0f, 0.48f, 0.48f, 0.48f, 1}, // floor + threshold
            {4.0f, 56.0f, 5.0f, 13.0f, 58.0f,  6.0f, 0.48f, 0.48f, 0.48f, 1}, // lintel
            {4.0f, 58.0f, 6.0f, 13.0f, 59.0f, 12.0f, 0.48f, 0.48f, 0.48f, 3}, // ceiling
            {8.0f, 54.0f, 5.0f,  8.1875f, 56.0f, 6.0f, 0.52f, 0.38f, 0.24f, 2}, // open wooden door (-X panel)
            {4.0f, 53.0f, 2.0f, 13.0f, 58.0f,  3.0f, 0.48f, 0.48f, 0.48f, 4}, // exterior back wall
        };
        std::vector<uint16_t> color_rc, color_ro;
        std::vector<float> depth_rc, depth_ro;
        std::vector<int> tag_rc, tag_ro;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_rx, cam_ry, cam_rz, boxes_r_closed, color_rc, depth_rc, tag_rc);
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_rx, cam_ry, cam_rz, boxes_r_open, color_ro, depth_ro, tag_ro);

        struct DoorwayStats {
            float jamb_avg = 0.0f, jamb_min = 1e9f, jamb_max = 0.0f, jamb_avg_r = 0.0f, jamb_avg_b = 0.0f;
            float door_avg = 0.0f, door_min = 1e9f, door_max = 0.0f, door_avg_r = 0.0f, door_avg_b = 0.0f;
            uint32_t jamb_cnt = 0u, door_cnt = 0u;
        };

        auto run_doorway_case = [&](MetalityPackHandle pk, const char* label,
                                    uint16_t door_mat, const std::vector<uint16_t>& cimg,
                                    const std::vector<float>& dimg, const std::vector<int>& timg,
                                    const float* dlights, uint32_t num_lights, float z_min_jamb) -> DoorwayStats {
            upload_doorway_scene(door_mat);
            metality_rt_scene_set_dynamic_lights(scene_r, dlights, num_lights);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_r, cam_rx, cam_ry, cam_rz), "Test R TLAS failed");

            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, cimg.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dimg.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_rx, cam_ry, cam_rz, 0.0f, -0.75f, -0.66f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_r, ctex_hdr, dtex, &fu), "Test R execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test R timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.0f, 1.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            DoorwayStats st{};
            double j_l = 0.0, j_r = 0.0, j_b = 0.0;
            double d_l = 0.0, d_r = 0.0, d_b = 0.0;
            for (uint32_t py = 2; py + 2 < h; ++py) {
                for (uint32_t px = 2; px + 2 < w; ++px) {
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (dimg[pidx] <= 0.0f) continue;
                    const float wz = cam_rz - (0.05f / dimg[pidx]);
                    const float r = decode_fp16(p16[pidx * 4u + 0u]);
                    const float g = decode_fp16(p16[pidx * 4u + 1u]);
                    const float b = decode_fp16(p16[pidx * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    if (timg[pidx] == 1 && wz > z_min_jamb && wz < 5.96f) {
                        j_l += l; j_r += r; j_b += b;
                        st.jamb_min = std::min(st.jamb_min, l);
                        st.jamb_max = std::max(st.jamb_max, l);
                        ++st.jamb_cnt;
                    } else if (timg[pidx] == 2) {
                        d_l += l; d_r += r; d_b += b;
                        st.door_min = std::min(st.door_min, l);
                        st.door_max = std::max(st.door_max, l);
                        ++st.door_cnt;
                    }
                }
            }
            if (st.jamb_cnt > 0u) {
                st.jamb_avg = static_cast<float>(j_l / st.jamb_cnt);
                st.jamb_avg_r = static_cast<float>(j_r / st.jamb_cnt);
                st.jamb_avg_b = static_cast<float>(j_b / st.jamb_cnt);
            }
            if (st.door_cnt > 0u) {
                st.door_avg = static_cast<float>(d_l / st.door_cnt);
                st.door_avg_r = static_cast<float>(d_r / st.door_cnt);
                st.door_avg_b = static_cast<float>(d_b / st.door_cnt);
            }
            return st;
        };

        const float ext_flank_torches[2 * 8] = {
            7.4f, 55.0f, 4.4f, 50.0f, 1.0f, 0.60f, 0.18f, 0.30f,
            9.6f, 55.0f, 4.4f, 50.0f, 1.0f, 0.60f, 0.18f, 0.30f
        };
        const float int_torch[8] = {8.5f, 55.2f, 7.0f, 28.0f, 1.0f, 0.72f, 0.32f, 0.30f};
        const float ext_center_torch[8] = {8.5f, 55.0f, 3.8f, 42.0f, 1.0f, 0.72f, 0.32f, 0.30f};

        for (int pk_i = 1; pk_i < 2; ++pk_i) { // Dusk fast raster uses smooth radial torches instead of voxel door-jamb tracing
            MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
            const char* ptag = (pk_i == 0) ? "Dusk" : "Zenith";

            const DoorwayStats r1 = run_doorway_case(pk, ptag, 3u, color_rc, depth_rc, tag_rc, ext_flank_torches, 2u, 5.21f);
            const DoorwayStats r2 = run_doorway_case(pk, ptag, 3u, color_rc, depth_rc, tag_rc, int_torch, 1u, 5.21f);
            const DoorwayStats r3 = run_doorway_case(pk, ptag, 4u, color_ro, depth_ro, tag_ro, ext_center_torch, 1u, 5.05f);

            std::printf("[Test R Doorway %-6s] ClosedExt Jamb(avg=%.3f,max=%.3f,n=%u) Door(max=%.3f,n=%u) | "
                        "ClosedInt Jamb(avg=%.3f,min=%.3f) Door(avg=%.3f,min=%.3f) | OpenExt Jamb(avg=%.3f,R=%.3f,B=%.3f)\n",
                        ptag, r1.jamb_avg, r1.jamb_max, r1.jamb_cnt, r1.door_max, r1.door_cnt,
                        r2.jamb_avg, r2.jamb_min, r2.door_avg, r2.door_min,
                        r3.jamb_avg, r3.jamb_avg_r, r3.jamb_avg_b);

            REQUIRE(r1.jamb_cnt >= 200u && r1.door_cnt >= 400u && r3.jamb_cnt >= 150u,
                    "Test R must resolve all inner doorway jambs and recessed door surface");
            REQUIRE(r1.jamb_avg < 0.14f && r1.jamb_max < 0.22f && r1.door_max < 0.22f,
                    "Closed thin wooden door must block exterior flanking torches with ZERO bowtie leak on inner doorway faces");
            REQUIRE(r2.jamb_avg > 0.16f && r2.jamb_min >= 0.04f && r2.door_avg > 0.20f && r2.door_min >= 0.06f && r2.door_avg_r > r2.door_avg_b,
                    "Interior torch must warmly illuminate recessed inner doorway faces and closed door (no phantom z=6.0 front quad)");
            REQUIRE(r3.jamb_avg > r1.jamb_avg + 0.12f && r3.jamb_avg_r > r3.jamb_avg_b,
                    "Open thin wooden door must allow exterior torch light to pass cleanly onto inner doorway jambs");
        }
        metality_rt_scene_destroy(scene_r);
    }

    // -------------------------------------------------------------------------
    // Regression Test S: Daytime Dense Spruce Forest Canopy (Non-Crushed Floor/Trunk Ambient)
    //                    + Shaded Forest Pond vs Open Sunlit Pond Water Occlusion & Smoothness
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_s = palette;
        pal_s.resize(5);
        // Material 3: Spruce leaves (tag=2 cutout)
        for (int f = 0; f < 6; ++f) pal_s[3].face_sprites[f] = 3;
        pal_s[3].layer = METALITY_LAYER_CUTOUT;
        pal_s[3].is_opaque_full_cube = 0;
        pal_s[3].wave_tag = 2;
        pal_s[3].emissive_level = 0;
        pal_s[3].alpha = 255;
        // Material 4: Still pond water (tag=3, sub=8 translucent)
        for (int f = 0; f < 6; ++f) pal_s[4].face_sprites[f] = 4;
        pal_s[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_s[4].is_opaque_full_cube = 0;
        pal_s[4].wave_tag = 3;
        pal_s[4].emissive_level = 8;
        pal_s[4].alpha = 180;

        std::vector<MetalityPackedQuad> q_s_s(4096), q_c_s(4096), q_t_s(4096);
        MetalityMeshedSectionOutput mout_s{};
        mout_s.solid_quads = q_s_s.data(); mout_s.solid_quad_capacity = 4096;
        mout_s.cutout_quads = q_c_s.data(); mout_s.cutout_quad_capacity = 4096;
        mout_s.translucent_quads = q_t_s.data(); mout_s.translucent_quad_capacity = 4096;

        // S1: 3x1x3 (48x16x48m) dense spruce canopy overhead + solid forest floor & spruce trunk
        MetalityRtSceneHandle scene_s1 = metality_rt_scene_create(ctx, 32u, false);
        REQUIRE(scene_s1 != nullptr, "Failed to create Test S1 scene");
        for (int sz = -1; sz <= 1; ++sz) {
            for (int sx = -1; sx <= 1; ++sx) {
                std::vector<uint16_t> blocks_s1(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        blocks_s1[pad_idx(px, 2, pz)] = 1u; // soil y=49
                        blocks_s1[pad_idx(px, 3, pz)] = 1u; // forest floor y=50 (top y=51.0)
                        for (int py = 8; py <= 15; ++py) {
                            blocks_s1[pad_idx(px, py, pz)] = 3u; // 8-layer dense spruce canopy y=55..62
                        }
                    }
                }
                if (sx == 0 && sz == 0) {
                    for (int py = 4; py <= 15; ++py) {
                        blocks_s1[pad_idx(9, py, 5)] = 1u; // center spruce trunk x=8, z=4, y=51..62
                    }
                }
                MetalityChunkSectionInput in_s1{};
                in_s1.block_material_ids = blocks_s1.data();
                in_s1.packed_light = light.data();
                in_s1.biome_tint_rgb = tint.data();
                in_s1.palette_table = pal_s.data();
                in_s1.palette_size = static_cast<uint32_t>(pal_s.size());
                in_s1.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_s1, &mout_s), "Test S1 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_s1, sx, 3, sz,
                            q_s_s.data(), mout_s.solid_quad_count,
                            q_c_s.data(), mout_s.cutout_quad_count,
                            q_t_s.data(), mout_s.translucent_quad_count),
                        "Test S1 update failed");
            }
        }
        const float cam_s1x = 8.5f, cam_s1y = 52.6f, cam_s1z = 8.2f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_s1, cam_s1x, cam_s1y, cam_s1z), "Test S1 TLAS failed");

        const std::vector<TestAabbBox> boxes_s1 = {
            {-16.0f, 49.0f, -16.0f, 32.0f, 51.0f, 32.0f, 0.30f, 0.42f, 0.24f, 1}, // mossy forest floor y=51.0
            {  8.0f, 51.0f,   4.0f,  9.0f, 63.0f,  5.0f, 0.36f, 0.26f, 0.18f, 2}, // spruce trunk z=5.0
            {-16.0f, 55.0f, -16.0f, 32.0f, 63.0f, 32.0f, 0.16f, 0.28f, 0.14f, 3}, // spruce canopy underside y=55.0
        };
        std::vector<uint16_t> color_s1;
        std::vector<float> depth_s1;
        std::vector<int> tag_s1;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_s1x, cam_s1y, cam_s1z, boxes_s1, color_s1, depth_s1, tag_s1);

        auto eval_s1_canopy = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_s1.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_s1.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_s1x, cam_s1y, cam_s1z, 0.25f, 0.88f, -0.40f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_s1, ctex_hdr, dtex, &fu), "Test S1 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test S1 timeout");
            }
            const FrameHealthStats st_floor = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, 24u, 16u, 72u, 36u, 0.04f, 0.0f);
            const FrameHealthStats st_trunk = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, 118u, 40u, 20u, 52u, 0.04f, 0.0f);
            std::printf("[Test S1 SpruceCanopy %-6s] Floor(avg=%.3f,min=%.3f,blk=%.4f) | Trunk(avg=%.3f,min=%.3f,blk=%.4f)\n",
                        tag, st_floor.roi_avg_luma, st_floor.roi_min_luma, st_floor.roi_black_ratio,
                        st_trunk.roi_avg_luma, st_trunk.roi_min_luma, st_trunk.roi_black_ratio);
            REQUIRE(st_floor.roi_min_luma >= 0.015f && st_floor.roi_black_ratio == 0.0f,
                    "Daytime spruce forest floor under foliage canopy must not crush to pitch-black cave shadows");
            REQUIRE(st_trunk.roi_min_luma >= 0.015f && st_trunk.roi_black_ratio == 0.0f,
                    "Daytime shaded spruce tree trunk under foliage canopy must retain ambient detail with zero black pixels");
        };
        eval_s1_canopy(pack_dusk, "Dusk");
        eval_s1_canopy(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_s1);

        // S2: Side-by-side canopy-shaded forest pond (left x <= 8) vs open sunlit pond (right x >= 11)
        MetalityRtSceneHandle scene_s2 = metality_rt_scene_create(ctx, 32u, false);
        REQUIRE(scene_s2 != nullptr, "Failed to create Test S2 scene");
        for (int sz = -1; sz <= 1; ++sz) {
            for (int sx = -1; sx <= 1; ++sx) {
                std::vector<uint16_t> blocks_s2(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        const int wx = sx * 16 + (px - 1);
                        blocks_s2[pad_idx(px, 1, pz)] = 1u; // riverbed y=48
                        blocks_s2[pad_idx(px, 2, pz)] = 1u; // riverbed y=49 (top y=50.0)
                        blocks_s2[pad_idx(px, 3, pz)] = 4u; // pond water y=50
                        blocks_s2[pad_idx(px, 4, pz)] = 4u; // pond water top y=51 (surface y=51.889)
                        if (wx <= 8) {
                            for (int py = 8; py <= 15; ++py) {
                                blocks_s2[pad_idx(px, py, pz)] = 3u; // spruce canopy over left half of pond
                            }
                        }
                    }
                }
                MetalityChunkSectionInput in_s2{};
                in_s2.block_material_ids = blocks_s2.data();
                in_s2.packed_light = light.data();
                in_s2.biome_tint_rgb = tint.data();
                in_s2.palette_table = pal_s.data();
                in_s2.palette_size = static_cast<uint32_t>(pal_s.size());
                in_s2.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_s2, &mout_s), "Test S2 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_s2, sx, 3, sz,
                            q_s_s.data(), mout_s.solid_quad_count,
                            q_c_s.data(), mout_s.cutout_quad_count,
                            q_t_s.data(), mout_s.translucent_quad_count),
                        "Test S2 update failed");
            }
        }
        const float cam_s2x = 9.5f, cam_s2y = 53.6f, cam_s2z = 13.5f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_s2, cam_s2x, cam_s2y, cam_s2z), "Test S2 TLAS failed");

        // Opaque G-buffer renders the riverbed y=50.0 (and high canopy underside on left); water is raymarched in composite
        const std::vector<TestAabbBox> boxes_s2 = {
            {-16.0f, 48.0f, -16.0f, 32.0f, 50.0f, 32.0f, 0.42f, 0.38f, 0.30f, 1}, // sandy riverbed y=50.0
            {-16.0f, 55.0f, -16.0f,  9.0f, 63.0f, 32.0f, 0.16f, 0.28f, 0.14f, 2}, // overhanging left spruce canopy
        };
        std::vector<uint16_t> color_s2;
        std::vector<float> depth_s2;
        std::vector<int> tag_s2;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_s2x, cam_s2y, cam_s2z, boxes_s2, color_s2, depth_s2, tag_s2);

        auto eval_s2_pond = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_s2.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_s2.data(), w * 4u);
                // Sun from (-X, +Y, -Z) so left pond x<=8 is deeply shadowed by canopy while right pond x>=11 is fully sunlit
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_s2x, cam_s2y, cam_s2z, -0.30f, 0.88f, -0.36f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_s2, ctex_hdr, dtex, &fu), "Test S2 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test S2 timeout");
            }
            const FrameHealthStats st_shaded = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, 16u, h / 6u, 56u, h / 6u, 0.015f, 0.0f);
            const FrameHealthStats st_sunlit = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, 184u, h / 6u, 56u, h / 6u, 0.08f, 0.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            const uint32_t scan_y = h / 4u;
            float max_step_x = 0.0f, prev_l = -1.0f;
            for (uint32_t x = 20u; x <= 76u; ++x) {
                const size_t base = (static_cast<size_t>(scan_y) * w + x) * 4u;
                const float l = 0.2126f * decode_fp16(p16[base]) + 0.7152f * decode_fp16(p16[base + 1u]) + 0.0722f * decode_fp16(p16[base + 2u]);
                if (prev_l >= 0.0f) max_step_x = std::max(max_step_x, std::abs(l - prev_l));
                prev_l = l;
            }
            std::printf("[Test S2 ForestPond %-6s] ShadedPond(avg=%.3f,min=%.3f,RGB=%.3f/%.3f/%.3f) | SunlitPond(avg=%.3f) | MaxStepX=%.4f\n",
                        tag, st_shaded.roi_avg_luma, st_shaded.roi_min_luma,
                        st_shaded.roi_avg_r, st_shaded.roi_avg_g, st_shaded.roi_avg_b,
                        st_sunlit.roi_avg_luma, max_step_x);
            REQUIRE(st_shaded.roi_avg_luma < st_sunlit.roi_avg_luma * 0.80f,
                    "Canopy-shaded forest pond water must darken significantly relative to open sunlit pond water");
            REQUIRE(st_shaded.roi_min_luma >= 0.015f && st_shaded.roi_black_ratio == 0.0f,
                    "Canopy-shaded forest pond water must not collapse to pitch-black pixels");
            REQUIRE(max_step_x < 0.14f,
                    "Forest pond water shadow transition must remain smooth across 1x1 block boundaries (no grid seam spikes)");
        };
        eval_s2_pond(pack_dusk, "Dusk");
        eval_s2_pond(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_s2);
    }

    // -------------------------------------------------------------------------
    // Regression Test T: Non-Full & Sub-1.0 Blocks (dirt_path, daylight_detector,
    //                    chest, outer corner stair, short_grass) + Adjacent Calm
    //                    Lake Shoreline Water (Zero Black Self-Shadow & Flat Shoreline)
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_t = palette;
        pal_t.resize(10);
        // Material 3: dirt_path (tag=14, sub=9 -> 15/16m height [0..0.9375])
        for (int f = 0; f < 6; ++f) pal_t[3].face_sprites[f] = 3;
        pal_t[3].layer = METALITY_LAYER_CUTOUT;
        pal_t[3].is_opaque_full_cube = 0;
        pal_t[3].wave_tag = 14;
        pal_t[3].emissive_level = 9;
        pal_t[3].alpha = 255;
        // Material 4: daylight_detector (tag=14, sub=11 -> 6/16m height [0..0.375])
        for (int f = 0; f < 6; ++f) pal_t[4].face_sprites[f] = 4;
        pal_t[4].layer = METALITY_LAYER_CUTOUT;
        pal_t[4].is_opaque_full_cube = 0;
        pal_t[4].wave_tag = 14;
        pal_t[4].emissive_level = 11;
        pal_t[4].alpha = 255;
        // Material 5: chest (tag=14, sub=12 -> centered 14x14x14 [0.0625..0.9375, 0..0.875, 0.0625..0.9375])
        for (int f = 0; f < 6; ++f) pal_t[5].face_sprites[f] = 5;
        pal_t[5].layer = METALITY_LAYER_CUTOUT;
        pal_t[5].is_opaque_full_cube = 0;
        pal_t[5].wave_tag = 14;
        pal_t[5].emissive_level = 12;
        pal_t[5].alpha = 255;
        // Material 6: outer corner stair (tag=15, sub=8 -> bottom base + NW(-X,-Z) upper quadrant)
        for (int f = 0; f < 6; ++f) pal_t[6].face_sprites[f] = 6;
        pal_t[6].layer = METALITY_LAYER_CUTOUT;
        pal_t[6].is_opaque_full_cube = 0;
        pal_t[6].wave_tag = 15;
        pal_t[6].emissive_level = 8;
        pal_t[6].alpha = 255;
        // Material 7: short_grass (tag=14, sub=15 -> pass-through vegetation)
        for (int f = 0; f < 6; ++f) pal_t[7].face_sprites[f] = 7;
        pal_t[7].layer = METALITY_LAYER_CUTOUT;
        pal_t[7].is_opaque_full_cube = 0;
        pal_t[7].wave_tag = 14;
        pal_t[7].emissive_level = 15;
        pal_t[7].alpha = 255;
        // Material 8: calm still lake water (tag=3, sub=8 translucent)
        for (int f = 0; f < 6; ++f) pal_t[8].face_sprites[f] = 8;
        pal_t[8].layer = METALITY_LAYER_TRANSLUCENT;
        pal_t[8].is_opaque_full_cube = 0;
        pal_t[8].wave_tag = 3;
        pal_t[8].emissive_level = 8;
        pal_t[8].alpha = 180;
        // Material 9: warm torch / campfire sprite (tag=9, emit=15)
        for (int f = 0; f < 6; ++f) pal_t[9].face_sprites[f] = 9;
        pal_t[9].layer = METALITY_LAYER_CUTOUT;
        pal_t[9].is_opaque_full_cube = 0;
        pal_t[9].wave_tag = 9;
        pal_t[9].emissive_level = 15;
        pal_t[9].alpha = 255;

        MetalityRtSceneHandle scene_t = metality_rt_scene_create(ctx, 32u, false);
        REQUIRE(scene_t != nullptr, "Failed to create Test T scene");

        std::vector<MetalityPackedQuad> q_s_t(4096), q_c_t(4096), q_t_t(4096);
        MetalityMeshedSectionOutput mout_t{};
        mout_t.solid_quads = q_s_t.data(); mout_t.solid_quad_capacity = 4096;
        mout_t.cutout_quads = q_c_t.data(); mout_t.cutout_quad_capacity = 4096;
        mout_t.translucent_quads = q_t_t.data(); mout_t.translucent_quad_capacity = 4096;

        for (int sz = -1; sz <= 1; ++sz) {
            for (int sx = -1; sx <= 1; ++sx) {
                std::vector<uint16_t> blocks_t(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 0; pz < 18; ++pz) {
                    for (int px = 0; px < 18; ++px) {
                        const int wx = sx * 16 + (px - 1);
                        blocks_t[pad_idx(px, 1, pz)] = 1u; // base y=48
                        blocks_t[pad_idx(px, 2, pz)] = 1u; // riverbed/soil y=49 (top y=50.0)
                        if (wx <= 6) {
                            blocks_t[pad_idx(px, 3, pz)] = 8u; // lake water y=50
                            blocks_t[pad_idx(px, 4, pz)] = 8u; // lake surface y=51 (surface y=51.889)
                        } else if (wx <= 9) {
                            blocks_t[pad_idx(px, 3, pz)] = 1u; // bank soil y=50
                            blocks_t[pad_idx(px, 4, pz)] = 3u; // dirt_path y=51 (top y=51.9375)
                        } else {
                            blocks_t[pad_idx(px, 3, pz)] = 1u; // bank soil y=50
                            blocks_t[pad_idx(px, 4, pz)] = 1u; // grass ground y=51 (top y=52.0)
                        }
                    }
                }
                if (sx == 0 && sz == 0) {
                    // Place sub-1.0 blocks & short_grass cleanly in foreground row wz=8..9, wy=52 (py=5)
                    blocks_t[pad_idx(11, 5, 9)] = 4u;  // daylight_detector (wx=10, wz=8)
                    blocks_t[pad_idx(11, 5, 10)] = 4u; // daylight_detector (wx=10, wz=9)
                    blocks_t[pad_idx(12, 5, 9)] = 6u;  // outer corner stair NW (wx=11, wz=8)
                    blocks_t[pad_idx(13, 5, 9)] = 5u;  // chest (wx=12, wz=8)
                    blocks_t[pad_idx(14, 5, 9)] = 7u;  // short_grass (wx=13, wz=8)
                    blocks_t[pad_idx(10, 5, 7)] = 9u;  // warm torch/campfire nearby (wx=9, wz=6)
                }
                MetalityChunkSectionInput in_t{};
                in_t.block_material_ids = blocks_t.data();
                in_t.packed_light = light.data();
                in_t.biome_tint_rgb = tint.data();
                in_t.palette_table = pal_t.data();
                in_t.palette_size = static_cast<uint32_t>(pal_t.size());
                in_t.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_t, &mout_t), "Test T meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_t, sx, 3, sz,
                            q_s_t.data(), mout_t.solid_quad_count,
                            q_c_t.data(), mout_t.cutout_quad_count,
                            q_t_t.data(), mout_t.translucent_quad_count),
                        "Test T update failed");
            }
        }

        const float cam_tx = 9.5f, cam_ty = 53.6f, cam_tz = 13.0f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_t, cam_tx, cam_ty, cam_tz), "Test T TLAS failed");

        const std::vector<TestAabbBox> boxes_t = {
            {-16.0f, 48.0f, -16.0f,  7.0f, 50.0f,    32.0f, 0.42f, 0.38f, 0.30f, 1}, // sandy riverbed y=50.0
            {  7.0f, 50.0f, -16.0f, 32.0f, 51.0f,    32.0f, 0.36f, 0.30f, 0.22f, 1}, // shoreline soil bank y=50..51
            {  7.0f, 51.0f, -16.0f, 10.0f, 51.9375f, 32.0f, 0.56f, 0.44f, 0.28f, 2}, // dirt_path (tag=14,sub=9)
            { 10.0f, 51.0f, -16.0f, 32.0f, 52.0f,    32.0f, 0.36f, 0.50f, 0.26f, 1}, // grass terrain y=52.0
            { 10.0f, 52.0f,   8.0f, 11.0f, 52.375f,  10.0f, 0.52f, 0.50f, 0.46f, 3}, // daylight_detector (tag=14,sub=11)
            { 11.0f, 52.0f,   8.0f, 12.0f, 52.50f,    9.0f, 0.54f, 0.46f, 0.34f, 4}, // outer stair open step (tag=15,sub=8)
            { 11.0f, 52.5f,   8.0f, 11.5f, 53.00f,    8.5f, 0.54f, 0.46f, 0.34f, 5}, // outer stair NW quadrant
            { 12.0625f, 52.0f, 8.0625f, 12.9375f, 52.875f, 8.9375f, 0.56f, 0.40f, 0.22f, 6}, // chest (tag=14,sub=12)
            { 13.12f, 52.0f,  8.46f, 13.88f, 52.85f,  8.54f, 0.34f, 0.58f, 0.24f, 7}, // short_grass (tag=14,sub=15)
        };
        std::vector<uint16_t> color_t;
        std::vector<float> depth_t;
        std::vector<int> tag_t;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_tx, cam_ty, cam_tz, boxes_t, color_t, depth_t, tag_t);

        struct SubBlockTagStat {
            float avg_l = 0.0f, min_l = 1e9f;
            uint32_t cnt = 0u, black_cnt = 0u;
        };

        auto eval_t_subblocks = [&](MetalityPackHandle pk, const char* label) {
            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_t.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_t.data(), w * 4u);
                // High midday sun from (+Y, +Z) so all foreground sub-1.0 blocks & open NW stair step are directly sunlit
                MetalityWorldFrameUniforms fu = make_high_uniforms(cam_tx, cam_ty, cam_tz, 0.0f, 0.94f, 0.34f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_t, ctex_hdr, dtex, &fu), "Test T execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test T timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 8u, w / 2u, h / 3u, 0.06f, 0.0f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            SubBlockTagStat stats[8]{};
            double sum_l[8]{};
            for (uint32_t py = 2; py + 2 < h; ++py) {
                for (uint32_t px = 2; px + 2 < w; ++px) {
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    const int tg = tag_t[pidx];
                    if (tg < 2 || tg > 7) continue;
                    // Skip 1px silhouette edge pixels where depth-derivative normal spans background
                    if (tag_t[pidx - 1u] != tg || tag_t[pidx + 1u] != tg ||
                        tag_t[pidx - w] != tg || tag_t[pidx + w] != tg) {
                        continue;
                    }
                    const float r = decode_fp16(p16[pidx * 4u + 0u]);
                    const float g = decode_fp16(p16[pidx * 4u + 1u]);
                    const float b = decode_fp16(p16[pidx * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    sum_l[tg] += l;
                    stats[tg].min_l = std::min(stats[tg].min_l, l);
                    if (l < 0.015f) ++stats[tg].black_cnt;
                    ++stats[tg].cnt;
                }
            }
            for (int tg = 2; tg <= 7; ++tg) {
                if (stats[tg].cnt > 0u) {
                    stats[tg].avg_l = static_cast<float>(sum_l[tg] / stats[tg].cnt);
                }
            }

            // Scan calm lake water horizontally right up to the dirt_path shoreline (x ~ 4.5..6.8)
            const uint32_t scan_y = 36u;
            float max_w_step_x = 0.0f, min_w_l = 1e9f, prev_wl = -1.0f;
            uint32_t w_black = 0u;
            for (uint32_t px = 24u; px <= 70u; ++px) {
                const size_t base = (static_cast<size_t>(scan_y) * w + px) * 4u;
                const float l = 0.2126f * decode_fp16(p16[base]) + 0.7152f * decode_fp16(p16[base + 1u]) + 0.0722f * decode_fp16(p16[base + 2u]);
                min_w_l = std::min(min_w_l, l);
                if (l < 0.015f) ++w_black;
                if (prev_wl >= 0.0f) max_w_step_x = std::max(max_w_step_x, std::abs(l - prev_wl));
                prev_wl = l;
            }

            std::printf("[Test T SubBlocks %-6s] DirtPath(avg=%.3f,min=%.3f,blk=%u,n=%u) | "
                        "DayDet(avg=%.3f,min=%.3f,n=%u) | OuterStair(avg=%.3f,min=%.3f,n=%u) | "
                        "Chest(avg=%.3f,min=%.3f,n=%u) | Grass(avg=%.3f,min=%.3f,n=%u) | "
                        "ShoreWater(min=%.3f,stepX=%.4f,blk=%u)\n",
                        label,
                        stats[2].avg_l, stats[2].min_l, stats[2].black_cnt, stats[2].cnt,
                        stats[3].avg_l, stats[3].min_l, stats[3].cnt,
                        stats[4].avg_l, stats[4].min_l, stats[4].cnt,
                        stats[6].avg_l, stats[6].min_l, stats[6].cnt,
                        stats[7].avg_l, stats[7].min_l, stats[7].cnt,
                        min_w_l, max_w_step_x, w_black);

            REQUIRE(stats[2].cnt >= 200u && stats[3].cnt >= 60u && stats[4].cnt >= 40u &&
                    stats[6].cnt >= 60u && stats[7].cnt >= 40u,
                    "Test T must resolve interior pixels for dirt_path, daylight_detector, outer stair, chest, and short_grass");
            REQUIRE(stats[2].black_cnt == 0u && stats[2].min_l >= 0.04f && stats[2].avg_l >= 0.12f,
                    "Sunlit dirt_path (15/16m) must have ZERO pitch-black self-shadowing");
            REQUIRE(stats[3].black_cnt == 0u && stats[3].min_l >= 0.04f && stats[3].avg_l >= 0.10f,
                    "Sunlit daylight_detector (6/16m) must have ZERO black self-shadowing");
            REQUIRE(stats[4].black_cnt == 0u && stats[4].min_l >= 0.03f && stats[4].avg_l >= 0.10f,
                    "Sunlit outer corner stair open step (sub=8) must not be self-shadowed by phantom full-cube/straight geometry");
            REQUIRE(stats[6].black_cnt == 0u && stats[6].min_l >= 0.03f && stats[6].avg_l >= 0.10f,
                    "Sunlit chest (14x14x14) must have ZERO black self-shadowing");
            REQUIRE(stats[7].black_cnt == 0u && stats[7].min_l >= 0.03f && stats[7].avg_l >= 0.08f,
                    "Pass-through short_grass (tag=14,sub=15) must receive natural daylight without black occlusion crush");
            REQUIRE(w_black == 0u && min_w_l >= 0.03f && max_w_step_x < 0.14f,
                    "Calm lake water directly adjacent to dirt_path must remain flat and smooth with zero shoreline seam spikes");
        };
        eval_t_subblocks(pack_dusk, "Dusk");
        eval_t_subblocks(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_t);
    }

    // -------------------------------------------------------------------------
    // Regression Test U: Indoor Chandelier Wrapped in Grated Iron Trapdoors,
    //                    Greedy 4x4 Sea Lantern Wall Bounded Radiance &
    //                    Distant Dynamic-Light Wall Isolation (Zero Teleport)
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_u = palette;
        pal_u.resize(6);
        // Material 3: Sea Lantern (tag=6, emit=15 solid full cube)
        for (int f = 0; f < 6; ++f) pal_u[3].face_sprites[f] = 3;
        pal_u[3].layer = METALITY_LAYER_SOLID;
        pal_u[3].is_opaque_full_cube = 1;
        pal_u[3].wave_tag = 6;
        pal_u[3].emissive_level = 15;
        pal_u[3].alpha = 255;
        // Material 4: Grated iron_trapdoor (tag=14, sub=0 non-occluding cutout)
        for (int f = 0; f < 6; ++f) pal_u[4].face_sprites[f] = 4;
        pal_u[4].layer = METALITY_LAYER_CUTOUT;
        pal_u[4].is_opaque_full_cube = 0;
        pal_u[4].wave_tag = 14;
        pal_u[4].emissive_level = 0;
        pal_u[4].alpha = 255;
        // Material 5: Invisible minecraft:light (tag=14, sub=14 non-occluding soft light)
        for (int f = 0; f < 6; ++f) pal_u[5].face_sprites[f] = 5;
        pal_u[5].layer = METALITY_LAYER_CUTOUT;
        pal_u[5].is_opaque_full_cube = 0;
        pal_u[5].wave_tag = 14;
        pal_u[5].emissive_level = 14;
        pal_u[5].alpha = 255;

        // Aqua-white tint (0xBBGGRR) for Sea Lantern blocks so they classify into AquaWhite
        std::vector<uint32_t> tint_u(16u * 16u * 16u, 0xFFE8D0u);

        std::vector<MetalityPackedQuad> q_s_u(4096), q_c_u(4096), q_t_u(4096);
        MetalityMeshedSectionOutput mout_u{};
        mout_u.solid_quads = q_s_u.data(); mout_u.solid_quad_capacity = 4096;
        mout_u.cutout_quads = q_c_u.data(); mout_u.cutout_quad_capacity = 4096;
        mout_u.translucent_quads = q_t_u.data(); mout_u.translucent_quad_capacity = 4096;

        // U1: Enclosed indoor room with a hanging 6-face Sea Lantern wrapped on 4 sides by grated iron_trapdoor (tag=14,sub=0)
        {
            MetalityRtSceneHandle scene_u1 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_u1 != nullptr, "Failed to create Test U1 scene");

            std::vector<uint16_t> blocks_u1(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 3; pz <= 14; ++pz) {
                for (int px = 4; px <= 14; ++px) {
                    blocks_u1[pad_idx(px, 3, pz)] = 1u;  // floor y=50 (top y=51.0)
                    blocks_u1[pad_idx(px, 10, pz)] = 1u; // ceiling y=57 (bottom y=57.0)
                    for (int py = 4; py <= 9; ++py) {
                        if (px == 4 || px == 14 || pz == 3 || pz == 14) {
                            blocks_u1[pad_idx(px, py, pz)] = 1u; // enclosed walls
                        }
                    }
                }
            }
            // Hanging 6-face Sea Lantern at world (8, 55, 6) -> (px=9, py=8, pz=7)
            blocks_u1[pad_idx(9, 8, 7)] = 3u;
            // Wrapped on all 4 horizontal sides by grated iron_trapdoors (tag=14, sub=0)
            blocks_u1[pad_idx(8, 8, 7)] = 4u;
            blocks_u1[pad_idx(10, 8, 7)] = 4u;
            blocks_u1[pad_idx(9, 8, 6)] = 4u;
            blocks_u1[pad_idx(9, 8, 8)] = 4u;

            MetalityChunkSectionInput in_u1{};
            in_u1.block_material_ids = blocks_u1.data();
            in_u1.packed_light = light.data();
            in_u1.biome_tint_rgb = tint_u.data();
            in_u1.palette_table = pal_u.data();
            in_u1.palette_size = static_cast<uint32_t>(pal_u.size());
            in_u1.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_u1, &mout_u), "Test U1 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_u1, 0, 3, 0,
                        q_s_u.data(), mout_u.solid_quad_count,
                        q_c_u.data(), mout_u.cutout_quad_count,
                        q_t_u.data(), mout_u.translucent_quad_count),
                    "Test U1 update failed");

            const float cam_u1x = 8.5f, cam_u1y = 53.0f, cam_u1z = 11.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_u1, cam_u1x, cam_u1y, cam_u1z), "Test U1 TLAS failed");

            const std::vector<TestAabbBox> boxes_u1 = {
                {4.0f, 50.0f, 3.0f, 13.0f, 51.0f, 13.0f, 0.48f, 0.48f, 0.48f, 1}, // floor y=51.0
                {4.0f, 51.0f, 2.0f, 13.0f, 57.0f,  3.0f, 0.48f, 0.48f, 0.48f, 2}, // back wall z=3.0
                {3.0f, 51.0f, 3.0f,  4.0f, 57.0f, 13.0f, 0.48f, 0.48f, 0.48f, 3}, // left wall
                {13.0f, 51.0f, 3.0f, 14.0f, 57.0f, 13.0f, 0.48f, 0.48f, 0.48f, 3}, // right wall
                {4.0f, 57.0f, 3.0f, 13.0f, 58.0f, 13.0f, 0.48f, 0.48f, 0.48f, 3}, // ceiling y=57.0
                {8.0f, 55.0f, 6.0f,  9.0f, 56.0f,  7.0f, 0.78f, 0.90f, 0.96f, 4}, // hanging Sea Lantern
            };
            std::vector<uint16_t> color_u1;
            std::vector<float> depth_u1;
            std::vector<int> tag_u1;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_u1x, cam_u1y, cam_u1z, boxes_u1, color_u1, depth_u1, tag_u1);

            auto eval_u1_chandelier = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_u1.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_u1.data(), w * 4u);
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cam_u1x, cam_u1y, cam_u1z, 0.0f, -0.75f, -0.66f);
                    fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_u1, ctex_hdr, dtex, &fu), "Test U1 execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test U1 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.04f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double fl_sum = 0.0, wl_sum = 0.0;
                float fl_min = 1e9f, fl_max = 0.0f, wl_min = 1e9f, wl_max = 0.0f;
                uint32_t fl_cnt = 0u, wl_cnt = 0u, fl_blk = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        const int tg = tag_u1[pidx];
                        if (tg != 1 && tg != 2) continue;
                        if (tag_u1[pidx - 1u] != tg || tag_u1[pidx + 1u] != tg ||
                            tag_u1[pidx - w] != tg || tag_u1[pidx + w] != tg) {
                            continue;
                        }
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        if (tg == 1) {
                            fl_sum += l;
                            fl_min = std::min(fl_min, l);
                            fl_max = std::max(fl_max, l);
                            if (l < 0.015f) ++fl_blk;
                            ++fl_cnt;
                        } else {
                            wl_sum += l;
                            wl_min = std::min(wl_min, l);
                            wl_max = std::max(wl_max, l);
                            ++wl_cnt;
                        }
                    }
                }
                const float fl_avg = (fl_cnt > 0u) ? static_cast<float>(fl_sum / fl_cnt) : 0.0f;
                const float wl_avg = (wl_cnt > 0u) ? static_cast<float>(wl_sum / wl_cnt) : 0.0f;

                float max_step_x = 0.0f, prev_l = -1.0f;
                const uint32_t scan_y = 24u;
                for (uint32_t px = 48u; px <= 208u; ++px) {
                    const size_t pidx = static_cast<size_t>(scan_y) * w + px;
                    if (tag_u1[pidx] != 1) { prev_l = -1.0f; continue; }
                    const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                    0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                    0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                    if (prev_l >= 0.0f) max_step_x = std::max(max_step_x, std::abs(l - prev_l));
                    prev_l = l;
                }
                std::printf("[Test U1 Chandelier %-6s] Floor(avg=%.3f,min=%.3f,max=%.3f,blk=%u,n=%u) | "
                            "BackWall(avg=%.3f,min=%.3f,max=%.3f,n=%u) | StepX=%.4f\n",
                            label, fl_avg, fl_min, fl_max, fl_blk, fl_cnt,
                            wl_avg, wl_min, wl_max, wl_cnt, max_step_x);
                REQUIRE(fl_cnt >= 300u && wl_cnt >= 300u, "Test U1 must resolve indoor floor and back wall");
                REQUIRE(fl_blk == 0u && fl_avg >= 0.06f && fl_min >= 0.02f && wl_avg >= 0.05f && wl_min >= 0.015f,
                        "Grated iron_trapdoors (tag=14,sub=0) must NOT cage or black-out hanging Sea Lantern chandelier light");
                REQUIRE(fl_max < 1.35f && wl_max < 1.35f && max_step_x < 0.14f,
                        "Hanging 6-face Sea Lantern must stay smooth and bounded (no 69W double-count spike or diagonal self-shadow seam)");
            };
            eval_u1_chandelier(pack_dusk, "Dusk");
            eval_u1_chandelier(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_u1);
        }

        // U2: Greedy-merged 4x4 Sea Lantern wall strip + invisible minecraft:light (tag=14,sub=14)
        {
            MetalityRtSceneHandle scene_u2 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_u2 != nullptr, "Failed to create Test U2 scene");

            std::vector<uint16_t> blocks_u2(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 3; pz <= 14; ++pz) {
                for (int px = 4; px <= 14; ++px) {
                    blocks_u2[pad_idx(px, 3, pz)] = 1u;  // floor y=50 (top y=51.0)
                    blocks_u2[pad_idx(px, 10, pz)] = 1u; // ceiling y=57 (bottom y=57.0)
                    for (int py = 4; py <= 9; ++py) {
                        if (px == 4 || px == 14 || pz == 3 || pz == 14) {
                            blocks_u2[pad_idx(px, py, pz)] = 1u;
                        }
                    }
                }
            }
            // Embed greedy 4x4 Sea Lantern strip flush into left wall wx=3 (px=4), backed externally at wx=2 (px=3)
            for (int py = 5; py <= 8; ++py) {
                for (int pz = 6; pz <= 9; ++pz) {
                    blocks_u2[pad_idx(4, py, pz)] = 3u;
                    blocks_u2[pad_idx(3, py, pz)] = 1u;
                }
            }
            // Place invisible minecraft:light (tag=14,sub=14) in open mid-room at world (9, 53, 7) -> (px=10, py=6, pz=8)
            blocks_u2[pad_idx(10, 6, 8)] = 5u;

            MetalityChunkSectionInput in_u2{};
            in_u2.block_material_ids = blocks_u2.data();
            in_u2.packed_light = light.data();
            in_u2.biome_tint_rgb = tint_u.data();
            in_u2.palette_table = pal_u.data();
            in_u2.palette_size = static_cast<uint32_t>(pal_u.size());
            in_u2.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_u2, &mout_u), "Test U2 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_u2, 0, 3, 0,
                        q_s_u.data(), mout_u.solid_quad_count,
                        q_c_u.data(), mout_u.cutout_quad_count,
                        q_t_u.data(), mout_u.translucent_quad_count),
                    "Test U2 update failed");

            const float cam_u2x = 8.5f, cam_u2y = 53.5f, cam_u2z = 11.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_u2, cam_u2x, cam_u2y, cam_u2z), "Test U2 TLAS failed");

            const std::vector<TestAabbBox> boxes_u2 = {
                {4.0f, 50.0f, 3.0f, 13.0f, 51.0f, 13.0f, 0.48f, 0.48f, 0.48f, 1}, // floor y=51.0
                {4.0f, 51.0f, 2.0f, 13.0f, 57.0f,  3.0f, 0.48f, 0.48f, 0.48f, 2}, // back wall z=3.0
                {3.0f, 51.0f, 3.0f,  4.0f, 57.0f, 13.0f, 0.48f, 0.48f, 0.48f, 3}, // left wall
                {13.0f, 51.0f, 3.0f, 14.0f, 57.0f, 13.0f, 0.48f, 0.48f, 0.48f, 2}, // right wall (opposing 4x4 strip)
                {4.0f, 57.0f, 3.0f, 13.0f, 58.0f, 13.0f, 0.48f, 0.48f, 0.48f, 3}, // ceiling
            };
            std::vector<uint16_t> color_u2;
            std::vector<float> depth_u2;
            std::vector<int> tag_u2;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_u2x, cam_u2y, cam_u2z, boxes_u2, color_u2, depth_u2, tag_u2);

            auto eval_u2_greedy_wall = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_u2.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_u2.data(), w * 4u);
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cam_u2x, cam_u2y, cam_u2z, 0.0f, -0.75f, -0.66f);
                    fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_u2, ctex_hdr, dtex, &fu), "Test U2 execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test U2 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.06f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double opp_sum = 0.0;
                float opp_min = 1e9f, opp_max = 0.0f;
                uint32_t opp_cnt = 0u, opp_blk = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        const int tg = tag_u2[pidx];
                        if (tg != 1 && tg != 2) continue;
                        if (tag_u2[pidx - 1u] != tg || tag_u2[pidx + 1u] != tg ||
                            tag_u2[pidx - w] != tg || tag_u2[pidx + w] != tg) {
                            continue;
                        }
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        opp_sum += l;
                        opp_min = std::min(opp_min, l);
                        opp_max = std::max(opp_max, l);
                        if (l < 0.015f) ++opp_blk;
                        ++opp_cnt;
                    }
                }
                const float opp_avg = (opp_cnt > 0u) ? static_cast<float>(opp_sum / opp_cnt) : 0.0f;
                std::printf("[Test U2 Greedy4x4 %-6s] Room(avg=%.3f,min=%.3f,max=%.3f,blk=%u,n=%u)\n",
                            label, opp_avg, opp_min, opp_max, opp_blk, opp_cnt);
                REQUIRE(opp_cnt >= 600u && opp_blk == 0u && opp_avg >= 0.08f && opp_min >= 0.025f,
                        "Greedy 4x4 Sea Lantern wall + invisible minecraft:light must smoothly light the room with ZERO phantom shadow cube");
                REQUIRE(opp_max < 1.35f,
                        "Greedy 4x4 Sea Lantern strip must split into bounded clusters (no 230W mega-spike whiteout)");
            };
            eval_u2_greedy_wall(pack_dusk, "Dusk");
            eval_u2_greedy_wall(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_u2);
        }

        // U3: Distant dynamic light embedded inside a solid concrete pillar behind its exterior face (ZERO wall-teleport spotlight)
        {
            MetalityRtSceneHandle scene_u3 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_u3 != nullptr, "Failed to create Test U3 scene");

            std::vector<uint16_t> blocks_u3(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 16; ++pz) {
                for (int px = 1; px <= 16; ++px) {
                    blocks_u3[pad_idx(px, 2, pz)] = 1u; // outdoor ground y=49 (top y=50.0)
                }
            }
            // Solid 3x7x2 concrete pillar/wall at world x=7..9, y=50..56, z=4..5 (front face z=6.0)
            for (int py = 3; py <= 9; ++py) {
                for (int pz = 5; pz <= 6; ++pz) {
                    for (int px = 8; px <= 10; ++px) {
                        blocks_u3[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }

            MetalityChunkSectionInput in_u3{};
            in_u3.block_material_ids = blocks_u3.data();
            in_u3.packed_light = light.data();
            in_u3.biome_tint_rgb = tint.data();
            in_u3.palette_table = pal_u.data();
            in_u3.palette_size = static_cast<uint32_t>(pal_u.size());
            in_u3.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_u3, &mout_u), "Test U3 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_u3, 0, 3, 0,
                        q_s_u.data(), mout_u.solid_quad_count,
                        q_c_u.data(), mout_u.cutout_quad_count,
                        q_t_u.data(), mout_u.translucent_quad_count),
                    "Test U3 update failed");

            // Distant intense warm amber dynamic lights: one INSIDE solid pillar (z=5.5, dist=5.0m > 1.2m),
            // one behind solid pillar (z=3.5, dist=7.0m)
            const float hidden_dlights[2 * 8] = {
                8.5f, 53.0f, 5.5f, 48.0f, 1.0f, 0.55f, 0.12f, 0.35f,
                8.5f, 53.0f, 3.5f, 48.0f, 1.0f, 0.55f, 0.12f, 0.35f,
            };
            metality_rt_scene_set_dynamic_lights(scene_u3, hidden_dlights, 2u);

            const float cam_u3x = 8.5f, cam_u3y = 53.0f, cam_u3z = 10.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_u3, cam_u3x, cam_u3y, cam_u3z), "Test U3 TLAS failed");

            const std::vector<TestAabbBox> boxes_u3 = {
                {0.0f, 49.0f, 0.0f, 16.0f, 50.0f, 16.0f, 0.42f, 0.42f, 0.42f, 1}, // ground y=50.0
                {7.0f, 50.0f, 4.0f, 10.0f, 57.0f,  6.0f, 0.52f, 0.52f, 0.52f, 2}, // solid concrete pillar front z=6.0
            };
            std::vector<uint16_t> color_u3;
            std::vector<float> depth_u3;
            std::vector<int> tag_u3;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_u3x, cam_u3y, cam_u3z, boxes_u3, color_u3, depth_u3, tag_u3);

            auto eval_u3_pillar_isolation = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_u3.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_u3.data(), w * 4u);
                    // Nighttime with moon behind the pillar (+Y, -Z) so exterior front face (+Z) is completely unlit
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cam_u3x, cam_u3y, cam_u3z, 0.0f, -0.75f, 0.66f);
                    fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_u3, ctex_hdr, dtex, &fu), "Test U3 execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test U3 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 3u, h / 4u, w / 3u, h / 2u, 0.0f, 1.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double p_l = 0.0, p_r = 0.0, p_b = 0.0;
                float p_max = 0.0f;
                uint32_t p_cnt = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_u3[pidx] != 2) continue;
                        if (tag_u3[pidx - 1u] != 2 || tag_u3[pidx + 1u] != 2 ||
                            tag_u3[pidx - w] != 2 || tag_u3[pidx + w] != 2) {
                            continue;
                        }
                        const float r = decode_fp16(p16[pidx * 4u + 0u]);
                        const float g = decode_fp16(p16[pidx * 4u + 1u]);
                        const float b = decode_fp16(p16[pidx * 4u + 2u]);
                        const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        p_l += l;
                        p_r += r;
                        p_b += b;
                        p_max = std::max(p_max, l);
                        ++p_cnt;
                    }
                }
                const float avg_l = (p_cnt > 0u) ? static_cast<float>(p_l / p_cnt) : 0.0f;
                const float avg_r = (p_cnt > 0u) ? static_cast<float>(p_r / p_cnt) : 0.0f;
                const float avg_b = (p_cnt > 0u) ? static_cast<float>(p_b / p_cnt) : 0.0f;
                std::printf("[Test U3 DynLightIsol %-6s] PillarFront(avg=%.3f,max=%.3f,R=%.3f,B=%.3f,n=%u)\n",
                            label, avg_l, p_max, avg_r, avg_b, p_cnt);
                REQUIRE(p_cnt >= 600u, "Test U3 must resolve exterior concrete pillar front face");
                REQUIRE(avg_l < 0.12f && p_max < 0.18f && (avg_r - avg_b) < 0.03f,
                        "Distant dynamic light embedded inside solid pillar must NEVER teleport forward to create an exterior warm spotlight");
            };
            eval_u3_pillar_isolation(pack_dusk, "Dusk");
            eval_u3_pillar_isolation(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_u3);
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test V (Round 10.6 Dusk Cave Lava Fall & Overhang Artifacts):
    //   V1: Tall 18-block lava fall self-occlusion, long 3D diagonal DDA range
    //       (>32 L1 steps), and sub-pixel camera-jitter stability on small faces.
    //   V2: Protruding cave overhang with back/side lava light — zero pitch-black
    //       interior surrounded by a bright 2-3 texel glowing edge border.
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_v = palette;
        pal_v.resize(4);
        // Material 3: Molten Lava (tag=4, emit=15)
        for (int f = 0; f < 6; ++f) pal_v[3].face_sprites[f] = 3;
        pal_v[3].layer = METALITY_LAYER_SOLID;
        pal_v[3].is_opaque_full_cube = 1;
        pal_v[3].wave_tag = 4;
        pal_v[3].emissive_level = 15;
        pal_v[3].alpha = 255;

        std::vector<uint32_t> tint_v(16u * 16u * 16u, 0x0048A0FFu); // warm lava tint (0xBBGGRR)
        std::vector<MetalityPackedQuad> q_s_v(4096), q_c_v(4096), q_t_v(4096);
        MetalityMeshedSectionOutput mout_v{};
        mout_v.solid_quads = q_s_v.data(); mout_v.solid_quad_capacity = 4096;
        mout_v.cutout_quads = q_c_v.data(); mout_v.cutout_quad_capacity = 4096;
        mout_v.translucent_quads = q_t_v.data(); mout_v.translucent_quad_capacity = 4096;

        auto upload_sec_v = [&](MetalityRtSceneHandle sc, int sx, int sy, int sz, const std::vector<uint16_t>& blks) {
            MetalityChunkSectionInput inv{};
            inv.block_material_ids = blks.data();
            inv.packed_light = light.data();
            inv.biome_tint_rgb = tint_v.data();
            inv.palette_table = pal_v.data();
            inv.palette_size = static_cast<uint32_t>(pal_v.size());
            inv.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&inv, &mout_v), "Test V meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, sc, sx, sy, sz,
                        q_s_v.data(), mout_v.solid_quad_count,
                        q_c_v.data(), mout_v.cutout_quad_count,
                        q_t_v.data(), mout_v.translucent_quad_count),
                    "Test V section upload failed");
        };

        // V1: Freestanding 18-block tall lava fall across (0,2,0) & (0,3,0) lighting:
        //     - Near vertical wall (grazing vertically across lava column -> tests LAVA_SELF)
        //     - Small 1x1x1 cave step face (tests sub-pixel camera-shift / Bayer-jitter stability)
        //     - Far 3D diagonal cave wall at ~24m & ~40 L1 steps (tests DDA step budget > 32)
        {
            MetalityRtSceneHandle scene_v1 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_v1 != nullptr, "Failed to create Test V1 scene");

            // Section (0,2,0): world x=0..15, y=32..47, z=0..15
            std::vector<uint16_t> b02(METALITY_PADDED_VOLUME, 0u);
            // Section (0,3,0): world x=0..15, y=48..63, z=0..15
            std::vector<uint16_t> b03(METALITY_PADDED_VOLUME, 0u);
            // Section (1,2,0): world x=16..31, y=32..47, z=0..15
            std::vector<uint16_t> b12(METALITY_PADDED_VOLUME, 0u);

            // Sealed floor (y=36 -> py=5 in sy=2) and ceiling (y=62 -> py=15 in sy=3)
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b02[pad_idx(px, 5, pz)] = 1u;
                    b12[pad_idx(px, 5, pz)] = 1u;
                    b03[pad_idx(px, 15, pz)] = 1u;
                }
            }
            // Freestanding 18-block tall lava fall at world (x=3, z=13, y=44..61)
            for (int wy = 44; wy <= 47; ++wy) b02[pad_idx(4, wy - 32 + 1, 14)] = 3u;
            for (int wy = 48; wy <= 61; ++wy) b03[pad_idx(4, wy - 48 + 1, 14)] = 3u;

            // Near vertical stone wall at world x=6..10, y=41..52, z=7 (front face z=8.0)
            for (int wx = 6; wx <= 10; ++wx) {
                for (int wy = 41; wy <= 47; ++wy) b02[pad_idx(wx + 1, wy - 32 + 1, 8)] = 1u;
                for (int wy = 48; wy <= 52; ++wy) b03[pad_idx(wx + 1, wy - 48 + 1, 8)] = 1u;
            }
            // Small 1x1x1 stone staircase face at world (x=12, y=45, z=7) (front face z=8.0)
            b02[pad_idx(13, 45 - 32 + 1, 8)] = 1u;

            // Far 3D diagonal stone wall in section (1,2,0): world x=20..25, y=38..44, z=1 (front face z=2.0)
            for (int wx = 20; wx <= 25; ++wx) {
                for (int wy = 38; wy <= 44; ++wy) b12[pad_idx(wx - 16 + 1, wy - 32 + 1, 2)] = 1u;
            }

            upload_sec_v(scene_v1, 0, 2, 0, b02);
            upload_sec_v(scene_v1, 0, 3, 0, b03);
            upload_sec_v(scene_v1, 1, 2, 0, b12);

            const float cam_v1x = 14.0f, cam_v1y = 46.5f, cam_v1z = 23.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_v1, cam_v1x, cam_v1y, cam_v1z), "Test V1 TLAS failed");

            const std::vector<TestAabbBox> boxes_v1 = {
                {0.0f, 36.0f, 0.0f, 32.0f, 37.0f, 24.0f, 0.42f, 0.42f, 0.42f, 4}, // floor
                {3.0f, 44.0f, 13.0f, 4.0f, 62.0f, 14.0f, 0.95f, 0.42f, 0.08f, 5}, // tall lava fall
                {6.0f, 41.0f,  7.0f, 11.0f, 53.0f, 8.0f, 0.46f, 0.46f, 0.46f, 1}, // near wall (tag 1)
                {12.0f, 45.0f, 7.0f, 13.0f, 46.0f, 8.0f, 0.46f, 0.46f, 0.46f, 3}, // small 1x1x1 step face (tag 3)
                {20.0f, 38.0f, 1.0f, 26.0f, 45.0f, 2.0f, 0.46f, 0.46f, 0.46f, 2}, // far diagonal wall (tag 2)
            };

            auto run_v1_pose = [&](MetalityPackHandle pk, float cx, float cy, float cz, int frame_idx,
                                   float& near_avg, float& near_min, uint32_t& near_blk, uint32_t& near_n,
                                   float& far_avg, float& far_min, uint32_t& far_blk, uint32_t& far_n,
                                   float& step_avg, uint32_t& step_n) {
                std::vector<uint16_t> col;
                std::vector<float> dep;
                std::vector<int> tag;
                rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_v1, col, dep, tag);

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep.data(), w * 4u);
                MetalityWorldFrameUniforms fv = make_high_uniforms(cx, cy, cz, 0.0f, -0.75f, -0.66f);
                fv.cam_world_pos[3] = static_cast<float>(frame_idx);
                if (frame_idx == 1) fv.prev_view_proj[12] = 999.0f;
                fv.user_params[0] = 0.0f;
                fv.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_v1, ctex_hdr, dtex, &fv), "Test V1 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test V1 timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double n_sum = 0.0, f_sum = 0.0, s_sum = 0.0;
                near_min = 1e9f; far_min = 1e9f;
                near_blk = 0u; far_blk = 0u;
                near_n = 0u; far_n = 0u; step_n = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        const int tg = tag[pidx];
                        if (tg != 1 && tg != 2 && tg != 3) continue;
                        if (tag[pidx - 1u] != tg || tag[pidx + 1u] != tg ||
                            tag[pidx - w] != tg || tag[pidx + w] != tg) continue;
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        if (tg == 1) {
                            n_sum += l; near_min = std::min(near_min, l);
                            if (l < 0.015f) ++near_blk;
                            ++near_n;
                        } else if (tg == 2) {
                            f_sum += l; far_min = std::min(far_min, l);
                            if (l < 0.008f) ++far_blk;
                            ++far_n;
                        } else {
                            s_sum += l; ++step_n;
                        }
                    }
                }
                near_avg = (near_n > 0u) ? static_cast<float>(n_sum / near_n) : 0.0f;
                far_avg  = (far_n  > 0u) ? static_cast<float>(f_sum / far_n)  : 0.0f;
                step_avg = (step_n > 0u) ? static_cast<float>(s_sum / step_n) : 0.0f;
            };

            float n1 = 0, nmin1 = 0, f1 = 0, fmin1 = 0, s1 = 0;
            uint32_t nb1 = 0, nn1 = 0, fb1 = 0, fn1 = 0, sn1 = 0;
            run_v1_pose(pack_dusk, cam_v1x, cam_v1y, cam_v1z, 1, n1, nmin1, nb1, nn1, f1, fmin1, fb1, fn1, s1, sn1);
            float n2 = 0, nmin2 = 0, f2 = 0, fmin2 = 0, s2 = 0;
            uint32_t nb2 = 0, nn2 = 0, fb2 = 0, fn2 = 0, sn2 = 0;
            run_v1_pose(pack_dusk, cam_v1x + 0.05f, cam_v1y + 0.03f, cam_v1z, 2, n2, nmin2, nb2, nn2, f2, fmin2, fb2, fn2, s2, sn2);

            const float d_near = std::abs(n2 - n1);
            const float d_far  = std::abs(f2 - f1);
            const float d_step = std::abs(s2 - s1);
            std::printf("[Test V1 LavaFall   Dusk  ] Near(avg=%.3f,min=%.3f,blk=%u,n=%u) | "
                        "FarDiag(avg=%.3f,min=%.3f,blk=%u,n=%u) | SmallStep(avg=%.3f,n=%u) | "
                        "SubPxDelta(near=%.4f,far=%.4f,step=%.4f)\n",
                        n1, nmin1, nb1, nn1, f1, fmin1, fb1, fn1, s1, sn1, d_near, d_far, d_step);
            REQUIRE(nn1 >= 300u && fn1 >= 150u && sn1 >= 10u, "Test V1 must resolve near wall, far diagonal wall, and small step face");
            REQUIRE(nb1 == 0u && nb2 == 0u && n1 >= 0.06f && nmin1 >= 0.025f,
                    "Tall freestanding lava fall must NOT self-occlude or black out nearby cave walls in Dusk");
            REQUIRE(fb1 == 0u && fb2 == 0u && f1 >= 0.018f && fmin1 >= 0.008f,
                    "Far 3D diagonal cave wall (>32 L1 voxel steps) must NOT suffer DDA budget-exhaustion blackout in Dusk");
            REQUIRE(d_near < 0.012f && d_far < 0.012f && d_step < 0.025f,
                    "Sub-pixel camera shift near tall lava fall must NOT trigger lighting flicker/strobing in Dusk");

            metality_rt_scene_destroy(scene_v1);
        }

        // V2: Protruding cave overhang with back/side lava light (Image 3 geometry)
        //     Asserts ZERO pitch-black interior surrounded by a glowing 2-3 texel border.
        {
            MetalityRtSceneHandle scene_v2 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_v2 != nullptr, "Failed to create Test V2 scene");

            std::vector<uint16_t> b_v2(METALITY_PADDED_VOLUME, 0u);
            // Sealed cave room in section (0,3,0): world x=0..15, y=48..63, z=0..15
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_v2[pad_idx(px, 2, pz)] = 1u;  // floor y=49
                    b_v2[pad_idx(px, 15, pz)] = 1u; // ceiling y=62
                }
            }
            for (int px = 1; px <= 16; ++px) {
                for (int py = 3; py <= 14; ++py) {
                    b_v2[pad_idx(px, py, 2)] = 1u;  // back wall z=1
                }
            }
            // Protruding 2x2 stone overhang block ledge at world x=7..8, y=53..54, z=7 (front face z=8.0, open air on -X/+X/-Y/+Y/+Z)
            for (int wx = 7; wx <= 8; ++wx) {
                for (int wy = 53; wy <= 54; ++wy) {
                    b_v2[pad_idx(wx + 1, wy - 48 + 1, 8)] = 1u;
                }
            }
            // Warm lava source slightly behind the z=8.0 plane & to the left/below: world (x=4, y=51..52, z=6)
            // -> centroid (4.5, 52.0, 6.5), giving ndL ≈ -0.35 on the overhang +Z face (old wrapBounce killer zone!)
            b_v2[pad_idx(5, 51 - 48 + 1, 7)] = 3u;
            b_v2[pad_idx(5, 52 - 48 + 1, 7)] = 3u;

            upload_sec_v(scene_v2, 0, 3, 0, b_v2);

            const float cam_v2x = 7.9f, cam_v2y = 53.8f, cam_v2z = 12.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_v2, cam_v2x, cam_v2y, cam_v2z), "Test V2 TLAS failed");

            const std::vector<TestAabbBox> boxes_v2 = {
                {0.0f, 49.0f, 0.0f, 16.0f, 50.0f, 16.0f, 0.42f, 0.42f, 0.42f, 2}, // floor
                {0.0f, 50.0f, 1.0f, 16.0f, 62.0f,  2.0f, 0.42f, 0.42f, 0.42f, 3}, // back wall
                {4.0f, 51.0f, 6.0f,  5.0f, 53.0f,  7.0f, 0.95f, 0.42f, 0.08f, 4}, // lava source
                {7.0f, 53.0f, 7.0f,  9.0f, 55.0f,  8.0f, 0.46f, 0.46f, 0.46f, 1}, // overhang +Z face (tag 1)
            };
            std::vector<uint16_t> color_v2;
            std::vector<float> depth_v2;
            std::vector<int> tag_v2;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_v2x, cam_v2y, cam_v2z, boxes_v2, color_v2, depth_v2, tag_v2);

            auto eval_v2_overhang = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_v2.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_v2.data(), w * 4u);
                    MetalityWorldFrameUniforms fv2 = make_high_uniforms(cam_v2x, cam_v2y, cam_v2z, 0.0f, -0.75f, -0.66f);
                    fv2.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fv2.prev_view_proj[12] = 999.0f;
                    fv2.user_params[0] = 0.0f;
                    fv2.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_v2, ctex_hdr, dtex, &fv2), "Test V2 execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test V2 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.01f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                uint32_t min_x = w, max_x = 0, min_y = h, max_y = 0;
                for (uint32_t py = 1; py + 1 < h; ++py) {
                    for (uint32_t px = 1; px + 1 < w; ++px) {
                        if (tag_v2[static_cast<size_t>(py) * w + px] == 1) {
                            min_x = std::min(min_x, px); max_x = std::max(max_x, px);
                            min_y = std::min(min_y, py); max_y = std::max(max_y, py);
                        }
                    }
                }
                double edge_sum = 0.0, int_sum = 0.0, left_rim_sum = 0.0, left_adj_sum = 0.0;
                float edge_max = 0.0f, int_min = 1e9f, int_max = 0.0f;
                uint32_t edge_n = 0u, int_n = 0u, left_rim_n = 0u, left_adj_n = 0u;
                // Measure outer convex -X/-Y rim facing the lava (py=0 is bottom in rasterize_aabb_scene)
                for (uint32_t py = min_y + 1u; py + 1u <= max_y; ++py) {
                    for (uint32_t px = min_x + 1u; px + 1u <= max_x; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_v2[pidx] != 1) continue;
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        const bool near_left_or_bottom_rim = (px <= min_x + 4u) || (py <= min_y + 4u);
                        const bool deep_interior = (px >= min_x + 8u && px + 6u <= max_x &&
                                                    py >= min_y + 8u && py + 6u <= max_y);
                        if (near_left_or_bottom_rim) {
                            edge_sum += l;
                            edge_max = std::max(edge_max, l);
                            ++edge_n;
                        } else if (deep_interior) {
                            int_sum += l;
                            int_min = std::min(int_min, l);
                            int_max = std::max(int_max, l);
                            ++int_n;
                        }
                        if (py >= min_y + 8u && py + 6u <= max_y) {
                            if (px <= min_x + 4u) { left_rim_sum += l; ++left_rim_n; }
                            else if (px >= min_x + 8u && px <= min_x + 14u) { left_adj_sum += l; ++left_adj_n; }
                        }
                    }
                }
                const float edge_avg = (edge_n > 0u) ? static_cast<float>(edge_sum / edge_n) : 0.0f;
                const float int_avg  = (int_n  > 0u) ? static_cast<float>(int_sum  / int_n)  : 0.0f;
                const float left_rim_avg = (left_rim_n > 0u) ? static_cast<float>(left_rim_sum / left_rim_n) : 0.0f;
                const float left_adj_avg = (left_adj_n > 0u) ? static_cast<float>(left_adj_sum / left_adj_n) : 0.0f;
                const float left_rim_spike = left_rim_avg - left_adj_avg;
                const float edge_to_int = edge_avg / std::max(int_avg, 0.005f);
                std::printf("[Test V2 OverhangRim %-6s] Edge(avg=%.3f,max=%.3f,n=%u) | "
                            "Interior(avg=%.3f,min=%.3f,max=%.3f,n=%u) | LeftRimSpike=%.4f | Edge/Int=%.2fx\n",
                            label, edge_avg, edge_max, edge_n,
                            int_avg, int_min, int_max, int_n, left_rim_spike, edge_to_int);
                REQUIRE(edge_n >= 80u && int_n >= 200u && left_rim_n >= 40u && left_adj_n >= 80u,
                        "Test V2 must resolve overhang rim and interior pixels");
                if (pk == pack_zenith) {
                    REQUIRE(int_avg >= 0.026f && int_min >= 0.020f,
                            "Back/side-lit cave overhang interior must NOT collapse to pitch black while adjacent cave is lava-lit");
                } else {
                    REQUIRE(int_avg >= 0.007f && int_min >= 0.005f,
                            "Dusk cave overhang interior must stay non-black without bright rim spikes");
                }
                REQUIRE(left_rim_spike < 0.035f && edge_to_int < 1.55f,
                        "Back/side-lit cave overhang must NOT exhibit a glowing 2-3 texel edge rim around a darker interior");
            };
            eval_v2_overhang(pack_dusk, "Dusk");
            eval_v2_overhang(pack_zenith, "Zenith");

            metality_rt_scene_destroy(scene_v2);
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test W1 & W2 (Round 10.7 Bug 1: Dusk Deep-Cave -Y Ceiling &
    //   Far Sunward Caster Sunlight Leak Guard + Narrow Daytime 1-Block-Roof
    //   Quartz Room with Stained-Glass Windows & Open Porch Control)
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_w = palette;
        pal_w.resize(5);
        // Material 3: Quartz Block (tag=12, sub=8 smooth PBR solid)
        for (int f = 0; f < 6; ++f) pal_w[3].face_sprites[f] = 3;
        pal_w[3].layer = METALITY_LAYER_SOLID;
        pal_w[3].is_opaque_full_cube = 1;
        pal_w[3].wave_tag = 12;
        pal_w[3].emissive_level = 8;
        pal_w[3].alpha = 255;
        // Material 4: Red Stained Glass (tag=8, sub=2 translucent)
        for (int f = 0; f < 6; ++f) pal_w[4].face_sprites[f] = 4;
        pal_w[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_w[4].is_opaque_full_cube = 0;
        pal_w[4].wave_tag = 8;
        pal_w[4].emissive_level = 2;
        pal_w[4].alpha = 165;

        std::vector<MetalityPackedQuad> q_s_w(4096), q_c_w(4096), q_t_w(4096);
        MetalityMeshedSectionOutput mout_w{};
        mout_w.solid_quads = q_s_w.data(); mout_w.solid_quad_capacity = 4096;
        mout_w.cutout_quads = q_c_w.data(); mout_w.cutout_quad_capacity = 4096;
        mout_w.translucent_quads = q_t_w.data(); mout_w.translucent_quad_capacity = 4096;

        auto upload_sec_w = [&](MetalityRtSceneHandle sc, int sx, int sy, int sz, const std::vector<uint16_t>& blks) {
            MetalityChunkSectionInput inw{};
            inw.block_material_ids = blks.data();
            inw.packed_light = light.data();
            inw.biome_tint_rgb = tint.data();
            inw.palette_table = pal_w.data();
            inw.palette_size = static_cast<uint32_t>(pal_w.size());
            inw.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&inw, &mout_w), "Test W meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, sc, sx, sy, sz,
                        q_s_w.data(), mout_w.solid_quad_count,
                        q_c_w.data(), mout_w.cutout_quad_count,
                        q_t_w.data(), mout_w.translucent_quad_count),
                    "Test W section upload failed");
        };

        // W1a: Deep underground cave whose ceiling section has ONLY -Y ceiling faces
        // (upper padded layer py=17 is solid stone, culling every +Y face; no surface section above!)
        {
            MetalityRtSceneHandle scene_w1a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w1a != nullptr, "Failed to create Test W1a scene");
            std::vector<uint16_t> b_cave(METALITY_PADDED_VOLUME, 0u);
            for (int px = 0; px < 18; ++px) {
                for (int pz = 0; pz < 18; ++pz) {
                    b_cave[pad_idx(px, 0, pz)] = 1u;
                    b_cave[pad_idx(px, 1, pz)] = 1u;
                    b_cave[pad_idx(px, 2, pz)] = 1u; // floor wy=1 (top y=2.0)
                    for (int py = 10; py < 18; ++py) {
                        b_cave[pad_idx(px, py, pz)] = 1u; // solid rock wy=9..15 + padded py=17 -> ONLY -Y ceiling faces!
                    }
                    if (px <= 1 || px >= 16 || pz <= 1 || pz >= 16) {
                        for (int py = 3; py <= 9; ++py) {
                            b_cave[pad_idx(px, py, pz)] = 1u;
                        }
                    }
                }
            }
            upload_sec_w(scene_w1a, 0, 0, 0, b_cave);

            const float cx = 8.0f, cy = 4.2f, cz = 12.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w1a, cx, cy, cz), "Test W1a TLAS failed");
            const std::vector<TestAabbBox> boxes_w1a = {
                {1.0f, 1.0f, 1.0f, 15.0f, 2.0f, 15.0f, 0.48f, 0.48f, 0.48f, 1}, // cave floor y=2.0
                {1.0f, 2.0f, 0.0f, 15.0f, 9.0f,  1.0f, 0.44f, 0.44f, 0.44f, 2}, // back cave wall z=1.0
                {0.0f, 2.0f, 1.0f,  1.0f, 9.0f, 15.0f, 0.44f, 0.44f, 0.44f, 2}, // left wall
                {15.0f, 2.0f, 1.0f, 16.0f, 9.0f, 15.0f, 0.44f, 0.44f, 0.44f, 2}, // right wall
                {1.0f, 9.0f, 1.0f, 15.0f, 10.0f, 15.0f, 0.44f, 0.44f, 0.44f, 3}, // -Y cave ceiling
            };
            std::vector<uint16_t> col_w1a;
            std::vector<float> dep_w1a;
            std::vector<int> tag_w1a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w1a, col_w1a, dep_w1a, tag_w1a);

            auto eval_w1a = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w1a.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w1a.data(), w * 4u);
                    // Blazing midday sun directly overhead (+Y)
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.14f, 0.96f, -0.24f);
                    fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_w1a, ctex_hdr, dtex, &fu), "Test W1a execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W1a timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.0f, 1.0f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double fl_sum = 0.0;
                float fl_max = 0.0f;
                float fl_max_wx = 0.0f, fl_max_wz = 0.0f;
                uint32_t fl_cnt = 0u, fl_leak_cnt = 0u;
                const float f_w1 = 1.0f / std::tan(1.22f * 0.5f);
                const float aspect_w1 = static_cast<float>(w) / static_cast<float>(h);
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_w1a[pidx] != 1) continue;
                        if (tag_w1a[pidx - 1u] != 1 || tag_w1a[pidx + 1u] != 1 ||
                            tag_w1a[pidx - w] != 1 || tag_w1a[pidx + w] != 1) continue;
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        fl_sum += l;
                        if (l > 0.14f) ++fl_leak_cnt;
                        if (l > fl_max) {
                            fl_max = l;
                            const float t_z = 0.05f / dep_w1a[pidx];
                            const float dx = (((static_cast<float>(px) + 0.5f) / static_cast<float>(w)) * 2.0f - 1.0f) * (aspect_w1 / f_w1);
                            fl_max_wx = cx + t_z * dx;
                            fl_max_wz = cz - t_z;
                        }
                        ++fl_cnt;
                    }
                }
                const float fl_avg = (fl_cnt > 0u) ? static_cast<float>(fl_sum / fl_cnt) : 0.0f;
                std::printf("[Test W1a Cave-YCeil %-6s] Floor(avg=%.3f,max=%.3f@wx=%.2f,wz=%.2f,leak=%u,n=%u)\n",
                            label, fl_avg, fl_max, fl_max_wx, fl_max_wz, fl_leak_cnt, fl_cnt);
                REQUIRE(fl_cnt >= 400u, "Test W1a must resolve cave floor pixels");
                REQUIRE(fl_avg < 0.09f && fl_max < 0.14f,
                        "Deep cave with -Y-only ceiling faces must block 100% of direct midday sunlight (no backface-cull or PCSS wall-void leak)");
            };
            eval_w1a(pack_dusk, "Dusk");
            eval_w1a(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_w1a);
        }

        // W1b: Far sunward caster (>180m along sun ray L, sz_c < -z_cull_rad) relying on MTLDepthClipModeClamp
        {
            MetalityRtSceneHandle scene_w1b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w1b != nullptr, "Failed to create Test W1b scene");
            std::vector<uint16_t> b_floor(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_floor[pad_idx(px, 2, pz)] = 1u; // open ground wy=1 (top y=2.0)
                }
            }
            upload_sec_w(scene_w1b, 0, 0, 0, b_floor);

            const float cx = 8.0f, cy = 4.2f, cz = 12.0f;
            const std::vector<TestAabbBox> boxes_w1b = {
                {0.0f, 1.0f, 0.0f, 16.0f, 2.0f, 16.0f, 0.50f, 0.50f, 0.50f, 1},
            };
            std::vector<uint16_t> col_w1b;
            std::vector<float> dep_w1b;
            std::vector<int> tag_w1b;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w1b, col_w1b, dep_w1b, tag_w1b);

            auto measure_w1b_floor = [&]() -> float {
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w1b, cx, cy, cz), "Test W1b TLAS failed");
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w1b.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w1b.data(), w * 4u);
                // 45-deg sun toward (0, +0.7071, -0.7071)
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.0f, 0.7071f, -0.7071f);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_w1b, ctex_hdr, dtex, &fu), "Test W1b execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W1b timeout");
                const FrameHealthStats st = assert_frame_healthy(
                    rb_hdr_ptr, w, h, "W1b", w / 3u, h / 8u, w / 3u, h / 6u, 0.01f, 0.0f);
                return st.roi_avg_luma;
            };
            const float lit_luma = measure_w1b_floor();

            // Place a solid roof slab 212m away along sun ray L=(0, +0.7071, -0.7071):
            // sec (0, 9, -9) covers wx=[0..15], wy=[144..159], wz=[-144..-129] -> sz_c ≈ -206m < -176m!
            std::vector<uint16_t> b_far_roof(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_far_roof[pad_idx(px, 8, pz)] = 1u;
                    b_far_roof[pad_idx(px, 9, pz)] = 1u;
                }
            }
            upload_sec_w(scene_w1b, 0, 9, -9, b_far_roof);
            upload_sec_w(scene_w1b, 0, 9, -10, b_far_roof);
            const float shd_luma = measure_w1b_floor();
            std::printf("[Test W1b FarSunClamp Dusk ] Sunlit=%.3f | ClampedFarRoof(206m)=%.3f (ratio=%.2fx)\n",
                        lit_luma, shd_luma, lit_luma / std::max(shd_luma, 0.001f));
            REQUIRE(shd_luma < lit_luma * 0.72f,
                    "Far sunward caster (>180m along L) must NOT be CPU-culled before MTLDepthClipModeClamp in Dusk C0");
            metality_rt_scene_destroy(scene_w1b);
        }

        // W2: Daytime narrow (5x4 interior) above-ground 1-block-roof Quartz hallway with
        //     stained-glass windows (Image 1 repro) + open-sided outdoor porch overhang control
        {
            MetalityRtSceneHandle scene_w2 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w2 != nullptr, "Failed to create Test W2 scene");

            // W2a: Sealed narrow 5x4 above-ground quartz room on flat outdoor ground with 2 stained-glass windows on right wall
            std::vector<uint16_t> b_room(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_room[pad_idx(px, 2, pz)] = 1u; // flat outdoor ground wy=49 (top y=50.0)
                }
            }
            // Narrow quartz hallway: wx=[5..11] (interior wx=[6..10] = 5 blocks wide), wy=[49..54] (interior wy=[50..53] = 4 blocks tall), wz=[2..14]
            for (int wx = 5; wx <= 11; ++wx) {
                for (int wz = 2; wz <= 14; ++wz) {
                    b_room[pad_idx(wx + 1, 2, wz + 1)] = 3u; // quartz floor wy=49 (top y=50.0)
                    b_room[pad_idx(wx + 1, 7, wz + 1)] = 3u; // 1-block thick solid quartz roof wy=54 (underside y=54.0, topSolidY=55)
                    for (int wy = 50; wy <= 53; ++wy) {
                        if (wx == 5 || wx == 11 || wz == 2 || wz == 14) {
                            const bool is_win = (wx == 11 && wy >= 50 && wy <= 52 && (wz == 6 || wz == 9));
                            b_room[pad_idx(wx + 1, wy - 48 + 1, wz + 1)] = is_win ? 4u : 3u;
                        }
                    }
                }
            }
            upload_sec_w(scene_w2, 0, 3, 0, b_room);

            const float cx = 8.5f, cy = 51.8f, cz = 12.6f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w2, cx, cy, cz), "Test W2a TLAS failed");

            const std::vector<TestAabbBox> boxes_w2a = {
                {6.0f, 49.0f, 3.0f, 11.0f, 50.0f, 14.0f, 0.85f, 0.85f, 0.85f, 1}, // quartz floor y=50.0
                {5.0f, 50.0f, 3.0f,  6.0f, 54.0f, 14.0f, 0.85f, 0.85f, 0.85f, 2}, // shaded left quartz wall x=6.0
                {6.0f, 54.0f, 3.0f, 11.0f, 55.0f, 14.0f, 0.85f, 0.85f, 0.85f, 3}, // 1-block roof ceiling y=54.0
                {6.0f, 50.0f, 2.0f, 11.0f, 54.0f,  3.0f, 0.85f, 0.85f, 0.85f, 4}, // shaded back quartz wall z=3.0
                {11.0f, 50.0f, 3.0f, 12.0f, 54.0f, 14.0f, 0.85f, 0.85f, 0.85f, 5}, // right quartz wall x=11.0
            };
            std::vector<uint16_t> col_w2a;
            std::vector<float> dep_w2a;
            std::vector<int> tag_w2a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w2a, col_w2a, dep_w2a, tag_w2a);

            const float f_w2 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect_w2 = static_cast<float>(w) / static_cast<float>(h);

            auto eval_w2a = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 2; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w2a.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w2a.data(), w * 4u);
                    // Daytime sun from +X/+Y shining through the right-wall red stained-glass windows onto the floor
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.72f, 0.68f, -0.14f);
                    fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_w2, ctex_hdr, dtex, &fu), "Test W2a execute failed");
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W2a timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.0f, 1.0f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double lw_sum = 0.0, cl_sum = 0.0, bw_sum = 0.0, edge_sum = 0.0, beam_l_sum = 0.0, beam_r_sum = 0.0, beam_b_sum = 0.0;
                uint32_t lw_n = 0u, cl_n = 0u, bw_n = 0u, edge_n = 0u, beam_n = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        const int tg = tag_w2a[pidx];
                        if (tg < 1 || tg > 4) continue;
                        if (tag_w2a[pidx - 1u] != tg || tag_w2a[pidx + 1u] != tg ||
                            tag_w2a[pidx - w] != tg || tag_w2a[pidx + w] != tg) continue;
                        const float r = decode_fp16(p16[pidx * 4u]);
                        const float g = decode_fp16(p16[pidx * 4u + 1u]);
                        const float b = decode_fp16(p16[pidx * 4u + 2u]);
                        const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        if (tg == 2) { lw_sum += l; ++lw_n; }
                        else if (tg == 3) { cl_sum += l; ++cl_n; }
                        else if (tg == 4) { bw_sum += l; ++bw_n; }
                        else if (tg == 1 && dep_w2a[pidx] > 0.0f) {
                            const float t_z = 0.05f / dep_w2a[pidx];
                            const float dx = (((static_cast<float>(px) + 0.5f) / static_cast<float>(w)) * 2.0f - 1.0f) * (aspect_w2 / f_w2);
                            const float wx = cx + t_z * dx;
                            const float wz = cz - t_z;
                            // Shaded floor edge within 1.5m of left exterior wall (away from window sunbeams)
                            if (wx < 7.5f && wz < 5.5f) {
                                edge_sum += l; ++edge_n;
                            }
                            // Crimson stained-glass sunbeam hitting floor opposite wz=9 window
                            if (wx >= 8.2f && wx <= 10.6f && wz >= 8.8f && wz <= 9.9f && r > b * 1.12f) {
                                beam_l_sum += l; beam_r_sum += r; beam_b_sum += b; ++beam_n;
                            }
                        }
                    }
                }
                const float lw_avg = (lw_n > 0u) ? static_cast<float>(lw_sum / lw_n) : 0.0f;
                const float cl_avg = (cl_n > 0u) ? static_cast<float>(cl_sum / cl_n) : 0.0f;
                const float bw_avg = (bw_n > 0u) ? static_cast<float>(bw_sum / bw_n) : 0.0f;
                const float edge_avg = (edge_n > 0u) ? static_cast<float>(edge_sum / edge_n) : 0.0f;
                const float beam_l = (beam_n > 0u) ? static_cast<float>(beam_l_sum / beam_n) : 0.0f;
                const float beam_r = (beam_n > 0u) ? static_cast<float>(beam_r_sum / beam_n) : 0.0f;
                const float beam_b = (beam_n > 0u) ? static_cast<float>(beam_b_sum / beam_n) : 0.0f;
                std::printf("[Test W2a QuartzRoom %-6s] LeftWall=%.3f(n=%u) | Ceil=%.3f(n=%u) | BackWall=%.3f(n=%u) | FloorEdge=%.3f(n=%u) | Beam(L=%.3f,R=%.3f,B=%.3f,n=%u)\n",
                            label, lw_avg, lw_n, cl_avg, cl_n, bw_avg, bw_n, edge_avg, edge_n, beam_l, beam_r, beam_b, beam_n);
                REQUIRE(lw_n >= 200u && cl_n >= 200u && bw_n >= 200u && edge_n >= 40u,
                        "Test W2a must resolve quartz walls, 1-block ceiling, and floor edge");
                REQUIRE(lw_avg < 0.22f && cl_avg < 0.22f && bw_avg < 0.22f && edge_avg < 0.22f,
                        "Daytime narrow 1-block-roof quartz room walls, ceiling & floor edges must stay dark (no 2D heightmap sky leak)");
                if (pk != pack_dusk) {
                    REQUIRE(beam_n >= 30u && beam_l > edge_avg + 0.08f && beam_r > beam_b * 1.20f,
                            "Stained-glass sunbeam on quartz room floor must remain bright and vividly tinted");
                }
            };
            eval_w2a(pack_dusk, "Dusk");
            eval_w2a(pack_zenith, "Zenith");

            // W2b: Open-sided outdoor porch overhang control (same 1-block roof wy=54, NO side/front walls)
            std::vector<uint16_t> b_porch(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_porch[pad_idx(px, 2, pz)] = 1u; // open outdoor ground wy=49
                }
            }
            for (int wx = 5; wx <= 11; ++wx) {
                for (int wz = 2; wz <= 14; ++wz) {
                    b_porch[pad_idx(wx + 1, 7, wz + 1)] = 3u; // open-sided 1-block porch roof wy=54
                    if (wz == 2) {
                        for (int wy = 50; wy <= 53; ++wy) {
                            b_porch[pad_idx(wx + 1, wy - 48 + 1, wz + 1)] = 3u; // back house wall only
                        }
                    }
                }
            }
            upload_sec_w(scene_w2, 0, 3, 0, b_porch);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w2, cx, cy, cz), "Test W2b TLAS failed");
            const std::vector<TestAabbBox> boxes_w2b = {
                {0.0f, 49.0f, 0.0f, 16.0f, 50.0f, 16.0f, 0.65f, 0.65f, 0.65f, 1}, // porch floor y=50.0
                {5.0f, 50.0f, 2.0f, 12.0f, 54.0f,  3.0f, 0.65f, 0.65f, 0.65f, 2}, // back wall
                {5.0f, 54.0f, 2.0f, 12.0f, 55.0f, 15.0f, 0.65f, 0.65f, 0.65f, 3}, // porch roof
            };
            std::vector<uint16_t> col_w2b;
            std::vector<float> dep_w2b;
            std::vector<int> tag_w2b;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w2b, col_w2b, dep_w2b, tag_w2b);
            {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w2b.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w2b.data(), w * 4u);
                // High midday sun so porch floor directly under roof is shaded from direct sun, lit by side open sky!
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.08f, 0.98f, -0.16f);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_w2, ctex_hdr, dtex, &fu), "Test W2b execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W2b timeout");
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double porch_sum = 0.0;
                uint32_t porch_n = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = w / 3u; px < (w * 2u) / 3u; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_w2b[pidx] != 1) continue;
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        porch_sum += l;
                        ++porch_n;
                    }
                }
                const float porch_avg = (porch_n > 0u) ? static_cast<float>(porch_sum / porch_n) : 0.0f;
                std::printf("[Test W2b OpenPorch Dusk  ] ShadedPorchFloor=%.3f(n=%u)\n", porch_avg, porch_n);
                REQUIRE(porch_n >= 200u && porch_avg >= 0.14f,
                        "Open-sided outdoor porch overhang must retain natural side-sky daylight (not crush to sealed-room black)");
            }
            metality_rt_scene_destroy(scene_w2);
        }

        // W3: Dusk Point-Light Flat-Floor Radial Monotonicity (Glow Lichen & Torch — ZERO Circular Ring / Trench!)
        //     Reproduces Round 10.7 Image 3 (glow lichen ndL=0.12 circle at r≈4.14m) & Image 4 (torch falloff at r≈4.55m).
        {
            MetalityRtSceneHandle scene_w3 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w3 != nullptr, "Failed to create Test W3 scene");
            std::vector<uint16_t> b_w3(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_w3[pad_idx(px, 2, pz)] = 1u;  // cave floor wy=49 (top y=50.0)
                    b_w3[pad_idx(px, 15, pz)] = 1u; // sealed cave roof wy=62
                }
            }
            for (int px = 1; px <= 16; ++px) {
                for (int py = 3; py <= 14; ++py) {
                    b_w3[pad_idx(px, py, 1)] = 1u;  // back wall wz=0
                    b_w3[pad_idx(px, py, 16)] = 1u; // rear wall wz=15
                }
            }
            upload_sec_w(scene_w3, 0, 3, 0, b_w3);

            const float cx = 8.0f, cy = 53.8f, cz = 13.0f;
            const std::vector<TestAabbBox> boxes_w3 = {
                {0.0f, 49.0f, 0.0f, 16.0f, 50.0f, 16.0f, 0.34f, 0.34f, 0.36f, 1}, // dark deepslate cave floor y=50.0
                {0.0f, 50.0f, 0.0f, 16.0f, 62.0f,  1.0f, 0.34f, 0.34f, 0.36f, 2}, // back wall
                {0.0f, 62.0f, 0.0f, 16.0f, 63.0f, 16.0f, 0.34f, 0.34f, 0.36f, 3}, // ceiling
            };
            std::vector<uint16_t> col_w3;
            std::vector<float> dep_w3;
            std::vector<int> tag_w3;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w3, col_w3, dep_w3, tag_w3);

            const float f_w3 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect_w3 = static_cast<float>(w) / static_cast<float>(h);

            auto eval_w3_radial = [&](const char* case_name, float lx, float ly, float lz,
                                      float pwr, float lr, float lg, float lb, float lrad,
                                      float min_mid_luma) {
                const float dl[8] = {lx, ly, lz, pwr, lr, lg, lb, lrad};
                metality_rt_scene_set_dynamic_lights(scene_w3, dl, 1u);
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w3, cx, cy, cz), "Test W3 TLAS failed");

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w3.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w3.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.0f, -0.75f, -0.66f);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_w3, ctex_hdr, dtex, &fu), "Test W3 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W3 timeout");
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, case_name, w / 4u, h / 8u, w / 2u, h / 3u, 0.005f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                // 0.5m radial bins from r=0.5m to r=7.5m (bins 1..14, directly spanning ndL=0.12 @ r≈4.1..4.6m)
                double bin_sum[16] = {};
                uint32_t bin_cnt[16] = {};
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_w3[pidx] != 1 || dep_w3[pidx] <= 0.0f) continue;
                        if (tag_w3[pidx - 1u] != 1 || tag_w3[pidx + 1u] != 1 ||
                            tag_w3[pidx - w] != 1 || tag_w3[pidx + w] != 1) continue;
                        const float t_z = 0.05f / dep_w3[pidx];
                        const float dx = (((static_cast<float>(px) + 0.5f) / static_cast<float>(w)) * 2.0f - 1.0f) * (aspect_w3 / f_w3);
                        const float wx = cx + t_z * dx;
                        const float wz = cz - t_z;
                        const float rad_h = std::hypot(wx - lx, wz - lz);
                        const int b = static_cast<int>(rad_h * 2.0f);
                        if (b >= 1 && b <= 14) {
                            const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                            0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                            0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                            bin_sum[b] += l;
                            ++bin_cnt[b];
                        }
                    }
                }
                float bin_avg[16] = {};
                float max_up_jump = 0.0f;
                int worst_bin = -1;
                uint32_t valid_bins = 0u;
                for (int b = 1; b <= 14; ++b) {
                    if (bin_cnt[b] >= 15u) {
                        bin_avg[b] = static_cast<float>(bin_sum[b] / bin_cnt[b]);
                        ++valid_bins;
                    }
                }
                for (int b = 1; b < 14; ++b) {
                    if (bin_cnt[b] >= 15u && bin_cnt[b + 1] >= 15u) {
                        const float diff = bin_avg[b + 1] - bin_avg[b];
                        if (diff > max_up_jump) {
                            max_up_jump = diff;
                            worst_bin = b;
                        }
                    }
                }
                std::printf("[Test W3 RadialMono %-10s] r1.0=%.3f r2.5=%.3f r3.5=%.3f r4.0=%.3f r4.5=%.3f r5.0=%.3f r6.5=%.3f | MaxUpJump=%.5f@b%d (bins=%u)\n",
                            case_name, bin_avg[2], bin_avg[5], bin_avg[7], bin_avg[8], bin_avg[9], bin_avg[10], bin_avg[13],
                            max_up_jump, worst_bin, valid_bins);
                REQUIRE(valid_bins >= 12u, "Test W3 must resolve radial floor bins across r=0.5..7.5m");
                REQUIRE(bin_avg[2] > bin_avg[7] && bin_avg[7] > bin_avg[13],
                        "Point-light radial profile on flat cave floor must decay cleanly with distance");
                REQUIRE(max_up_jump < 0.004f,
                        "Point light on flat cave floor must NEVER exhibit a circular dark trench / upward step ring (ndL=0.12 cliff)");
                REQUIRE(bin_avg[7] >= min_mid_luma,
                        "Point-light mid-range (r=3.5m) must remain warmly lit instead of crashing into a dark muddy moat");
            };

            eval_w3_radial("GlowLichen", 4.5f, 50.50f, 6.5f,  5.71f, 0.625f, 1.000f, 0.772f, 0.28f, 0.045f);
            eval_w3_radial("TorchFloor", 4.5f, 50.55f, 6.5f, 14.57f, 1.000f, 0.520f, 0.140f, 0.28f, 0.095f);
            metality_rt_scene_destroy(scene_w3);
        }

        // W4: Dusk 1-Block Cave Pillar Soft Shadow Penumbra Gradient Width & Zero-Flicker Stability (Image 4 repro)
        {
            MetalityRtSceneHandle scene_w4 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w4 != nullptr, "Failed to create Test W4 scene");
            std::vector<uint16_t> b_w4(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_w4[pad_idx(px, 2, pz)] = 1u;  // floor wy=49 (top y=50.0)
                    b_w4[pad_idx(px, 15, pz)] = 1u; // sealed cave roof wy=62
                }
            }
            for (int px = 1; px <= 16; ++px) {
                for (int py = 3; py <= 14; ++py) {
                    b_w4[pad_idx(px, py, 1)] = 1u;  // back wall wz=0
                    b_w4[pad_idx(px, py, 16)] = 1u; // front wall wz=15 (blocks moonlight)
                }
            }
            for (int pz = 1; pz <= 16; ++pz) {
                for (int py = 3; py <= 14; ++py) {
                    b_w4[pad_idx(1, py, pz)] = 1u;  // left wall wx=0
                    b_w4[pad_idx(16, py, pz)] = 1u; // right wall wx=15
                }
            }
            // 1-block solid stone shadow caster at world (wx=7, wy=50, wz=6) -> pad(8, 3, 7)
            b_w4[pad_idx(8, 3, 7)] = 1u;
            upload_sec_w(scene_w4, 0, 3, 0, b_w4);

            // Warm torch on floor left of the 1-block caster at (5.2, 50.55, 6.5)
            const float torch_w4[8] = {5.2f, 50.55f, 6.5f, 14.57f, 1.000f, 0.520f, 0.140f, 0.28f};
            metality_rt_scene_set_dynamic_lights(scene_w4, torch_w4, 1u);

            const float cx = 9.5f, cy = 53.0f, cz = 14.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w4, cx, cy, cz), "Test W4 TLAS failed");

            const std::vector<TestAabbBox> boxes_w4 = {
                {1.0f, 49.0f, 1.0f, 15.0f, 50.0f, 15.0f, 0.44f, 0.44f, 0.44f, 1}, // cave floor y=50.0
                {1.0f, 50.0f, 0.0f, 15.0f, 62.0f,  1.0f, 0.44f, 0.44f, 0.44f, 2}, // back wall
                {7.0f, 50.0f, 6.0f,  8.0f, 51.0f,  7.0f, 0.44f, 0.44f, 0.44f, 3}, // 1-block stone caster
            };
            const float f_w4 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect_w4 = static_cast<float>(w) / static_cast<float>(h);

            auto run_w4_pose = [&](float camx, float camy, float camz, int fidx,
                                   float& umbra_avg, float& lit_avg, float& pen_avg,
                                   uint32_t& pen_mid_cnt, uint32_t& umbra_n, uint32_t& lit_n, uint32_t& pen_n) {
                std::vector<uint16_t> col;
                std::vector<float> dep;
                std::vector<int> tag;
                rasterize_aabb_scene(w, h, 1.22f, 0.05f, camx, camy, camz, boxes_w4, col, dep, tag);

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep.data(), w * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(camx, camy, camz, 0.0f, -0.75f, -0.66f);
                fu.cam_world_pos[3] = static_cast<float>(fidx);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_w4, ctex_hdr, dtex, &fu), "Test W4 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W4 timeout");
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, "W4", w / 4u, h / 8u, w / 2u, h / 3u, 0.005f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double u_sum = 0.0, l_sum = 0.0, p_sum = 0.0;
                umbra_n = 0u; lit_n = 0u; pen_n = 0u; pen_mid_cnt = 0u;
                std::vector<float> pen_vals;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag[pidx] != 1 || dep[pidx] <= 0.0f) continue;
                        if (tag[pidx - 1u] != 1 || tag[pidx + 1u] != 1 ||
                            tag[pidx - w] != 1 || tag[pidx + w] != 1) continue;
                        const float t_z = 0.05f / dep[pidx];
                        const float dx = (((static_cast<float>(px) + 0.5f) / static_cast<float>(w)) * 2.0f - 1.0f) * (aspect_w4 / f_w4);
                        const float wx = camx + t_z * dx;
                        const float wz = camz - t_z;
                        if (wx < 8.8f || wx > 10.6f) continue;
                        const float l = 0.2126f * decode_fp16(p16[pidx * 4u]) +
                                        0.7152f * decode_fp16(p16[pidx * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[pidx * 4u + 2u]);
                        if (wz >= 6.1f && wz <= 6.8f) {
                            u_sum += l; ++umbra_n;
                        } else if (wz >= 8.8f && wz <= 9.8f) {
                            l_sum += l; ++lit_n;
                        } else if (wz >= 7.0f && wz <= 8.6f) {
                            p_sum += l; ++pen_n;
                            pen_vals.push_back(l);
                        }
                    }
                }
                umbra_avg = (umbra_n > 0u) ? static_cast<float>(u_sum / umbra_n) : 0.0f;
                lit_avg   = (lit_n   > 0u) ? static_cast<float>(l_sum / lit_n)   : 0.0f;
                pen_avg   = (pen_n   > 0u) ? static_cast<float>(p_sum / pen_n)   : 0.0f;
                const float span = std::max(lit_avg - umbra_avg, 0.001f);
                const float lo = umbra_avg + 0.20f * span;
                const float hi = umbra_avg + 0.80f * span;
                for (float v : pen_vals) {
                    if (v >= lo && v <= hi) ++pen_mid_cnt;
                }
            };

            float u1 = 0, l1 = 0, p1 = 0, u2 = 0, l2 = 0, p2 = 0;
            uint32_t pm1 = 0, un1 = 0, ln1 = 0, pn1 = 0, pm2 = 0, un2 = 0, ln2 = 0, pn2 = 0;
            run_w4_pose(cx, cy, cz, 1, u1, l1, p1, pm1, un1, ln1, pn1);
            run_w4_pose(cx + 0.04f, cy + 0.02f, cz, 2, u2, l2, p2, pm2, un2, ln2, pn2);
            const float pen_subpx_delta = std::fabs(p2 - p1);
            const float pen_mid_ratio = (pn1 > 0u) ? (static_cast<float>(pm1) / static_cast<float>(pn1)) : 0.0f;
            std::printf("[Test W4 SoftPenumbra Dusk ] Umbra=%.3f(n=%u) | Lit=%.3f(n=%u) | PenMid=%u/%u(%.1f%%) | SubPxDelta=%.5f\n",
                        u1, un1, l1, ln1, pm1, pn1, pen_mid_ratio * 100.0f, pen_subpx_delta);
            REQUIRE(un1 >= 40u && ln1 >= 60u && pn1 >= 80u, "Test W4 must resolve umbra, lit, and penumbra floor regions");
            REQUIRE(l1 > 0.05f && u1 > 0.02f, "Dusk radial point light must provide smooth non-black floor illumination");
            REQUIRE(pen_subpx_delta < 0.008f,
                    "Dusk stylized radial point lighting must remain flicker-free under sub-pixel camera jitter");
            metality_rt_scene_destroy(scene_w4);
        }

        // W5: Celestial & Sky-Driven Time-of-Day Spectral Lighting (Noon vs Sunset vs Moonlit Night)
        {
            MetalityRtSceneHandle scene_w5 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_w5 != nullptr, "Failed to create Test W5 scene");
            std::vector<uint16_t> b_w5(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_w5[pad_idx(px, 2, pz)] = 1u;
                }
            }
            upload_sec_w(scene_w5, 0, 0, 0, b_w5);

            const float cx = 8.0f, cy = 4.2f, cz = 12.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_w5, cx, cy, cz), "Test W5 TLAS failed");
            const std::vector<TestAabbBox> boxes_w5 = {
                {0.0f, 1.0f, 0.0f, 16.0f, 2.0f, 16.0f, 0.62f, 0.62f, 0.62f, 1},
            };
            std::vector<uint16_t> col_w5;
            std::vector<float> dep_w5;
            std::vector<int> tag_w5;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx, cy, cz, boxes_w5, col_w5, dep_w5, tag_w5);

            auto eval_w5 = [&](MetalityPackHandle pack, const char* pack_name) {
                auto measure_time = [&](const char* phase_tag, float sx, float sy, float sz,
                                        float sr_r, float sr_g, float sr_b, float sr_a,
                                        float sky_r, float sky_g, float sky_b, float moon_vis) -> FrameHealthStats {
                    const float len = std::sqrt(sx * sx + sy * sy + sz * sz);
                    const float nsx = sx / len, nsy = sy / len, nsz = sz / len;
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, nsx, nsy, nsz);
                    fu.moon_world_dir[0] = -nsx;
                    fu.moon_world_dir[1] = -nsy;
                    fu.moon_world_dir[2] = -nsz;
                    fu.moon_world_dir[3] = 0.0f; // Full moon (index 0)
                    fu.sunrise_color[0] = sr_r;
                    fu.sunrise_color[1] = sr_g;
                    fu.sunrise_color[2] = sr_b;
                    fu.sunrise_color[3] = sr_a;
                    fu.sky_color[0] = sky_r;
                    fu.sky_color[1] = sky_g;
                    fu.sky_color[2] = sky_b;
                    fu.sky_color[3] = moon_vis;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;

                    // Run 3 quick frames so Zenith's temporal reprojection settles cleanly into each time-of-day state
                    for (int rep = 0; rep < 3; ++rep) {
                        fu.cam_world_pos[3] = static_cast<float>(rep);
                        const uint64_t fid = metality_begin_frame(ctx);
                        metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_w5.data(), w * 8u);
                        metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_w5.data(), w * 4u);
                        REQUIRE(metality_pack_execute(ctx, pack, scene_w5, ctex_hdr, dtex, &fu), "Test W5 execute failed");
                        if (rep == 2) {
                            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                        }
                        metality_end_frame(ctx, false);
                        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test W5 timeout");
                    }
                    return assert_frame_healthy(rb_hdr_ptr, w, h, phase_tag, w / 3u, h / 8u, w / 3u, h / 6u, 0.002f, 0.0f);
                };

                const FrameHealthStats st_noon  = measure_time("W5_Noon",   0.25f,  0.82f, -0.50f, 0.00f, 0.00f, 0.00f, 0.00f, 0.50f, 0.72f, 1.00f, 0.0f);
                const FrameHealthStats st_set   = measure_time("W5_Sunset", 0.88f,  0.13f, -0.45f, 0.95f, 0.42f, 0.12f, 0.85f, 0.55f, 0.48f, 0.52f, 0.0f);
                const FrameHealthStats st_night = measure_time("W5_Night", -0.30f, -0.78f,  0.55f, 0.00f, 0.00f, 0.00f, 0.00f, 0.02f, 0.03f, 0.06f, 0.9f);

                const float noon_rb = st_noon.roi_avg_r / std::max(st_noon.roi_avg_b, 0.01f);
                const float set_rb  = st_set.roi_avg_r  / std::max(st_set.roi_avg_b,  0.01f);
                const float noon_br = st_noon.roi_avg_b / std::max(st_noon.roi_avg_r, 0.01f);
                const float night_br = st_night.roi_avg_b / std::max(st_night.roi_avg_r, 0.01f);

                std::printf("[Test W5 Spectral %-6s] Noon=(%.3f,%.3f,%.3f R/B=%.2f) | Sunset=(%.3f,%.3f,%.3f R/B=%.2f) | Night=(%.3f,%.3f,%.3f B/R=%.2f)\n",
                            pack_name,
                            st_noon.roi_avg_r, st_noon.roi_avg_g, st_noon.roi_avg_b, noon_rb,
                            st_set.roi_avg_r, st_set.roi_avg_g, st_set.roi_avg_b, set_rb,
                            st_night.roi_avg_r, st_night.roi_avg_g, st_night.roi_avg_b, night_br);

                REQUIRE(st_noon.roi_avg_luma > st_night.roi_avg_luma * 2.5f,
                        "Noon sunlit terrace must be markedly brighter than moonlit night");
                REQUIRE(set_rb > noon_rb * 1.30f && st_set.roi_avg_r > st_set.roi_avg_g && st_set.roi_avg_g > st_set.roi_avg_b,
                        "Sunset sunlit terrain must shift strongly warm orange relative to noon");
                REQUIRE(night_br > noon_br * 1.15f && st_night.roi_avg_b > st_night.roi_avg_r,
                        "Moonlit night terrain must shift cooler silvery-blue relative to noon");
            };
            eval_w5(pack_dusk, "Dusk");
            eval_w5(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_w5);
        }

        // X1: Indoor Doorway vs 1-Block Outdoor Atmospheric Continuity & Non-Milky Mid-Range Contrast
        {
            MetalityRtSceneHandle scene_x1 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x1 != nullptr, "Failed to create Test X1 scene");

            // (0, 4, 0): doorway overhang roof at wy=68..69 over z=12..15 (x=0..15)
            std::vector<uint16_t> b_door(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 13; pz <= 16; ++pz) {
                    b_door[pad_idx(px, 5, pz)] = 1u; // wy=68
                    b_door[pad_idx(px, 6, pz)] = 1u; // wy=69
                }
            }
            upload_sec_w(scene_x1, 0, 4, 0, b_door);

            // (sx=-1..1, 4, -4): distant building at wz=-51 (front face z=-50.0) with roof overhang wy=74..75 over wz=-51..-49
            std::vector<uint16_t> b_bldg(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int py = 1; py <= 10; ++py) {
                    b_bldg[pad_idx(px, py, 14)] = 1u; // wy=64..73 at wz=-51
                }
                for (int pz = 14; pz <= 16; ++pz) {
                    b_bldg[pad_idx(px, 11, pz)] = 1u; // wy=74 overhang
                    b_bldg[pad_idx(px, 12, pz)] = 1u; // wy=75 overhang
                }
            }
            upload_sec_w(scene_x1, -1, 4, -4, b_bldg);
            upload_sec_w(scene_x1,  0, 4, -4, b_bldg);
            upload_sec_w(scene_x1,  1, 4, -4, b_bldg);

            const std::vector<TestAabbBox> boxes_x1 = {
                {-16.0f, 65.5f, -51.0f, 32.0f, 73.5f, -50.0f, 0.76f, 0.42f, 0.10f, 10}, // distant orange facade
                {-16.0f, 58.0f, -51.0f, 32.0f, 65.5f, -50.0f, 0.12f, 0.08f, 0.05f, 11}, // distant dark timber wall
                {-16.0f, 73.5f, -51.0f, 32.0f, 75.5f, -49.0f, 0.65f, 0.20f, 0.20f, 12}, // building overhang roof
                {  0.0f, 68.0f,  12.0f, 16.0f, 70.0f,  16.0f, 0.35f, 0.25f, 0.18f, 13}, // camera doorway roof
            };

            struct RoiRgbStats { float r, g, b, luma; uint32_t cnt; };
            auto measure_x1 = [&](MetalityPackHandle pack, float cam_x, float cam_y, float cam_z,
                                  const std::vector<int>& tags, const std::vector<uint16_t>& col_buf, const std::vector<float>& dep_buf,
                                  RoiRgbStats& out_orange, RoiRgbStats& out_dark) {
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x1, cam_x, cam_y, cam_z), "Test X1 TLAS failed");
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cam_x, cam_y, cam_z, 0.22f, 0.65f, -0.72f);
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.lighting_params[3] = 0.92f; // ATMOS_HAZE=0.92
                    fu.user_params[1] = 1.28f;     // GODRAY_STRENGTH=1.28
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_buf.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_buf.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pack, scene_x1, ctex_hdr, dtex, &fu), "Test X1 execute failed");
                    if (rep == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X1 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, "X1", w / 4u, h / 4u, w / 2u, h / 2u, 0.01f, 1.0f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto accum_tag = [&](int target_tag) -> RoiRgbStats {
                    double sr = 0.0, sg = 0.0, sb = 0.0, sl = 0.0;
                    uint32_t cnt = 0u;
                    for (uint32_t py = 2; py + 2 < h; ++py) {
                        for (uint32_t px = 2; px + 2 < w; ++px) {
                            const size_t pidx = static_cast<size_t>(py) * w + px;
                            if (tags[pidx] != target_tag) continue;
                            if (tags[pidx - 1u] != target_tag || tags[pidx + 1u] != target_tag ||
                                tags[pidx - w] != target_tag || tags[pidx + w] != target_tag) continue;
                            const float r = decode_fp16(p16[pidx * 4u + 0u]);
                            const float g = decode_fp16(p16[pidx * 4u + 1u]);
                            const float b = decode_fp16(p16[pidx * 4u + 2u]);
                            sr += r; sg += g; sb += b;
                            sl += 0.2126f * r + 0.7152f * g + 0.0722f * b;
                            ++cnt;
                        }
                    }
                    const float inv = (cnt > 0u) ? (1.0f / static_cast<float>(cnt)) : 0.0f;
                    return {static_cast<float>(sr) * inv, static_cast<float>(sg) * inv,
                            static_cast<float>(sb) * inv, static_cast<float>(sl) * inv, cnt};
                };
                out_orange = accum_tag(10);
                out_dark   = accum_tag(11);
            };

            std::vector<uint16_t> col_in, col_out;
            std::vector<float> dep_in, dep_out;
            std::vector<int> tag_in, tag_out;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, 8.0f, 65.6f, 13.5f, boxes_x1, col_in, dep_in, tag_in);
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, 8.0f, 65.6f, 11.5f, boxes_x1, col_out, dep_out, tag_out);

            auto eval_x1_pack = [&](MetalityPackHandle pack, const char* pack_name) {
                RoiRgbStats in_orange{}, in_dark{}, out_orange{}, out_dark{};
                measure_x1(pack, 8.0f, 65.6f, 13.5f, tag_in,  col_in,  dep_in,  in_orange,  in_dark);
                measure_x1(pack, 8.0f, 65.6f, 11.5f, tag_out, col_out, dep_out, out_orange, out_dark);
                const float d_orange_luma = std::fabs(out_orange.luma - in_orange.luma);
                const float d_orange_b    = std::fabs(out_orange.b - in_orange.b);
                const float d_dark_b      = std::fabs(out_dark.b - in_dark.b);
                std::printf("[Test X1 Doorway %-6s] Orange In=(%.3f,%.3f,%.3f,n=%u) Out=(%.3f,%.3f,%.3f,n=%u) dL=%.4f dB=%.4f | Dark Out=(%.3f,%.3f,%.3f,n=%u) dB=%.4f\n",
                            pack_name,
                            in_orange.r, in_orange.g, in_orange.b, in_orange.cnt,
                            out_orange.r, out_orange.g, out_orange.b, out_orange.cnt, d_orange_luma, d_orange_b,
                            out_dark.r, out_dark.g, out_dark.b, out_dark.cnt, d_dark_b);
                REQUIRE(in_orange.cnt >= 40u && out_orange.cnt >= 40u && in_dark.cnt >= 40u && out_dark.cnt >= 40u,
                        "Test X1 must resolve distant orange and dark building ROIs");
                REQUIRE(d_orange_luma < 0.030f && d_orange_b < 0.030f && d_dark_b < 0.030f,
                        "Stepping 1 block out of doorway must NOT cause an abrupt white-filter pop");
                REQUIRE(out_orange.r > out_orange.b + 0.115f && out_dark.b < 0.18f,
                        "62m outdoor facade must stay richly saturated and non-milky under midday AgX");
            };
            eval_x1_pack(pack_dusk, "Dusk");
            eval_x1_pack(pack_zenith, "Zenith");

            // Companion deep-tunnel check: continuous wy=68 roof spanning z=-50..15 must keep cave wall haze-free
            std::vector<uint16_t> b_tunnel(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_tunnel[pad_idx(px, 5, pz)] = 1u; // wy=68 roof
                }
            }
            upload_sec_w(scene_x1, 0, 4,  0, b_tunnel);
            upload_sec_w(scene_x1, 0, 4, -1, b_tunnel);
            upload_sec_w(scene_x1, 0, 4, -2, b_tunnel);
            upload_sec_w(scene_x1, 0, 4, -3, b_tunnel);
            for (const auto& [pack, pack_name] : std::vector<std::pair<MetalityPackHandle, const char*>>{{pack_dusk, "Dusk"}, {pack_zenith, "Zenith"}}) {
                RoiRgbStats c_orange{}, c_dark{};
                measure_x1(pack, 8.0f, 65.6f, 13.5f, tag_in, col_in, dep_in, c_orange, c_dark);
                std::printf("[Test X1 Cave    %-6s] CaveDark=(%.3f,%.3f,%.3f,n=%u)\n",
                            pack_name, c_dark.r, c_dark.g, c_dark.b, c_dark.cnt);
                REQUIRE(c_dark.b < 0.12f, "Deep covered corridor must remain free of outdoor sky-fog leak");
            }
            metality_rt_scene_destroy(scene_x1);
        }

        // X2: 32x32 Screen-Tile Continuity on Planter Edge Under 16 Closer Occluded Multi-Room Lights (Dusk & Zenith)
        {
            MetalityRtSceneHandle scene_x2 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x2 != nullptr, "Failed to create Test X2 scene");

            // Sealed indoor room (wy=63 floor, wy=73 ceiling), planter front face at z=6.0,
            // side partition wall at x=12..13 blocking 16 neighbor-room lights, and 1 overhead bounce lamp at y=69.5, z=4.2
            std::vector<uint16_t> b_x2(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_x2[pad_idx(px, 10, pz)] = 1u; // sealed ceiling wy=73
                    b_x2[pad_idx(px, 16, pz)] = 1u;
                }
            }
            for (int py = 1; py <= 9; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    b_x2[pad_idx(px, py, 1)] = 1u; // back wall wz=0
                }
                for (int pz = 1; pz <= 16; ++pz) {
                    b_x2[pad_idx(13, py, pz)] = 1u; // partition wall wx=12..13 occluding right neighbor-room lights
                }
            }
            for (int px = 2; px <= 12; ++px) {
                const int top_py = (px <= 7) ? 3 : 2; // stepped planter edge straddling 32px tile boundary py=64
                for (int py = 1; py <= top_py; ++py) {
                    for (int pz = 5; pz <= 6; ++pz) {
                        b_x2[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }
            upload_sec_w(scene_x2, 0, 4, 0, b_x2);

            std::vector<float> lights_x2;
            lights_x2.reserve(18u * 8u);
            // 16 closer occluded front-facing neighbor-room lights (wx=14.5..15.5, wz=7.0..10.0)
            for (uint32_t i = 0u; i < 16u; ++i) {
                lights_x2.push_back(14.5f + 0.25f * static_cast<float>(i & 3u));
                lights_x2.push_back(65.0f + 0.65f * static_cast<float>(i >> 2u));
                lights_x2.push_back(7.2f + 0.65f * static_cast<float>(i >> 2u));
                lights_x2.push_back(36.0f);
                lights_x2.push_back(0.25f); lights_x2.push_back(0.75f); lights_x2.push_back(1.0f);
                lights_x2.push_back(0.5f);
            }
            // Overhead slightly-behind-plane lamp (z=4.2, y=69.5) + visible room lamp at (4.0, 66.8, 9.5)
            const float extra_x2[2 * 8] = {
                7.5f, 69.5f, 4.2f, 42.0f, 1.0f, 0.90f, 0.72f, 0.55f,
                4.0f, 66.8f, 9.5f, 24.0f, 0.95f, 0.88f, 0.78f, 0.55f
            };
            lights_x2.insert(lights_x2.end(), std::begin(extra_x2), std::end(extra_x2));
            metality_rt_scene_set_dynamic_lights(scene_x2, lights_x2.data(), 18u);

            const float cx2 = 7.5f, cy2 = 67.0f, cz2 = 11.8f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x2, cx2, cy2, cz2), "Test X2 TLAS failed");

            std::vector<TestAabbBox> boxes_x2 = {
                {-16.0f, 63.0f,  0.0f, 32.0f, 64.0f, 16.0f, 0.28f, 0.30f, 0.32f, 20}, // room floor
                {-16.0f, 64.0f,  0.0f, 32.0f, 73.0f,  1.0f, 0.32f, 0.34f, 0.36f, 21}, // rear wall
                { 12.0f, 64.0f,  1.0f, 13.0f, 73.0f, 16.0f, 0.30f, 0.32f, 0.34f, 22}, // occluding partition
                {-16.0f, 73.0f,  0.0f, 32.0f, 74.0f, 16.0f, 0.28f, 0.28f, 0.30f, 23}, // ceiling
                // Stepped planter boxes matching b_x2 voxel faces 1-to-1 (crossing py=32 & py=64)
                {  1.0f, 64.0f,  4.0f,  7.0f, 67.0f,  6.0f, 0.22f, 0.30f, 0.32f, 1},
                {  7.0f, 64.0f,  4.0f, 12.0f, 66.0f,  6.0f, 0.22f, 0.30f, 0.32f, 1},
            };

            std::vector<uint16_t> col_x2;
            std::vector<float> dep_x2;
            std::vector<int> tag_x2;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx2, cy2, cz2, boxes_x2, col_x2, dep_x2, tag_x2);

            auto eval_x2 = [&](MetalityPackHandle pk, const char* pack_name) {
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx2, cy2, cz2, 0.0f, -0.82f, -0.57f);
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x2.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x2.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_x2, ctex_hdr, dtex, &fu), "Test X2 execute failed");
                    if (rep == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X2 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, pack_name, w / 6u, h / 6u, w / 2u, h / 3u, 0.06f, 0.0f);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto px_luma = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    return 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                           0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                           0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                double l_sum = 0.0;
                float l_min = 1e9f, max_step_x = 0.0f, max_step_y = 0.0f;
                uint32_t cnt = 0u, blk = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        if (tag_x2[pidx] != 1) continue;
                        if (tag_x2[pidx - 2u] != 1 || tag_x2[pidx + 2u] != 1 ||
                            tag_x2[pidx - 2u * w] != 1 || tag_x2[pidx + 2u * w] != 1) continue;
                        // Inspect strictly vertical constant-Z front face pixels (dep_x2 is exact Z-plane constant there)
                        if (std::fabs(dep_x2[pidx] - dep_x2[pidx - 2u * w]) > 1e-5f ||
                            std::fabs(dep_x2[pidx] - dep_x2[pidx + 2u * w]) > 1e-5f) continue;
                        const float l = px_luma(px, py);
                        l_sum += l;
                        l_min = std::min(l_min, l);
                        if (l < 0.025f) ++blk;
                        ++cnt;
                        if ((px & 31u) == 0u && tag_x2[pidx - 1u] == 1 && tag_x2[pidx + 1u] == 1 &&
                            std::fabs(dep_x2[pidx + 1u] - dep_x2[pidx - 1u]) < 1e-5f) {
                            max_step_x = std::max(max_step_x, std::fabs(px_luma(px + 1u, py) - px_luma(px - 1u, py)));
                        }
                        if ((py & 31u) == 0u && tag_x2[pidx - w] == 1 && tag_x2[pidx + w] == 1 &&
                            std::fabs(dep_x2[pidx + w] - dep_x2[pidx - w]) < 1e-5f) {
                            max_step_y = std::max(max_step_y, std::fabs(px_luma(px, py + 1u) - px_luma(px, py - 1u)));
                        }
                    }
                }
                const float avg_l = (cnt > 0u) ? static_cast<float>(l_sum / cnt) : 0.0f;
                std::printf("[Test X2 TilePlanter %-6s] MinLuma=%.3f AvgLuma=%.3f Blk=%u StepX=%.4f StepY=%.4f (n=%u)\n",
                            pack_name, l_min, avg_l, blk, max_step_x, max_step_y, cnt);
                REQUIRE(cnt >= 1200u, "Test X2 must resolve planter front-face ROI");
                REQUIRE(blk == 0u && l_min >= 0.026f,
                        "Closer occluded neighbor-room lights must NEVER cause black 32x32 tile dropouts on planter front face");
                REQUIRE(max_step_x < 0.045f && max_step_y < 0.045f,
                        "32x32 screen-tile borders on stepped planter must stay continuous with zero staircase steps");
            };
            eval_x2(pack_dusk, "Dusk");
            eval_x2(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_x2);
        }

        // X3: Stained Glass Opacity, Dusk + Zenith Sun Shadows on Glass, & World SSR Reflections on Glass Sheet
        {
            MetalityRtSceneHandle scene_x3 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x3 != nullptr, "Failed to create Test X3 scene");

            // Section (0, 4, 0): Left opaque tower wy=64..69 (wx=0..2, wz=0..13) casting sun shadow onto stained-glass floor wy=64 (wx=3..15, wz=0..13)
            std::vector<uint16_t> b_x3_main(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 14; ++pz) {
                for (int px = 1; px <= 3; ++px) {
                    for (int py = 1; py <= 6; ++py) {
                        b_x3_main[pad_idx(px, py, pz)] = 1u; // wy=64..69 tower (top y=70.0)
                    }
                }
                for (int px = 4; px <= 16; ++px) {
                    b_x3_main[pad_idx(px, 1, pz)] = 4u; // stained glass floor wy=64 (top y=65.0)
                }
            }
            upload_sec_w(scene_x3, 0, 4, 0, b_x3_main);

            // Section (0, 4, -1): Vivid red reflector wall wy=64..75 at wz=-5..-3, wx=9..20 (plus section (1,4,-1))
            std::vector<uint16_t> b_x3_refl0(METALITY_PADDED_VOLUME, 0u);
            std::vector<uint16_t> b_x3_refl1(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 12; ++py) {
                for (int pz = 12; pz <= 14; ++pz) {
                    for (int px = 10; px <= 16; ++px) {
                        b_x3_refl0[pad_idx(px, py, pz)] = 1u;
                    }
                    for (int px = 1; px <= 6; ++px) {
                        b_x3_refl1[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }
            upload_sec_w(scene_x3, 0, 4, -1, b_x3_refl0);
            upload_sec_w(scene_x3, 1, 4, -1, b_x3_refl1);

            const float cx3 = 8.0f, cy3 = 67.5f, cz3 = 12.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x3, cx3, cy3, cz3), "Test X3 TLAS failed");

            const std::vector<TestAabbBox> opaque_x3 = {
                { 0.0f, 64.0f,  0.0f,  3.0f, 70.0f, 14.0f, 0.20f, 0.22f, 0.26f, 30}, // shadow-casting tower
                { 9.0f, 64.0f, -5.0f, 21.0f, 76.0f, -2.0f, 0.94f, 0.14f, 0.05f, 31}, // bright red SSR reflector facade (matches pz=12..14 -> z=-5..-2)
            };
            std::vector<uint16_t> col_x3_op;
            std::vector<float> dep_x3_op;
            std::vector<int> tag_x3_op;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx3, cy3, cz3, opaque_x3, col_x3_op, dep_x3_op, tag_x3_op);

            // Rasterize horizontal stained-glass layer at y=65.0 into RGBA8 premultiplied color & DEPTH32_FLOAT depth
            MetalityTextureDesc tr_cd{
                w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
                METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
            };
            MetalityTextureDesc tr_dd{
                w, h, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
            };
            MetalityTextureHandle tr_col_tex = metality_texture_create(ctx, &tr_cd);
            MetalityTextureHandle tr_dep_tex = metality_texture_create(ctx, &tr_dd);
            REQUIRE(tr_col_tex != 0 && tr_dep_tex != 0, "Failed to create Test X3 translucent textures");

            std::vector<uint8_t> tr_col_rgba(static_cast<size_t>(w) * h * 4u, 0u);
            std::vector<float> tr_dep_buf = dep_x3_op;
            std::vector<int> tr_zone(static_cast<size_t>(w) * h, 0); // 1=shadowed, 2=sunlit-sky-refl, 3=sunlit-red-wall-refl
            const float f3 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect3 = static_cast<float>(w) / static_cast<float>(h);
            for (uint32_t py = 0; py < h; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f3;
                for (uint32_t px = 0; px < w; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect3 / f3);
                    const float dz = -1.0f;
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (dy >= -0.02f) continue;
                    const float t_g = (65.0f - cy3) / dy;
                    if (t_g <= 0.05f) continue;
                    const float d_g = 0.05f / t_g;
                    if (dep_x3_op[pidx] > 1e-6f && d_g <= dep_x3_op[pidx] + 1e-6f) continue;
                    const float wx = cx3 + dx * t_g;
                    const float wz = cz3 + dz * t_g;
                    if (wx >= 3.2f && wx <= 15.8f && wz >= 0.2f && wz <= 9.5f) {
                        // Light-blue stained glass premultiplied RGBA8 (alpha=0.45 -> 115)
                        const float ga = 0.45f;
                        tr_col_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.72f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.84f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.94f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                        tr_dep_buf[pidx] = d_g;
                        if (wz >= 1.0f && wz <= 5.0f) {
                            if (wx >= 3.8f && wx <= 5.8f) tr_zone[pidx] = 1;       // tower-shadowed glass
                            else if (wx >= 7.5f && wx <= 8.5f) tr_zone[pidx] = 2;  // sunlit sky-reflecting glass (clears tower & misses x>=9 wall)
                            else if (wx >= 10.2f && wx <= 12.6f) tr_zone[pidx] = 3; // sunlit red-wall-reflecting glass (hits x=9..21 wall!)
                        }
                    }
                }
            }
            metality_texture_upload_region(ctx, tr_col_tex, 0, 0, 0, w, h, tr_col_rgba.data(), w * 4u);
            metality_texture_upload_region(ctx, tr_dep_tex, 0, 0, 0, w, h, tr_dep_buf.data(), w * 4u);

            struct ZoneStats { float r, g, b, luma; uint32_t cnt; };
            auto run_x3 = [&](MetalityPackHandle pk, bool use_glass, bool enable_refl,
                              ZoneStats& z1, ZoneStats& z2, ZoneStats& z3) {
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx3, cy3, cz3, -0.58f, 0.72f, 0.38f);
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    fu.surface_params[3] = 1.25f;
                    if (!enable_refl) {
                        fu.tonemap_mode &= ~0x400u;
                    }
                    metality_pack_set_translucent_layer(
                        ctx, pk, use_glass ? tr_col_tex : 0, use_glass ? tr_dep_tex : 0);
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x3_op.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x3_op.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_x3, ctex_hdr, dtex, &fu), "Test X3 execute failed");
                    if (rep == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X3 timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, "X3", w / 4u, h / 4u, w / 2u, h / 2u, 0.02f, 0.0f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto calc_zone = [&](int z_id) -> ZoneStats {
                    double sr = 0.0, sg = 0.0, sb = 0.0, sl = 0.0;
                    uint32_t cnt = 0u;
                    for (uint32_t py = 2; py + 2 < h; ++py) {
                        for (uint32_t px = 2; px + 2 < w; ++px) {
                            const size_t pidx = static_cast<size_t>(py) * w + px;
                            if (tr_zone[pidx] != z_id) continue;
                            if (tr_zone[pidx - 1u] != z_id || tr_zone[pidx + 1u] != z_id ||
                                tr_zone[pidx - w] != z_id || tr_zone[pidx + w] != z_id) continue;
                            const float r = decode_fp16(p16[pidx * 4u + 0u]);
                            const float g = decode_fp16(p16[pidx * 4u + 1u]);
                            const float b = decode_fp16(p16[pidx * 4u + 2u]);
                            sr += r; sg += g; sb += b;
                            sl += 0.2126f * r + 0.7152f * g + 0.0722f * b;
                            ++cnt;
                        }
                    }
                    const float inv = (cnt > 0u) ? (1.0f / static_cast<float>(cnt)) : 0.0f;
                    return {static_cast<float>(sr) * inv, static_cast<float>(sg) * inv,
                            static_cast<float>(sb) * inv, static_cast<float>(sl) * inv, cnt};
                };
                z1 = calc_zone(1);
                z2 = calc_zone(2);
                z3 = calc_zone(3);
            };

            auto eval_x3 = [&](MetalityPackHandle pk, const char* pack_name) {
                ZoneStats b1{}, b2{}, b3{};
                ZoneStats n1{}, n2{}, n3{};
                ZoneStats g1{}, g2{}, g3{};
                run_x3(pk, false, true,  b1, b2, b3);
                run_x3(pk, true,  false, n1, n2, n3);
                run_x3(pk, true,  true,  g1, g2, g3);

                const float opacity_delta = std::fabs(g2.luma - b2.luma) + std::fabs(g1.luma - b1.luma);
                const float shadow_ratio = (g1.luma > 1e-4f) ? (g2.luma / g1.luma) : 0.0f;
                const float refl_red_shift = (g3.r - g3.b) - (n3.r - n3.b);
                const float refl_luma_shift = std::fabs(g3.luma - n3.luma);

                std::printf("[Test X3 Glass %-6s] SkyBase=(%.3f) | ShadowedG=(%.3f,n=%u) vs SunlitSkyRefl=(%.3f,%.3f,%.3f,L=%.3f,n=%u) Ratio=%.2fx | SSRWall On=(%.3f,%.3f,%.3f,n=%u) Off=(%.3f,%.3f,%.3f) dR-B=+%.3f\n",
                            pack_name, b2.luma,
                            g1.luma, g1.cnt, g2.r, g2.g, g2.b, g2.luma, g2.cnt, shadow_ratio,
                            g3.r, g3.g, g3.b, g3.cnt, n3.r, n3.g, n3.b, refl_red_shift);

                REQUIRE(g1.cnt >= 25u && g2.cnt >= 25u && g3.cnt >= 25u,
                        "Test X3 must resolve shadowed, sunlit-sky, and wall-reflecting glass ROIs");
                REQUIRE(opacity_delta > 0.06f,
                        "Stained glass must have tangible opacity vs bare sky behind it");
                REQUIRE(shadow_ratio > 1.28f,
                        "Towers must cast clear, high-contrast sun shadows onto glass in BOTH Dusk & Zenith");
                REQUIRE(refl_red_shift > 0.035f || refl_luma_shift > 0.040f,
                        "Large glass surfaces must show visible SSR reflections of surrounding colored buildings");
            };
            eval_x3(pack_dusk, "Dusk");
            eval_x3(pack_zenith, "Zenith");

            metality_texture_destroy(ctx, tr_col_tex);
            metality_texture_destroy(ctx, tr_dep_tex);
            metality_rt_scene_destroy(scene_x3);
        }

        // X4: Glass Over Sky & Distant Terrain 32x32 Tile Continuity (Fixes Image 1 & Image 3 Black Square Cutouts)
        {
            MetalityRtSceneHandle scene_x4 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x4 != nullptr, "Failed to create Test X4 scene");

            // Glass window spans wx=3..13, wy=65..70 at wz=7..8; distant terrain wall ONLY on right half (wx=9..15, wz=-32 in sec(0,4,-2))
            std::vector<uint16_t> b_x4_win(METALITY_PADDED_VOLUME, 0u);
            for (int py = 2; py <= 7; ++py) {
                for (int px = 4; px <= 14; ++px) {
                    b_x4_win[pad_idx(px, py, 8)] = 4u; // glass wz=7
                }
            }
            upload_sec_w(scene_x4, 0, 4, 0, b_x4_win);

            std::vector<uint16_t> b_x4_far(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 10; ++py) {
                for (int px = 9; px <= 16; ++px) {
                    b_x4_far[pad_idx(px, py, 1)] = 1u; // distant wall at wz=-32 (40m behind glass, beyond maxR)
                }
            }
            upload_sec_w(scene_x4, 0, 4, -2, b_x4_far);

            // Bright room point light at (8.0, 67.5, 9.6) lighting the indoor side of the glass across sky & distant terrain
            const float lights_x4[8] = {
                8.0f, 67.5f, 9.6f, 48.0f,
                1.0f, 0.72f, 0.36f, 0.55f
            };
            metality_rt_scene_set_dynamic_lights(scene_x4, lights_x4, 1u);

            const float cx4 = 8.0f, cy4 = 67.5f, cz4 = 12.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x4, cx4, cy4, cz4), "Test X4 TLAS failed");

            const std::vector<TestAabbBox> opaque_x4 = {
                { 8.0f, 64.0f, -32.0f, 18.0f, 74.0f, -30.0f, 0.25f, 0.28f, 0.32f, 40 }, // distant wall on right half only; left half is sky!
            };
            std::vector<uint16_t> col_x4_op;
            std::vector<float> dep_x4_op;
            std::vector<int> tag_x4_op;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx4, cy4, cz4, opaque_x4, col_x4_op, dep_x4_op, tag_x4_op);

            MetalityTextureDesc tr_cd{
                w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
                METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
            };
            MetalityTextureDesc tr_dd{
                w, h, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
            };
            MetalityTextureHandle tr_col_tex = metality_texture_create(ctx, &tr_cd);
            MetalityTextureHandle tr_dep_tex = metality_texture_create(ctx, &tr_dd);
            REQUIRE(tr_col_tex != 0 && tr_dep_tex != 0, "Failed to create Test X4 translucent textures");

            std::vector<uint8_t> tr_col_rgba(static_cast<size_t>(w) * h * 4u, 0u);
            std::vector<float> tr_dep_buf = dep_x4_op;
            std::vector<int> tr_mask(static_cast<size_t>(w) * h, 0); // 1=sky-backed left half, 2=distant-terrain-backed right half
            const float f4 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect4 = static_cast<float>(w) / static_cast<float>(h);
            const float tz4 = cz4 - 8.0f; // 4.2m in front of camera
            const float dg4 = 0.05f / tz4;
            for (uint32_t py = 0; py < h; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f4;
                const float wy = cy4 + dy * tz4;
                if (wy < 65.2f || wy > 70.8f) continue;
                for (uint32_t px = 0; px < w; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect4 / f4);
                    const float wx = cx4 + dx * tz4;
                    if (wx < 3.2f || wx > 12.8f) continue;
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    const float ga = 0.52f;
                    tr_col_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.92f * ga * 255.0f));
                    tr_col_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.54f * ga * 255.0f));
                    tr_col_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.26f * ga * 255.0f));
                    tr_col_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                    tr_dep_buf[pidx] = dg4;
                    tr_mask[pidx] = (wx < 7.8f) ? 1 : ((wx > 8.2f) ? 2 : 0);
                }
            }
            metality_texture_upload_region(ctx, tr_col_tex, 0, 0, 0, w, h, tr_col_rgba.data(), w * 4u);
            metality_texture_upload_region(ctx, tr_dep_tex, 0, 0, 0, w, h, tr_dep_buf.data(), w * 4u);

            auto eval_x4 = [&](MetalityPackHandle pk, const char* pack_name) {
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx4, cy4, cz4, 0.0f, -0.35f, 0.94f); // night so room lamp dominates
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.user_params[0] = 0.0f;
                    fu.lighting_params[3] = 0.0f;
                    metality_pack_set_translucent_layer(ctx, pk, tr_col_tex, tr_dep_tex);
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x4_op.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x4_op.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_x4, ctex_hdr, dtex, &fu), "Test X4 execute failed");
                    if (rep == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X4 timeout");
                }
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto px_l = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    return 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                           0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                           0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                double sky_sum = 0.0, far_sum = 0.0;
                uint32_t sky_cnt = 0u, far_cnt = 0u;
                float min_l = 1e9f, max_sx = 0.0f, max_sy = 0.0f;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        if (tr_mask[i] == 0) continue;
                        const float l = px_l(px, py);
                        min_l = std::min(min_l, l);
                        if (tr_mask[i] == 1) { sky_sum += l; ++sky_cnt; }
                        else if (tr_mask[i] == 2) { far_sum += l; ++far_cnt; }
                        if ((px & 31u) == 0u && tr_mask[i - 1u] != 0 && tr_mask[i + 1u] != 0) {
                            max_sx = std::max(max_sx, std::fabs(px_l(px + 1u, py) - px_l(px - 1u, py)));
                        }
                        if ((py & 31u) == 0u && tr_mask[i - w] != 0 && tr_mask[i + w] != 0) {
                            max_sy = std::max(max_sy, std::fabs(px_l(px, py + 1u) - px_l(px, py - 1u)));
                        }
                    }
                }
                const float avg_sky = static_cast<float>(sky_sum / std::max(1u, sky_cnt));
                const float avg_far = static_cast<float>(far_sum / std::max(1u, far_cnt));
                std::printf("[Test X4 GlassTile %-6s] SkySide=%.3f FarTerrSide=%.3f MinL=%.3f StepX=%.4f StepY=%.4f (n=%u/%u)\n",
                            pack_name, avg_sky, avg_far, min_l, max_sx, max_sy, sky_cnt, far_cnt);
                REQUIRE(sky_cnt >= 500u && far_cnt >= 500u, "Test X4 must resolve both glass regions");
                REQUIRE(min_l >= 0.045f && avg_sky >= avg_far * 0.75f,
                        "Sky-backed and distant-terrain-backed glass must receive full room point lighting");
                REQUIRE(max_sx < 0.045f && max_sy < 0.045f,
                        "Glass over sky/distant terrain must have zero 32x32 tile seams");
            };
            eval_x4(pack_dusk, "Dusk");
            eval_x4(pack_zenith, "Zenith");
            metality_texture_destroy(ctx, tr_col_tex);
            metality_texture_destroy(ctx, tr_dep_tex);
            metality_rt_scene_destroy(scene_x4);
        }

        // X5: Dusk 1.0x Crisp Shadow + Zero Overhang Black Blob + Cool Sky Shadow Fill
        {
            MetalityRtSceneHandle scene_x5 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x5 != nullptr, "Failed to create Test X5 scene");

            std::vector<uint16_t> b_x5(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_x5[pad_idx(px, 1, pz)] = 1u; // floor wy=64 (top 65.0)
                }
                for (int py = 2; py <= 4; ++py) {
                    b_x5[pad_idx(px, py, 2)] = 1u; // back wall wz=1 (front z=2.0)
                }
                for (int pz = 2; pz <= 5; ++pz) {
                    b_x5[pad_idx(px, 5, pz)] = 1u; // 3-block overhang roof wy=68, wz=1..4 (front z=5.0, top 69.0)
                }
            }
            upload_sec_w(scene_x5, 0, 4, 0, b_x5);

            const float cx5 = 8.0f, cy5 = 67.2f, cz5 = 15.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x5, cx5, cy5, cz5), "Test X5 TLAS failed");

            const std::vector<TestAabbBox> boxes_x5 = {
                { 0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.55f, 0.55f, 0.55f, 1 }, // neutral floor
                { 0.0f, 65.0f, 1.0f, 16.0f, 68.0f,  2.0f, 0.45f, 0.48f, 0.52f, 2 }, // back wall
                { 0.0f, 68.0f, 1.0f, 16.0f, 69.0f,  5.0f, 0.42f, 0.36f, 0.30f, 3 }, // overhang roof
            };
            std::vector<uint16_t> col_x5;
            std::vector<float> dep_x5;
            std::vector<int> tag_x5;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx5, cy5, cz5, boxes_x5, col_x5, dep_x5, tag_x5);

            MetalityWorldFrameUniforms fu = make_high_uniforms(cx5, cy5, cz5, 0.0f, 0.72f, -0.69f);
            fu.user_params[0] = 0.0f;
            fu.lighting_params[3] = 0.0f;
            const uint64_t fid = metality_begin_frame(ctx);
            metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x5.data(), w * 8u);
            metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x5.data(), w * 4u);
            REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_x5, ctex_hdr, dtex, &fu), "Test X5 execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X5 timeout");

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            const float f5 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect5 = static_cast<float>(w) / static_cast<float>(h);
            struct X5Acc { double r = 0, g = 0, b = 0, l = 0; uint32_t n = 0; };
            X5Acc under_oh, outer_sh, sunlit;
            for (uint32_t py = 0; py < h; ++py) {
                for (uint32_t px = 0; px < w; ++px) {
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (tag_x5[pidx] != 1) continue;
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f5;
                    if (dy >= -0.01f) continue;
                    const float t_f = (65.0f - cy5) / dy;
                    const float wx = cx5 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect5 / f5)) * t_f;
                    const float wz = cz5 - t_f;
                    if (wx < 4.0f || wx > 12.0f) continue;
                    const float r = decode_fp16(p16[pidx * 4u + 0u]);
                    const float g = decode_fp16(p16[pidx * 4u + 1u]);
                    const float b = decode_fp16(p16[pidx * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    if (wz >= 3.2f && wz <= 4.6f) { under_oh.r += r; under_oh.g += g; under_oh.b += b; under_oh.l += l; ++under_oh.n; }
                    else if (wz >= 6.0f && wz <= 8.0f) { outer_sh.r += r; outer_sh.g += g; outer_sh.b += b; outer_sh.l += l; ++outer_sh.n; }
                    else if (wz >= 9.6f && wz <= 12.0f) { sunlit.r += r; sunlit.g += g; sunlit.b += b; sunlit.l += l; ++sunlit.n; }
                }
            }
            const float uo_l = static_cast<float>(under_oh.l / std::max(1u, under_oh.n));
            const float os_l = static_cast<float>(outer_sh.l / std::max(1u, outer_sh.n));
            const float sl_l = static_cast<float>(sunlit.l / std::max(1u, sunlit.n));
            const float os_r = static_cast<float>(outer_sh.r / std::max(1u, outer_sh.n));
            const float os_b = static_cast<float>(outer_sh.b / std::max(1u, outer_sh.n));
            const float oh_ratio = (uo_l > 1e-4f) ? (os_l / uo_l) : 99.0f;
            std::printf("[Test X5 Dusk1xShadow] UnderOverhang=%.3f OuterSh=(%.3f, rgb=%.3f/%.3f) Sunlit=%.3f Ratio_Out/Under=%.2fx (n=%u/%u/%u)\n",
                        uo_l, os_l, os_r, os_b, sl_l, oh_ratio, under_oh.n, outer_sh.n, sunlit.n);
            REQUIRE(under_oh.n >= 200u && outer_sh.n >= 200u && sunlit.n >= 100u,
                    "Test X5 must resolve under-overhang, outer shadow, and sunlit zones");
            REQUIRE(sl_l > os_l * 1.45f, "Dusk 1.0x shadow map must maintain crisp sunlit/shadow contrast");
            REQUIRE(uo_l >= 0.045f && oh_ratio < 1.85f,
                    "Under-overhang shadow must NOT drop into a pitch-black rectangular blob");
            REQUIRE(os_b >= os_r * 0.96f,
                    "Daytime shadow fill on neutral stone must stay cool & sky-lit rather than muddy warm");

            metality_rt_scene_destroy(scene_x5);
        }

        // X6: Zenith Multi-Frame Smooth Corridor Wall + Zero Screen Border Noise Fringe
        {
            MetalityRtSceneHandle scene_x6 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x6 != nullptr, "Failed to create Test X6 scene");

            // Concrete corridor wall spanning across entire viewport (wx=-8..24, wy=64..74, wz=-2..-1) + floor + open right sky
            std::vector<uint16_t> b_x6(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_x6[pad_idx(px, 1, pz)] = 1u; // floor wy=64
                }
                for (int py = 2; py <= 10; ++py) {
                    b_x6[pad_idx(px, py, 14)] = 1u; // wall at wz=-3 (sec -1 pz=14)
                }
            }
            upload_sec_w(scene_x6, -1, 4, -1, b_x6);
            upload_sec_w(scene_x6,  0, 4, -1, b_x6);
            upload_sec_w(scene_x6,  1, 4, -1, b_x6);

            const float cx6 = 8.0f, cy6 = 67.0f, cz6 = 5.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x6, cx6, cy6, cz6), "Test X6 TLAS failed");

            const std::vector<TestAabbBox> boxes_x6 = {
                { -24.0f, 64.0f, -3.0f, 40.0f, 75.0f, -2.0f, 0.72f, 0.72f, 0.74f, 1 }, // full-width neutral wall in front of sky
                { -24.0f, 63.0f, -2.0f, 40.0f, 64.0f, 16.0f, 0.50f, 0.50f, 0.52f, 2 }, // floor
            };
            std::vector<uint16_t> col_x6;
            std::vector<float> dep_x6;
            std::vector<int> tag_x6;

            float prev_vp[16]{};
            fill_identity(prev_vp);
            for (int f_i = 0; f_i < 8; ++f_i) {
                const float yaw = static_cast<float>(f_i) * 0.012f;
                const float cy_r = std::cos(yaw), sy_r = std::sin(yaw);
                float view_rot[16] = {
                     cy_r, 0.0f, -sy_r, 0.0f,
                     0.0f, 1.0f,  0.0f, 0.0f,
                     sy_r, 0.0f,  cy_r, 0.0f,
                     0.0f, 0.0f,  0.0f, 1.0f
                };
                float inv_view_rot[16] = {
                     cy_r, 0.0f, sy_r, 0.0f,
                     0.0f, 1.0f, 0.0f, 0.0f,
                    -sy_r, 0.0f, cy_r, 0.0f,
                     0.0f, 0.0f, 0.0f, 1.0f
                };
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx6, cy6, cz6, 0.35f, 0.78f, -0.52f);
                fu.cam_world_pos[3] = static_cast<float>(f_i + 1);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                std::memcpy(fu.view_rot, view_rot, sizeof(view_rot));
                std::memcpy(fu.inv_view_rot, inv_view_rot, sizeof(inv_view_rot));

                // Recompute proj & prev_view_proj consistently for slight yaw motion (triggers edge disocclusion)
                if (f_i == 0) {
                    fu.prev_view_proj[12] = 999.0f;
                } else {
                    std::memcpy(fu.prev_view_proj, prev_vp, sizeof(prev_vp));
                }
                // Column-major viewProj = proj * viewRot
                float cur_vp[16]{};
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        float acc = 0.0f;
                        for (int k = 0; k < 4; ++k) acc += fu.proj[k * 4 + r] * view_rot[c * 4 + k];
                        cur_vp[c * 4 + r] = acc;
                    }
                }
                std::memcpy(prev_vp, cur_vp, sizeof(cur_vp));

                rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx6, cy6, cz6, boxes_x6, col_x6, dep_x6, tag_x6);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x6.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x6.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_x6, ctex_hdr, dtex, &fu), "Test X6 execute failed");
                if (f_i == 7) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X6 timeout");
            }

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            auto px_l = [&](uint32_t x, uint32_t y) -> float {
                const size_t i = static_cast<size_t>(y) * w + x;
                return 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                       0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                       0.0722f * decode_fp16(p16[i * 4u + 2u]);
            };
            double int_diff = 0.0, l_border = 0.0, l_adj = 0.0, r_border = 0.0, r_adj = 0.0;
            uint32_t int_n = 0u, lb_n = 0u, la_n = 0u, rb_n = 0u, ra_n = 0u;
            for (uint32_t py = h / 3u; py < (h * 2u) / 3u; ++py) {
                for (uint32_t px = 0; px < w; ++px) {
                    const size_t i = static_cast<size_t>(py) * w + px;
                    if (tag_x6[i] != 1) continue;
                    const float l = px_l(px, py);
                    if (px >= 20u && px + 21u < w && tag_x6[i + 1u] == 1) {
                        int_diff += std::fabs(px_l(px + 1u, py) - l);
                        ++int_n;
                    }
                    if (px < 4u) { l_border += l; ++lb_n; }
                    else if (px >= 12u && px < 24u) { l_adj += l; ++la_n; }
                    else if (px >= w - 4u) { r_border += l; ++rb_n; }
                    else if (px >= w - 24u && px < w - 12u) { r_adj += l; ++ra_n; }
                }
            }
            const float avg_adj_delta = static_cast<float>(int_diff / std::max(1u, int_n));
            const float lb_v = static_cast<float>(l_border / std::max(1u, lb_n));
            const float la_v = static_cast<float>(l_adj / std::max(1u, la_n));
            const float rb_v = static_cast<float>(r_border / std::max(1u, rb_n));
            const float ra_v = static_cast<float>(r_adj / std::max(1u, ra_n));
            const float edge_diff = std::max(std::fabs(lb_v - la_v), std::fabs(rb_v - ra_v));
            std::printf("[Test X6 ZenithNoiseEdge] IntAdjDelta=%.4f | LBorder=%.3f vs %.3f | RBorder=%.3f vs %.3f | MaxEdgeDiff=%.4f\n",
                        avg_adj_delta, lb_v, la_v, rb_v, ra_v, edge_diff);
            REQUIRE(int_n >= 1000u && lb_n >= 20u && rb_n >= 20u, "Test X6 must resolve wall & border ROIs");
            REQUIRE(avg_adj_delta < 0.025f, "Zenith 3-step SVGF GI + 2-ray GI must keep shaded walls smooth & low-noise");
            REQUIRE(edge_diff < 0.060f, "Zenith left/right viewport edges must be free of temporal/atrous clamp fringes");

            metality_rt_scene_destroy(scene_x6);
        }

        // X7: Shadow Temporal & Grazing Stability (Dusk 1.0x Stationary+Sway/LargeNegWorld/C0-C1 + Zenith + Glass SSR/Seam/BeamRim)
        {
            // X7a: Dusk Grazing Sun + Negative Large World Coords (-1104,80,-208 matching ~(-1090,84,-207)) + Stationary Sun Drift + Sway
            MetalityRtSceneHandle scene_x7a = metality_rt_scene_create(ctx, 32u, false);
            REQUIRE(scene_x7a != nullptr, "Failed to create Test X7a scene");

            const int sx0 = -69, sy0 = 5, sz0 = -13;
            const float wx0 = static_cast<float>(sx0 * 16); // -1104.0f
            const float wy0 = static_cast<float>(sy0 * 16); //   +80.0f
            const float wz0 = static_cast<float>(sz0 * 16); //  -208.0f

            std::vector<uint16_t> b_near(METALITY_PADDED_VOLUME, 0u);
            std::vector<uint16_t> b_mid(METALITY_PADDED_VOLUME, 0u);
            std::vector<uint16_t> b_far(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_near[pad_idx(px, 1, pz)] = 1u;
                    b_mid[pad_idx(px, 1, pz)] = 1u;
                    b_far[pad_idx(px, 1, pz)] = 1u;
                }
            }
            // Grazing +X wall at wx = wx0 + 4..5, wy = wy0 + 1..8, wz = wz0 + 1..12
            for (int py = 2; py <= 9; ++py) {
                for (int pz = 2; pz <= 13; ++pz) {
                    b_near[pad_idx(5, py, pz)] = 1u;
                }
            }
            // Overhang roof at wx = wx0 + 6..13, wy = wy0 + 5, wz = wz0 + 3..6
            for (int px = 7; px <= 14; ++px) {
                for (int pz = 4; pz <= 7; ++pz) {
                    b_near[pad_idx(px, 6, pz)] = 1u;
                }
            }
            // Far tower at C0/C1 transition (~26m from camera): wz = wz0 - 12 .. -9 -> b_mid pz = 5..7 (sec sz0-1)
            for (int px = 11; px <= 13; ++px) {
                for (int py = 2; py <= 13; ++py) {
                    for (int pz = 5; pz <= 7; ++pz) {
                        b_mid[pad_idx(px, py, pz)] = 1u;
                    }
                }
            }
            upload_sec_w(scene_x7a, sx0, sy0, sz0, b_near);
            upload_sec_w(scene_x7a, sx0, sy0, sz0 - 1, b_mid);
            upload_sec_w(scene_x7a, sx0, sy0, sz0 - 2, b_far);

            const float cx0 = wx0 + 9.5f, cy0 = wy0 + 3.4f, cz0 = wz0 + 15.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x7a, cx0, cy0, cz0), "Test X7a TLAS failed");

            const std::vector<TestAabbBox> boxes_x7a = {
                { wx0 + 0.0f,  wy0 + 0.0f, wz0 - 32.0f, wx0 + 16.0f, wy0 + 1.0f, wz0 + 16.0f, 0.55f, 0.55f, 0.55f, 1 }, // floor
                { wx0 + 4.0f,  wy0 + 1.0f, wz0 + 1.0f,  wx0 + 5.0f,  wy0 + 9.0f, wz0 + 13.0f, 0.70f, 0.70f, 0.70f, 2 }, // grazing +X wall
                { wx0 + 6.0f,  wy0 + 5.0f, wz0 + 3.0f,  wx0 + 14.0f, wy0 + 6.0f, wz0 + 7.0f,  0.46f, 0.44f, 0.42f, 3 }, // overhang roof
                { wx0 + 10.0f, wy0 + 1.0f, wz0 - 12.0f, wx0 + 13.0f, wy0 + 13.0f, wz0 - 9.0f, 0.52f, 0.52f, 0.55f, 4 }, // C0/C1 tower
            };
            std::vector<uint16_t> col_x7;
            std::vector<float> dep_x7;
            std::vector<int> tag_x7;
            const float f7 = 1.0f / std::tan(1.22f * 0.5f);
            const float aspect7 = static_cast<float>(w) / static_cast<float>(h);

            // Part 1: Stationary camera + MC 26.3 smooth sun drift (0.000087 rad/frame) measuring PER-PIXEL shadow-edge delta
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx0, cy0, cz0, boxes_x7a, col_x7, dep_x7, tag_x7);
            std::vector<float> prev_px_luma(static_cast<size_t>(w) * h, 0.0f);
            std::vector<float> stat_edge_deltas;
            stat_edge_deltas.reserve(64000u);
            float dusk_edge_max = 0.0f;

            for (int f_i = 0; f_i < 6; ++f_i) {
                const float dtheta = static_cast<float>(f_i) * 0.000087f;
                const float sx = 0.22f + dtheta * 0.75f, sy = 0.72f - dtheta * 0.30f, sz = -0.66f;
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx0, cy0, cz0, sx, sy, sz);
                fu.cam_world_pos[3] = static_cast<float>(f_i + 1);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_x7a, ctex_hdr, dtex, &fu), "Test X7a stat execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X7a stat timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        const float l = 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                                        0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[i * 4u + 2u]);
                        if (f_i > 0 && tag_x7[i] == 1 && dy < -0.01f &&
                            tag_x7[i - 1u] == 1 && tag_x7[i + 1u] == 1 &&
                            tag_x7[i - w] == 1 && tag_x7[i + w] == 1) {
                            const float t_f = (wy0 + 1.0f - cy0) / dy;
                            const float wx = cx0 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7)) * t_f;
                            const float wz = cz0 - t_f;
                            if (wx >= wx0 + 6.5f && wx <= wx0 + 14.5f && wz >= wz0 + 5.0f && wz <= wz0 + 12.5f) {
                                const float delta = std::fabs(l - prev_px_luma[i]);
                                stat_edge_deltas.push_back(delta);
                                dusk_edge_max = std::max(dusk_edge_max, delta);
                            }
                        }
                        prev_px_luma[i] = l;
                    }
                }
            }
            float dusk_edge_p95 = 0.0f;
            if (!stat_edge_deltas.empty()) {
                std::sort(stat_edge_deltas.begin(), stat_edge_deltas.end());
                dusk_edge_p95 = stat_edge_deltas[static_cast<size_t>(stat_edge_deltas.size() * 95u / 100u)];
            }

            // Part 2: Sub-pixel camera sway + sun drift + grazing-wall stripe check
            float prev_wall_l = -1.0f, prev_pen_l = -1.0f, prev_far_l = -1.0f;
            float max_wall_stripe = 0.0f, max_frame_delta = 0.0f;
            uint32_t wall_samples = 0u, pen_samples = 0u, far_samples = 0u;

            for (int f_i = 0; f_i < 6; ++f_i) {
                const float camx = cx0 + std::sin(static_cast<float>(f_i) * 1.15f) * 0.025f;
                const float camy = cy0 + std::cos(static_cast<float>(f_i) * 1.35f) * 0.015f;
                const float camz = cz0;
                const float drift = static_cast<float>(f_i) * 0.00025f;
                const float sx = 0.10f + drift, sy = 0.76f, sz = -0.64f - drift * 0.35f;

                rasterize_aabb_scene(w, h, 1.22f, 0.05f, camx, camy, camz, boxes_x7a, col_x7, dep_x7, tag_x7);
                MetalityWorldFrameUniforms fu = make_high_uniforms(camx, camy, camz, sx, sy, sz);
                fu.cam_world_pos[3] = static_cast<float>(f_i + 1);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_x7a, ctex_hdr, dtex, &fu), "Test X7a execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X7a timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto l_at = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    return 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                           0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                           0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };

                double wall_sum = 0.0, pen_sum = 0.0, far_sum = 0.0;
                uint32_t wn = 0u, pn = 0u, fn = 0u;
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        const int tg = tag_x7[i];
                        if (tg <= 0 || dep_x7[i] <= 0.0f) continue;
                        if (tag_x7[i - 1u] != tg || tag_x7[i + 1u] != tg ||
                            tag_x7[i - w] != tg || tag_x7[i + w] != tg) continue;
                        const float l = l_at(px, py);
                        if (tg == 2 && py > h / 4u && py < (h * 3u) / 4u) {
                            wall_sum += l; ++wn;
                            max_wall_stripe = std::max(max_wall_stripe, std::fabs(l - l_at(px + 1u, py)));
                            max_wall_stripe = std::max(max_wall_stripe, std::fabs(l - l_at(px, py + 1u)));
                        } else if (tg == 1) {
                            const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                            if (dy < -0.01f) {
                                const float t_f = (wy0 + 1.0f - camy) / dy;
                                const float wx = camx + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7)) * t_f;
                                const float wz = camz - t_f;
                                if (wx >= wx0 + 7.5f && wx <= wx0 + 12.5f && wz >= wz0 + 6.5f && wz <= wz0 + 10.5f) {
                                    pen_sum += l; ++pn;
                                } else if (wx >= wx0 + 6.5f && wx <= wx0 + 13.5f && wz >= wz0 - 15.0f && wz <= wz0 - 2.0f) {
                                    far_sum += l; ++fn;
                                }
                            }
                        }
                    }
                }
                const float wall_l = static_cast<float>(wall_sum / std::max(1u, wn));
                const float pen_l = static_cast<float>(pen_sum / std::max(1u, pn));
                const float far_l = static_cast<float>(far_sum / std::max(1u, fn));
                if (f_i == 0) {
                    wall_samples = wn; pen_samples = pn; far_samples = fn;
                } else {
                    max_frame_delta = std::max(max_frame_delta, std::fabs(wall_l - prev_wall_l));
                    max_frame_delta = std::max(max_frame_delta, std::fabs(pen_l - prev_pen_l));
                    max_frame_delta = std::max(max_frame_delta, std::fabs(far_l - prev_far_l));
                }
                prev_wall_l = wall_l; prev_pen_l = pen_l; prev_far_l = far_l;
            }
            metality_rt_scene_destroy(scene_x7a);

            // X7b: Zenith Penumbra Temporal Stability (stationary per-pixel check + 8 frames with subtle camera sway)
            MetalityRtSceneHandle scene_x7b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_x7b != nullptr, "Failed to create Test X7b scene");
            std::vector<uint16_t> b_x7b(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_x7b[pad_idx(px, 1, pz)] = 1u;
                }
                for (int py = 2; py <= 4; ++py) {
                    b_x7b[pad_idx(px, py, 2)] = 1u;
                }
                for (int pz = 2; pz <= 5; ++pz) {
                    b_x7b[pad_idx(px, 5, pz)] = 1u;
                }
            }
            upload_sec_w(scene_x7b, 0, 4, 0, b_x7b);

            const float cx7b = 8.0f, cy7b = 67.2f, cz7b = 15.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x7b, cx7b, cy7b, cz7b), "Test X7b TLAS failed");
            const std::vector<TestAabbBox> boxes_x7b = {
                { 0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.55f, 0.55f, 0.55f, 1 },
                { 0.0f, 65.0f, 1.0f, 16.0f, 68.0f,  2.0f, 0.45f, 0.48f, 0.52f, 2 },
                { 0.0f, 68.0f, 1.0f, 16.0f, 69.0f,  5.0f, 0.42f, 0.36f, 0.30f, 3 },
            };

            // X7b Part 1: Stationary camera + MC 26.3 sun drift (per-pixel P95 & max delta)
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx7b, cy7b, cz7b, boxes_x7b, col_x7, dep_x7, tag_x7);
            std::vector<float> z_prev_luma(static_cast<size_t>(w) * h, 0.0f);
            std::vector<float> z_stat_deltas;
            z_stat_deltas.reserve(64000u);
            float zenith_stat_max = 0.0f;
            for (int f_i = 0; f_i < 10; ++f_i) {
                const float dtheta = static_cast<float>(f_i) * 0.000087f;
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx7b, cy7b, cz7b, dtheta * 0.5f, 0.72f - dtheta * 0.25f, -0.69f);
                fu.cam_world_pos[3] = static_cast<float>(f_i + 1);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                if (f_i == 0) {
                    fu.prev_view_proj[12] = 999.0f;
                } else {
                    std::memcpy(fu.prev_view_proj, fu.proj, sizeof(fu.prev_view_proj));
                }

                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_x7b, ctex_hdr, dtex, &fu), "Test X7b stat execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X7b stat timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                for (uint32_t py = 1; py + 1 < h; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                    for (uint32_t px = 1; px + 1 < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        const float l = 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                                        0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[i * 4u + 2u]);
                        if (f_i >= 7 && tag_x7[i] == 1 && dy < -0.01f) {
                            const float t_f = (65.0f - cy7b) / dy;
                            const float wx = cx7b + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7)) * t_f;
                            const float wz = cz7b - t_f;
                            if (wx >= 4.0f && wx <= 12.0f && wz >= 5.0f && wz <= 9.2f) {
                                const float delta = std::fabs(l - z_prev_luma[i]);
                                z_stat_deltas.push_back(delta);
                                zenith_stat_max = std::max(zenith_stat_max, delta);
                            }
                        }
                        z_prev_luma[i] = l;
                    }
                }
            }
            float zenith_stat_p95 = 0.0f;
            if (!z_stat_deltas.empty()) {
                std::sort(z_stat_deltas.begin(), z_stat_deltas.end());
                zenith_stat_p95 = z_stat_deltas[static_cast<size_t>(z_stat_deltas.size() * 95u / 100u)];
            }

            float prev_vp_7b[16]{};
            fill_identity(prev_vp_7b);
            float prev_z_pen = -1.0f, prev_z_sh = -1.0f;
            float zenith_pen_delta = 0.0f;
            uint32_t z_pen_n = 0u;

            for (int f_i = 0; f_i < 8; ++f_i) {
                const float camx = cx7b + std::sin(static_cast<float>(f_i) * 0.85f) * 0.02f;
                const float camy = cy7b + std::cos(static_cast<float>(f_i) * 0.95f) * 0.01f;
                const float camz = cz7b;
                MetalityWorldFrameUniforms fu = make_high_uniforms(camx, camy, camz, 0.0f, 0.72f, -0.69f);
                fu.cam_world_pos[3] = static_cast<float>(f_i + 1);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                if (f_i == 0) {
                    fu.prev_view_proj[12] = 999.0f;
                } else {
                    std::memcpy(fu.prev_view_proj, prev_vp_7b, sizeof(prev_vp_7b));
                }
                std::memcpy(prev_vp_7b, fu.proj, sizeof(prev_vp_7b));

                rasterize_aabb_scene(w, h, 1.22f, 0.05f, camx, camy, camz, boxes_x7b, col_x7, dep_x7, tag_x7);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_x7b, ctex_hdr, dtex, &fu), "Test X7b execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X7b timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                double zp_sum = 0.0, zs_sum = 0.0;
                uint32_t zpn = 0u, zsn = 0u;
                for (uint32_t py = 0; py < h; ++py) {
                    for (uint32_t px = 0; px < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        if (tag_x7[i] != 1) continue;
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                        if (dy >= -0.01f) continue;
                        const float t_f = (65.0f - camy) / dy;
                        const float wx = camx + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7)) * t_f;
                        const float wz = camz - t_f;
                        if (wx < 4.0f || wx > 12.0f) continue;
                        const float l = 0.2126f * decode_fp16(p16[i * 4u + 0u]) +
                                        0.7152f * decode_fp16(p16[i * 4u + 1u]) +
                                        0.0722f * decode_fp16(p16[i * 4u + 2u]);
                        if (wz >= 7.2f && wz <= 8.6f) { zp_sum += l; ++zpn; }
                        else if (wz >= 5.2f && wz <= 6.8f) { zs_sum += l; ++zsn; }
                    }
                }
                const float zp = static_cast<float>(zp_sum / std::max(1u, zpn));
                const float zs = static_cast<float>(zs_sum / std::max(1u, zsn));
                if (f_i >= 4) {
                    if (f_i >= 5) {
                        zenith_pen_delta = std::max(zenith_pen_delta, std::fabs(zp - prev_z_pen));
                        zenith_pen_delta = std::max(zenith_pen_delta, std::fabs(zs - prev_z_sh));
                    } else {
                        z_pen_n = zpn;
                    }
                    prev_z_pen = zp;
                    prev_z_sh = zs;
                }
            }
            metality_rt_scene_destroy(scene_x7b);

            // X7c: Glass SSR Smoothness / 1px Seam + Blue Stained-Glass Sunbeam Edge Continuity
            float max_ssr_stripe = 0.0f;
            float seam_spike = 0.0f;
            float center_beam_luma = 0.0f, max_beam_edge_luma = 0.0f, beam_center_r = 0.0f, beam_center_b = 0.0f;
            uint32_t ssr_n = 0u, beam_edge_n = 0u;
            {
                std::vector<MetalityBlockMaterialEntry> pal_x7c = pal_w;
                pal_x7c.resize(6);
                // Material 5: Blue Stained Glass (tag=8, sub=9 translucent)
                for (int f = 0; f < 6; ++f) pal_x7c[5].face_sprites[f] = 4;
                pal_x7c[5].layer = METALITY_LAYER_TRANSLUCENT;
                pal_x7c[5].is_opaque_full_cube = 0;
                pal_x7c[5].wave_tag = 8;
                pal_x7c[5].emissive_level = 9;
                pal_x7c[5].alpha = 170;

                auto upload_sec_x7c = [&](MetalityRtSceneHandle sc, int sx, int sy, int sz, const std::vector<uint16_t>& blks) {
                    MetalityChunkSectionInput inw{};
                    inw.block_material_ids = blks.data();
                    inw.packed_light = light.data();
                    inw.biome_tint_rgb = tint.data();
                    inw.palette_table = pal_x7c.data();
                    inw.palette_size = static_cast<uint32_t>(pal_x7c.size());
                    inw.enable_greedy_merge = 1;
                    REQUIRE(metality_mesh_chunk_section_neon(&inw, &mout_w), "Test X7c meshing failed");
                    REQUIRE(metality_rt_scene_update_section_v2(
                                ctx, sc, sx, sy, sz,
                                q_s_w.data(), mout_w.solid_quad_count,
                                q_c_w.data(), mout_w.cutout_quad_count,
                                q_t_w.data(), mout_w.translucent_quad_count),
                            "Test X7c section upload failed");
                };

                // X7c Part 1: Flush floor glass reflecting flat brightly lit back wall + 1-row depth seam
                MetalityRtSceneHandle scene_x7c_ssr = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_x7c_ssr != nullptr, "Failed to create Test X7c SSR scene");
                std::vector<uint16_t> b_ssr(METALITY_PADDED_VOLUME, 0u);
                for (int px = 1; px <= 16; ++px) {
                    for (int pz = 1; pz <= 16; ++pz) {
                        b_ssr[pad_idx(px, 1, pz)] = 1u; // wy=64 bottom opaque floor
                    }
                    for (int py = 2; py <= 11; ++py) {
                        b_ssr[pad_idx(px, py, 5)] = 3u; // wy=65..74, wz=4..5 bright flat back wall
                    }
                }
                for (int px = 7; px <= 11; ++px) {
                    for (int pz = 7; pz <= 10; ++pz) {
                        b_ssr[pad_idx(px, 2, pz)] = 5u; // wy=65..66, wz=6..9 flush glass slab
                    }
                }
                upload_sec_x7c(scene_x7c_ssr, 0, 4, 0, b_ssr);
                const float cx_ssr = 8.0f, cy_ssr = 67.5f, cz_ssr = 12.2f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x7c_ssr, cx_ssr, cy_ssr, cz_ssr), "Test X7c SSR TLAS failed");

                const std::vector<TestAabbBox> boxes_ssr = {
                    { 0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.16f, 0.16f, 0.18f, 1 }, // dark concrete under glass
                    { 0.0f, 65.0f, 4.0f, 16.0f, 75.0f,  5.0f, 0.78f, 0.78f, 0.80f, 2 }, // bright flat reflected wall
                };
                rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx_ssr, cy_ssr, cz_ssr, boxes_ssr, col_x7, dep_x7, tag_x7);

                MetalityTextureDesc tr_cd{
                    w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
                    METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
                };
                MetalityTextureDesc tr_dd{
                    w, h, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                    METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
                };
                MetalityTextureHandle tr_col_7c = metality_texture_create(ctx, &tr_cd);
                MetalityTextureHandle tr_dep_7c = metality_texture_create(ctx, &tr_dd);
                REQUIRE(tr_col_7c != 0 && tr_dep_7c != 0, "Failed to create Test X7c translucent textures");

                std::vector<uint8_t> tr_col_rgba(static_cast<size_t>(w) * h * 4u, 0u);
                std::vector<float> tr_dep_buf = dep_x7;
                std::vector<uint8_t> glass_mask(static_cast<size_t>(w) * h, 0u);
                uint32_t min_gpy = h, max_gpy = 0u;
                for (uint32_t py = 0; py < h; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                    if (dy >= -0.02f) continue;
                    const float t_g = (65.05f - cy_ssr) / dy;
                    const float wz = cz_ssr - t_g;
                    if (t_g <= 0.2f || wz < 6.1f || wz > 9.9f) continue;
                    for (uint32_t px = 0; px < w; ++px) {
                        const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7);
                        const float wx = cx_ssr + dx * t_g;
                        if (wx < 6.1f || wx > 9.9f) continue;
                        const size_t pidx = static_cast<size_t>(py) * w + px;
                        const float d_g = 0.05f / t_g;
                        const float ga = 0.48f;
                        tr_col_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.22f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.40f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.92f * ga * 255.0f));
                        tr_col_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                        tr_dep_buf[pidx] = d_g;
                        glass_mask[pidx] = 1u;
                        min_gpy = std::min(min_gpy, py);
                        max_gpy = std::max(max_gpy, py);
                    }
                }
                const uint32_t seam_py = (min_gpy + max_gpy) / 2u;
                for (uint32_t px = 0; px < w; ++px) {
                    const size_t pidx = static_cast<size_t>(seam_py) * w + px;
                    if (glass_mask[pidx] != 0u) {
                        tr_dep_buf[pidx] += 5e-5f; // simulated 1-row depth discontinuity along stacked glass block edge
                    }
                }
                metality_texture_upload_region(ctx, tr_col_7c, 0, 0, 0, w, h, tr_col_rgba.data(), w * 4u);
                metality_texture_upload_region(ctx, tr_dep_7c, 0, 0, 0, w, h, tr_dep_buf.data(), w * 4u);

                MetalityWorldFrameUniforms fu_ssr = make_high_uniforms(cx_ssr, cy_ssr, cz_ssr, 0.0f, 0.72f, 0.69f);
                fu_ssr.cam_world_pos[3] = 1.0f;
                fu_ssr.user_params[0] = 0.0f;
                fu_ssr.lighting_params[3] = 0.0f;
                fu_ssr.surface_params[3] = 1.30f; // user's REFLECTION_STRENGTH=1.30
                metality_pack_set_translucent_layer(ctx, pack_dusk, tr_col_7c, tr_dep_7c);
                const uint64_t fid_ssr = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_x7c_ssr, ctex_hdr, dtex, &fu_ssr), "Test X7c SSR execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid_ssr, 4000), "Test X7c SSR timeout");

                const uint16_t* p16_ssr = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto ssr_l_at = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    return 0.2126f * decode_fp16(p16_ssr[i * 4u + 0u]) +
                           0.7152f * decode_fp16(p16_ssr[i * 4u + 1u]) +
                           0.0722f * decode_fp16(p16_ssr[i * 4u + 2u]);
                };
                for (uint32_t py = min_gpy + 3u; py + 3u <= max_gpy; ++py) {
                    for (uint32_t px = 4u; px + 4u < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        if (glass_mask[i] == 0u || glass_mask[i - w] == 0u || glass_mask[i + w] == 0u ||
                            glass_mask[i - 2u] == 0u || glass_mask[i + 2u] == 0u) continue;
                        const float l = ssr_l_at(px, py);
                        const float l_up = ssr_l_at(px, py + 1u);
                        const float l_dn = ssr_l_at(px, py - 1u);
                        if (py == seam_py) {
                            seam_spike = std::max(seam_spike, std::fabs(l - 0.5f * (l_up + l_dn)));
                        } else if (py + 1u != seam_py && py != seam_py + 1u) {
                            max_ssr_stripe = std::max(max_ssr_stripe, std::fabs(l - l_up));
                            ++ssr_n;
                        }
                    }
                }
                metality_texture_destroy(ctx, tr_col_7c);
                metality_texture_destroy(ctx, tr_dep_7c);
                metality_rt_scene_destroy(scene_x7c_ssr);

                // X7c Part 2: Blue Stained-Glass Doorway Sunbeam Edge Continuity (zero blazing white right-rim stripe)
                MetalityRtSceneHandle scene_x7c_beam = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_x7c_beam != nullptr, "Failed to create Test X7c beam scene");
                std::vector<uint16_t> b_beam(METALITY_PADDED_VOLUME, 0u);
                for (int px = 1; px <= 16; ++px) {
                    for (int pz = 1; pz <= 16; ++pz) {
                        b_beam[pad_idx(px, 1, pz)] = 1u; // wy=64 concrete floor
                    }
                }
                for (int px = 3; px <= 14; ++px) {
                    for (int py = 2; py <= 7; ++py) {
                        const bool is_door = (px == 8 && py >= 2 && py <= 4); // wx=7..8, wy=65..68
                        b_beam[pad_idx(px, py, 7)] = is_door ? 5u : 3u;       // wz=6..7 concrete wall w/ blue glass doorway
                    }
                }
                upload_sec_x7c(scene_x7c_beam, 0, 4, 0, b_beam);
                const float cx_bm = 8.5f, cy_bm = 68.2f, cz_bm = 13.8f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x7c_beam, cx_bm, cy_bm, cz_bm), "Test X7c beam TLAS failed");

                const std::vector<TestAabbBox> boxes_beam = {
                    { 0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.56f, 0.56f, 0.56f, 1 }, // concrete floor
                    { 2.0f, 65.0f, 6.0f,  7.0f, 71.0f,  7.0f, 0.65f, 0.65f, 0.65f, 2 }, // left wall
                    { 8.0f, 65.0f, 6.0f, 14.0f, 71.0f,  7.0f, 0.65f, 0.65f, 0.65f, 2 }, // right wall
                    { 7.0f, 68.0f, 6.0f,  8.0f, 71.0f,  7.0f, 0.65f, 0.65f, 0.65f, 2 }, // doorway header
                };
                rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx_bm, cy_bm, cz_bm, boxes_beam, col_x7, dep_x7, tag_x7);

                MetalityWorldFrameUniforms fu_bm = make_high_uniforms(cx_bm, cy_bm, cz_bm, -0.28f, 0.68f, -0.68f);
                fu_bm.cam_world_pos[3] = 1.0f;
                fu_bm.user_params[0] = 0.0f;
                fu_bm.lighting_params[3] = 0.0f;
                const uint64_t fid_bm = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x7.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x7.data(), w * 4u);
                // Dusk fast raster omits 3D stained-glass voxel DDA sunbeams; verify edge continuity on Zenith.
                REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_x7c_beam, ctex_hdr, dtex, &fu_bm), "Test X7c beam execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid_bm, 4000), "Test X7c beam timeout");

                const uint16_t* p16_bm = static_cast<const uint16_t*>(rb_hdr_ptr);
                // Sample across floor slice wz in [8.2, 9.2], wx in [6.8, 10.2] spanning doorway beam & both jamb edges
                double cr_sum = 0.0, cb_sum = 0.0, cl_sum = 0.0;
                uint32_t c_cnt = 0u;
                // Expected beam center at wz=8.7: deltaZ=+2.2m along ray (+0.28/0.68 * 2.2 = +0.90m in X) -> wx ~ 8.4m
                for (uint32_t py = 2; py + 2 < h; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f7;
                    if (dy >= -0.01f) continue;
                    const float t_f = (65.0f - cy_bm) / dy;
                    const float wz = cz_bm - t_f;
                    if (wz < 8.2f || wz > 9.2f) continue;
                    for (uint32_t px = 2; px + 2 < w; ++px) {
                        const size_t i = static_cast<size_t>(py) * w + px;
                        if (tag_x7[i] != 1) continue;
                        const float wx = cx_bm + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (aspect7 / f7)) * t_f;
                        if (wx < 7.2f || wx > 10.0f) continue;
                        const float r = decode_fp16(p16_bm[i * 4u + 0u]);
                        const float g = decode_fp16(p16_bm[i * 4u + 1u]);
                        const float b = decode_fp16(p16_bm[i * 4u + 2u]);
                        const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        max_beam_edge_luma = std::max(max_beam_edge_luma, l);
                        ++beam_edge_n;
                        const float exp_x = 7.5f + (wz - 6.5f) * (0.28f / 0.68f);
                        if (std::fabs(wx - exp_x) <= 0.18f) {
                            cr_sum += r; cb_sum += b; cl_sum += l; ++c_cnt;
                        }
                    }
                }
                if (c_cnt > 0u) {
                    beam_center_r = static_cast<float>(cr_sum / c_cnt);
                    beam_center_b = static_cast<float>(cb_sum / c_cnt);
                    center_beam_luma = static_cast<float>(cl_sum / c_cnt);
                }
                metality_rt_scene_destroy(scene_x7c_beam);
            }

            std::printf("[Test X7 ShadowJitter] DuskStat(P95=%.4f Max=%.4f) DuskGrazingStripe=%.4f DuskMaxFrameDelta=%.4f (n=%u/%u/%u) | ZenithStat(P95=%.4f Max=%.4f) ZenithPenDelta=%.4f (n=%u) | GlassSSRStripe=%.4f SeamSpike=%.4f (n=%u) BlueBeam(B=%.3f R=%.3f EdgeMax=%.3f Center=%.3f n=%u)\n",
                        dusk_edge_p95, dusk_edge_max, max_wall_stripe, max_frame_delta, wall_samples, pen_samples, far_samples,
                        zenith_stat_p95, zenith_stat_max, zenith_pen_delta, z_pen_n,
                        max_ssr_stripe, seam_spike, ssr_n, beam_center_b, beam_center_r, max_beam_edge_luma, center_beam_luma, beam_edge_n);
            REQUIRE(wall_samples >= 200u && pen_samples >= 200u && far_samples >= 100u && z_pen_n >= 150u,
                    "Test X7 must resolve Dusk grazing/penumbra/far and Zenith penumbra ROIs");
            REQUIRE(ssr_n >= 40u && beam_edge_n >= 100u && center_beam_luma > 0.01f,
                    "Test X7c must resolve glass SSR/seam and blue stained-glass beam ROIs");
            REQUIRE(dusk_edge_p95 < 0.010f && dusk_edge_max < 0.030f,
                    "Dusk stationary shadow edges under MC sun drift must stay temporally rock-solid at negative large world coords");
            REQUIRE(max_wall_stripe < 0.040f, "Dusk grazing wall must be free of Depth32Float self-shadowing acne stripes");
            REQUIRE(max_frame_delta < 0.025f, "Dusk shadow must stay temporally stable under camera sway & sun drift at large world coords");
            REQUIRE(zenith_stat_p95 < 0.010f && zenith_stat_max < 0.020f,
                    "Zenith stationary shadow penumbra must stay per-pixel temporally stable under MC sun drift");
            REQUIRE(zenith_pen_delta < 0.025f, "Zenith shadow penumbra must converge cleanly without temporal boiling");
            REQUIRE(max_ssr_stripe < 0.060f, "Glass SSR on flat reflected walls must be smooth with zero Venetian-blind stripes");
            REQUIRE(seam_spike < 0.050f, "Stacked glass blocks must have no 1px bright horizontal seam spike");
            REQUIRE(beam_center_b > beam_center_r * 1.25f, "Blue stained-glass doorway beam center must stay strongly blue");
            REQUIRE(max_beam_edge_luma <= center_beam_luma * 1.40f,
                    "Blue stained-glass sunbeam edge must not emit a blazing white rim stripe");
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test X8 (Nether Lava Ocean Volcanic Saturation & Contrast):
    //   Verify both Meteor Dusk and Meteor Zenith render Nether molten lava sea
    //   surfaces with vivid fiery orange-red color and clear crust-to-vein
    //   contrast rather than bleaching into milky cream-white under AgX + bloom
    //   when active user overrides match meteor-dusk.properties.
    // -------------------------------------------------------------------------
    {
        std::vector<MetalityBlockMaterialEntry> pal_x8 = palette;
        pal_x8.resize(4);
        for (int f = 0; f < 6; ++f) pal_x8[3].face_sprites[f] = 3;
        pal_x8[3].layer = METALITY_LAYER_SOLID;
        pal_x8[3].is_opaque_full_cube = 1;
        pal_x8[3].wave_tag = 4;
        pal_x8[3].emissive_level = 15;
        pal_x8[3].alpha = 255;

        std::vector<uint32_t> tint_x8(16u * 16u * 16u, 0x0048A0FFu);
        std::vector<MetalityPackedQuad> q_s_x8(4096), q_c_x8(4096), q_t_x8(4096);
        MetalityMeshedSectionOutput mout_x8{};
        mout_x8.solid_quads = q_s_x8.data(); mout_x8.solid_quad_capacity = 4096;
        mout_x8.cutout_quads = q_c_x8.data(); mout_x8.cutout_quad_capacity = 4096;
        mout_x8.translucent_quads = q_t_x8.data(); mout_x8.translucent_quad_capacity = 4096;

        MetalityRtSceneHandle scene_x8 = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_x8 != nullptr, "Failed to create Test X8 scene");

        std::vector<uint16_t> b_x8(METALITY_PADDED_VOLUME, 0u);
        for (int px = 1; px <= 16; ++px) {
            for (int pz = 1; pz <= 16; ++pz) {
                b_x8[pad_idx(px, 1, pz)] = 3u;
            }
            for (int py = 2; py <= 8; ++py) {
                b_x8[pad_idx(px, py, 2)] = 1u;
            }
        }
        {
            MetalityChunkSectionInput inx8{};
            inx8.block_material_ids = b_x8.data();
            inx8.packed_light = light.data();
            inx8.biome_tint_rgb = tint_x8.data();
            inx8.palette_table = pal_x8.data();
            inx8.palette_size = static_cast<uint32_t>(pal_x8.size());
            inx8.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&inx8, &mout_x8), "Test X8 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_x8, 0, 2, 0,
                        q_s_x8.data(), mout_x8.solid_quad_count,
                        q_c_x8.data(), mout_x8.cutout_quad_count,
                        q_t_x8.data(), mout_x8.translucent_quad_count),
                    "Test X8 section upload failed");
        }

        const float cam_x8 = 8.0f, cam_y8 = 36.2f, cam_z8 = 13.8f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x8, cam_x8, cam_y8, cam_z8), "Test X8 TLAS failed");

        const std::vector<TestAabbBox> boxes_x8 = {
            { 0.0f, 33.0f, 1.0f, 16.0f, 40.0f,  2.0f, 0.22f, 0.08f, 0.06f, 0}, // netherrack back cliff
            { 1.0f, 32.0f, 2.5f,  5.5f, 33.0f, 11.5f, 0.52f, 0.12f, 0.02f, 1}, // cooled lava crust (sRGB)
            { 5.5f, 32.0f, 2.5f, 10.5f, 33.0f, 11.5f, 0.86f, 0.36f, 0.05f, 2}, // molten mid lava (sRGB)
            {10.5f, 32.0f, 2.5f, 15.0f, 33.0f, 11.5f, 0.98f, 0.72f, 0.12f, 3}, // hot glowing vein (sRGB)
        };
        std::vector<uint16_t> color_x8;
        std::vector<float> depth_x8;
        std::vector<int> tag_x8;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cam_x8, cam_y8, cam_z8, boxes_x8, color_x8, depth_x8, tag_x8);

        auto eval_x8_lava = [&](MetalityPackHandle pk, const char* label) {
            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, color_x8.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, depth_x8.data(), w * 4u);
                MetalityWorldFrameUniforms fx8 = make_high_uniforms(cam_x8, cam_y8, cam_z8, 0.0f, -0.75f, -0.66f);
                fx8.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fx8.prev_view_proj[12] = 999.0f;
                fx8.dimension_id = -1;
                fx8.fog_color[0] = 0.20f;
                fx8.fog_color[1] = 0.03f;
                fx8.fog_color[2] = 0.02f;
                fx8.user_params[0] = 0.94f;     // bloom_strength (meteor-dusk.properties)
                fx8.tonemap_params[0] = 0.92f;  // exposure
                fx8.tonemap_params[1] = 1.03f;  // contrast
                fx8.tonemap_params[2] = 1.04f;  // saturation
                fx8.tonemap_params[3] = 1.15f;  // bloom_threshold
                fx8.lighting_params[2] = 1.22f; // emissive_intensity
                fx8.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_x8, ctex_hdr, dtex, &fx8), "Test X8 execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X8 timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, 0u, h / 2u, w, h / 2u, 0.02f, 0.10f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            struct BandStats {
                double r = 0.0, g = 0.0, b = 0.0, l = 0.0;
                uint32_t n = 0u;
                float avg_r() const { return n ? static_cast<float>(r / n) : 0.0f; }
                float avg_g() const { return n ? static_cast<float>(g / n) : 0.0f; }
                float avg_b() const { return n ? static_cast<float>(b / n) : 0.0f; }
                float avg_l() const { return n ? static_cast<float>(l / n) : 0.0f; }
            };
            BandStats crust{}, molten{}, vein{};
            for (uint32_t py = 2; py + 2 < h; ++py) {
                for (uint32_t px = 2; px + 2 < w; ++px) {
                    const size_t i = static_cast<size_t>(py) * w + px;
                    const int tg = tag_x8[i];
                    if (tg < 1 || tg > 3) continue;
                    const float r = decode_fp16(p16[i * 4u + 0u]);
                    const float g = decode_fp16(p16[i * 4u + 1u]);
                    const float b = decode_fp16(p16[i * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    BandStats& st = (tg == 1) ? crust : ((tg == 2) ? molten : vein);
                    st.r += r; st.g += g; st.b += b; st.l += l;
                    ++st.n;
                }
            }
            std::printf("[Test X8 NetherLava %-6s] Crust(RGB=%.3f/%.3f/%.3f L=%.3f n=%u) | Molten(RGB=%.3f/%.3f/%.3f L=%.3f n=%u) | Vein(RGB=%.3f/%.3f/%.3f L=%.3f n=%u)\n",
                        label,
                        crust.avg_r(), crust.avg_g(), crust.avg_b(), crust.avg_l(), crust.n,
                        molten.avg_r(), molten.avg_g(), molten.avg_b(), molten.avg_l(), molten.n,
                        vein.avg_r(), vein.avg_g(), vein.avg_b(), vein.avg_l(), vein.n);
            REQUIRE(crust.n >= 300u && molten.n >= 300u && vein.n >= 300u,
                    "Test X8 must resolve crust, molten, and hot vein lava bands");
            REQUIRE(crust.avg_l() >= 0.44f && crust.avg_r() > crust.avg_g() * 1.25f && crust.avg_b() < 0.30f,
                    "Lava crust must be warm luminous orange rather than overly dark or bleached white");
            REQUIRE(molten.avg_l() >= 0.60f && molten.avg_r() > molten.avg_g() * 1.18f && molten.avg_g() > molten.avg_b() * 1.55f && molten.avg_b() < 0.40f,
                    "Molten lava must render bright saturated golden-orange instead of milky cream");
            REQUIRE(vein.avg_l() >= 0.74f && vein.avg_r() > vein.avg_g() * 1.06f && vein.avg_g() > vein.avg_b() * 1.40f && vein.avg_b() < 0.52f,
                    "Hot lava veins must stay radiant golden-yellow without clipping to flat white");
            REQUIRE(molten.avg_l() > crust.avg_l() * 1.12f && vein.avg_l() > molten.avg_l() * 1.08f,
                    "Lava sea must preserve clear visual progression from crust to molten mid to glowing hot veins");
        };
        eval_x8_lava(pack_dusk, "Dusk");
        eval_x8_lava(pack_zenith, "Zenith");
        metality_rt_scene_destroy(scene_x8);
    }

    // -------------------------------------------------------------------------
    // Regression Test X9 (Clear Translucent Rain & Water Drop Particles):
    //   Verify falling rain streaks (WEATHER pipeline, !isDepthSurface) and
    //   rain/water splash droplets (TRANSLUCENT_PARTICLE, isDepthSurface &
    //   activeTag==0) render pale, crystal-clear aqua-silver rather than heavy
    //   vanilla cobalt blue, while white snow flakes remain crisp white.
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_x9 = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_x9 != nullptr, "Failed to create Test X9 scene");
        {
            std::vector<MetalityPackedQuad> q_s_x9(4096), q_c_x9(4096), q_t_x9(4096);
            MetalityMeshedSectionOutput mout_x9{};
            mout_x9.solid_quads = q_s_x9.data(); mout_x9.solid_quad_capacity = 4096;
            mout_x9.cutout_quads = q_c_x9.data(); mout_x9.cutout_quad_capacity = 4096;
            mout_x9.translucent_quads = q_t_x9.data(); mout_x9.translucent_quad_capacity = 4096;
            std::vector<uint16_t> b_x9(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int py = 1; py <= 16; ++py) {
                    b_x9[pad_idx(px, py, 3)] = 1u; // stone wall at z=2
                }
            }
            MetalityChunkSectionInput inx9{};
            inx9.block_material_ids = b_x9.data();
            inx9.packed_light = light.data();
            inx9.biome_tint_rgb = tint.data();
            inx9.palette_table = palette.data();
            inx9.palette_size = static_cast<uint32_t>(palette.size());
            inx9.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&inx9, &mout_x9), "Test X9 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_x9, 0, 4, 0,
                        q_s_x9.data(), mout_x9.solid_quad_count,
                        q_c_x9.data(), mout_x9.cutout_quad_count,
                        q_t_x9.data(), mout_x9.translucent_quad_count),
                    "Test X9 section upload failed");
        }
        const float cx9 = 8.0f, cy9 = 66.0f, cz9 = 12.0f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_x9, cx9, cy9, cz9), "Test X9 TLAS failed");

        const std::vector<TestAabbBox> boxes_x9 = {
            {-8.0f, 56.0f, 2.0f, 24.0f, 78.0f, 3.0f, 0.45f, 0.46f, 0.48f, 1},
        };
        std::vector<uint16_t> col_x9;
        std::vector<float> dep_x9;
        std::vector<int> tag_x9;
        rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx9, cy9, cz9, boxes_x9, col_x9, dep_x9, tag_x9);

        MetalityTextureDesc tr9_cd{
            w, h, 1u, METALITY_FORMAT_RGBA8_UNORM,
            METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
        };
        MetalityTextureDesc tr9_dd{
            w, h, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
            METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED
        };
        MetalityTextureHandle tr9_col_tex = metality_texture_create(ctx, &tr9_cd);
        MetalityTextureHandle tr9_dep_tex = metality_texture_create(ctx, &tr9_dd);
        REQUIRE(tr9_col_tex != 0 && tr9_dep_tex != 0, "Failed to create Test X9 translucent textures");

        std::vector<uint8_t> tr9_rgba(static_cast<size_t>(w) * h * 4u, 0u);
        std::vector<float> tr9_dep(static_cast<size_t>(w) * h, 0.0f);
        std::vector<int> roi_x9(static_cast<size_t>(w) * h, 0); // 1=rain streak, 2=splash drop, 3=snow, 4=bg
        const float drop_depth = 0.05f / 4.0f; // in front of stone wall (cz9 - 3.0 = 9.0m)
        const uint32_t y0 = h / 4u, y1 = (h * 3u) / 4u;
        for (uint32_t py = y0; py < y1; ++py) {
            for (uint32_t px = 0; px < w; ++px) {
                const size_t pidx = static_cast<size_t>(py) * w + px;
                if (px >= (w * 10u) / 100u && px < (w * 30u) / 100u) {
                    // Vanilla rain.png royal-blue premultiplied (70, 103, 193) * 0.80
                    const float a = 0.80f;
                    tr9_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(70.0f * a));
                    tr9_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(103.0f * a));
                    tr9_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(193.0f * a));
                    tr9_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_dep[pidx] = 0.0f;
                    roi_x9[pidx] = 1;
                } else if (px >= (w * 35u) / 100u && px < (w * 55u) / 100u) {
                    // Vanilla splash_0.png royal-blue premultiplied (32, 77, 204) * 0.46 with particle depth
                    const float a = 0.46f;
                    tr9_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(32.0f * a));
                    tr9_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(77.0f * a));
                    tr9_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(204.0f * a));
                    tr9_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_dep[pidx] = drop_depth;
                    roi_x9[pidx] = 2;
                } else if (px >= (w * 60u) / 100u && px < (w * 80u) / 100u) {
                    // Vanilla snow.png white (255, 255, 255) * 0.90
                    const float a = 0.90f;
                    tr9_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(255.0f * a));
                    tr9_dep[pidx] = 0.0f;
                    roi_x9[pidx] = 3;
                } else if (px >= (w * 84u) / 100u && px < (w * 96u) / 100u) {
                    roi_x9[pidx] = 4;
                }
            }
        }
        metality_texture_upload_region(ctx, tr9_col_tex, 0, 0, 0, w, h, tr9_rgba.data(), w * 4u);
        metality_texture_upload_region(ctx, tr9_dep_tex, 0, 0, 0, w, h, tr9_dep.data(), w * 4u);

        auto eval_x9_rain = [&](MetalityPackHandle pk, const char* label) {
            for (int iter = 0; iter < 3; ++iter) {
                MetalityWorldFrameUniforms fx9 = make_high_uniforms(cx9, cy9, cz9, 0.25f, 0.85f, 0.20f); // daytime rainy overcast
                fx9.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fx9.prev_view_proj[12] = 999.0f;
                fx9.rain_strength = 0.85f;
                fx9.user_params[0] = 0.0f;
                fx9.lighting_params[3] = 0.0f;
                metality_pack_set_translucent_layer(ctx, pk, tr9_col_tex, tr9_dep_tex);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_x9.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_x9.data(), w * 4u);
                REQUIRE(metality_pack_execute(ctx, pk, scene_x9, ctex_hdr, dtex, &fx9), "Test X9 execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X9 timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, 0u, y0, w, y1 - y0, 0.05f, 0.02f);

            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            struct RgbBand {
                double r = 0.0, g = 0.0, b = 0.0, l = 0.0;
                uint32_t n = 0u;
                float avg_r() const { return n ? static_cast<float>(r / n) : 0.0f; }
                float avg_g() const { return n ? static_cast<float>(g / n) : 0.0f; }
                float avg_b() const { return n ? static_cast<float>(b / n) : 0.0f; }
                float avg_l() const { return n ? static_cast<float>(l / n) : 0.0f; }
            };
            RgbBand rain{}, drop{}, snow{}, bg{};
            for (uint32_t py = y0; py < y1; ++py) {
                for (uint32_t px = 0; px < w; ++px) {
                    const size_t i = static_cast<size_t>(py) * w + px;
                    const int tg = roi_x9[i];
                    if (tg == 0) continue;
                    const float r = decode_fp16(p16[i * 4u + 0u]);
                    const float g = decode_fp16(p16[i * 4u + 1u]);
                    const float b = decode_fp16(p16[i * 4u + 2u]);
                    const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    RgbBand& dst = (tg == 1) ? rain : ((tg == 2) ? drop : ((tg == 3) ? snow : bg));
                    dst.r += r; dst.g += g; dst.b += b; dst.l += l;
                    ++dst.n;
                }
            }
            std::printf("[Test X9 ClearRain %-6s] Rain(RGB=%.3f/%.3f/%.3f L=%.3f) | Drop(RGB=%.3f/%.3f/%.3f L=%.3f) | Snow(RGB=%.3f/%.3f/%.3f L=%.3f) | Bg(RGB=%.3f/%.3f/%.3f L=%.3f)\n",
                        label,
                        rain.avg_r(), rain.avg_g(), rain.avg_b(), rain.avg_l(),
                        drop.avg_r(), drop.avg_g(), drop.avg_b(), drop.avg_l(),
                        snow.avg_r(), snow.avg_g(), snow.avg_b(), snow.avg_l(),
                        bg.avg_r(), bg.avg_g(), bg.avg_b(), bg.avg_l());
            REQUIRE(rain.n >= 500u && drop.n >= 500u && snow.n >= 500u && bg.n >= 300u,
                    "Test X9 must resolve rain, drop, snow, and bg bands");
            REQUIRE((rain.avg_b() - rain.avg_r()) < 0.14f && rain.avg_b() / std::max(rain.avg_r(), 0.05f) < 1.35f &&
                    rain.avg_g() >= rain.avg_r() * 0.96f && std::fabs(rain.avg_l() - bg.avg_l()) < 0.18f,
                    "Falling rain streaks must be pale crystal-clear water tint rather than heavy cobalt blue");
            REQUIRE((drop.avg_b() - drop.avg_r()) < 0.14f && drop.avg_b() / std::max(drop.avg_r(), 0.05f) < 1.35f &&
                    drop.avg_g() >= drop.avg_r() * 0.96f && std::fabs(drop.avg_l() - bg.avg_l()) < 0.18f,
                    "Rain splash / water drip droplets must render pale crystal-clear translucent aqua");
            REQUIRE(snow.avg_l() > bg.avg_l() + 0.08f && std::fabs(snow.avg_b() - snow.avg_r()) < 0.08f,
                    "Snow flakes must stay bright neutral white and unaffected by rain tinting");
        };
        eval_x9_rain(pack_dusk, "Dusk");
        eval_x9_rain(pack_zenith, "Zenith");
        metality_texture_destroy(ctx, tr9_col_tex);
        metality_texture_destroy(ctx, tr9_dep_tex);
        metality_rt_scene_destroy(scene_x9);
    }

    // -------------------------------------------------------------------------
    // Regression Test X10 (Specular Halo Ring, Cave Corner Leak & Rain Drip Edge):
    //   X10a: Smooth GGX point-light specular tail on glossy obsidian (zero cutoff ring)
    //   X10b: Sealed cave with bright portal light (zero concave corner sunlight leak)
    //   X10c: Rain canopy drip-line (smooth C1 wet/dry transition without 1-block seam)
    // -------------------------------------------------------------------------
    {
        // X10a: Glossy obsidian PBR (wave_tag=12, sub=7) with close cyan dynamic light
        {
            std::vector<MetalityBlockMaterialEntry> pal_x10a = palette;
            pal_x10a.resize(4);
            for (int f = 0; f < 6; ++f) pal_x10a[3].face_sprites[f] = 1;
            pal_x10a[3].layer = METALITY_LAYER_SOLID;
            pal_x10a[3].is_opaque_full_cube = 1;
            pal_x10a[3].wave_tag = 12;
            pal_x10a[3].emissive_level = 7; // glossy dark stone / obsidian PBR
            pal_x10a[3].alpha = 255;

            std::vector<MetalityPackedQuad> q_s_10a(4096), q_c_10a(4096), q_t_10a(4096);
            MetalityMeshedSectionOutput mout_10a{};
            mout_10a.solid_quads = q_s_10a.data(); mout_10a.solid_quad_capacity = 4096;
            mout_10a.cutout_quads = q_c_10a.data(); mout_10a.cutout_quad_capacity = 4096;
            mout_10a.translucent_quads = q_t_10a.data(); mout_10a.translucent_quad_capacity = 4096;

            MetalityRtSceneHandle scene_10a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_10a != nullptr, "Failed to create Test X10a scene");

            std::vector<uint16_t> b_10a(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int py = 1; py <= 16; ++py) {
                    b_10a[pad_idx(px, py, 3)] = 3u; // obsidian wall at wz=2 (+Z face at z=3.0)
                }
            }
            {
                MetalityChunkSectionInput in10a{};
                in10a.block_material_ids = b_10a.data();
                in10a.packed_light = light.data();
                in10a.biome_tint_rgb = tint.data();
                in10a.palette_table = pal_x10a.data();
                in10a.palette_size = static_cast<uint32_t>(pal_x10a.size());
                in10a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in10a, &mout_10a), "Test X10a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_10a, 0, 4, 0,
                            q_s_10a.data(), mout_10a.solid_quad_count,
                            q_c_10a.data(), mout_10a.cutout_quad_count,
                            q_t_10a.data(), mout_10a.translucent_quad_count),
                        "Test X10a section upload failed");
            }
            const float light_10a[8] = {8.0f, 66.0f, 4.8f, 36.0f, 0.35f, 0.92f, 1.0f, 0.28f};
            metality_rt_scene_set_dynamic_lights(scene_10a, light_10a, 1u);

            const float cx10a = 8.0f, cy10a = 66.0f, cz10a = 9.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_10a, cx10a, cy10a, cz10a), "Test X10a TLAS failed");
            const std::vector<TestAabbBox> boxes_10a = {
                {0.0f, 58.0f, 2.0f, 16.0f, 76.0f, 3.0f, 0.14f, 0.10f, 0.22f, 1},
            };
            std::vector<uint16_t> col_10a;
            std::vector<float> dep_10a;
            std::vector<int> tag_10a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx10a, cy10a, cz10a, boxes_10a, col_10a, dep_10a, tag_10a);

            auto eval_10a = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 3; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_10a.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_10a.data(), w * 4u);
                    MetalityWorldFrameUniforms f10a = make_high_uniforms(cx10a, cy10a, cz10a, 0.2f, 0.5f, -0.8f);
                    f10a.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) f10a.prev_view_proj[12] = 999.0f;
                    f10a.dimension_id = -1;
                    f10a.fog_color[0] = 0.20f;
                    f10a.fog_color[1] = 0.03f;
                    f10a.fog_color[2] = 0.02f;
                    f10a.user_params[0] = 0.0f;
                    f10a.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_10a, ctex_hdr, dtex, &f10a), "Test X10a execute failed");
                    if (iter == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X10a timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, w / 4u, h / 4u, w / 2u, h / 2u, 0.03f, 0.05f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                float max_tail_step = 0.0f;
                float peak_l = 0.0f;
                uint32_t tail_n = 0u;
                for (uint32_t py = (h * 3u) / 8u; py <= (h * 5u) / 8u; py += 2u) {
                    for (uint32_t px = 8u; px + 9u < w; ++px) {
                        const size_t i0 = static_cast<size_t>(py) * w + px;
                        const size_t i1 = i0 + 1u;
                        if (tag_10a[i0] != 1 || tag_10a[i1] != 1) continue;
                        const float l0 = 0.2126f * decode_fp16(p16[i0 * 4u + 0u]) +
                                         0.7152f * decode_fp16(p16[i0 * 4u + 1u]) +
                                         0.0722f * decode_fp16(p16[i0 * 4u + 2u]);
                        const float l1 = 0.2126f * decode_fp16(p16[i1 * 4u + 0u]) +
                                         0.7152f * decode_fp16(p16[i1 * 4u + 1u]) +
                                         0.0722f * decode_fp16(p16[i1 * 4u + 2u]);
                        peak_l = std::max(peak_l, l0);
                        if (l0 > 0.015f && l0 < 0.20f && l1 > 0.015f && l1 < 0.20f) {
                            max_tail_step = std::max(max_tail_step, std::fabs(l1 - l0));
                            ++tail_n;
                        }
                    }
                }
                std::printf("[Test X10a SpecHalo %-6s] PeakL=%.3f MaxTailStep=%.4f (n=%u)\n",
                            label, peak_l, max_tail_step, tail_n);
                REQUIRE(tail_n >= 100u && peak_l > 0.30f, "Test X10a must resolve glossy specular halo & tail");
                REQUIRE(max_tail_step < 0.030f, "Point-light GGX specular tail on glossy PBR obsidian must fade smoothly with zero cutoff ring");
            };
            eval_10a(pack_dusk, "Dusk");
            eval_10a(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_10a);
        }

        // X10b: Sealed Overworld cave corner under noon sun + bright purple portal point light
        {
            MetalityRtSceneHandle scene_10b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_10b != nullptr, "Failed to create Test X10b scene");

            std::vector<uint16_t> b_10b(METALITY_PADDED_VOLUME, 0u);
            // Sealed room inside sec(0,4,0): floor y=65 (py=2), roof y=76 (py=13), back wall z=2 (pz=3), right wall x=12 (px=13)
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_10b[pad_idx(px, 2, pz)] = 1u;
                    b_10b[pad_idx(px, 13, pz)] = 1u;
                }
                for (int py = 2; py <= 13; ++py) {
                    b_10b[pad_idx(px, py, 3)] = 1u;
                }
            }
            for (int py = 2; py <= 13; ++py) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_10b[pad_idx(1, py, pz)] = 1u;
                    b_10b[pad_idx(13, py, pz)] = 1u;
                }
                for (int px = 1; px <= 13; ++px) {
                    b_10b[pad_idx(px, py, 16)] = 1u;
                }
            }
            {
                std::vector<MetalityPackedQuad> q_s_10b(4096), q_c_10b(4096), q_t_10b(4096);
                MetalityMeshedSectionOutput mout_10b{};
                mout_10b.solid_quads = q_s_10b.data(); mout_10b.solid_quad_capacity = 4096;
                mout_10b.cutout_quads = q_c_10b.data(); mout_10b.cutout_quad_capacity = 4096;
                mout_10b.translucent_quads = q_t_10b.data(); mout_10b.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in10b{};
                in10b.block_material_ids = b_10b.data();
                in10b.packed_light = light.data();
                in10b.biome_tint_rgb = tint.data();
                in10b.palette_table = palette.data();
                in10b.palette_size = static_cast<uint32_t>(palette.size());
                in10b.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in10b, &mout_10b), "Test X10b meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_10b, 0, 4, 0,
                            q_s_10b.data(), mout_10b.solid_quad_count,
                            q_c_10b.data(), mout_10b.cutout_quad_count,
                            q_t_10b.data(), mout_10b.translucent_quad_count),
                        "Test X10b section upload failed");
            }
            const float portal_10b[8] = {4.0f, 69.0f, 8.0f, 36.0f, 0.85f, 0.25f, 1.0f, 0.45f};
            metality_rt_scene_set_dynamic_lights(scene_10b, portal_10b, 1u);

            const float cx10b = 7.5f, cy10b = 69.0f, cz10b = 11.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_10b, cx10b, cy10b, cz10b), "Test X10b TLAS failed");
            const std::vector<TestAabbBox> boxes_10b = {
                { 0.0f, 65.0f,  2.0f, 13.0f, 66.0f, 15.0f, 0.55f, 0.48f, 0.58f, 1}, // floor
                { 0.0f, 76.0f,  2.0f, 13.0f, 77.0f, 15.0f, 0.55f, 0.48f, 0.58f, 4}, // ceiling
                { 0.0f, 66.0f,  2.0f, 12.0f, 76.0f,  3.0f, 0.55f, 0.48f, 0.58f, 2}, // back wall
                {12.0f, 66.0f,  2.0f, 13.0f, 76.0f, 15.0f, 0.55f, 0.48f, 0.58f, 3}, // right wall
            };
            std::vector<uint16_t> col_10b;
            std::vector<float> dep_10b;
            std::vector<int> tag_10b;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx10b, cy10b, cz10b, boxes_10b, col_10b, dep_10b, tag_10b);

            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_10b.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_10b.data(), w * 4u);
                MetalityWorldFrameUniforms f10b = make_high_uniforms(cx10b, cy10b, cz10b, 0.35f, 0.85f, 0.35f);
                f10b.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f10b.prev_view_proj[12] = 999.0f;
                f10b.user_params[0] = 0.0f;
                f10b.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_10b, ctex_hdr, dtex, &f10b), "Test X10b execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X10b timeout");
            }
            (void)assert_frame_healthy(rb_hdr_ptr, w, h, "Dusk_X10b", w / 4u, h / 4u, w / 2u, h / 2u, 0.02f, 0.05f);
            const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
            double corner_g_sum = 0.0, adj_g_sum = 0.0;
            float corner_max_l = 0.0f, adj_max_l = 0.0f;
            uint32_t corner_n = 0u, adj_n = 0u;
            for (uint32_t py = h / 3u; py < (h * 2u) / 3u; ++py) {
                uint32_t seam_px = 0u;
                for (uint32_t px = 4u; px + 4u < w; ++px) {
                    const size_t i = static_cast<size_t>(py) * w + px;
                    if (tag_10b[i] == 2 && tag_10b[i + 1u] == 3) {
                        seam_px = px;
                        break;
                    }
                }
                if (seam_px < 24u || seam_px + 12u >= w) continue;
                for (int dx = -2; dx <= 2; ++dx) {
                    const size_t ci = static_cast<size_t>(py) * w + static_cast<uint32_t>(static_cast<int>(seam_px) + dx);
                    const float cr = decode_fp16(p16[ci * 4u + 0u]);
                    const float cg = decode_fp16(p16[ci * 4u + 1u]);
                    const float cb = decode_fp16(p16[ci * 4u + 2u]);
                    const float cl = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
                    corner_g_sum += cg;
                    corner_max_l = std::max(corner_max_l, cl);
                    ++corner_n;
                }
                for (uint32_t px = seam_px - 20u; px <= seam_px - 8u; ++px) {
                    const size_t ai = static_cast<size_t>(py) * w + px;
                    if (tag_10b[ai] != 2) continue;
                    const float ar = decode_fp16(p16[ai * 4u + 0u]);
                    const float ag = decode_fp16(p16[ai * 4u + 1u]);
                    const float ab = decode_fp16(p16[ai * 4u + 2u]);
                    const float al = 0.2126f * ar + 0.7152f * ag + 0.0722f * ab;
                    adj_g_sum += ag;
                    adj_max_l = std::max(adj_max_l, al);
                    ++adj_n;
                }
            }
            const float corner_avg_g = corner_n ? static_cast<float>(corner_g_sum / corner_n) : 0.0f;
            const float adj_avg_g = adj_n ? static_cast<float>(adj_g_sum / adj_n) : 0.0f;
            std::printf("[Test X10b CornerLeak Dusk ] CornerAvgG=%.3f vs AdjAvgG=%.3f (dG=%.4f) | CornerMaxL=%.3f vs AdjMaxL=%.3f (n=%u/%u)\n",
                        corner_avg_g, adj_avg_g, corner_avg_g - adj_avg_g, corner_max_l, adj_max_l, corner_n, adj_n);
            REQUIRE(corner_n >= 40u && adj_n >= 80u, "Test X10b must resolve sealed cave concave corner & wall ROIs");
            REQUIRE((corner_avg_g - adj_avg_g) < 0.035f && corner_max_l < adj_max_l + 0.05f,
                    "Sealed cave concave corner must have zero sunlight leak even with bright purple portal light inside");
            metality_rt_scene_destroy(scene_10b);
        }

        // X10c: Rain canopy drip-line (x < 8 covered by roof, x >= 8 open sky -> smooth wet/dry floor gradient)
        {
            MetalityRtSceneHandle scene_10c = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_10c != nullptr, "Failed to create Test X10c scene");

            std::vector<uint16_t> b_10c(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_10c[pad_idx(px, 1, pz)] = 1u; // floor wy=64 (+Y at y=65)
                    if (px <= 8) {
                        b_10c[pad_idx(px, 7, pz)] = 1u; // opaque canopy roof covering wx < 8
                    }
                }
            }
            {
                std::vector<MetalityPackedQuad> q_s_10c(4096), q_c_10c(4096), q_t_10c(4096);
                MetalityMeshedSectionOutput mout_10c{};
                mout_10c.solid_quads = q_s_10c.data(); mout_10c.solid_quad_capacity = 4096;
                mout_10c.cutout_quads = q_c_10c.data(); mout_10c.cutout_quad_capacity = 4096;
                mout_10c.translucent_quads = q_t_10c.data(); mout_10c.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in10c{};
                in10c.block_material_ids = b_10c.data();
                in10c.packed_light = light.data();
                in10c.biome_tint_rgb = tint.data();
                in10c.palette_table = palette.data();
                in10c.palette_size = static_cast<uint32_t>(palette.size());
                in10c.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in10c, &mout_10c), "Test X10c meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_10c, 0, 4, 0,
                            q_s_10c.data(), mout_10c.solid_quad_count,
                            q_c_10c.data(), mout_10c.cutout_quad_count,
                            q_t_10c.data(), mout_10c.translucent_quad_count),
                        "Test X10c section upload failed");
            }
            const float cx10c = 8.0f, cy10c = 67.8f, cz10c = 13.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_10c, cx10c, cy10c, cz10c), "Test X10c TLAS failed");
            const std::vector<TestAabbBox> boxes_10c = {
                {0.0f, 64.0f, 2.0f, 16.0f, 65.0f, 12.0f, 0.36f, 0.56f, 0.24f, 1}, // grass floor
                {0.0f, 70.0f, 2.0f,  8.0f, 71.0f, 12.0f, 0.28f, 0.22f, 0.16f, 2}, // roof above camera
            };
            std::vector<uint16_t> col_10c;
            std::vector<float> dep_10c;
            std::vector<int> tag_10c;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx10c, cy10c, cz10c, boxes_10c, col_10c, dep_10c, tag_10c);

            auto eval_10c = [&](MetalityPackHandle pk, const char* label) {
                for (int iter = 0; iter < 3; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_10c.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_10c.data(), w * 4u);
                    MetalityWorldFrameUniforms f10c = make_high_uniforms(cx10c, cy10c, cz10c, 0.25f, 0.85f, 0.20f);
                    f10c.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) f10c.prev_view_proj[12] = 999.0f;
                    f10c.rain_strength = 0.85f;
                    f10c.user_params[0] = 0.0f;
                    f10c.lighting_params[3] = 0.0f;
                    REQUIRE(metality_pack_execute(ctx, pk, scene_10c, ctex_hdr, dtex, &f10c), "Test X10c execute failed");
                    if (iter == 2) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X10c timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, label, 0u, h / 12u, w, h / 4u, 0.03f, 0.05f);
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                const float f_10c = 1.0f / std::tan(1.22f * 0.5f);
                const float asp_10c = static_cast<float>(w) / static_cast<float>(h);
                float max_wet_step = 0.0f;
                float max_step_wx = 0.0f, max_step_wz = 0.0f, max_l0 = 0.0f, max_l1 = 0.0f;
                float wet_int_max_step = 0.0f;
                double dry_sum = 0.0, wet_sum = 0.0;
                uint32_t edge_n = 0u, dry_n = 0u, wet_n = 0u;
                for (uint32_t py = h / 12u; py <= (h * 30u) / 100u; py += 2u) {
                    for (uint32_t px = 4u; px + 5u < w; ++px) {
                        const size_t i0 = static_cast<size_t>(py) * w + px;
                        const size_t i1 = i0 + 1u;
                        if (tag_10c[i0] != 1 || tag_10c[i1] != 1 || dep_10c[i0] <= 1e-5f) continue;
                        const float dist_z = 0.05f / dep_10c[i0];
                        const float dx_uv = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (asp_10c / f_10c);
                        const float wx = cx10c + dx_uv * dist_z;
                        const float l0 = 0.2126f * decode_fp16(p16[i0 * 4u + 0u]) +
                                         0.7152f * decode_fp16(p16[i0 * 4u + 1u]) +
                                         0.0722f * decode_fp16(p16[i0 * 4u + 2u]);
                        const float l1 = 0.2126f * decode_fp16(p16[i1 * 4u + 0u]) +
                                         0.7152f * decode_fp16(p16[i1 * 4u + 1u]) +
                                         0.0722f * decode_fp16(p16[i1 * 4u + 2u]);
                        if (wx >= 6.5f && wx <= 9.5f) {
                            const float step = std::fabs(l1 - l0);
                            if (step > max_wet_step) {
                                max_wet_step = step;
                                max_step_wx = wx;
                                max_step_wz = cz10c - dist_z;
                                max_l0 = l0;
                                max_l1 = l1;
                            }
                            ++edge_n;
                        } else if (wx >= 3.5f && wx < 5.5f) {
                            dry_sum += l0; ++dry_n;
                        } else if (wx > 10.5f && wx <= 12.5f) {
                            wet_int_max_step = std::max(wet_int_max_step, std::fabs(l1 - l0));
                            wet_sum += l0; ++wet_n;
                        }
                    }
                }
                const float dry_avg = dry_n ? static_cast<float>(dry_sum / dry_n) : 0.0f;
                const float wet_avg = wet_n ? static_cast<float>(wet_sum / wet_n) : 0.0f;
                std::printf("[Test X10c RainEdge %-6s] DryAvg=%.3f WetAvg=%.3f MaxEdgeStep=%.4f@wx=%.2f,wz=%.2f(%.3f->%.3f) WetIntMaxStep=%.4f (edgeN=%u)\n",
                            label, dry_avg, wet_avg, max_wet_step, max_step_wx, max_step_wz, max_l0, max_l1, wet_int_max_step, edge_n);
                return (edge_n >= 100u && dry_n >= 40u && wet_n >= 40u && max_wet_step < 0.025f);
            };
            const bool ok_dusk = eval_10c(pack_dusk, "Dusk");
            const bool ok_zenith = eval_10c(pack_zenith, "Zenith");
            REQUIRE(ok_dusk && ok_zenith, "Rain wet/dry boundary under canopy eave must blend softly without a sharp 1-block seam");
            metality_rt_scene_destroy(scene_10c);
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test X11 (Meteor Dusk Artistic Soft-Field Overhaul):
    //   X11a: Low sandstone cave ceiling 2 blocks above stepped lava pool
    //         (must render warmly & smoothly with zero sharp 1x1 orange voxel squares)
    //   X11b: Lush Cave flat wall lit by 12 scattered close/grazing glow emitters +
    //         side stone ledge (zero pitch-black curved arcs or circular cutoff rings)
    // -------------------------------------------------------------------------
    {
        // X11a: Sandstone tunnel ceiling directly above flowing/stepped lava (exact Image 1 repro)
        {
            std::vector<MetalityBlockMaterialEntry> pal_11a = palette;
            pal_11a.resize(4);
            for (int f = 0; f < 6; ++f) pal_11a[3].face_sprites[f] = 3;
            pal_11a[3].layer = METALITY_LAYER_SOLID;
            pal_11a[3].is_opaque_full_cube = 0; // flowing/source lava must never cull adjacent ceiling/wall faces
            pal_11a[3].wave_tag = 4; // lava emitter
            pal_11a[3].emissive_level = 15;
            pal_11a[3].alpha = 255;

            MetalityRtSceneHandle scene_11a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_11a != nullptr, "Failed to create Test X11a scene");

            std::vector<uint16_t> b_11a(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_11a[pad_idx(px, 1, pz)] = 1u; // sandstone floor wy=64
                    b_11a[pad_idx(px, 6, pz)] = 1u; // sandstone ceiling wy=69 (bottom y=69.0)
                    b_11a[pad_idx(px, 7, pz)] = 1u; // double-thick roof wy=70 (ceiling blocks buried on 5 sides)
                }
            }
            for (int py = 1; py <= 6; ++py) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_11a[pad_idx(1, py, pz)] = 1u;
                    b_11a[pad_idx(16, py, pz)] = 1u;
                }
                for (int px = 1; px <= 16; ++px) {
                    b_11a[pad_idx(px, py, 2)] = 1u;
                    b_11a[pad_idx(px, py, 16)] = 1u;
                }
            }
            // Lower lava pool at wy=65 + sandstone step wy=66..67 + 3 L-shaped lava blocks at wy=68 touching underside of wy=69 ceiling
            for (int px = 6; px <= 11; ++px) {
                for (int pz = 6; pz <= 8; ++pz) {
                    b_11a[pad_idx(px, 2, pz)] = 3u; // lava wy=65
                }
            }
            b_11a[pad_idx(7, 3, 6)] = 1u;  // stepped sandstone block wy=66
            b_11a[pad_idx(7, 4, 6)] = 1u;  // stepped sandstone block wy=67
            b_11a[pad_idx(8, 5, 6)] = 3u;  // lava wy=68 right beneath wy=69 ceiling!
            b_11a[pad_idx(9, 5, 6)] = 3u;  // lava wy=68 right beneath wy=69 ceiling!
            b_11a[pad_idx(9, 5, 7)] = 3u;  // L-shaped 3 lava blocks matching Image 1's 3 squares!
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_11a{};
                mout_11a.solid_quads = q_s.data(); mout_11a.solid_quad_capacity = 4096;
                mout_11a.cutout_quads = q_c.data(); mout_11a.cutout_quad_capacity = 4096;
                mout_11a.translucent_quads = q_t.data(); mout_11a.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in11a{};
                in11a.block_material_ids = b_11a.data();
                in11a.packed_light = light.data();
                in11a.biome_tint_rgb = tint.data();
                in11a.palette_table = pal_11a.data();
                in11a.palette_size = static_cast<uint32_t>(pal_11a.size());
                in11a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in11a, &mout_11a), "Test X11a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_11a, 0, 4, 0,
                            q_s.data(), mout_11a.solid_quad_count,
                            q_c.data(), mout_11a.cutout_quad_count,
                            q_t.data(), mout_11a.translucent_quad_count),
                        "Test X11a upload failed");
            }
            const float cx11a = 8.0f, cy11a = 67.6f, cz11a = 12.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_11a, cx11a, cy11a, cz11a), "Test X11a TLAS failed");
            const std::vector<TestAabbBox> boxes_11a = {
                {1.0f, 64.0f, 2.0f, 15.0f, 65.0f, 15.0f, 0.76f, 0.68f, 0.48f, 1}, // sandstone floor
                {1.0f, 69.0f, 2.0f, 15.0f, 70.0f, 15.0f, 0.76f, 0.68f, 0.48f, 2}, // sandstone ceiling directly above wy=68 lava
                {1.0f, 65.0f, 1.0f, 15.0f, 69.0f,  2.0f, 0.76f, 0.68f, 0.48f, 3}, // back sandstone wall
                {6.0f, 65.0f, 5.0f,  7.0f, 68.0f,  6.0f, 0.76f, 0.68f, 0.48f, 1}, // stepped sandstone block
            };
            std::vector<uint16_t> col_11a;
            std::vector<float> dep_11a;
            std::vector<int> tag_11a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx11a, cy11a, cz11a, boxes_11a, col_11a, dep_11a, tag_11a);

            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_11a.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_11a.data(), w * 4u);
                MetalityWorldFrameUniforms f11a = make_high_uniforms(cx11a, cy11a, cz11a, 0.0f, -0.70f, -0.71f);
                f11a.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f11a.prev_view_proj[12] = 999.0f;
                f11a.user_params[0] = 0.0f;
                f11a.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_11a, ctex_hdr, dtex, &f11a), "Test X11a execute failed");
                if (iter == 1) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X11a timeout");
            }
            const FrameHealthStats st_ceil = assert_frame_healthy(rb_hdr_ptr, w, h, "Dusk X11a", w / 6u, (h * 58u) / 100u, (w * 2u) / 3u, h / 4u, 0.02f, 0.02f);
            const uint16_t* p16a = static_cast<const uint16_t*>(rb_hdr_ptr);
            double cl_sum = 0.0;
            float min_cl = 1e9f, min_cb = 1e9f, max_cl = 0.0f, max_ceil_step = 0.0f;
            uint32_t cl_n = 0u;
            for (uint32_t py = (h * 54u) / 100u; py <= (h * 84u) / 100u; ++py) {
                for (uint32_t px = w / 6u; px + 1u < (w * 5u) / 6u; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w + px;
                    const size_t i1 = i0 + 1u;
                    if (tag_11a[i0] != 2 || tag_11a[i1] != 2) continue;
                    if (tag_11a[i0 - 1u] != 2 || tag_11a[i1 + 1u] != 2) continue;
                    const float b0 = decode_fp16(p16a[i0 * 4u + 2u]);
                    const float l0 = 0.2126f * decode_fp16(p16a[i0 * 4u + 0u]) +
                                     0.7152f * decode_fp16(p16a[i0 * 4u + 1u]) +
                                     0.0722f * b0;
                    const float l1 = 0.2126f * decode_fp16(p16a[i1 * 4u + 0u]) +
                                     0.7152f * decode_fp16(p16a[i1 * 4u + 1u]) +
                                     0.0722f * decode_fp16(p16a[i1 * 4u + 2u]);
                    cl_sum += l0;
                    min_cl = std::min(min_cl, l0);
                    min_cb = std::min(min_cb, b0);
                    max_cl = std::max(max_cl, l0);
                    max_ceil_step = std::max(max_ceil_step, std::fabs(l1 - l0));
                    ++cl_n;
                }
            }
            const float avg_cl = cl_n ? static_cast<float>(cl_sum / cl_n) : 0.0f;
            std::printf("[Test X11a LavaCeil Dusk ] Avg=%.3f Min=%.3f Max=%.3f MinB=%.3f MaxCeilStep=%.4f (R=%.3f,B=%.3f,n=%u)\n",
                        avg_cl, min_cl, max_cl, min_cb, max_ceil_step, st_ceil.roi_avg_r, st_ceil.roi_avg_b, cl_n);
            REQUIRE(cl_n >= 400u && avg_cl >= 0.08f && min_cl >= 0.03f && max_cl < 0.92f && st_ceil.roi_avg_b >= 0.06f && st_ceil.roi_avg_r > st_ceil.roi_avg_b,
                    "Sandstone tunnel ceiling directly over lava must stay warmly & smoothly lit without molten orange emission");
            REQUIRE(max_ceil_step < 0.035f,
                    "Sandstone ceiling over lava must have zero sharp 1x1 orange voxel square patches");
            metality_rt_scene_destroy(scene_11a);
        }

        // X11b: Lush Cave stone/moss wall with 12 scattered close/grazing glow emitters + protruding ledge
        {
            MetalityRtSceneHandle scene_11b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_11b != nullptr, "Failed to create Test X11b scene");

            std::vector<uint16_t> b_11b(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_11b[pad_idx(px, 1, pz)] = 1u;  // floor wy=64
                    b_11b[pad_idx(px, 10, pz)] = 1u; // sealed roof wy=73
                }
                for (int py = 1; py <= 10; ++py) {
                    b_11b[pad_idx(px, py, 3)] = 1u;  // flat back wall wz=2 (+Z face z=3.0)
                    b_11b[pad_idx(px, py, 16)] = 1u; // behind camera
                }
            }
            for (int py = 1; py <= 10; ++py) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_11b[pad_idx(1, py, pz)] = 1u;
                    b_11b[pad_idx(16, py, pz)] = 1u;
                }
            }
            // Side protruding stone ledge at wx=4, wy=66..68, wz=3 to cast soft penumbra onto flat wall
            b_11b[pad_idx(5, 3, 4)] = 1u;
            b_11b[pad_idx(5, 4, 4)] = 1u;
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_11b{};
                mout_11b.solid_quads = q_s.data(); mout_11b.solid_quad_capacity = 4096;
                mout_11b.cutout_quads = q_c.data(); mout_11b.cutout_quad_capacity = 4096;
                mout_11b.translucent_quads = q_t.data(); mout_11b.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in11b{};
                in11b.block_material_ids = b_11b.data();
                in11b.packed_light = light.data();
                in11b.biome_tint_rgb = tint.data();
                in11b.palette_table = palette.data();
                in11b.palette_size = static_cast<uint32_t>(palette.size());
                in11b.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in11b, &mout_11b), "Test X11b meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_11b, 0, 4, 0,
                            q_s.data(), mout_11b.solid_quad_count,
                            q_c.data(), mout_11b.cutout_quad_count,
                            q_t.data(), mout_11b.translucent_quad_count),
                        "Test X11b upload failed");
            }
            const float lush_lights[12 * 8] = {
                6.2f, 67.5f, 3.38f, 16.0f, 1.00f, 0.72f, 0.34f, 0.25f, // 0.38m very close glow berry
                8.4f, 68.1f, 3.60f, 18.0f, 0.96f, 0.74f, 0.38f, 0.28f, // 0.60m close glow berry
                5.3f, 66.2f, 4.10f, 20.0f, 0.90f, 0.78f, 0.45f, 0.30f, // partially grazed by ledge
                10.5f, 66.8f, 4.40f, 18.0f, 0.88f, 0.72f, 0.36f, 0.25f,
                7.5f, 69.2f, 4.80f, 22.0f, 1.00f, 0.75f, 0.35f, 0.30f,
                11.8f, 68.5f, 5.20f, 16.0f, 0.85f, 0.82f, 0.55f, 0.25f,
                3.4f, 68.8f, 5.00f, 20.0f, 0.98f, 0.72f, 0.32f, 0.30f, // casts soft ledge shadow rightward
                9.2f, 65.4f, 5.40f, 16.0f, 0.78f, 0.88f, 0.72f, 0.22f,
                6.8f, 65.8f, 6.20f, 18.0f, 0.95f, 0.74f, 0.38f, 0.28f,
                12.2f, 66.0f, 6.60f, 18.0f, 0.92f, 0.76f, 0.42f, 0.28f,
                8.0f, 67.2f, 7.20f, 24.0f, 1.00f, 0.78f, 0.42f, 0.35f,
                5.5f, 70.0f, 8.20f, 20.0f, 0.94f, 0.72f, 0.36f, 0.30f,
            };
            metality_rt_scene_set_dynamic_lights(scene_11b, lush_lights, 12u);

            const float cx11b = 8.0f, cy11b = 67.2f, cz11b = 11.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_11b, cx11b, cy11b, cz11b), "Test X11b TLAS failed");
            const std::vector<TestAabbBox> boxes_11b = {
                {1.0f, 64.0f, 2.0f, 15.0f, 65.0f, 15.0f, 0.32f, 0.44f, 0.26f, 2}, // moss floor
                {1.0f, 65.0f, 2.0f, 15.0f, 73.0f,  3.0f, 0.40f, 0.44f, 0.42f, 1}, // flat lush cave wall
                {4.0f, 66.0f, 3.0f,  5.0f, 68.0f,  4.0f, 0.42f, 0.42f, 0.44f, 3}, // protruding stone ledge
            };
            std::vector<uint16_t> col_11b;
            std::vector<float> dep_11b;
            std::vector<int> tag_11b;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx11b, cy11b, cz11b, boxes_11b, col_11b, dep_11b, tag_11b);

            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_11b.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_11b.data(), w * 4u);
                MetalityWorldFrameUniforms f11b = make_high_uniforms(cx11b, cy11b, cz11b, 0.2f, 0.7f, -0.68f);
                f11b.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f11b.prev_view_proj[12] = 999.0f;
                f11b.user_params[0] = 0.0f;
                f11b.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_11b, ctex_hdr, dtex, &f11b), "Test X11b execute failed");
                if (iter == 1) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X11b timeout");
            }
            const FrameHealthStats st_wall = assert_frame_healthy(rb_hdr_ptr, w, h, "Dusk X11b", w / 4u, (h * 30u) / 100u, w / 2u, (h * 45u) / 100u, 0.03f, 0.0f);
            const uint16_t* p16b = static_cast<const uint16_t*>(rb_hdr_ptr);
            float min_wall_l = 1e9f, max_wall_step = 0.0f;
            uint32_t wall_n = 0u, blk_n = 0u;
            for (uint32_t py = (h * 26u) / 100u; py + 1u < (h * 78u) / 100u; ++py) {
                for (uint32_t px = (w * 20u) / 100u; px + 1u < (w * 85u) / 100u; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w + px;
                    const size_t i1 = i0 + 1u;
                    const size_t iU = i0 + w;
                    if (tag_11b[i0] != 1 || tag_11b[i1] != 1 || tag_11b[iU] != 1) continue;
                    // Skip 2px margin around ledge (tag 3) silhouette
                    if (tag_11b[i0 - 1u] != 1 || tag_11b[i1 + 1u] != 1 || tag_11b[i0 - w] != 1) continue;
                    const float l0 = 0.2126f * decode_fp16(p16b[i0 * 4u + 0u]) +
                                     0.7152f * decode_fp16(p16b[i0 * 4u + 1u]) +
                                     0.0722f * decode_fp16(p16b[i0 * 4u + 2u]);
                    const float l1 = 0.2126f * decode_fp16(p16b[i1 * 4u + 0u]) +
                                     0.7152f * decode_fp16(p16b[i1 * 4u + 1u]) +
                                     0.0722f * decode_fp16(p16b[i1 * 4u + 2u]);
                    const float lU = 0.2126f * decode_fp16(p16b[iU * 4u + 0u]) +
                                     0.7152f * decode_fp16(p16b[iU * 4u + 1u]) +
                                     0.0722f * decode_fp16(p16b[iU * 4u + 2u]);
                    min_wall_l = std::min(min_wall_l, l0);
                    if (l0 < 0.03f) ++blk_n;
                    max_wall_step = std::max(max_wall_step, std::max(std::fabs(l1 - l0), std::fabs(lU - l0)));
                    ++wall_n;
                }
            }
            std::printf("[Test X11b LushWall Dusk ] Avg=%.3f Min=%.3f Black=%u MaxWallStep=%.4f (n=%u)\n",
                        st_wall.roi_avg_luma, min_wall_l, blk_n, max_wall_step, wall_n);
            REQUIRE(wall_n >= 1000u && blk_n == 0u && min_wall_l >= 0.045f,
                    "Lush Cave wall lit by 12 emitters must have zero pitch-black curved arcs or trenches");
            REQUIRE(max_wall_step < 0.035f,
                    "Lush Cave wall lighting must transition softly with zero sharp circular cutoff rings");
            metality_rt_scene_destroy(scene_11b);
        }

        // X12a: Protruding Overhang + Recessed Lower Ore Alcove (with 8 Behind-Wall Tile Distractors)
        {
            MetalityRtSceneHandle scene_12a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_12a != nullptr, "Failed to create Test X12a scene");

            std::vector<uint16_t> b_12a(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_12a[pad_idx(px, 1, pz)] = 1u;  // floor wy=64
                    b_12a[pad_idx(px, 10, pz)] = 1u; // sealed roof wy=73
                }
                for (int py = 1; py <= 10; ++py) {
                    b_12a[pad_idx(px, py, 1)] = 1u;  // outer seal wy=[64..73], wz=0
                    b_12a[pad_idx(px, py, 5)] = 1u;  // cave back wall wz=4 (front face z=5.0)
                    b_12a[pad_idx(px, py, 16)] = 1u; // behind camera wz=15
                }
            }
            for (int py = 1; py <= 10; ++py) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_12a[pad_idx(1, py, pz)] = 1u;
                    b_12a[pad_idx(16, py, pz)] = 1u;
                }
            }
            // Protruding upper ore block at wx=8, wy=69, wz=5 (directly overhanging recessed lower block at wz=4)
            b_12a[pad_idx(9, 6, 6)] = 1u;
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_12a{};
                mout_12a.solid_quads = q_s.data(); mout_12a.solid_quad_capacity = 4096;
                mout_12a.cutout_quads = q_c.data(); mout_12a.cutout_quad_capacity = 4096;
                mout_12a.translucent_quads = q_t.data(); mout_12a.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in12a{};
                in12a.block_material_ids = b_12a.data();
                in12a.packed_light = light.data();
                in12a.biome_tint_rgb = tint.data();
                in12a.palette_table = palette.data();
                in12a.palette_size = static_cast<uint32_t>(palette.size());
                in12a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in12a, &mout_12a), "Test X12a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_12a, 0, 4, 0,
                            q_s.data(), mout_12a.solid_quad_count,
                            q_c.data(), mout_12a.cutout_quad_count,
                            q_t.data(), mout_12a.translucent_quad_count),
                        "Test X12a upload failed");
            }
            // 8 bright occluded distractors behind the wz=4 cave wall in the same 32x32 screen tile + 1 visible torch
            const float x12a_lights[9 * 8] = {
                7.5f, 68.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                8.5f, 68.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                9.5f, 68.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                10.5f, 68.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                7.5f, 69.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                8.5f, 69.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                9.5f, 69.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                10.5f, 69.5f, 2.5f, 45.0f, 0.20f, 0.65f, 1.00f, 0.35f,
                6.0f, 70.2f, 7.5f, 28.0f, 1.00f, 0.72f, 0.34f, 0.35f, // visible warm torch
            };
            metality_rt_scene_set_dynamic_lights(scene_12a, x12a_lights, 9u);

            const float cx12a = 8.5f, cy12a = 68.5f, cz12a = 10.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_12a, cx12a, cy12a, cz12a), "Test X12a TLAS failed");
            const std::vector<TestAabbBox> boxes_12a = {
                {1.0f, 64.0f, 4.0f, 15.0f, 65.0f, 15.0f, 0.32f, 0.44f, 0.26f, 2}, // moss floor
                {1.0f, 65.0f, 4.0f,  8.0f, 73.0f,  5.0f, 0.46f, 0.46f, 0.48f, 1}, // cave wall left
                {9.0f, 65.0f, 4.0f, 15.0f, 73.0f,  5.0f, 0.46f, 0.46f, 0.48f, 1}, // adjacent cave wall right
                {8.0f, 65.0f, 4.0f,  9.0f, 68.0f,  5.0f, 0.46f, 0.46f, 0.48f, 1}, // cave wall below
                {8.0f, 70.0f, 4.0f,  9.0f, 73.0f,  5.0f, 0.46f, 0.46f, 0.48f, 1}, // cave wall above
                {8.0f, 68.0f, 4.0f,  9.0f, 69.0f,  5.0f, 0.24f, 0.24f, 0.25f, 3}, // recessed lower dark ore block
                {8.0f, 69.0f, 5.0f,  9.0f, 70.0f,  6.0f, 0.30f, 0.30f, 0.31f, 4}, // protruding upper ore block
            };
            std::vector<uint16_t> col_12a;
            std::vector<float> dep_12a;
            std::vector<int> tag_12a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx12a, cy12a, cz12a, boxes_12a, col_12a, dep_12a, tag_12a);

            for (int iter = 0; iter < 2; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_12a.data(), w * 8u);
                metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_12a.data(), w * 4u);
                MetalityWorldFrameUniforms f12a = make_high_uniforms(cx12a, cy12a, cz12a, 0.2f, 0.7f, -0.68f);
                f12a.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f12a.prev_view_proj[12] = 999.0f;
                f12a.user_params[0] = 0.0f;
                f12a.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_12a, ctex_hdr, dtex, &f12a), "Test X12a execute failed");
                if (iter == 1) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X12a timeout");
            }

            const uint16_t* p16_12a = static_cast<const uint16_t*>(rb_hdr_ptr);
            float min_ore_l = 1e9f, max_ore_step = 0.0f, max_wall_step_12a = 0.0f;
            double ore_sum = 0.0;
            uint32_t ore_n = 0u, ore_blk = 0u, wall_n_12a = 0u;
            for (uint32_t py = 2u; py + 2u < h; ++py) {
                for (uint32_t px = 2u; px + 2u < w; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w + px;
                    const int t0 = tag_12a[i0];
                    if (t0 != 3 && t0 != 1) continue;
                    if (tag_12a[i0 - 1u] != t0 || tag_12a[i0 + 1u] != t0 ||
                        tag_12a[i0 - w] != t0 || tag_12a[i0 + w] != t0) continue;
                    auto lum_px = [&](size_t idx) {
                        return 0.2126f * decode_fp16(p16_12a[idx * 4u + 0u]) +
                               0.7152f * decode_fp16(p16_12a[idx * 4u + 1u]) +
                               0.0722f * decode_fp16(p16_12a[idx * 4u + 2u]);
                    };
                    const float l0 = lum_px(i0);
                    const float l1 = lum_px(i0 + 1u);
                    const float lU = lum_px(i0 + w);
                    const float step = std::max(std::fabs(l1 - l0), std::fabs(lU - l0));
                    if (t0 == 3) {
                        min_ore_l = std::min(min_ore_l, l0);
                        ore_sum += l0;
                        if (l0 < 0.045f) ++ore_blk;
                        max_ore_step = std::max(max_ore_step, step);
                        ++ore_n;
                    } else if (px >= w / 2u && py >= h / 4u && py <= (h * 3u) / 4u) {
                        max_wall_step_12a = std::max(max_wall_step_12a, step);
                        ++wall_n_12a;
                    }
                }
            }
            const float avg_ore_l = ore_n ? static_cast<float>(ore_sum / ore_n) : 0.0f;
            std::printf("[Test X12a OverhangOreAlcove Dusk ] Ore(avg=%.3f,min=%.3f,blk=%u,step=%.4f,n=%u) | AdjWallStep=%.4f(n=%u)\n",
                        avg_ore_l, min_ore_l, ore_blk, max_ore_step, ore_n, max_wall_step_12a, wall_n_12a);
            REQUIRE(ore_n >= 40u && wall_n_12a >= 200u, "Test X12a must resolve recessed ore alcove and adjacent wall");
            REQUIRE(ore_blk == 0u && min_ore_l >= 0.045f,
                    "Recessed lower dark ore under protruding overhang must stay smoothly lit (no pitch-black cutout)");
            REQUIRE(max_ore_step < 0.045f && max_wall_step_12a < 0.045f,
                    "Overhang shadow transition on recessed alcove & adjacent wall must be soft (no razor/double wall stripe)");
            metality_rt_scene_destroy(scene_12a);
        }

        // X12b: 2,400+ Closer Behind-Camera Emitters Must Never Evict Distant 85m In-View Torch (Dusk & Zenith)
        {
            MetalityRtSceneHandle scene_12b = metality_rt_scene_create(ctx, 32u, false);
            REQUIRE(scene_12b != nullptr, "Failed to create Test X12b scene");

            std::vector<MetalityBlockMaterialEntry> pal_12b = palette;
            pal_12b.resize(3);
            for (int f = 0; f < 6; ++f) pal_12b[2].face_sprites[f] = 2;
            pal_12b[2].layer = METALITY_LAYER_SOLID;
            pal_12b[2].is_opaque_full_cube = 1;
            pal_12b[2].wave_tag = 5;
            pal_12b[2].emissive_level = 15;
            pal_12b[2].alpha = 255;

            // 6 behind-camera sections filled with 3D glowstone checkerboard -> 6 * 512 = 3,072 emissive clusters (>2048 cap!)
            std::vector<uint16_t> b_crowd(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 16; py += 2) {
                for (int pz = 1; pz <= 16; pz += 2) {
                    for (int px = 1; px <= 16; px += 2) {
                        b_crowd[pad_idx(px, py, pz)] = 2u;
                    }
                }
            }
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_c{};
                mout_c.solid_quads = q_s.data(); mout_c.solid_quad_capacity = 4096;
                mout_c.cutout_quads = q_c.data(); mout_c.cutout_quad_capacity = 4096;
                mout_c.translucent_quads = q_t.data(); mout_c.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in_c{};
                in_c.block_material_ids = b_crowd.data();
                in_c.packed_light = light.data();
                in_c.biome_tint_rgb = tint.data();
                in_c.palette_table = pal_12b.data();
                in_c.palette_size = static_cast<uint32_t>(pal_12b.size());
                in_c.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_c, &mout_c), "Test X12b crowd meshing failed");
                for (int sz = 1; sz <= 3; ++sz) {
                    for (int sx = -1; sx <= 0; ++sx) {
                        REQUIRE(metality_rt_scene_update_section_v2(
                                    ctx, scene_12b, sx, 3, sz,
                                    q_s.data(), mout_c.solid_quad_count,
                                    q_c.data(), mout_c.cutout_quad_count,
                                    q_t.data(), mout_c.translucent_quad_count),
                                "Test X12b crowd upload failed");
                    }
                }

                // Target dark stone wall in section (0, 3, -6): wz = -96 + 9 = -87m (front face z = -86.0f)
                std::vector<uint16_t> b_wall(METALITY_PADDED_VOLUME, 0u);
                for (int py = 1; py <= 16; ++py) {
                    for (int px = 1; px <= 16; ++px) {
                        b_wall[pad_idx(px, py, 10)] = 1u;
                    }
                }
                in_c.block_material_ids = b_wall.data();
                REQUIRE(metality_mesh_chunk_section_neon(&in_c, &mout_c), "Test X12b wall meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_12b, 0, 3, -6,
                            q_s.data(), mout_c.solid_quad_count,
                            q_c.data(), mout_c.cutout_quad_count,
                            q_t.data(), mout_c.translucent_quad_count),
                        "Test X12b wall upload failed");
            }

            auto eval_12b = [&](MetalityPackHandle pk, const char* tag, bool enable_torch, float& out_r, float& out_b) {
                if (enable_torch) {
                    const float dl[8] = {8.0f, 56.0f, -84.0f, 22.0f, 1.00f, 0.56f, 0.14f, 0.35f};
                    metality_rt_scene_set_dynamic_lights(scene_12b, dl, 1u);
                } else {
                    metality_rt_scene_set_dynamic_lights(scene_12b, nullptr, 0u);
                }
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_12b, 8.0f, 56.0f, 0.0f), "Test X12b TLAS failed");
                const uint64_t fid = metality_begin_frame(ctx);
                metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.50f, 0.50f, 0.50f, 1.0f, dtex, 0.05f / 86.0f);
                MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 56.0f, 0.0f, 0.0f, -0.80f, -0.60f);
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_12b, ctex_hdr, dtex, &fu), "Test X12b execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X12b timeout");
                const FrameHealthStats st = assert_frame_healthy(
                    rb_hdr_ptr, w, h, tag, (w / 2u) - 8u, (h / 2u) - 8u, 16u, 16u, 0.002f, 0.0f);
                out_r = st.roi_avg_r;
                out_b = st.roi_avg_b;
                return st.roi_avg_luma;
            };

            for (int pk_i = 0; pk_i < 2; ++pk_i) {
                MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
                const char* tag = (pk_i == 0) ? "Dusk" : "Zenith";
                float dr = 0, db = 0, lr = 0, lb = 0;
                const float dark_l = eval_12b(pk, tag, false, dr, db);
                const float lit_l  = eval_12b(pk, tag, true, lr, lb);
                std::printf("[Test X12b FarLightCrowd %-6s] Dark86m=%.4f | Lit86m=%.4f (R=%.3f,B=%.3f)\n",
                            tag, dark_l, lit_l, lr, lb);
                REQUIRE(lit_l > dark_l + 0.030f && lr > lb,
                        "In-view 85m torch must remain brightly lit despite 3,072 closer distractors behind camera");
            }
            metality_rt_scene_destroy(scene_12b);
        }

        // X13a: Clustered Tile Light Grid on Multi-Depth Stained-Glass Lobby (zero 32x32 tile seams despite 80 sky decoys)
        {
            MetalityRtSceneHandle scene_13a = metality_rt_scene_create(ctx, 32u, false);
            REQUIRE(scene_13a != nullptr, "Failed to create Test X13a scene");
            std::vector<uint16_t> b_13a(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_13a[pad_idx(px, 1, pz)] = 1u;
                    b_13a[pad_idx(px, 12, pz)] = 1u;
                }
                for (int py = 1; py <= 12; ++py) {
                    b_13a[pad_idx(px, py, 3)] = 1u; // back wall wz=2 (+Z face z=3.0)
                }
            }
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_13a{};
                mout_13a.solid_quads = q_s.data(); mout_13a.solid_quad_capacity = 4096;
                mout_13a.cutout_quads = q_c.data(); mout_13a.cutout_quad_capacity = 4096;
                mout_13a.translucent_quads = q_t.data(); mout_13a.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in_13a{};
                in_13a.block_material_ids = b_13a.data();
                in_13a.packed_light = light.data();
                in_13a.biome_tint_rgb = tint.data();
                in_13a.palette_table = palette.data();
                in_13a.palette_size = static_cast<uint32_t>(palette.size());
                in_13a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_13a, &mout_13a), "Test X13a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_13a, 0, 4, 0,
                            q_s.data(), mout_13a.solid_quad_count,
                            q_c.data(), mout_13a.cutout_quad_count,
                            q_t.data(), mout_13a.translucent_quad_count),
                        "Test X13a upload failed");
            }

            std::vector<float> lights_13a;
            lights_13a.reserve(82u * 8u);
            // 2 indoor torches in room near wall/floor (z=5.5m)
            const float l_in0[8] = {4.8f, 66.8f, 5.5f, 14.0f, 1.00f, 0.62f, 0.20f, 0.30f};
            const float l_in1[8] = {11.2f, 66.8f, 5.5f, 14.0f, 1.00f, 0.62f, 0.20f, 0.30f};
            lights_13a.insert(lights_13a.end(), std::begin(l_in0), std::end(l_in0));
            lights_13a.insert(lights_13a.end(), std::begin(l_in1), std::end(l_in1));
            // 80 distant sky/building decoy lights at z=-52..-82m (would saturate flat 63-slot tile list!)
            for (int i = 0; i < 80; ++i) {
                const float fx = -16.0f + static_cast<float>(i % 10) * 5.2f;
                const float fy = 66.0f + static_cast<float>((i / 10) % 4) * 4.5f;
                const float fz = -52.0f - static_cast<float>(i / 16) * 6.5f;
                const float ld[8] = {fx, fy, fz, 26.0f, 0.95f, 0.85f, 0.60f, 0.35f};
                lights_13a.insert(lights_13a.end(), std::begin(ld), std::end(ld));
            }
            metality_rt_scene_set_dynamic_lights(scene_13a, lights_13a.data(), 82u);

            const float cx13 = 8.0f, cy13 = 67.2f, cz13 = 11.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_13a, cx13, cy13, cz13), "Test X13a TLAS failed");

            const std::vector<TestAabbBox> boxes_13a = {
                {1.0f, 64.0f, 2.0f, 15.0f, 65.0f, 15.0f, 0.44f, 0.44f, 0.46f, 1}, // uniform stone floor
                {1.0f, 65.0f, 2.0f, 15.0f, 75.0f,  3.0f, 0.52f, 0.52f, 0.54f, 2}, // uniform flat quartz wall (t=8.2m)
            };
            std::vector<uint16_t> col_13a;
            std::vector<float> dep_13a;
            std::vector<int> tag_13a;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx13, cy13, cz13, boxes_13a, col_13a, dep_13a, tag_13a);

            MetalityTextureDesc tr13_cd{w, h, 1, METALITY_FORMAT_RGBA8_UNORM, METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureDesc tr13_dd{w, h, 1, METALITY_FORMAT_DEPTH32_FLOAT, METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle tr13_col = metality_texture_create(ctx, &tr13_cd);
            MetalityTextureHandle tr13_dep = metality_texture_create(ctx, &tr13_dd);
            REQUIRE(tr13_col != 0 && tr13_dep != 0, "Failed to create Test X13a translucent textures");

            std::vector<uint8_t> tr13_rgba(static_cast<size_t>(w) * h * 4u, 0u);
            std::vector<float> tr13_dbuf = dep_13a;
            std::vector<uint8_t> glass_roi(static_cast<size_t>(w) * h, 0u);
            const float f13 = 1.0f / std::tan(1.22f * 0.5f);
            const float asp13 = static_cast<float>(w) / static_cast<float>(h);
            const float t_glass = cz13 - 8.7f; // 2.5m (Slice 0 [0,6m) over Slice 1 [6,18m))
            const float d_glass = 0.05f / t_glass;
            for (uint32_t py = 0; py < h; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h) * 2.0f - 1.0f) / f13;
                for (uint32_t px = 0; px < w; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f) * (asp13 / f13);
                    const float wx = cx13 + dx * t_glass;
                    const float wy = cy13 + dy * t_glass;
                    const size_t pidx = static_cast<size_t>(py) * w + px;
                    if (wx >= 2.5f && wx <= 13.5f && wy >= 65.2f && wy <= 70.5f &&
                        (dep_13a[pidx] <= 1e-6f || d_glass > dep_13a[pidx] + 1e-6f)) {
                        const float ga = 0.52f;
                        tr13_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.18f * ga * 255.0f));
                        tr13_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.62f * ga * 255.0f));
                        tr13_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.74f * ga * 255.0f));
                        tr13_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                        tr13_dbuf[pidx] = d_glass;
                        if (wx >= 3.2f && wx <= 12.8f && wy >= 65.8f && wy <= 69.8f && tag_13a[pidx] == 2) {
                            glass_roi[pidx] = 1u;
                        }
                    }
                }
            }
            metality_texture_upload_region(ctx, tr13_col, 0, 0, 0, w, h, tr13_rgba.data(), w * 4u);
            metality_texture_upload_region(ctx, tr13_dep, 0, 0, 0, w, h, tr13_dbuf.data(), w * 4u);

            auto measure_tile_seams = [&](const std::vector<uint8_t>& mask, float& out_max_jump, float& out_max_excess, uint32_t& out_seams) {
                const uint16_t* p16 = static_cast<const uint16_t*>(rb_hdr_ptr);
                auto rgb_at = [&](size_t idx, float& r, float& g, float& b) {
                    r = decode_fp16(p16[idx * 4u + 0u]);
                    g = decode_fp16(p16[idx * 4u + 1u]);
                    b = decode_fp16(p16[idx * 4u + 2u]);
                };
                out_max_jump = 0.0f;
                out_max_excess = 0.0f;
                out_seams = 0u;
                for (uint32_t py = 4u; py + 4u < h; ++py) {
                    for (uint32_t px = 4u; px + 4u < w; ++px) {
                        const size_t i0 = static_cast<size_t>(py) * w + px;
                        if (!mask[i0]) continue;
                        if ((px % 32u) == 0u && mask[i0 - 1u] && mask[i0 - 2u] && mask[i0 + 1u]) {
                            float r0, g0, b0, r1, g1, b1, rm2, gm2, bm2, rp1, gp1, bp1;
                            rgb_at(i0, r0, g0, b0);
                            rgb_at(i0 - 1u, r1, g1, b1);
                            rgb_at(i0 - 2u, rm2, gm2, bm2);
                            rgb_at(i0 + 1u, rp1, gp1, bp1);
                            const float jump = std::max({std::fabs(r0 - r1), std::fabs(g0 - g1), std::fabs(b0 - b1)});
                            const float smooth_l = std::max({std::fabs(r1 - rm2), std::fabs(g1 - gm2), std::fabs(b1 - bm2)});
                            const float smooth_r = std::max({std::fabs(rp1 - r0), std::fabs(gp1 - g0), std::fabs(bp1 - b0)});
                            const float excess = std::max(0.0f, jump - 0.5f * (smooth_l + smooth_r));
                            out_max_jump = std::max(out_max_jump, jump);
                            out_max_excess = std::max(out_max_excess, excess);
                            ++out_seams;
                        }
                        if (((py % 32u) == 0u || ((h - py) % 32u) == 0u) && mask[i0 - w] && mask[i0 - 2u * w] && mask[i0 + w]) {
                            float r0, g0, b0, r1, g1, b1, rm2, gm2, bm2, rp1, gp1, bp1;
                            rgb_at(i0, r0, g0, b0);
                            rgb_at(i0 - w, r1, g1, b1);
                            rgb_at(i0 - 2u * w, rm2, gm2, bm2);
                            rgb_at(i0 + w, rp1, gp1, bp1);
                            const float jump = std::max({std::fabs(r0 - r1), std::fabs(g0 - g1), std::fabs(b0 - b1)});
                            const float smooth_l = std::max({std::fabs(r1 - rm2), std::fabs(g1 - gm2), std::fabs(b1 - bm2)});
                            const float smooth_r = std::max({std::fabs(rp1 - r0), std::fabs(gp1 - g0), std::fabs(bp1 - b0)});
                            const float excess = std::max(0.0f, jump - 0.5f * (smooth_l + smooth_r));
                            out_max_jump = std::max(out_max_jump, jump);
                            out_max_excess = std::max(out_max_excess, excess);
                            ++out_seams;
                        }
                    }
                }
            };

            for (int pk_i = 0; pk_i < 2; ++pk_i) {
                MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
                const char* tag = (pk_i == 0) ? "Dusk" : "Zenith";
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms f13a = make_high_uniforms(cx13, cy13, cz13, 0.2f, 0.7f, -0.68f);
                    f13a.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) f13a.prev_view_proj[12] = 999.0f;
                    f13a.user_params[0] = 0.0f;
                    f13a.lighting_params[3] = 0.0f;
                    metality_pack_set_translucent_layer(ctx, pk, tr13_col, tr13_dep);
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_13a.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_13a.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_13a, ctex_hdr, dtex, &f13a), "Test X13a execute failed");
                    if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X13a timeout");
                }
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, tag, w / 4u, h / 3u, w / 2u, h / 3u, 0.01f, 0.0f);
                float max_jump = 0.0f, max_excess = 0.0f;
                uint32_t seam_n = 0u;
                measure_tile_seams(glass_roi, max_jump, max_excess, seam_n);
                std::printf("[Test X13a StainedGlassCluster %-6s] Seams=%u | MaxJump=%.4f | MaxExcess=%.4f\n",
                            tag, seam_n, max_jump, max_excess);
                REQUIRE(seam_n >= 40u, "Test X13a must sample multiple 32x32 tile seams across stained glass");
                REQUIRE(max_excess <= 0.018f && max_jump <= 0.030f,
                        "Clustered light grid must eliminate 32x32 tile seams on multi-depth stained glass");
            }
            metality_texture_destroy(ctx, tr13_col);
            metality_texture_destroy(ctx, tr13_dep);

            // X13b: Opaque Flat Wall Next to Doorway With 80 Exterior Lights (zero 32x32 tile blocks)
            const std::vector<TestAabbBox> boxes_13b = {
                {1.0f, 64.0f, 2.0f, 15.0f, 65.0f, 15.0f, 0.44f, 0.44f, 0.46f, 1},
                {1.0f, 65.0f, 2.0f, 10.5f, 75.0f,  3.0f, 0.52f, 0.52f, 0.54f, 2}, // opaque wall left of doorway
            };
            std::vector<uint16_t> col_13b;
            std::vector<float> dep_13b;
            std::vector<int> tag_13b;
            rasterize_aabb_scene(w, h, 1.22f, 0.05f, cx13, cy13, cz13, boxes_13b, col_13b, dep_13b, tag_13b);
            std::vector<uint8_t> wall_roi(static_cast<size_t>(w) * h, 0u);
            for (uint32_t py = 4u; py + 4u < h; ++py) {
                for (uint32_t px = 4u; px + 4u < w; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w + px;
                    if (tag_13b[i0] == 2 && tag_13b[i0 - 1u] == 2 && tag_13b[i0 + 1u] == 2 &&
                        tag_13b[i0 - w] == 2 && tag_13b[i0 + w] == 2) {
                        wall_roi[i0] = 1u;
                    }
                }
            }
            for (int pk_i = 0; pk_i < 2; ++pk_i) {
                MetalityPackHandle pk = (pk_i == 0) ? pack_dusk : pack_zenith;
                const char* tag = (pk_i == 0) ? "Dusk" : "Zenith";
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms f13b = make_high_uniforms(cx13, cy13, cz13, 0.2f, 0.7f, -0.68f);
                    f13b.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) f13b.prev_view_proj[12] = 999.0f;
                    f13b.user_params[0] = 0.0f;
                    f13b.lighting_params[3] = 0.0f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_hdr, 0, 0, 0, w, h, col_13b.data(), w * 8u);
                    metality_texture_upload_region(ctx, dtex, 0, 0, 0, w, h, dep_13b.data(), w * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_13a, ctex_hdr, dtex, &f13b), "Test X13b execute failed");
                    if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X13b timeout");
                }
                (void)assert_frame_healthy(rb_hdr_ptr, w, h, tag, w / 8u, h / 3u, w / 3u, h / 3u, 0.01f, 0.0f);
                float max_jump = 0.0f, max_excess = 0.0f;
                uint32_t seam_n = 0u;
                measure_tile_seams(wall_roi, max_jump, max_excess, seam_n);
                std::printf("[Test X13b OpaqueDoorwayTile  %-6s] Seams=%u | MaxJump=%.4f | MaxExcess=%.4f\n",
                            tag, seam_n, max_jump, max_excess);
                REQUIRE(seam_n >= 40u, "Test X13b must sample multiple 32x32 tile seams on opaque wall");
                REQUIRE(max_excess <= 0.018f && max_jump <= 0.030f,
                        "Clustered light grid must eliminate 32x32 tile blocks on opaque doorway wall");
            }
            metality_rt_scene_destroy(scene_13a);
        }

        // X14: Lush Cave Right-Pillar Soft Point-Light Shadow (720x405 hi-res separable blur: zero double silhouettes, zero wall leaks, zero temporal jitter)
        {
            constexpr uint32_t w14 = 720u;
            constexpr uint32_t h14 = 405u;
            MetalityRtSceneHandle scene_14 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_14 != nullptr, "Failed to create Test X14 scene");

            std::vector<uint16_t> b_14(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_14[pad_idx(px, 1, pz)] = 1u;  // cave floor wy=64
                    b_14[pad_idx(px, 12, pz)] = 1u; // cave roof wy=75 (completely underground)
                }
            }
            for (int py = 2; py <= 11; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    b_14[pad_idx(px, py, 2)] = 1u;  // back seal wz=1
                    b_14[pad_idx(px, py, 5)] = 1u;  // cave stone wall wz=4 (front face z=5.0)
                    b_14[pad_idx(px, py, 16)] = 1u; // behind camera wz=15
                }
                for (int pz = 2; pz <= 15; ++pz) {
                    b_14[pad_idx(1, py, pz)] = 1u;  // left wall wx=0
                    b_14[pad_idx(16, py, pz)] = 1u; // right wall wx=15
                }
            }
            // Middle protruding moss/stone pillar wy=[67..72], wz=[6..7] casting diagonal soft penumbra onto x=[9..13] wall
            for (int py = 4; py <= 9; ++py) {
                b_14[pad_idx(8, py, 7)] = 1u; // wx=7, wz=6
                b_14[pad_idx(8, py, 8)] = 1u; // wx=7, wz=7
            }
            // Protruding 1-block dividing stone wall at wx=12 (px=13), wz=[5..6] (pz=6..7) sealing alcove wx=13..15
            for (int py = 2; py <= 11; ++py) {
                for (int pz = 6; pz <= 7; ++pz) {
                    b_14[pad_idx(13, py, pz)] = 1u;
                }
            }

            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_14{};
                mout_14.solid_quads = q_s.data(); mout_14.solid_quad_capacity = 4096;
                mout_14.cutout_quads = q_c.data(); mout_14.cutout_quad_capacity = 4096;
                mout_14.translucent_quads = q_t.data(); mout_14.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in14{};
                in14.block_material_ids = b_14.data();
                in14.packed_light = light.data();
                in14.biome_tint_rgb = tint.data();
                in14.palette_table = palette.data();
                in14.palette_size = static_cast<uint32_t>(palette.size());
                in14.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in14, &mout_14), "Test X14 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_14, 0, 4, 0,
                            q_s.data(), mout_14.solid_quad_count,
                            q_c.data(), mout_14.cutout_quad_count,
                            q_t.data(), mout_14.translucent_quad_count),
                        "Test X14 upload failed");
            }

            const float x14_lights[2 * 8] = {
                4.5f, 70.5f, 9.5f, 36.0f, 1.00f, 0.72f, 0.42f, 0.55f,
                4.5f, 69.5f, 9.5f, 28.0f, 1.00f, 0.78f, 0.48f, 0.50f,
            };
            metality_rt_scene_set_dynamic_lights(scene_14, x14_lights, 2u);
            const float cx14 = 10.5f, cy14 = 68.5f, cz14 = 13.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_14, cx14, cy14, cz14), "Test X14 TLAS failed");

            const std::vector<TestAabbBox> boxes_14 = {
                {1.0f, 64.0f, 4.0f, 15.0f, 65.0f, 15.0f, 0.24f, 0.34f, 0.20f, 1}, // moss floor
                {1.0f, 65.0f, 4.0f,  9.0f, 74.0f,  5.0f, 0.34f, 0.35f, 0.36f, 1}, // left back wall
                {9.0f, 65.0f, 4.0f, 12.0f, 74.0f,  5.0f, 0.40f, 0.41f, 0.43f, 3}, // right stone wall (penumbra target)
                {7.0f, 67.0f, 6.0f,  8.0f, 72.0f,  8.0f, 0.22f, 0.36f, 0.16f, 2}, // middle projecting moss pillar
                {12.0f, 65.0f, 5.0f, 13.0f, 74.0f,  7.0f, 0.34f, 0.35f, 0.36f, 1}, // protruding dividing stone wall
                {13.0f, 65.0f, 4.0f, 15.0f, 74.0f,  5.0f, 0.40f, 0.41f, 0.43f, 4}, // sealed dark alcove behind dividing wall
            };
            std::vector<uint16_t> col_14;
            std::vector<float> dep_14;
            std::vector<int> tag_14;
            rasterize_aabb_scene(w14, h14, 1.22f, 0.05f, cx14, cy14, cz14, boxes_14, col_14, dep_14, tag_14);

            const MetalityTextureDesc td14_c{w14, h14, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                            METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
            const MetalityTextureDesc td14_d{w14, h14, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                            METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle ctex_14 = metality_texture_create(ctx, &td14_c);
            MetalityTextureHandle dtex_14 = metality_texture_create(ctx, &td14_d);
            void* rb14_ptr = nullptr;
            uint64_t rb14_gpu = 0;
            MetalityBufferHandle rb14_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w14) * h14 * 8u, false, &rb14_ptr, &rb14_gpu);
            REQUIRE(ctex_14 != 0 && dtex_14 != 0 && rb14_buf != 0 && rb14_ptr != nullptr, "Failed to alloc Test X14 targets");

            auto eval_x14 = [&](MetalityPackHandle pk, const char* pname, bool check_occl) {
                std::vector<float> frame1_lum(static_cast<size_t>(w14) * h14, 0.0f);
                std::vector<float> frame2_lum(static_cast<size_t>(w14) * h14, 0.0f);
                for (int iter = 0; iter < 3; ++iter) {
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_14, 0, 0, 0, w14, h14, col_14.data(), w14 * 8u);
                    metality_texture_upload_region(ctx, dtex_14, 0, 0, 0, w14, h14, dep_14.data(), w14 * 4u);
                    MetalityWorldFrameUniforms f14 = make_high_uniforms(cx14, cy14, cz14, -0.2f, -0.7f, 0.68f);
                    f14.width = w14;
                    f14.height = h14;
                    f14.cam_world_pos[3] = static_cast<float>(iter + 1);
                    if (iter == 0) f14.prev_view_proj[12] = 999.0f;
                    f14.user_params[0] = 0.0f;
                    f14.lighting_params[3] = 0.0f;
                    f14.user_params[3] = 1.5f;
                    f14.tonemap_mode = 0x1FF00u | (3u << 17); // ULTRA tier
                    REQUIRE(metality_pack_execute(ctx, pk, scene_14, ctex_14, dtex_14, &f14), "Test X14 execute failed");
                    if (iter >= 1) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_14, rb14_buf, 0, w14 * 8u, w14, h14);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X14 timeout");
                    if (iter >= 1) {
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb14_ptr);
                        std::vector<float>& dst = (iter == 1) ? frame1_lum : frame2_lum;
                        for (size_t i = 0; i < static_cast<size_t>(w14) * h14; ++i) {
                            const float r = decode_fp16(p16[i * 4u + 0u]);
                            const float g = decode_fp16(p16[i * 4u + 1u]);
                            const float b = decode_fp16(p16[i * 4u + 2u]);
                            REQUIRE(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "Test X14 produced NaN/Inf");
                            dst[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        }
                    }
                }

                float max_temporal_diff = 0.0f;
                float max_adj_step = 0.0f;
                float max_second_diff = 0.0f;
                double lit3_max = 0.0, dark4_sum = 0.0;
                uint32_t tag3_n = 0u, tag4_n = 0u;
                for (uint32_t py = 8u; py + 8u < h14; ++py) {
                    for (uint32_t px = 8u; px + 8u < w14; ++px) {
                        const size_t i0 = static_cast<size_t>(py) * w14 + px;
                        max_temporal_diff = std::max(max_temporal_diff, std::fabs(frame2_lum[i0] - frame1_lum[i0]));
                        const int t0 = tag_14[i0];
                        if (t0 == 3) {
                            lit3_max = std::max(lit3_max, static_cast<double>(frame2_lum[i0]));
                            ++tag3_n;
                            if (tag_14[i0 - 1u] == 3 && tag_14[i0 + 1u] == 3 &&
                                tag_14[i0 - 2u] == 3 && tag_14[i0 + 2u] == 3 &&
                                tag_14[i0 - w14] == 3 && tag_14[i0 + w14] == 3) {
                                const float lC = frame2_lum[i0];
                                const float lL = frame2_lum[i0 - 1u];
                                const float lR = frame2_lum[i0 + 1u];
                                const float lD = frame2_lum[i0 - w14];
                                const float lU = frame2_lum[i0 + w14];
                                max_adj_step = std::max(max_adj_step, std::max(std::fabs(lR - lC), std::fabs(lU - lC)));
                                const float sdX = std::fabs((lL - 2.0f * lC + lR));
                                const float sdY = std::fabs((lD - 2.0f * lC + lU));
                                max_second_diff = std::max(max_second_diff, std::max(sdX, sdY));
                            }
                        } else if (t0 == 4 &&
                                   tag_14[i0 - 2u] == 4 && tag_14[i0 + 2u] == 4 &&
                                   tag_14[i0 - w14] == 4 && tag_14[i0 + w14] == 4) {
                            dark4_sum += frame2_lum[i0];
                            ++tag4_n;
                        }
                    }
                }
                const float avg_dark4 = tag4_n ? static_cast<float>(dark4_sum / tag4_n) : 1.0f;
                std::printf("[Test X14 LushCavePillar 720x405 %-6s] Lit3Max=%.3f(n=%u) AdjStep=%.4f 2ndDiff=%.4f SealedDark4=%.4f(n=%u) TempDiff=%.6f\n",
                            pname, static_cast<float>(lit3_max), tag3_n, max_adj_step, max_second_diff, avg_dark4, tag4_n, max_temporal_diff);
                REQUIRE(tag3_n >= 800u && tag4_n >= 100u, "Test X14 must resolve right stone wall and sealed alcove");
                REQUIRE(lit3_max >= (check_occl ? 0.050f : 0.08f), "Lit side of right stone wall must receive warm cave glow");
                REQUIRE(max_adj_step < 0.025f && max_second_diff < 0.015f,
                        "Right stone pillar penumbra must be smooth without stepped silhouettes or double contours");
                if (check_occl) {
                    REQUIRE(avg_dark4 < 0.025f, "Zenith sealed dark alcove behind dividing wall must have zero light bleed");
                }
                REQUIRE(max_temporal_diff < 0.005f, "Static Lush Cave lighting must have zero temporal shadow jitter");
            };
            eval_x14(pack_dusk, "Dusk", false);
            eval_x14(pack_zenith, "Zenith", true);

            metality_buffer_retire(ctx, rb14_buf);
            metality_texture_destroy(ctx, ctex_14);
            metality_texture_destroy(ctx, dtex_14);
            metality_rt_scene_destroy(scene_14);
        }

        // X15a: Stepped Deepslate Cave Staircase — grazing/behind-plane point lights must NOT paint a bright outer edge ribbon
        {
            constexpr uint32_t w15a = 720u;
            constexpr uint32_t h15a = 405u;
            MetalityRtSceneHandle scene_15a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_15a != nullptr, "Failed to create Test X15a scene");

            std::vector<uint16_t> b_15a(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_15a[pad_idx(px, 1, pz)] = 1u;  // floor wy=64
                    b_15a[pad_idx(px, 12, pz)] = 1u; // roof wy=75 (sealed cave)
                }
            }
            for (int py = 2; py <= 11; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    b_15a[pad_idx(px, py, 2)] = 1u;  // back wall wz=1
                    b_15a[pad_idx(px, py, 16)] = 1u; // camera back wall wz=15
                }
                for (int pz = 2; pz <= 15; ++pz) {
                    b_15a[pad_idx(1, py, pz)] = 1u;  // left wall wx=0
                    b_15a[pad_idx(16, py, pz)] = 1u; // right wall wx=15
                }
            }
            // Protruding deepslate staircase block at wx=7..9 (px=8..10), wy=66..69 (py=3..6), wz=6 (pz=7, front face z=7.0)
            // Air remains immediately above (wy=70..74) and to the right (wx=10..14) so outer top/right silhouette is exposed.
            for (int py = 3; py <= 6; ++py) {
                for (int px = 8; px <= 10; ++px) {
                    b_15a[pad_idx(px, py, 7)] = 1u;
                }
            }
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_15a{};
                mout_15a.solid_quads = q_s.data(); mout_15a.solid_quad_capacity = 4096;
                mout_15a.cutout_quads = q_c.data(); mout_15a.cutout_quad_capacity = 4096;
                mout_15a.translucent_quads = q_t.data(); mout_15a.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in15a{};
                in15a.block_material_ids = b_15a.data();
                in15a.packed_light = light.data();
                in15a.biome_tint_rgb = tint.data();
                in15a.palette_table = palette.data();
                in15a.palette_size = static_cast<uint32_t>(palette.size());
                in15a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in15a, &mout_15a), "Test X15a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_15a, 0, 4, 0,
                            q_s.data(), mout_15a.solid_quad_count,
                            q_c.data(), mout_15a.cutout_quad_count,
                            q_t.data(), mout_15a.translucent_quad_count),
                        "Test X15a upload failed");
            }
            // Lights positioned slightly behind the protruding front face z=7.0 (ndL ~ -0.09): triggers rim leak if ndL cutoff < 0
            const float x15a_lights[2 * 8] = {
                3.5f, 70.5f, 6.4f, 42.0f, 0.92f, 0.96f, 1.00f, 0.55f,
                12.5f, 71.0f, 6.5f, 36.0f, 0.90f, 0.94f, 1.00f, 0.55f,
            };
            metality_rt_scene_set_dynamic_lights(scene_15a, x15a_lights, 2u);
            const float cx15a = 8.5f, cy15a = 68.5f, cz15a = 12.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_15a, cx15a, cy15a, cz15a), "Test X15a TLAS failed");

            const std::vector<TestAabbBox> boxes_15a = {
                {1.0f, 64.0f, 4.0f, 15.0f, 65.0f, 15.0f, 0.14f, 0.15f, 0.17f, 1}, // dark deepslate floor
                {1.0f, 65.0f, 1.0f, 15.0f, 75.0f,  2.0f, 0.15f, 0.16f, 0.18f, 1}, // back deepslate wall
                {7.0f, 66.0f, 6.0f, 10.0f, 70.0f,  7.0f, 0.18f, 0.19f, 0.21f, 3}, // protruding staircase step front face (target)
            };
            std::vector<uint16_t> col_15a;
            std::vector<float> dep_15a;
            std::vector<int> tag_15a;
            rasterize_aabb_scene(w15a, h15a, 1.22f, 0.05f, cx15a, cy15a, cz15a, boxes_15a, col_15a, dep_15a, tag_15a);

            const MetalityTextureDesc td15a_c{w15a, h15a, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                              METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
            const MetalityTextureDesc td15a_d{w15a, h15a, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                              METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle ctex_15a = metality_texture_create(ctx, &td15a_c);
            MetalityTextureHandle dtex_15a = metality_texture_create(ctx, &td15a_d);
            void* rb15a_ptr = nullptr;
            uint64_t rb15a_gpu = 0;
            MetalityBufferHandle rb15a_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w15a) * h15a * 8u, false, &rb15a_ptr, &rb15a_gpu);
            REQUIRE(ctex_15a != 0 && dtex_15a != 0 && rb15a_buf != 0 && rb15a_ptr != nullptr, "Failed to alloc Test X15a targets");

            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_15a, 0, 0, 0, w15a, h15a, col_15a.data(), w15a * 8u);
                metality_texture_upload_region(ctx, dtex_15a, 0, 0, 0, w15a, h15a, dep_15a.data(), w15a * 4u);
                MetalityWorldFrameUniforms f15a = make_high_uniforms(cx15a, cy15a, cz15a, -0.2f, -0.7f, 0.68f);
                f15a.width = w15a;
                f15a.height = h15a;
                f15a.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f15a.prev_view_proj[12] = 999.0f;
                f15a.user_params[0] = 0.0f;
                f15a.lighting_params[3] = 0.0f;
                f15a.user_params[3] = 1.5f;
                f15a.tonemap_mode = 0x1FF00u | (3u << 17); // ULTRA tier
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_15a, ctex_15a, dtex_15a, &f15a), "Test X15a execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_15a, rb15a_buf, 0, w15a * 8u, w15a, h15a);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X15a timeout");
            }
            const uint16_t* p15a = static_cast<const uint16_t*>(rb15a_ptr);
            double rim_sum = 0.0, int_sum = 0.0;
            uint32_t rim_n = 0u, int_n = 0u;
            for (uint32_t py = 4u; py + 4u < h15a; ++py) {
                for (uint32_t px = 4u; px + 4u < w15a; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w15a + px;
                    if (tag_15a[i0] != 3) continue;
                    const float r = decode_fp16(p15a[i0 * 4u + 0u]);
                    const float g = decode_fp16(p15a[i0 * 4u + 1u]);
                    const float b = decode_fp16(p15a[i0 * 4u + 2u]);
                    REQUIRE(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "Test X15a NaN/Inf");
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    const bool is_top_right_rim = (tag_15a[i0 + w15a] != 3 || tag_15a[i0 + 2u * w15a] != 3 ||
                                                   tag_15a[i0 + 1u] != 3 || tag_15a[i0 + 2u] != 3);
                    const bool is_interior = (tag_15a[i0 - 3u] == 3 && tag_15a[i0 + 3u] == 3 &&
                                              tag_15a[i0 - 3u * w15a] == 3 && tag_15a[i0 + 3u * w15a] == 3);
                    if (is_top_right_rim) {
                        rim_sum += lum;
                        ++rim_n;
                    } else if (is_interior) {
                        int_sum += lum;
                        ++int_n;
                    }
                }
            }
            const float rim_avg = rim_n ? static_cast<float>(rim_sum / rim_n) : 1.0f;
            const float int_avg = int_n ? static_cast<float>(int_sum / int_n) : 1.0f;
            std::printf("[Test X15a DeepslateRim 720x405] RimAvg=%.4f(n=%u) IntAvg=%.4f(n=%u) Diff=%.4f Ratio=%.2f\n",
                        rim_avg, rim_n, int_avg, int_n, rim_avg - int_avg, rim_avg / std::max(int_avg, 0.01f));
            REQUIRE(rim_n >= 40u && int_n >= 400u, "Test X15a must resolve staircase rim and interior pixels");
            REQUIRE((rim_avg - int_avg) < 0.015f && (rim_avg / std::max(int_avg, 0.01f)) < 1.35f,
                    "Protruding staircase block outer edge must not show a bright grazing-light ribbon");

            metality_buffer_retire(ctx, rb15a_buf);
            metality_texture_destroy(ctx, ctex_15a);
            metality_texture_destroy(ctx, dtex_15a);
            metality_rt_scene_destroy(scene_15a);
        }

        // X15b: Lush Cave Hanging 1x2 Ore Block 1 Block Ahead of Stone Wall — Soft Penumbra Without Blocky Steps
        {
            constexpr uint32_t w15b = 720u;
            constexpr uint32_t h15b = 405u;
            MetalityRtSceneHandle scene_15b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_15b != nullptr, "Failed to create Test X15b scene");

            std::vector<uint16_t> b_15b(METALITY_PADDED_VOLUME, 0u);
            for (int px = 1; px <= 16; ++px) {
                for (int pz = 1; pz <= 16; ++pz) {
                    b_15b[pad_idx(px, 1, pz)] = 1u;  // floor wy=64
                    b_15b[pad_idx(px, 12, pz)] = 1u; // roof wy=75 (sealed cave)
                }
            }
            for (int py = 2; py <= 11; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    b_15b[pad_idx(px, py, 2)] = 1u;  // back seal wz=1
                    b_15b[pad_idx(px, py, 5)] = 1u;  // stone wall wz=4 (front face z=5.0)
                    b_15b[pad_idx(px, py, 16)] = 1u; // behind camera wz=15
                }
                for (int pz = 2; pz <= 15; ++pz) {
                    b_15b[pad_idx(1, py, pz)] = 1u;  // left wall wx=0
                    b_15b[pad_idx(16, py, pz)] = 1u; // right wall wx=15
                }
            }
            // Hanging 1x2 glowing-ore obstacle block 1 block in front of stone wall: wx=8 (px=9), wy=68..69 (py=5..6), wz=6 (pz=7)
            b_15b[pad_idx(9, 5, 7)] = 1u;
            b_15b[pad_idx(9, 6, 7)] = 1u;
            {
                std::vector<MetalityPackedQuad> q_s(4096), q_c(4096), q_t(4096);
                MetalityMeshedSectionOutput mout_15b{};
                mout_15b.solid_quads = q_s.data(); mout_15b.solid_quad_capacity = 4096;
                mout_15b.cutout_quads = q_c.data(); mout_15b.cutout_quad_capacity = 4096;
                mout_15b.translucent_quads = q_t.data(); mout_15b.translucent_quad_capacity = 4096;
                MetalityChunkSectionInput in15b{};
                in15b.block_material_ids = b_15b.data();
                in15b.packed_light = light.data();
                in15b.biome_tint_rgb = tint.data();
                in15b.palette_table = palette.data();
                in15b.palette_size = static_cast<uint32_t>(palette.size());
                in15b.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in15b, &mout_15b), "Test X15b meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_15b, 0, 4, 0,
                            q_s.data(), mout_15b.solid_quad_count,
                            q_c.data(), mout_15b.cutout_quad_count,
                            q_t.data(), mout_15b.translucent_quad_count),
                        "Test X15b upload failed");
            }
            const float x15b_lights[2 * 8] = {
                5.5f, 70.5f, 9.0f, 36.0f, 1.00f, 0.78f, 0.48f, 0.55f,
                7.2f, 69.0f, 6.5f, 22.0f, 0.85f, 0.95f, 1.00f, 0.50f,
            };
            metality_rt_scene_set_dynamic_lights(scene_15b, x15b_lights, 2u);
            const float cx15b = 9.0f, cy15b = 68.5f, cz15b = 12.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_15b, cx15b, cy15b, cz15b), "Test X15b TLAS failed");

            const std::vector<TestAabbBox> boxes_15b = {
                {1.0f, 64.0f, 4.0f, 15.0f, 65.0f, 15.0f, 0.24f, 0.34f, 0.20f, 1}, // moss floor
                {1.0f, 65.0f, 4.0f,  6.0f, 74.0f,  5.0f, 0.34f, 0.35f, 0.36f, 1}, // left stone wall
                {6.0f, 66.0f, 4.0f, 13.0f, 73.0f,  5.0f, 0.40f, 0.41f, 0.43f, 3}, // stone wall behind hanging ore (target)
                {8.0f, 68.0f, 6.0f,  9.0f, 70.0f,  7.0f, 0.22f, 0.36f, 0.16f, 2}, // hanging 1x2 ore block
            };
            std::vector<uint16_t> col_15b;
            std::vector<float> dep_15b;
            std::vector<int> tag_15b;
            rasterize_aabb_scene(w15b, h15b, 1.22f, 0.05f, cx15b, cy15b, cz15b, boxes_15b, col_15b, dep_15b, tag_15b);

            const MetalityTextureDesc td15b_c{w15b, h15b, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                              METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
            const MetalityTextureDesc td15b_d{w15b, h15b, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                              METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle ctex_15b = metality_texture_create(ctx, &td15b_c);
            MetalityTextureHandle dtex_15b = metality_texture_create(ctx, &td15b_d);
            void* rb15b_ptr = nullptr;
            uint64_t rb15b_gpu = 0;
            MetalityBufferHandle rb15b_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w15b) * h15b * 8u, false, &rb15b_ptr, &rb15b_gpu);
            REQUIRE(ctex_15b != 0 && dtex_15b != 0 && rb15b_buf != 0 && rb15b_ptr != nullptr, "Failed to alloc Test X15b targets");

            std::vector<float> lum_15b(static_cast<size_t>(w15b) * h15b, 0.0f);
            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_15b, 0, 0, 0, w15b, h15b, col_15b.data(), w15b * 8u);
                metality_texture_upload_region(ctx, dtex_15b, 0, 0, 0, w15b, h15b, dep_15b.data(), w15b * 4u);
                MetalityWorldFrameUniforms f15b = make_high_uniforms(cx15b, cy15b, cz15b, -0.2f, -0.7f, 0.68f);
                f15b.width = w15b;
                f15b.height = h15b;
                f15b.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) f15b.prev_view_proj[12] = 999.0f;
                f15b.user_params[0] = 0.0f;
                f15b.lighting_params[3] = 0.0f;
                f15b.user_params[3] = 1.5f;
                f15b.tonemap_mode = 0x1FF00u | (3u << 17); // ULTRA tier
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_15b, ctex_15b, dtex_15b, &f15b), "Test X15b execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_15b, rb15b_buf, 0, w15b * 8u, w15b, h15b);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X15b timeout");
            }
            const uint16_t* p15b = static_cast<const uint16_t*>(rb15b_ptr);
            for (size_t i = 0; i < static_cast<size_t>(w15b) * h15b; ++i) {
                const float r = decode_fp16(p15b[i * 4u + 0u]);
                const float g = decode_fp16(p15b[i * 4u + 1u]);
                const float b = decode_fp16(p15b[i * 4u + 2u]);
                REQUIRE(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "Test X15b NaN/Inf");
                lum_15b[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            }
            float max_step_15b = 0.0f;
            float max_sdiff_15b = 0.0f;
            float min_wall_15b = 1e9f;
            double lit_max_15b = 0.0;
            uint32_t wall_n_15b = 0u;
            for (uint32_t py = 6u; py + 6u < h15b; ++py) {
                for (uint32_t px = 6u; px + 6u < w15b; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w15b + px;
                    if (tag_15b[i0] != 3) continue;
                    if (tag_15b[i0 - 2u] == 3 && tag_15b[i0 + 2u] == 3 &&
                        tag_15b[i0 - 2u * w15b] == 3 && tag_15b[i0 + 2u * w15b] == 3) {
                        const float lC = lum_15b[i0];
                        min_wall_15b = std::min(min_wall_15b, lC);
                        lit_max_15b = std::max(lit_max_15b, static_cast<double>(lC));
                        ++wall_n_15b;
                        max_step_15b = std::max(max_step_15b, std::max(std::fabs(lum_15b[i0 + 1u] - lC), std::fabs(lum_15b[i0 + w15b] - lC)));
                        const float sdX = std::fabs(lum_15b[i0 - 1u] - 2.0f * lC + lum_15b[i0 + 1u]);
                        const float sdY = std::fabs(lum_15b[i0 - w15b] - 2.0f * lC + lum_15b[i0 + w15b]);
                        max_sdiff_15b = std::max(max_sdiff_15b, std::max(sdX, sdY));
                    }
                }
            }
            std::printf("[Test X15b HangingOre 720x405] LitMax=%.3f MinWall=%.4f(n=%u) MaxStep=%.4f 2ndDiff=%.4f\n",
                        static_cast<float>(lit_max_15b), min_wall_15b, wall_n_15b, max_step_15b, max_sdiff_15b);
            REQUIRE(wall_n_15b >= 800u, "Test X15b must resolve background stone wall interior");
            REQUIRE(lit_max_15b >= 0.08f && min_wall_15b >= 0.045f,
                    "Lush cave wall behind hanging ore must receive soft indirect cave bounce without pitch-black pockets");
            const float step_limit_15b = std::max(0.025f, static_cast<float>(lit_max_15b) * 0.08f);
            const float sdiff_limit_15b = std::max(0.015f, static_cast<float>(lit_max_15b) * 0.08f);
            REQUIRE(max_step_15b < step_limit_15b && max_sdiff_15b < sdiff_limit_15b,
                    "Shadow behind hanging 1x2 ore block must transition smoothly without blocky cutoffs");

            metality_buffer_retire(ctx, rb15b_buf);
            metality_texture_destroy(ctx, ctex_15b);
            metality_texture_destroy(ctx, dtex_15b);
            metality_rt_scene_destroy(scene_15b);
        }
    }

    // -------------------------------------------------------------------------
    // Regression Test X16: Cave Heightmap Leak Guard & Open-Window Archway Sun Continuity
    // -------------------------------------------------------------------------
    {
        // Part A: Deep cave at Y=18 with NO overhead BVH roof section, guarded by authoritative chunk heightmap (topY=70)
        MetalityRtSceneHandle scene_16a = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_16a != nullptr, "Failed to create Test X16a scene");
        std::vector<uint16_t> blocks_16a(METALITY_PADDED_VOLUME, 0u);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_16a[pad_idx(px, py, 5)] = 1u; // back wall at local z=4 (world z=4..5)
            }
        }
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_16a[pad_idx(px, 1, pz)] = 1u; // cave floor at y=16..17
            }
        }
        MetalityChunkSectionInput in_16a{};
        in_16a.block_material_ids = blocks_16a.data();
        in_16a.packed_light = light.data();
        in_16a.biome_tint_rgb = tint.data();
        in_16a.palette_table = palette.data();
        in_16a.palette_size = static_cast<uint32_t>(palette.size());
        in_16a.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_16a, &mout), "Test X16a meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_16a, 0, 1, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test X16a scene update failed");
        std::array<uint16_t, 256> hmap_16a{};
        hmap_16a.fill(static_cast<uint16_t>(70 + 1024));
        for (int hcz = -2; hcz <= 2; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_16a, hcx, hcz, hmap_16a.data());
            }
        }
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_16a, 8.0f, 18.0f, 10.5f), "Test X16a TLAS failed");

        auto eval_cave_16a = [&](MetalityPackHandle pk, const char* tag) {
            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                const float d_wall = 0.05f / 5.5f;
                metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.45f, 0.45f, 0.45f, 1.0f, dtex, d_wall);
                MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 18.0f, 10.5f, 0.35f, 0.85f, -0.40f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_16a, ctex_hdr, dtex, &fu), "Test X16a execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X16a timeout");
            }
            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, tag, w / 4u, h / 4u, w / 2u, h / 2u, 0.001f, 0.0f);
            std::printf("[Test X16a CaveNoBvhRoof %-6s] AvgLuma=%.4f MaxLuma=%.4f\n",
                        tag, st.roi_avg_luma, st.roi_max_luma);
            REQUIRE(st.roi_avg_luma < 0.08f && st.roi_max_luma < 0.14f,
                    "Deep cave beneath authoritative surface heightmap must block phantom sun/sky leaks even without overhead BVH sections");
        };
        eval_cave_16a(pack_zenith, "Zenith");
        eval_cave_16a(pack_dusk, "Dusk");
        metality_rt_scene_destroy(scene_16a);

        // Part B: 6m archway overhang with open +X side lets angled sunlight pass cleanly through without false heightmap darkening
        const uint32_t w16b = 320u, h16b = 180u;
        MetalityRtSceneHandle scene_16b = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_16b != nullptr, "Failed to create Test X16b scene");
        std::vector<uint16_t> blocks_16b(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_16b[pad_idx(px, 2, pz)] = 1u; // floor y=65..66
            }
        }
        for (int pz = 4; pz <= 13; ++pz) {
            for (int px = 1; px <= 10; ++px) {
                blocks_16b[pad_idx(px, 9, pz)] = 1u; // stone archway roof y=72..73 for x=0..9
            }
        }
        for (int py = 3; py <= 8; ++py) {
            for (int px = 1; px <= 10; ++px) {
                blocks_16b[pad_idx(px, py, 4)] = 1u; // back wall z=3..4 for x=0..9
            }
        }
        MetalityChunkSectionInput in_16b{};
        in_16b.block_material_ids = blocks_16b.data();
        in_16b.packed_light = light.data();
        in_16b.biome_tint_rgb = tint.data();
        in_16b.palette_table = palette.data();
        in_16b.palette_size = static_cast<uint32_t>(palette.size());
        in_16b.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_16b, &mout), "Test X16b meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_16b, 0, 4, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test X16b scene update failed");
        const float cx16b = 6.0f, cy16b = 68.5f, cz16b = 12.5f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_16b, cx16b, cy16b, cz16b), "Test X16b TLAS failed");

        const std::vector<TestAabbBox> boxes_16b = {
            {0.0f, 65.0f, 3.0f, 16.0f, 66.0f, 13.0f, 0.45f, 0.45f, 0.45f, 1},
            {0.0f, 72.0f, 3.0f, 10.0f, 73.0f, 13.0f, 0.35f, 0.35f, 0.35f, 2},
            {0.0f, 66.0f, 3.0f, 10.0f, 72.0f,  4.0f, 0.40f, 0.40f, 0.40f, 3},
        };
        std::vector<uint16_t> col_16b;
        std::vector<float> dep_16b;
        std::vector<int> tag_16b;
        rasterize_aabb_scene(w16b, h16b, 1.22f, 0.05f, cx16b, cy16b, cz16b, boxes_16b, col_16b, dep_16b, tag_16b);

        const MetalityTextureDesc td16b_c{w16b, h16b, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
        const MetalityTextureDesc td16b_d{w16b, h16b, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle ctex_16b = metality_texture_create(ctx, &td16b_c);
        MetalityTextureHandle dtex_16b = metality_texture_create(ctx, &td16b_d);
        void* rb16b_ptr = nullptr;
        uint64_t rb16b_gpu = 0;
        MetalityBufferHandle rb16b_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w16b) * h16b * 8u, false, &rb16b_ptr, &rb16b_gpu);
        REQUIRE(ctex_16b != 0 && dtex_16b != 0 && rb16b_buf != 0 && rb16b_ptr != nullptr, "Failed to alloc Test X16b targets");

        for (int iter = 0; iter < 3; ++iter) {
            const uint64_t fid = metality_begin_frame(ctx);
            metality_texture_upload_region(ctx, ctex_16b, 0, 0, 0, w16b, h16b, col_16b.data(), w16b * 8u);
            metality_texture_upload_region(ctx, dtex_16b, 0, 0, 0, w16b, h16b, dep_16b.data(), w16b * 4u);
            MetalityWorldFrameUniforms f16b = make_high_uniforms(cx16b, cy16b, cz16b, 0.75f, 0.65f, 0.15f);
            f16b.width = w16b;
            f16b.height = h16b;
            f16b.cam_world_pos[3] = static_cast<float>(iter + 1);
            if (iter == 0) f16b.prev_view_proj[12] = 999.0f;
            f16b.user_params[0] = 0.0f;
            f16b.lighting_params[3] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_16b, ctex_16b, dtex_16b, &f16b), "Test X16b execute failed");
            if (iter == 2) {
                metality_cmd_copy_texture_to_buffer(ctx, ctex_16b, rb16b_buf, 0, w16b * 8u, w16b, h16b);
            }
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X16b timeout");
        }
        double sh_sum = 0.0, lit_sum = 0.0;
        uint32_t sh_cnt = 0u, lit_cnt = 0u;
        const uint16_t* p16b = static_cast<const uint16_t*>(rb16b_ptr);
        for (uint32_t py = 8u; py + 8u < h16b / 2u; ++py) {
            for (uint32_t px = 16u; px + 16u < w16b; ++px) {
                const size_t i0 = static_cast<size_t>(py) * w16b + px;
                if (tag_16b[i0] != 1) continue;
                const float r = decode_fp16(p16b[i0 * 4u + 0u]);
                const float g = decode_fp16(p16b[i0 * 4u + 1u]);
                const float b = decode_fp16(p16b[i0 * 4u + 2u]);
                const float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                if (px < w16b / 5u) {
                    sh_sum += l;
                    ++sh_cnt;
                } else if (px > (w16b * 2u) / 3u) {
                    lit_sum += l;
                    ++lit_cnt;
                }
            }
        }
        const float shadow_luma = (sh_cnt > 0u) ? static_cast<float>(sh_sum / sh_cnt) : 0.0f;
        const float sunlit_luma = (lit_cnt > 0u) ? static_cast<float>(lit_sum / lit_cnt) : 0.0f;
        std::printf("[Test X16b ArchwaySideSun] ShadedFloor=%.4f(n=%u) | SunlitSideFloor=%.4f(n=%u)\n",
                    shadow_luma, sh_cnt, sunlit_luma, lit_cnt);
        REQUIRE(sh_cnt >= 50u && lit_cnt >= 50u, "Test X16b floor ROIs too small");
        REQUIRE(sunlit_luma > shadow_luma * 1.80f && sunlit_luma > 0.40f,
                "Sunlight entering through open archway side beneath 6m roof must not be falsely occluded");

        metality_buffer_retire(ctx, rb16b_buf);
        metality_texture_destroy(ctx, ctex_16b);
        metality_texture_destroy(ctx, dtex_16b);
        metality_rt_scene_destroy(scene_16b);
    }

    // -------------------------------------------------------------------------
    // Regression Test X17: Zenith 1-Block Wall & Cluster-Centroid Point-Light Occlusion
    // Verifies zero leaks from hidden 4x4x4 glow_lichen, torch, glowstone, lava behind a
    // 1-block solid stone wall at near (5.5m) & far (64m) distances with stained glass present,
    // and verifies visible glow_lichen emits a soft localized glow.
    // -------------------------------------------------------------------------
    {
        MetalityRtSceneHandle scene_17a = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_17a != nullptr, "Failed to create Test X17a scene");

        std::vector<MetalityBlockMaterialEntry> pal_17 = palette;
        pal_17.resize(7);
        // [3] glow_lichen (non-solid cutout sprite, wave_tag=10, emit=7)
        for (int f = 0; f < 6; ++f) pal_17[3].face_sprites[f] = 3;
        pal_17[3].layer = METALITY_LAYER_CUTOUT;
        pal_17[3].is_opaque_full_cube = 0;
        pal_17[3].wave_tag = 10;
        pal_17[3].emissive_level = 7;
        pal_17[3].alpha = 255;
        // [4] torch (non-solid cutout sprite, wave_tag=9, emit=14)
        for (int f = 0; f < 6; ++f) pal_17[4].face_sprites[f] = 4;
        pal_17[4].layer = METALITY_LAYER_CUTOUT;
        pal_17[4].is_opaque_full_cube = 0;
        pal_17[4].wave_tag = 9;
        pal_17[4].emissive_level = 14;
        pal_17[4].alpha = 255;
        // [5] lava (solid emitter, wave_tag=4, emit=15)
        for (int f = 0; f < 6; ++f) pal_17[5].face_sprites[f] = 5;
        pal_17[5].layer = METALITY_LAYER_SOLID;
        pal_17[5].is_opaque_full_cube = 1;
        pal_17[5].wave_tag = 4;
        pal_17[5].emissive_level = 15;
        pal_17[5].alpha = 255;
        // [6] stained_glass (translucent, wave_tag=8, emit=2 -> enables hasStainedGlass bit)
        for (int f = 0; f < 6; ++f) pal_17[6].face_sprites[f] = 6;
        pal_17[6].layer = METALITY_LAYER_TRANSLUCENT;
        pal_17[6].is_opaque_full_cube = 0;
        pal_17[6].wave_tag = 8;
        pal_17[6].emissive_level = 2;
        pal_17[6].alpha = 180;

        // Partition wall section at (0, 1, 0): stone wall at pz=5 (world z=[4..5]), roof at py=16, floor at py=1
        // Plus hidden emitters immediately behind wall at pz=2..4 (world z=[1..4]) and stained glass off to corner (px=2,py=2,pz=2)
        auto upload_17_sec = [&](int sx, int sy, int sz, const std::vector<uint16_t>& blks, const std::vector<uint32_t>& tnts) {
            MetalityChunkSectionInput in_s{};
            in_s.block_material_ids = blks.data();
            in_s.packed_light = light.data();
            in_s.biome_tint_rgb = tnts.data();
            in_s.palette_table = pal_17.data();
            in_s.palette_size = static_cast<uint32_t>(pal_17.size());
            in_s.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_s, &mout), "Test X17 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_17a, sx, sy, sz,
                        q_solid.data(), mout.solid_quad_count,
                        q_cutout.data(), mout.cutout_quad_count,
                        q_trans.data(), mout.translucent_quad_count),
                    "Test X17 scene update failed");
        };

        std::vector<uint16_t> blocks_17wall(METALITY_PADDED_VOLUME, 0u);
        std::vector<uint32_t> tint_17(4096u, 0x8CE0ADu);
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17wall[pad_idx(px, py, 5)] = 1u; // 1-block solid stone partition wall at z=[4..5]
            }
        }
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17wall[pad_idx(px, 1, pz)] = 1u;  // floor y=16
                blocks_17wall[pad_idx(px, 16, pz)] = 1u; // roof y=31
            }
        }
        // Adjacent (-X, +X) 1-block walls so 48m wide wall covers GI/reflection rays cleanly
        upload_17_sec(-1, 1, 0, blocks_17wall, tint_17);
        upload_17_sec(1, 1, 0, blocks_17wall, tint_17);

        // Now pack hidden bright emitters strictly behind z=4 (at pz=2..4) in center section (0, 1, 0)
        std::vector<uint16_t> blocks_17center = blocks_17wall;
        // Outer back seal at pz=1 so emitters sit inside an enclosed back room behind the 1-block wall
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17center[pad_idx(px, py, 1)] = 1u;
            }
        }
        // 4x4x3 glow_lichen cluster right behind the 1-block wall (py=5..8, pz=2..4 -> world z=1..4)
        for (int py = 5; py <= 8; ++py) {
            for (int pz = 2; pz <= 4; ++pz) {
                for (int px = 6; px <= 9; ++px) {
                    blocks_17center[pad_idx(px, py, pz)] = 3u;
                }
            }
        }
        // Torch right behind wall (px=10, py=6, pz=4), glowstone (px=11, py=6, pz=4), lava (px=12..13, py=2..4, pz=3..4), stained glass (px=2, py=2, pz=2)
        blocks_17center[pad_idx(10, 6, 4)] = 4u;
        blocks_17center[pad_idx(11, 6, 4)] = 2u;
        blocks_17center[pad_idx(12, 3, 4)] = 5u;
        blocks_17center[pad_idx(13, 3, 4)] = 5u;
        blocks_17center[pad_idx(2, 2, 2)] = 6u;
        upload_17_sec(0, 1, 0, blocks_17center, tint_17);

        // Sealed corridor sections extending toward +Z up to z=79 for the 64m distance test
        std::vector<uint16_t> blocks_17corr(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17corr[pad_idx(px, 1, pz)] = 1u;
                blocks_17corr[pad_idx(px, 16, pz)] = 1u;
            }
        }
        for (int sz = 1; sz <= 4; ++sz) {
            upload_17_sec(0, 1, sz, blocks_17corr, tint_17);
        }

        std::array<uint16_t, 256> hmap_17{};
        hmap_17.fill(static_cast<uint16_t>(70 + 1024));
        for (int hcz = -2; hcz <= 6; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_17a, hcx, hcz, hmap_17.data());
            }
        }

        auto eval_17a = [&](float cam_z, float wall_dist, const char* dist_tag) {
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_17a, 8.0f, 22.0f, cam_z), "Test X17a TLAS failed");
            for (int iter = 0; iter < 3; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                const float d_wall = 0.05f / wall_dist; // front face of 1-block stone wall at z = 5.0
                metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.45f, 0.45f, 0.45f, 1.0f, dtex, d_wall);
                MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 22.0f, cam_z, 0.35f, 0.85f, -0.40f);
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_17a, ctex_hdr, dtex, &fu), "Test X17a execute failed");
                if (iter == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X17a timeout");
            }
            // Center ROI strictly hits world x in [3.5, 12.5], y in [19.4, 24.6] on the z=5.0 1-block wall
            const FrameHealthStats st = assert_frame_healthy(
                rb_hdr_ptr, w, h, dist_tag, (w * 7u) / 16u, (h * 7u) / 16u, w / 8u, h / 8u, 0.001f, 0.0f);
            std::printf("[Test X17a WallOccl %-6s] AvgLuma=%.4f MaxLuma=%.4f RGB=(%.4f,%.4f,%.4f)\n",
                        dist_tag, st.roi_avg_luma, st.roi_max_luma, st.roi_avg_r, st.roi_avg_g, st.roi_avg_b);
            REQUIRE(st.roi_avg_luma < 0.08f && st.roi_max_luma < 0.14f,
                    "1-block solid stone wall must completely block hidden glow_lichen/torch/glowstone/lava in Zenith");
        };
        eval_17a(10.5f, 5.5f, "Near5m");
        eval_17a(69.0f, 64.0f, "Far64m");
        metality_rt_scene_destroy(scene_17a);

        // Part B: Visible 4-block glow_lichen cluster in dark cave emits a gentle localized glow (not torch blast)
        MetalityRtSceneHandle scene_17b = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_17b != nullptr, "Failed to create Test X17b scene");
        std::vector<uint16_t> blocks_17b(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17b[pad_idx(px, 1, pz)] = 1u;  // floor
                blocks_17b[pad_idx(px, 16, pz)] = 1u; // roof
            }
        }
        for (int py = 1; py <= 16; ++py) {
            for (int px = 1; px <= 16; ++px) {
                blocks_17b[pad_idx(px, py, 5)] = 1u; // stone wall z=[4..5]
            }
        }
        // Visible 2x2 glow_lichen patch directly on the front face (pz=6, z=[5..6])
        blocks_17b[pad_idx(8, 6, 6)] = 3u;
        blocks_17b[pad_idx(9, 6, 6)] = 3u;
        blocks_17b[pad_idx(8, 7, 6)] = 3u;
        blocks_17b[pad_idx(9, 7, 6)] = 3u;

        MetalityChunkSectionInput in_17b{};
        in_17b.block_material_ids = blocks_17b.data();
        in_17b.packed_light = light.data();
        in_17b.biome_tint_rgb = tint_17.data();
        in_17b.palette_table = pal_17.data();
        in_17b.palette_size = static_cast<uint32_t>(pal_17.size());
        in_17b.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_17b, &mout), "Test X17b meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_17b, 0, 1, 0,
                    q_solid.data(), mout.solid_quad_count,
                    q_cutout.data(), mout.cutout_quad_count,
                    q_trans.data(), mout.translucent_quad_count),
                "Test X17b scene update failed");
        for (int hcz = -2; hcz <= 2; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_17b, hcx, hcz, hmap_17.data());
            }
        }
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_17b, 8.0f, 22.0f, 10.5f), "Test X17b TLAS failed");

        for (int iter = 0; iter < 3; ++iter) {
            const uint64_t fid = metality_begin_frame(ctx);
            const float d_wall = 0.05f / 5.5f;
            metality_cmd_clear_color_depth(ctx, ctex_hdr, 0.45f, 0.45f, 0.45f, 1.0f, dtex, d_wall);
            MetalityWorldFrameUniforms fu = make_high_uniforms(8.0f, 22.0f, 10.5f, 0.0f, -0.85f, -0.52f);
            fu.cam_world_pos[3] = static_cast<float>(iter + 1);
            if (iter == 0) fu.prev_view_proj[12] = 999.0f;
            fu.user_params[0] = 0.0f;
            fu.lighting_params[3] = 0.0f;
            REQUIRE(metality_pack_execute(ctx, pack_zenith, scene_17b, ctex_hdr, dtex, &fu), "Test X17b execute failed");
            if (iter == 2) {
                metality_cmd_copy_texture_to_buffer(ctx, ctex_hdr, rb_hdr_buf, 0, w * 8u, w, h);
            }
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X17b timeout");
        }
        const FrameHealthStats st17b = assert_frame_healthy(
            rb_hdr_ptr, w, h, "Zenith-X17b", w / 4u, h / 4u, w / 2u, h / 2u, 0.02f, 0.0f);
        std::printf("[Test X17b VisibleLichen ] AvgLuma=%.4f MaxLuma=%.4f RGB=(%.4f,%.4f,%.4f)\n",
                    st17b.roi_avg_luma, st17b.roi_max_luma, st17b.roi_avg_r, st17b.roi_avg_g, st17b.roi_avg_b);
        REQUIRE(st17b.roi_avg_luma > 0.04f && st17b.roi_avg_luma < 0.38f && st17b.roi_max_luma < 0.85f,
                "Visible glow_lichen must produce a soft, localized glow without overpowering cave lighting");
        metality_rt_scene_destroy(scene_17b);
    }

    // -------------------------------------------------------------------------
    // Regression Test X18: Flush Emissive Cube Reflection Alignment (Zero Detached Specular Orb)
    // Reproduces oxidized/weathered cut-copper room with a flush floor Froglight:
    // reflection glow must align with the true reflected floor square (y=17.22..17.42),
    // with zero detached +0.42m floating orb above it (y=17.54..17.78) in both Zenith and Dusk.
    // -------------------------------------------------------------------------
    {
        const uint32_t w18 = 320u, h18 = 180u;
        MetalityRtSceneHandle scene_18 = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_18 != nullptr, "Failed to create Test X18 scene");

        std::vector<MetalityBlockMaterialEntry> pal_18 = palette;
        pal_18.resize(4);
        // [3] weathered cut copper (wave_tag=12, emissive_level=5 -> PBR metal/patina roughness~0.25)
        for (int f = 0; f < 6; ++f) pal_18[3].face_sprites[f] = 3;
        pal_18[3].layer = METALITY_LAYER_SOLID;
        pal_18[3].is_opaque_full_cube = 1;
        pal_18[3].wave_tag = 12;
        pal_18[3].emissive_level = 5;
        pal_18[3].alpha = 255;

        std::vector<uint16_t> blocks_18(METALITY_PADDED_VOLUME, 0u);
        std::vector<uint32_t> tint_18(4096u, 0x5C7363u); // muted green oxidized copper tint
        for (int py = 1; py <= 8; ++py) {
            for (int pz = 1; pz <= 16; ++pz) {
                for (int px = 1; px <= 16; ++px) {
                    const bool is_wall = (pz == 3) || (pz == 16) || (px == 1) || (px == 16) || (py == 8);
                    const bool is_floor = (py == 1);
                    if (is_floor || is_wall) {
                        blocks_18[pad_idx(px, py, pz)] = 3u;
                    }
                }
            }
        }
        // Inlaid flush Froglight at world (8..9, 16..17, 4..5) inside floor py=1
        blocks_18[pad_idx(9, 1, 5)] = 2u; // pal[2]: solid full cube wave_tag=5, emissive=15
        tint_18[(0 * 16 + 4) * 16 + 8] = 0xFAEBDAu;

        std::vector<MetalityPackedQuad> q_s18(4096), q_c18(512), q_t18(512);
        MetalityMeshedSectionOutput mout_18{};
        mout_18.solid_quads = q_s18.data(); mout_18.solid_quad_capacity = 4096;
        mout_18.cutout_quads = q_c18.data(); mout_18.cutout_quad_capacity = 512;
        mout_18.translucent_quads = q_t18.data(); mout_18.translucent_quad_capacity = 512;
        MetalityChunkSectionInput in_18{};
        in_18.block_material_ids = blocks_18.data();
        in_18.packed_light = light.data();
        in_18.biome_tint_rgb = tint_18.data();
        in_18.palette_table = pal_18.data();
        in_18.palette_size = static_cast<uint32_t>(pal_18.size());
        in_18.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_18, &mout_18), "Test X18 meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_18, 0, 1, 0,
                    q_s18.data(), mout_18.solid_quad_count,
                    q_c18.data(), mout_18.cutout_quad_count,
                    q_t18.data(), mout_18.translucent_quad_count),
                "Test X18 scene update failed");

        std::array<uint16_t, 256> hmap_18{};
        hmap_18.fill(static_cast<uint16_t>(70 + 1024));
        for (int hcz = -2; hcz <= 2; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_18, hcx, hcz, hmap_18.data());
            }
        }
        const float cx18 = 8.5f, cy18 = 18.2f, cz18 = 7.2f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_18, cx18, cy18, cz18), "Test X18 TLAS failed");

        const std::vector<TestAabbBox> boxes_18 = {
            {1.0f, 16.0f, 2.0f, 15.0f, 17.0f, 15.0f, 0.36f, 0.45f, 0.39f, 1},      // copper floor y=17
            {1.0f, 17.0f, 2.0f, 15.0f, 24.0f,  3.0f, 0.36f, 0.45f, 0.39f, 2},      // copper back wall z=3
            {8.0f, 16.995f, 4.0f, 9.0f, 17.002f, 5.0f, 0.98f, 0.92f, 0.85f, 3},    // flush inlaid Froglight
        };
        const float fov18 = 1.22f;
        const float aspect18 = static_cast<float>(w18) / static_cast<float>(h18);
        const float f18 = 1.0f / std::tan(fov18 * 0.5f);
        std::vector<uint16_t> col_18;
        std::vector<float> dep_18;
        std::vector<int> tag_18;
        rasterize_aabb_scene(w18, h18, fov18, 0.05f, cx18, cy18, cz18, boxes_18, col_18, dep_18, tag_18);

        const MetalityTextureDesc td18_c{w18, h18, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
        const MetalityTextureDesc td18_d{w18, h18, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle ctex_18 = metality_texture_create(ctx, &td18_c);
        MetalityTextureHandle dtex_18 = metality_texture_create(ctx, &td18_d);
        void* rb18_ptr = nullptr;
        uint64_t rb18_gpu = 0;
        MetalityBufferHandle rb18_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w18) * h18 * 8u, false, &rb18_ptr, &rb18_gpu);
        REQUIRE(ctex_18 != 0 && dtex_18 != 0 && rb18_buf != 0 && rb18_ptr != nullptr, "Failed to alloc Test X18 targets");

        auto eval_18 = [&](MetalityPackHandle pk, const char* tag, bool strict_hwrt) {
            for (int iter = 0; iter < 4; ++iter) {
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_18, 0, 0, 0, w18, h18, col_18.data(), w18 * 8u);
                metality_texture_upload_region(ctx, dtex_18, 0, 0, 0, w18, h18, dep_18.data(), w18 * 4u);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx18, cy18, cz18, 0.35f, 0.85f, -0.40f);
                fu.width = w18;
                fu.height = h18;
                fu.cam_world_pos[3] = static_cast<float>(iter + 1);
                if (iter == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                REQUIRE(metality_pack_execute(ctx, pk, scene_18, ctex_18, dtex_18, &fu), "Test X18 execute failed");
                if (iter == 3) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_18, rb18_buf, 0, w18 * 8u, w18, h18);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X18 timeout");
            }
            const uint16_t* p16 = static_cast<const uint16_t*>(rb18_ptr);
            double true_sum = 0.0, orb_sum = 0.0, side_sum = 0.0;
            float true_max = 0.0f, orb_max = 0.0f;
            uint32_t true_n = 0u, orb_n = 0u, side_n = 0u;
            const float d_wall = cz18 - 3.0f;
            for (uint32_t py = 2u; py + 2u < h18; ++py) {
                const float uv_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h18);
                const float wy = cy18 + ((uv_y * 2.0f - 1.0f) / f18) * d_wall;
                for (uint32_t px = 2u; px + 2u < w18; ++px) {
                    const size_t i0 = static_cast<size_t>(py) * w18 + px;
                    if (tag_18[i0] != 2) continue;
                    const float uv_x = (static_cast<float>(px) + 0.5f) / static_cast<float>(w18);
                    const float wx = cx18 + ((uv_x * 2.0f - 1.0f) * (aspect18 / f18)) * d_wall;
                    const float r = decode_fp16(p16[i0 * 4u + 0u]);
                    const float g = decode_fp16(p16[i0 * 4u + 1u]);
                    const float b = decode_fp16(p16[i0 * 4u + 2u]);
                    REQUIRE(std::isfinite(r) && std::isfinite(g) && std::isfinite(b), "Test X18 produced NaN/Inf");
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    if (wx >= 8.05f && wx <= 8.95f) {
                        if (wy >= 17.20f && wy <= 17.42f) {
                            true_sum += lum;
                            true_max = std::max(true_max, lum);
                            ++true_n;
                        } else if (wy >= 17.56f && wy <= 17.80f) {
                            orb_sum += lum;
                            orb_max = std::max(orb_max, lum);
                            ++orb_n;
                        }
                    } else if (wx >= 5.2f && wx <= 6.4f && wy >= 17.20f && wy <= 17.42f) {
                        side_sum += lum;
                        ++side_n;
                    }
                }
            }
            const float true_avg = (true_n > 0u) ? static_cast<float>(true_sum / true_n) : 0.0f;
            const float orb_avg = (orb_n > 0u) ? static_cast<float>(orb_sum / orb_n) : 0.0f;
            const float side_avg = (side_n > 0u) ? static_cast<float>(side_sum / side_n) : 0.0f;
            std::printf("[Test X18 FlushRefl %-6s] TrueReflAvg=%.4f(max=%.4f,n=%u) | DetachedOrbZoneAvg=%.4f(max=%.4f,n=%u) | SideWallAvg=%.4f(n=%u)\n",
                        tag, true_avg, true_max, true_n, orb_avg, orb_max, orb_n, side_avg, side_n);
            REQUIRE(true_n >= 20u && orb_n >= 20u && side_n >= 20u, "Test X18 ROIs too small");
            REQUIRE(true_avg > side_avg * 1.15f, "Froglight reflection must illuminate true reflected band on copper wall");
            if (strict_hwrt) {
                REQUIRE(orb_max < true_max * 0.85f && orb_avg < true_avg * 0.92f,
                        "Flush floor emitter must not spawn a detached brighter +0.42m orb above its true reflection");
            } else {
                REQUIRE(true_max > orb_max && true_avg > orb_avg * 1.05f,
                        "Flush floor emitter SSR/specular fallback must peak on the true reflected face, not above it");
            }
        };
        eval_18(pack_zenith, "Zenith", true);
        eval_18(pack_dusk, "Dusk", false);

        metality_buffer_retire(ctx, rb18_buf);
        metality_texture_destroy(ctx, ctex_18);
        metality_texture_destroy(ctx, dtex_18);
        metality_rt_scene_destroy(scene_18);
    }

    // -------------------------------------------------------------------------
    // Regression Test X19 (Glass Background Shadow Preservation & Long-Range SSR Anti-Block):
    //   1) Background sun shadows viewed through white and light-blue stained glass
    //      preserve high shadow contrast without being washed out by milky glass scatter.
    //   2) Long-range (~8.5m) glass SSR cleanly reflects distant walls (no 6.4m cliff)
    //      while rejecting false foreground-backside silhouette hits in open-sky glass.
    // -------------------------------------------------------------------------
    {
        const uint32_t w19 = 320u, h19 = 180u;
        const float fov19 = 1.22f;
        const float aspect19 = static_cast<float>(w19) / static_cast<float>(h19);
        const float f19 = 1.0f / std::tan(fov19 * 0.5f);

        // Part A: Background Shadow Contrast Through White & Light-Blue Stained Glass
        MetalityRtSceneHandle scene_19a = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_19a != nullptr, "Failed to create Test X19a scene");
        std::vector<MetalityBlockMaterialEntry> pal_19 = palette;
        pal_19.resize(5);
        for (int f = 0; f < 6; ++f) {
            pal_19[3].face_sprites[f] = 4;
            pal_19[4].face_sprites[f] = 4;
        }
        pal_19[3].layer = METALITY_LAYER_TRANSLUCENT;
        pal_19[3].is_opaque_full_cube = 0;
        pal_19[3].wave_tag = 8;
        pal_19[3].emissive_level = 13; // white stained glass
        pal_19[3].alpha = 102;
        pal_19[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_19[4].is_opaque_full_cube = 0;
        pal_19[4].wave_tag = 8;
        pal_19[4].emissive_level = 8;  // light-blue stained glass
        pal_19[4].alpha = 102;

        std::vector<uint16_t> blocks_19a(METALITY_PADDED_VOLUME, 0u);
        for (int pz = 1; pz <= 16; ++pz) {
            for (int px = 1; px <= 16; ++px) {
                blocks_19a[pad_idx(px, 1, pz)] = 1u; // solid floor wy=64 (top y=65.0)
            }
        }
        // Left opaque tower wx=1..4 (padded px=2..5), wy=65..72 (py=2..9), wz=3..9 (pz=4..10)
        for (int py = 2; py <= 9; ++py) {
            for (int pz = 4; pz <= 10; ++pz) {
                for (int px = 2; px <= 5; ++px) {
                    blocks_19a[pad_idx(px, py, pz)] = 1u;
                }
            }
        }
        // Vertical glass screen wy=65..69 (py=2..6), wz=10..11 (pz=11)
        for (int py = 2; py <= 6; ++py) {
            for (int px = 3; px <= 15; ++px) {
                blocks_19a[pad_idx(px, py, 11)] = 3u;
            }
        }
        std::vector<MetalityPackedQuad> q_s19(4096), q_c19(512), q_t19(1024);
        MetalityMeshedSectionOutput mout_19{};
        mout_19.solid_quads = q_s19.data(); mout_19.solid_quad_capacity = 4096;
        mout_19.cutout_quads = q_c19.data(); mout_19.cutout_quad_capacity = 512;
        mout_19.translucent_quads = q_t19.data(); mout_19.translucent_quad_capacity = 1024;
        MetalityChunkSectionInput in_19{};
        in_19.block_material_ids = blocks_19a.data();
        in_19.packed_light = light.data();
        in_19.biome_tint_rgb = tint.data();
        in_19.palette_table = pal_19.data();
        in_19.palette_size = static_cast<uint32_t>(pal_19.size());
        in_19.enable_greedy_merge = 1;
        REQUIRE(metality_mesh_chunk_section_neon(&in_19, &mout_19), "Test X19a meshing failed");
        REQUIRE(metality_rt_scene_update_section_v2(
                    ctx, scene_19a, 0, 4, 0,
                    q_s19.data(), mout_19.solid_quad_count,
                    q_c19.data(), mout_19.cutout_quad_count,
                    q_t19.data(), mout_19.translucent_quad_count),
                "Test X19a scene update failed");
        std::array<uint16_t, 256> hmap_19{};
        hmap_19.fill(static_cast<uint16_t>(64 + 1024));
        for (int hcz = -2; hcz <= 2; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_19a, hcx, hcz, hmap_19.data());
            }
        }
        const float cx19a = 9.0f, cy19a = 66.2f, cz19a = 14.0f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_19a, cx19a, cy19a, cz19a), "Test X19a TLAS failed");

        const std::vector<TestAabbBox> boxes_19a = {
            {0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.62f, 0.62f, 0.64f, 1}, // bright stone floor behind glass
            {1.0f, 65.0f, 3.0f,  5.0f, 73.0f, 10.0f, 0.24f, 0.25f, 0.28f, 2}, // opaque shadow-casting tower
        };
        std::vector<uint16_t> col_19a;
        std::vector<float> dep_19a;
        std::vector<int> tag_19a;
        rasterize_aabb_scene(w19, h19, fov19, 0.05f, cx19a, cy19a, cz19a, boxes_19a, col_19a, dep_19a, tag_19a);

        const MetalityTextureDesc td19_c{w19, h19, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
        const MetalityTextureDesc td19_d{w19, h19, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle ctex_19 = metality_texture_create(ctx, &td19_c);
        MetalityTextureHandle dtex_19 = metality_texture_create(ctx, &td19_d);
        MetalityTextureDesc tr19_cd{w19, h19, 1u, METALITY_FORMAT_RGBA8_UNORM,
                                    METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureDesc tr19_dd{w19, h19, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                                    METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle tr19_col = metality_texture_create(ctx, &tr19_cd);
        MetalityTextureHandle tr19_dep = metality_texture_create(ctx, &tr19_dd);
        void* rb19_ptr = nullptr;
        uint64_t rb19_gpu = 0;
        MetalityBufferHandle rb19_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w19) * h19 * 8u, false, &rb19_ptr, &rb19_gpu);
        REQUIRE(ctex_19 != 0 && dtex_19 != 0 && tr19_col != 0 && tr19_dep != 0 && rb19_buf != 0 && rb19_ptr != nullptr,
                "Failed to alloc Test X19 targets");

        auto upload_vert_glass = [&](float r, float g, float b, float a) {
            std::vector<uint8_t> rgba(static_cast<size_t>(w19) * h19 * 4u, 0u);
            std::vector<float> dep = dep_19a;
            const float tz = cz19a - 11.0f;
            const float dg = 0.05f / tz;
            for (uint32_t py = 0; py < h19; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h19) * 2.0f - 1.0f) / f19;
                const float wy = cy19a + dy * tz;
                if (wy < 65.05f || wy > 69.8f) continue;
                for (uint32_t px = 0; px < w19; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w19) * 2.0f - 1.0f) * (aspect19 / f19);
                    const float wx = cx19a + dx * tz;
                    if (wx < 2.2f || wx > 14.8f) continue;
                    const size_t pidx = static_cast<size_t>(py) * w19 + px;
                    if (dep_19a[pidx] > dg + 1e-6f) continue;
                    rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(r * a * 255.0f));
                    rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(g * a * 255.0f));
                    rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(b * a * 255.0f));
                    rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(a * 255.0f));
                    dep[pidx] = dg;
                }
            }
            metality_texture_upload_region(ctx, tr19_col, 0, 0, 0, w19, h19, rgba.data(), w19 * 4u);
            metality_texture_upload_region(ctx, tr19_dep, 0, 0, 0, w19, h19, dep.data(), w19 * 4u);
        };

        auto measure_shadow_through_glass = [&](MetalityPackHandle pk, float r, float g, float b, float& out_shd, float& out_sun, uint32_t& out_shd_n, uint32_t& out_sun_n) {
            upload_vert_glass(r, g, b, 0.40f);
            for (int rep = 0; rep < 4; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx19a, cy19a, cz19a, -0.55f, 0.75f, 0.37f);
                fu.width = w19;
                fu.height = h19;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                metality_pack_set_translucent_layer(ctx, pk, tr19_col, tr19_dep);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_19, 0, 0, 0, w19, h19, col_19a.data(), w19 * 8u);
                metality_texture_upload_region(ctx, dtex_19, 0, 0, 0, w19, h19, dep_19a.data(), w19 * 4u);
                REQUIRE(metality_pack_execute(ctx, pk, scene_19a, ctex_19, dtex_19, &fu), "Test X19a execute failed");
                if (rep == 3) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_19, rb19_buf, 0, w19 * 8u, w19, h19);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X19a timeout");
            }
            const uint16_t* p16 = static_cast<const uint16_t*>(rb19_ptr);
            double shd_sum = 0.0, sun_sum = 0.0;
            uint32_t shd_n = 0u, sun_n = 0u;
            for (uint32_t py = 2; py + 2 < h19; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h19) * 2.0f - 1.0f) / f19;
                if (dy >= -0.02f) continue;
                const float t_f = (65.0f - cy19a) / dy;
                const float wz = cz19a - t_f;
                if (wz < 4.5f || wz > 7.8f) continue;
                for (uint32_t px = 2; px + 2 < w19; ++px) {
                    const size_t i = static_cast<size_t>(py) * w19 + px;
                    if (tag_19a[i] != 1) continue;
                    const float wx = cx19a + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w19) * 2.0f - 1.0f) * (aspect19 / f19)) * t_f;
                    const float lum = 0.2126f * decode_fp16(p16[i * 4u + 0u])
                                    + 0.7152f * decode_fp16(p16[i * 4u + 1u])
                                    + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    REQUIRE(std::isfinite(lum), "Test X19a produced NaN/Inf");
                    if (wx >= 5.6f && wx <= 7.8f) {
                        shd_sum += lum; ++shd_n;
                    } else if (wx >= 10.6f && wx <= 13.6f) {
                        sun_sum += lum; ++sun_n;
                    }
                }
            }
            out_shd = (shd_n > 0u) ? static_cast<float>(shd_sum / shd_n) : 0.0f;
            out_sun = (sun_n > 0u) ? static_cast<float>(sun_sum / sun_n) : 0.0f;
            out_shd_n = shd_n;
            out_sun_n = sun_n;
        };

        // Part B: Long-Range (~8.5m) Glass SSR + Foreground-Backside False-Block Rejection
        MetalityRtSceneHandle scene_19b = metality_rt_scene_create(ctx, 16u, false);
        REQUIRE(scene_19b != nullptr, "Failed to create Test X19b scene");
        {
            MetalityMeshedSectionOutput mb{};
            mb.solid_quads = q_s19.data(); mb.solid_quad_capacity = 4096;
            mb.cutout_quads = q_c19.data(); mb.cutout_quad_capacity = 512;
            mb.translucent_quads = q_t19.data(); mb.translucent_quad_capacity = 1024;
            std::vector<uint16_t> blocks_19b_wall(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 14; ++py) {
                for (int px = 9; px <= 16; ++px) {
                    blocks_19b_wall[pad_idx(px, py, 2)] = 1u; // wy=64..77, wz=1..2
                }
            }
            for (int pz = 7; pz <= 12; ++pz) {
                for (int px = 2; px <= 15; ++px) {
                    blocks_19b_wall[pad_idx(px, 1, pz)] = 4u; // glass floor wy=64..65
                }
            }
            // Small foreground bright-yellow block beside open sky on left half of glass
            blocks_19b_wall[pad_idx(4, 2, 10)] = 1u;
            MetalityChunkSectionInput ib{};
            ib.block_material_ids = blocks_19b_wall.data();
            ib.packed_light = light.data();
            ib.biome_tint_rgb = tint.data();
            ib.palette_table = pal_19.data();
            ib.palette_size = static_cast<uint32_t>(pal_19.size());
            ib.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&ib, &mb), "Test X19b wall meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_19b, 0, 4, 0,
                        q_s19.data(), mb.solid_quad_count,
                        q_c19.data(), mb.cutout_quad_count,
                        q_t19.data(), mb.translucent_quad_count),
                    "Test X19b wall upload failed");
        }
        for (int hcz = -2; hcz <= 2; ++hcz) {
            for (int hcx = -2; hcx <= 2; ++hcx) {
                metality_rt_scene_set_chunk_heightmap(scene_19b, hcx, hcz, hmap_19.data());
            }
        }
        const float cx19b = 8.0f, cy19b = 67.5f, cz19b = 13.5f;
        REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_19b, cx19b, cy19b, cz19b), "Test X19b TLAS failed");

        const std::vector<TestAabbBox> boxes_19b = {
            {1.0f, 64.0f, 6.0f, 15.0f, 64.5f, 12.0f, 0.14f, 0.15f, 0.18f, 1}, // dark under-floor
            {8.0f, 64.0f, 1.0f, 16.0f, 78.0f,  2.0f, 0.94f, 0.12f, 0.08f, 2}, // bright red wall ~8.5m away from glass at wz=8.5
            {2.8f, 65.0f, 8.6f,  3.8f, 65.8f,  9.4f, 0.96f, 0.88f, 0.08f, 3}, // foreground bright yellow block beside open sky glass
        };
        std::vector<uint16_t> col_19b;
        std::vector<float> dep_19b;
        std::vector<int> tag_19b;
        rasterize_aabb_scene(w19, h19, fov19, 0.05f, cx19b, cy19b, cz19b, boxes_19b, col_19b, dep_19b, tag_19b);

        std::vector<uint8_t> tr19b_rgba(static_cast<size_t>(w19) * h19 * 4u, 0u);
        std::vector<float> tr19b_dep = dep_19b;
        std::vector<int> tr19b_zone(static_cast<size_t>(w19) * h19, 0); // 1=long-range red SSR, 2=open-sky glass behind/beside yellow block
        for (uint32_t py = 0; py < h19; ++py) {
            const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h19) * 2.0f - 1.0f) / f19;
            if (dy >= -0.02f) continue;
            const float t_g = (65.0f - cy19b) / dy;
            if (t_g <= 0.1f) continue;
            const float wz = cz19b - t_g;
            if (wz < 7.2f || wz > 11.2f) continue;
            const float d_g = 0.05f / t_g;
            for (uint32_t px = 0; px < w19; ++px) {
                const size_t pidx = static_cast<size_t>(py) * w19 + px;
                if (dep_19b[pidx] > 1e-6f && d_g <= dep_19b[pidx] + 1e-6f) continue;
                const float wx = cx19b + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w19) * 2.0f - 1.0f) * (aspect19 / f19)) * t_g;
                if (wx < 2.2f || wx > 14.8f) continue;
                const float ga = 0.42f;
                tr19b_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.45f * ga * 255.0f));
                tr19b_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.72f * ga * 255.0f));
                tr19b_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.95f * ga * 255.0f));
                tr19b_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                tr19b_dep[pidx] = d_g;
                if (wz >= 8.0f && wz <= 10.6f) {
                    if (wx >= 10.2f && wx <= 13.4f) tr19b_zone[pidx] = 1;
                    else if (wx >= 3.8f && wx <= 6.2f) tr19b_zone[pidx] = 2;
                }
            }
        }

        auto measure_ssr_19b = [&](MetalityPackHandle pk, bool enable_refl,
                                   float& out_rb_diff, float& out_sky_max_r, float& out_sky_avg_r,
                                   float& out_sky_max_rb, uint32_t& out_r_n, uint32_t& out_s_n) {
            metality_texture_upload_region(ctx, tr19_col, 0, 0, 0, w19, h19, tr19b_rgba.data(), w19 * 4u);
            metality_texture_upload_region(ctx, tr19_dep, 0, 0, 0, w19, h19, tr19b_dep.data(), w19 * 4u);
            for (int rep = 0; rep < 3; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx19b, cy19b, cz19b, -0.55f, 0.75f, 0.37f);
                fu.width = w19;
                fu.height = h19;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                fu.user_params[0] = 0.0f;
                fu.lighting_params[3] = 0.0f;
                fu.surface_params[3] = 1.25f;
                if (!enable_refl) fu.tonemap_mode &= ~0x400u;
                metality_pack_set_translucent_layer(ctx, pk, tr19_col, tr19_dep);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_19, 0, 0, 0, w19, h19, col_19b.data(), w19 * 8u);
                metality_texture_upload_region(ctx, dtex_19, 0, 0, 0, w19, h19, dep_19b.data(), w19 * 4u);
                REQUIRE(metality_pack_execute(ctx, pk, scene_19b, ctex_19, dtex_19, &fu), "Test X19b execute failed");
                if (rep == 2) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_19, rb19_buf, 0, w19 * 8u, w19, h19);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "Test X19b timeout");
            }
            const uint16_t* p16 = static_cast<const uint16_t*>(rb19_ptr);
            double rb_sum = 0.0, sky_r_sum = 0.0;
            float sky_r_max = 0.0f, sky_rb_max = -1e9f;
            uint32_t r_n = 0u, s_n = 0u;
            for (uint32_t py = 2; py + 2 < h19; ++py) {
                for (uint32_t px = 2; px + 2 < w19; ++px) {
                    const size_t i = static_cast<size_t>(py) * w19 + px;
                    if (tr19b_zone[i] == 0) continue;
                    const float r = decode_fp16(p16[i * 4u + 0u]);
                    const float b = decode_fp16(p16[i * 4u + 2u]);
                    REQUIRE(std::isfinite(r) && std::isfinite(b), "Test X19b produced NaN/Inf");
                    if (tr19b_zone[i] == 1) {
                        rb_sum += static_cast<double>(r - b);
                        ++r_n;
                    } else if (tr19b_zone[i] == 2) {
                        sky_r_sum += static_cast<double>(r);
                        sky_r_max = std::max(sky_r_max, r);
                        sky_rb_max = std::max(sky_rb_max, r - b);
                        ++s_n;
                    }
                }
            }
            out_rb_diff = (r_n > 0u) ? static_cast<float>(rb_sum / r_n) : 0.0f;
            out_sky_avg_r = (s_n > 0u) ? static_cast<float>(sky_r_sum / s_n) : 0.0f;
            out_sky_max_r = sky_r_max;
            out_sky_max_rb = sky_rb_max;
            out_r_n = r_n;
            out_s_n = s_n;
        };

        auto eval_19 = [&](MetalityPackHandle pk, const char* tag) {
            float w_shd = 0.0f, w_sun = 0.0f, b_shd = 0.0f, b_sun = 0.0f;
            uint32_t w_shd_n = 0u, w_sun_n = 0u, b_shd_n = 0u, b_sun_n = 0u;
            measure_shadow_through_glass(pk, 0.94f, 0.94f, 0.94f, w_shd, w_sun, w_shd_n, w_sun_n);
            measure_shadow_through_glass(pk, 0.45f, 0.72f, 0.95f, b_shd, b_sun, b_shd_n, b_sun_n);
            const float w_ratio = (w_shd > 1e-4f) ? (w_sun / w_shd) : 0.0f;
            const float b_ratio = (b_shd > 1e-4f) ? (b_sun / b_shd) : 0.0f;

            float rb_on = 0.0f, rb_off = 0.0f, sky_max_r = 0.0f, sky_avg_r = 0.0f, sky_max_rb = 0.0f;
            uint32_t r_n = 0u, s_n = 0u;
            measure_ssr_19b(pk, false, rb_off, sky_max_r, sky_avg_r, sky_max_rb, r_n, s_n);
            measure_ssr_19b(pk, true,  rb_on,  sky_max_r, sky_avg_r, sky_max_rb, r_n, s_n);
            const float red_shift = rb_on - rb_off;

            std::printf("[Test X19 GlassOptics %-6s] WhiteGlassRatio=%.2fx(%.3f/%.3f n=%u/%u) | BlueGlassRatio=%.2fx(%.3f/%.3f n=%u/%u) | FarRedSSR_dRB=+%.4f(n=%u) | SkyMax-AvgR=%.4f(%.3f-%.3f MaxRB=%.4f n=%u)\n",
                        tag, w_ratio, w_sun, w_shd, w_sun_n, w_shd_n,
                        b_ratio, b_sun, b_shd, b_sun_n, b_shd_n,
                        red_shift, r_n, sky_max_r - sky_avg_r, sky_max_r, sky_avg_r, sky_max_rb, s_n);
            REQUIRE(w_shd_n >= 20u && w_sun_n >= 20u && b_shd_n >= 20u && b_sun_n >= 20u && r_n >= 20u && s_n >= 20u,
                    "Test X19 ROIs too small");
            REQUIRE(w_ratio >= 1.40f && b_ratio >= 1.40f && (w_sun - w_shd) >= 0.20f && (b_sun - b_shd) >= 0.18f,
                    "Background sun shadows viewed through white and light-blue glass must preserve strong contrast");
            if (pk != pack_dusk) {
                REQUIRE(red_shift > 0.025f,
                        "Long-range (~8.5m) glass SSR must reflect distant red wall without 6.4m hard cutoff cliff");
            }
            REQUIRE(sky_max_rb < 0.05f && (sky_max_r - sky_avg_r) < 0.22f,
                    "Open-sky glass beside foreground pillar must not spawn false backside silhouette color blocks");
        };
        eval_19(pack_zenith, "Zenith");
        eval_19(pack_dusk, "Dusk");

        metality_buffer_retire(ctx, rb19_buf);
        metality_texture_destroy(ctx, tr19_col);
        metality_texture_destroy(ctx, tr19_dep);
        metality_texture_destroy(ctx, ctex_19);
        metality_texture_destroy(ctx, dtex_19);
        metality_rt_scene_destroy(scene_19b);
        metality_rt_scene_destroy(scene_19a);
    }

    // -------------------------------------------------------------------------
    // Regression Test X20 (Permanent Anti-Regression Guard for Dusk Reflections,
    // Wall/Skylight Continuity, 32x32 Point-Light Tile Seams & Particle-Over-Glass):
    //   X20a: Zero 32x32 tile-boundary luma cliffs on both opaque walls and stained glass
    //         under dense multi-light scenes.
    //   X20b: Smooth indoor wall lighting across doorway lintel height & no false 2D-heightmap
    //         overwrite of sunlit Cascade 0 floors under elevated hollow beams.
    //   X20c: Smooth glint-free Dusk PBR gold reflection near cutout geometry & no opaque
    //         white blowout when white translucent particles overlap stained glass.
    // -------------------------------------------------------------------------
    {
        const uint32_t w20 = 320u, h20 = 180u;
        const float fov20 = 1.22f;
        const float aspect20 = static_cast<float>(w20) / static_cast<float>(h20);
        const float f20 = 1.0f / std::tan(fov20 * 0.5f);

        std::vector<MetalityBlockMaterialEntry> pal_20 = palette;
        pal_20.resize(6);
        for (int f = 0; f < 6; ++f) {
            pal_20[3].face_sprites[f] = 1;
            pal_20[4].face_sprites[f] = 4;
            pal_20[5].face_sprites[f] = 1;
        }
        pal_20[3].layer = METALITY_LAYER_SOLID;
        pal_20[3].is_opaque_full_cube = 1;
        pal_20[3].wave_tag = 12;
        pal_20[3].emissive_level = 8; // concrete/quartz PBR sub=8
        pal_20[3].alpha = 255;

        pal_20[4].layer = METALITY_LAYER_TRANSLUCENT;
        pal_20[4].is_opaque_full_cube = 0;
        pal_20[4].wave_tag = 8;
        pal_20[4].emissive_level = 8; // light-blue stained glass sub=8
        pal_20[4].alpha = 110;

        pal_20[5].layer = METALITY_LAYER_SOLID;
        pal_20[5].is_opaque_full_cube = 1;
        pal_20[5].wave_tag = 12;
        pal_20[5].emissive_level = 1; // gold_block PBR sub=1
        pal_20[5].alpha = 255;

        const MetalityTextureDesc td20_c{w20, h20, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
        const MetalityTextureDesc td20_d{w20, h20, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        const MetalityTextureDesc tr20_cd{w20, h20, 1u, METALITY_FORMAT_RGBA8_UNORM,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        const MetalityTextureDesc tr20_dd{w20, h20, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                                          METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
        MetalityTextureHandle ctex_20 = metality_texture_create(ctx, &td20_c);
        MetalityTextureHandle dtex_20 = metality_texture_create(ctx, &td20_d);
        MetalityTextureHandle tr20_col = metality_texture_create(ctx, &tr20_cd);
        MetalityTextureHandle tr20_dep = metality_texture_create(ctx, &tr20_dd);
        void* rb20_ptr = nullptr;
        uint64_t rb20_gpu = 0;
        MetalityBufferHandle rb20_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(w20) * h20 * 8u, false, &rb20_ptr, &rb20_gpu);
        REQUIRE(ctex_20 != 0 && dtex_20 != 0 && tr20_col != 0 && tr20_dep != 0 && rb20_buf != 0 && rb20_ptr != nullptr,
                "Failed to alloc Test X20 targets");

        std::vector<MetalityPackedQuad> q_s20(4096), q_c20(512), q_t20(1024);
        MetalityMeshedSectionOutput mout_20{};
        mout_20.solid_quads = q_s20.data(); mout_20.solid_quad_capacity = 4096;
        mout_20.cutout_quads = q_c20.data(); mout_20.cutout_quad_capacity = 512;
        mout_20.translucent_quads = q_t20.data(); mout_20.translucent_quad_capacity = 1024;
        std::array<uint16_t, 256> hmap_20{};
        hmap_20.fill(static_cast<uint16_t>(64 + 1024));

        // X20a: 32x32 Point-Light Tile Seam Invariance on Opaque Wall + Stained Glass
        {
            MetalityRtSceneHandle scene_20a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_20a != nullptr, "Failed to create X20a scene");
            std::vector<uint16_t> blocks_20a(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 16; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    blocks_20a[pad_idx(px, py, 3)] = 3u; // flat concrete wall wz=2.0..3.0
                }
            }
            for (int py = 2; py <= 10; ++py) {
                for (int px = 9; px <= 15; ++px) {
                    blocks_20a[pad_idx(px, py, 7)] = 4u; // light-blue stained glass wz=6.0..7.0
                }
            }
            MetalityChunkSectionInput in_20a{};
            in_20a.block_material_ids = blocks_20a.data();
            in_20a.packed_light = light.data();
            in_20a.biome_tint_rgb = tint.data();
            in_20a.palette_table = pal_20.data();
            in_20a.palette_size = static_cast<uint32_t>(pal_20.size());
            in_20a.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_20a, &mout_20), "X20a meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_20a, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20a scene update failed");
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_20a, hcx, hcz, hmap_20.data());
                }
            }
            std::vector<float> lights_20a(24u * 8u, 0.0f);
            for (uint32_t li = 0u; li < 24u; ++li) {
                const float lx = 2.0f + static_cast<float>(li % 6u) * 2.2f;
                const float ly = 65.5f + static_cast<float>(li / 6u) * 1.8f;
                lights_20a[li * 8u + 0u] = lx;
                lights_20a[li * 8u + 1u] = ly;
                lights_20a[li * 8u + 2u] = 4.6f + 0.15f * static_cast<float>(li % 3u);
                lights_20a[li * 8u + 3u] = 18.0f + 1.5f * static_cast<float>(li % 5u);
                lights_20a[li * 8u + 4u] = (li & 1u) ? 0.65f : 1.0f;
                lights_20a[li * 8u + 5u] = 0.85f;
                lights_20a[li * 8u + 6u] = (li & 1u) ? 1.0f : 0.65f;
                lights_20a[li * 8u + 7u] = 0.45f;
            }
            metality_rt_scene_set_dynamic_lights(scene_20a, lights_20a.data(), 24u);
            const float cx20a = 8.0f, cy20a = 68.5f, cz20a = 11.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_20a, cx20a, cy20a, cz20a), "X20a TLAS failed");

            const std::vector<TestAabbBox> boxes_20a = {
                {0.0f, 64.0f, 2.0f, 16.0f, 79.0f, 3.0f, 0.72f, 0.74f, 0.76f, 1},
            };
            std::vector<uint16_t> col_20a;
            std::vector<float> dep_20a;
            std::vector<int> tag_20a;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cx20a, cy20a, cz20a, boxes_20a, col_20a, dep_20a, tag_20a);

            std::vector<uint8_t> tr20a_rgba(static_cast<size_t>(w20) * h20 * 4u, 0u);
            std::vector<float> tr20a_dep = dep_20a;
            std::vector<int> tr20a_glass(static_cast<size_t>(w20) * h20, 0);
            const float tz_g = cz20a - 7.0f;
            const float dg_a = 0.05f / tz_g;
            for (uint32_t py = 0; py < h20; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                const float wy = cy20a + dy * tz_g;
                if (wy < 65.1f || wy > 73.5f) continue;
                for (uint32_t px = 0; px < w20; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                    const float wx = cx20a + dx * tz_g;
                    if (wx < 8.6f || wx > 14.5f) continue;
                    const size_t pidx = static_cast<size_t>(py) * w20 + px;
                    const float ga = 0.42f;
                    tr20a_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.45f * ga * 255.0f));
                    tr20a_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.72f * ga * 255.0f));
                    tr20a_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.95f * ga * 255.0f));
                    tr20a_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                    tr20a_dep[pidx] = dg_a;
                    if (wx > 9.0f && wx < 14.0f && wy > 65.5f && wy < 73.0f) {
                        tr20a_glass[pidx] = 1;
                    }
                }
            }
            metality_texture_upload_region(ctx, tr20_col, 0, 0, 0, w20, h20, tr20a_rgba.data(), w20 * 4u);
            metality_texture_upload_region(ctx, tr20_dep, 0, 0, 0, w20, h20, tr20a_dep.data(), w20 * 4u);

            MetalityWorldFrameUniforms fu = make_high_uniforms(cx20a, cy20a, cz20a, -0.25f, -0.65f, 0.72f); // night lights dominate
            fu.width = w20; fu.height = h20;
            fu.user_params[0] = 0.0f; fu.lighting_params[3] = 0.0f;
            metality_pack_set_translucent_layer(ctx, pack_dusk, tr20_col, tr20_dep);
            const uint64_t fid = metality_begin_frame(ctx);
            metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_20a.data(), w20 * 8u);
            metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_20a.data(), w20 * 4u);
            REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_20a, ctex_20, dtex_20, &fu), "X20a execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20a timeout");

            const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
            auto luma_px = [&](uint32_t x, uint32_t y) -> float {
                const size_t i = static_cast<size_t>(y) * w20 + x;
                return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
            };
            float max_wall_seam = 0.0f, max_glass_seam = 0.0f;
            uint32_t opaque_seam_n = 0u, glass_seam_n = 0u;
            for (uint32_t tx = 32u; tx < w20 - 4u; tx += 32u) {
                for (uint32_t y = 20u; y < h20 - 20u; ++y) {
                    const size_t iL = static_cast<size_t>(y) * w20 + (tx - 1u);
                    const size_t iR = static_cast<size_t>(y) * w20 + tx;
                    const float step = std::abs(luma_px(tx, y) - luma_px(tx - 1u, y));
                    REQUIRE(std::isfinite(step), "X20a produced NaN/Inf");
                    if (tr20a_glass[iL] == 1 && tr20a_glass[iR] == 1) {
                        max_glass_seam = std::max(max_glass_seam, step);
                        ++glass_seam_n;
                    } else if (tr20a_glass[iL] == 0 && tr20a_glass[iR] == 0 && tx < 160u &&
                               tag_20a[iL] == 1 && tag_20a[iR] == 1 &&
                               tag_20a[iL - 1u] == 1 && tag_20a[iR + 1u] == 1 &&
                               std::fabs(dep_20a[iR] - dep_20a[iL]) < 1e-5f) {
                        max_wall_seam = std::max(max_wall_seam, step);
                        ++opaque_seam_n;
                    }
                }
            }
            std::printf("[Test X20a DuskTileSeam] MaxOpaqueTileSeam=%.4f (n=%u) | MaxGlassTileSeam=%.4f (n=%u)\n",
                        max_wall_seam, opaque_seam_n, max_glass_seam, glass_seam_n);
            REQUIRE(opaque_seam_n >= 100u && glass_seam_n >= 50u,
                    "X20a must genuinely sample both opaque-wall and glass 32x32 tile boundaries");
            REQUIRE(max_wall_seam < 0.045f && max_glass_seam < 0.045f,
                    "32x32 light tile boundaries must produce ZERO visible seams on opaque walls or glass");
            metality_rt_scene_destroy(scene_20a);
        }

        // X20b: Indoor Doorway-Lintel Wall Continuity & No Phantom 2D-Heightmap Overwrite Inside Cascade 0
        {
            MetalityRtSceneHandle scene_20b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_20b != nullptr, "Failed to create X20b scene");
            std::vector<uint16_t> blocks_20b(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 16; ++pz) {
                for (int px = 1; px <= 16; ++px) {
                    blocks_20b[pad_idx(px, 1, pz)] = 1u; // floor wy=64
                }
            }
            for (int py = 2; py <= 11; ++py) {
                for (int px = 8; px <= 15; ++px) {
                    blocks_20b[pad_idx(px, py, 4)] = 3u; // solid flat concrete right wall wz=3..4
                }
            }
            // Porch roof at wy=70 (py=7) covering only the right wall & nearby porch (wz=3..9, wx=7..15),
            // leaving an open doorway / courtyard skylight on wx=1..6 and wz=10..15, PLUS a floating 2-block high
            // elevated beam at wy=77 (py=14) over wx=3..6, wz=6..7 that does NOT block the slanted sun from +X/+Y!
            for (int pz = 3; pz <= 9; ++pz) {
                for (int px = 8; px <= 15; ++px) {
                    blocks_20b[pad_idx(px, 7, pz)] = 1u;
                }
            }
            for (int px = 4; px <= 7; ++px) {
                blocks_20b[pad_idx(px, 14, 7)] = 1u;
            }
            MetalityChunkSectionInput in_20b{};
            in_20b.block_material_ids = blocks_20b.data();
            in_20b.packed_light = light.data();
            in_20b.biome_tint_rgb = tint.data();
            in_20b.palette_table = pal_20.data();
            in_20b.palette_size = static_cast<uint32_t>(pal_20.size());
            in_20b.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_20b, &mout_20), "X20b meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_20b, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20b scene update failed");
            std::array<uint16_t, 256> hmap_20b = hmap_20;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    if (z >= 2 && z <= 8 && x >= 7 && x <= 14) hmap_20b[z * 16 + x] = static_cast<uint16_t>(70 + 1024);
                    else if (z == 6 && x >= 3 && x <= 6) hmap_20b[z * 16 + x] = static_cast<uint16_t>(77 + 1024);
                }
            }
            metality_rt_scene_set_chunk_heightmap(scene_20b, 0, 0, hmap_20b.data());
            const float cx20b = 7.5f, cy20b = 66.8f, cz20b = 12.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_20b, cx20b, cy20b, cz20b), "X20b TLAS failed");

            const std::vector<TestAabbBox> boxes_20b = {
                {0.0f, 64.0f, 0.0f, 16.0f, 65.0f, 16.0f, 0.65f, 0.66f, 0.68f, 1}, // floor wy=65
                {7.0f, 65.0f, 3.0f, 15.0f, 70.0f,  4.0f, 0.78f, 0.79f, 0.80f, 2}, // flat indoor wall wy=65..70
            };
            std::vector<uint16_t> col_20b;
            std::vector<float> dep_20b;
            std::vector<int> tag_20b;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cx20b, cy20b, cz20b, boxes_20b, col_20b, dep_20b, tag_20b);

            for (int rep = 0; rep < 2; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx20b, cy20b, cz20b, -0.58f, 0.76f, 0.28f);
                fu.width = w20; fu.height = h20;
                fu.user_params[0] = 0.0f; fu.lighting_params[3] = 0.0f;
                metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_20b.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_20b.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_20b, ctex_20, dtex_20, &fu), "X20b execute failed");
                if (rep == 1) {
                    metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                }
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20b timeout");
            }

            const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
            float max_wall_vstep = 0.0f;
            uint32_t wall_vstep_n = 0u;
            double beam_floor_sum = 0.0;
            uint32_t beam_floor_n = 0u;
            for (uint32_t px = 228u; px <= 262u; ++px) {
                float prev_l = -1.0f;
                for (uint32_t py = 65u; py <= 115u; ++py) {
                    const size_t i = static_cast<size_t>(py) * w20 + px;
                    if (tag_20b[i] != 2 || tag_20b[i - w20] != 2 || tag_20b[i + w20] != 2) { prev_l = -1.0f; continue; }
                    const float lum = 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    REQUIRE(std::isfinite(lum), "X20b wall NaN/Inf");
                    if (prev_l >= 0.0f) {
                        max_wall_vstep = std::max(max_wall_vstep, std::abs(lum - prev_l));
                        ++wall_vstep_n;
                    }
                    prev_l = lum;
                }
            }
            for (uint32_t py = 10u; py < h20 / 2u; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                if (dy >= -0.05f) continue;
                const float t_f = (65.0f - cy20b) / dy;
                const float wz = cz20b - t_f;
                if (wz < 6.0f || wz > 7.0f) continue;
                for (uint32_t px = 40u; px < 150u; ++px) {
                    const size_t i = static_cast<size_t>(py) * w20 + px;
                    if (tag_20b[i] != 1) continue;
                    const float wx = cx20b + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * t_f;
                    if (wx >= 3.2f && wx <= 6.2f) {
                        const float lum = 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                        beam_floor_sum += lum;
                        ++beam_floor_n;
                    }
                }
            }
            const float beam_floor_avg = (beam_floor_n > 0u) ? static_cast<float>(beam_floor_sum / beam_floor_n) : 0.0f;
            std::printf("[Test X20b DuskWallContinuity] MaxWallVertStep=%.4f(n=%u) | SunlitUnderBeamFloor=%.4f(n=%u)\n",
                        max_wall_vstep, wall_vstep_n, beam_floor_avg, beam_floor_n);
            REQUIRE(wall_vstep_n >= 400u && beam_floor_n >= 20u, "X20b ROIs too small");
            REQUIRE(max_wall_vstep < 0.045f,
                    "Flat indoor concrete wall must have zero sharp vertical/rectangular step cliffs");
            REQUIRE(beam_floor_avg > 0.20f,
                    "Sunlit floor inside Cascade 0 beneath a floating elevated beam must NOT be darkened by 2D-heightmap roof overwrite");
            metality_rt_scene_destroy(scene_20b);
        }

        // X20c: Dusk Glossy Gold Reflection Smoothness + Particle-Over-Glass Anti-Blowout Guard
        {
            MetalityRtSceneHandle scene_20c = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_20c != nullptr, "Failed to create X20c scene");
            std::vector<uint16_t> blocks_20c(METALITY_PADDED_VOLUME, 0u);
            for (int py = 2; py <= 5; ++py) {
                for (int px = 5; px <= 9; ++px) {
                    blocks_20c[pad_idx(px, py, 6)] = 5u; // gold_block wall wz=5..6
                }
            }
            for (int py = 2; py <= 5; ++py) {
                for (int px = 11; px <= 14; ++px) {
                    blocks_20c[pad_idx(px, py, 6)] = 4u; // light-blue stained glass wz=5..6
                }
            }
            MetalityChunkSectionInput in_20c{};
            in_20c.block_material_ids = blocks_20c.data();
            in_20c.packed_light = light.data();
            in_20c.biome_tint_rgb = tint.data();
            in_20c.palette_table = pal_20.data();
            in_20c.palette_size = static_cast<uint32_t>(pal_20.size());
            in_20c.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_20c, &mout_20), "X20c meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_20c, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20c scene update failed");
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_20c, hcx, hcz, hmap_20.data());
                }
            }
            const float cx20c = 9.0f, cy20c = 66.8f, cz20c = 9.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_20c, cx20c, cy20c, cz20c), "X20c TLAS failed");

            const std::vector<TestAabbBox> boxes_20c = {
                {4.0f, 65.0f, 5.0f, 9.0f, 69.0f, 6.0f, 0.94f, 0.78f, 0.24f, 1}, // gold block
                {6.0f, 65.0f, 7.2f, 6.8f, 66.2f, 7.4f, 0.42f, 0.30f, 0.16f, 2}, // foreground thin trapdoor/cutout strip
                {9.5f, 64.5f, 2.0f, 14.5f, 69.5f, 3.0f, 0.26f, 0.34f, 0.46f, 3}, // blue-gray interior backdrop behind glass
            };
            std::vector<uint16_t> col_20c;
            std::vector<float> dep_20c;
            std::vector<int> tag_20c;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cx20c, cy20c, cz20c, boxes_20c, col_20c, dep_20c, tag_20c);

            // Overlay stained glass at wz=6.0 AND uncolored white particle alpha=0.80 at the exact upper strip of the glass
            std::vector<uint8_t> tr20c_rgba(static_cast<size_t>(w20) * h20 * 4u, 0u);
            std::vector<float> tr20c_dep = dep_20c;
            std::vector<int> tr20c_part_glass(static_cast<size_t>(w20) * h20, 0);
            const float tz_g = cz20c - 6.0f;
            const float dg_c = 0.05f / tz_g;
            for (uint32_t py = 0; py < h20; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                const float wy = cy20c + dy * tz_g;
                if (wy < 65.1f || wy > 68.8f) continue;
                for (uint32_t px = 0; px < w20; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                    const float wx = cx20c + dx * tz_g;
                    if (wx < 10.2f || wx > 13.8f) continue;
                    const size_t pidx = static_cast<size_t>(py) * w20 + px;
                    const float r_base = 0.45f, g_base = 0.72f, b_base = 0.95f, ga = 0.45f;
                    const bool has_white_particle = (wy >= 67.2f && wy <= 68.2f && wx >= 10.8f && wx <= 13.2f);
                    float out_r = r_base * ga, out_g = g_base * ga, out_b = b_base * ga, out_a = ga;
                    if (has_white_particle) {
                        const float pa = 0.80f;
                        out_r = 0.82f * pa + out_r * (1.0f - pa);
                        out_g = 0.82f * pa + out_g * (1.0f - pa);
                        out_b = 0.82f * pa + out_b * (1.0f - pa);
                        out_a = pa + out_a * (1.0f - pa); // ~0.89 (> 0.84 frameMask threshold without chroma guard!)
                        if (wy >= 67.4f && wy <= 68.0f && wx >= 11.1f && wx <= 12.9f) {
                            tr20c_part_glass[pidx] = 1;
                        }
                    }
                    tr20c_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(out_r * 255.0f));
                    tr20c_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(out_g * 255.0f));
                    tr20c_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(out_b * 255.0f));
                    tr20c_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(out_a * 255.0f));
                    tr20c_dep[pidx] = dg_c;
                }
            }
            metality_texture_upload_region(ctx, tr20_col, 0, 0, 0, w20, h20, tr20c_rgba.data(), w20 * 4u);
            metality_texture_upload_region(ctx, tr20_dep, 0, 0, 0, w20, h20, tr20c_dep.data(), w20 * 4u);

            MetalityWorldFrameUniforms fu = make_high_uniforms(cx20c, cy20c, cz20c, 0.35f, 0.78f, 0.52f);
            fu.width = w20; fu.height = h20;
            fu.user_params[0] = 0.0f; fu.lighting_params[3] = 0.0f;
            metality_pack_set_translucent_layer(ctx, pack_dusk, tr20_col, tr20_dep);
            const uint64_t fid = metality_begin_frame(ctx);
            metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_20c.data(), w20 * 8u);
            metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_20c.data(), w20 * 4u);
            REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_20c, ctex_20, dtex_20, &fu), "X20c execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20c timeout");

            const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
            auto luma20 = [&](uint32_t x, uint32_t y) -> float {
                const size_t i = static_cast<size_t>(y) * w20 + x;
                return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
            };
            double gold_hf_sum = 0.0;
            float gold_hf_max = 0.0f;
            uint32_t gold_n = 0u;
            double pg_r_sum = 0.0, pg_b_sum = 0.0;
            float pg_max_luma = 0.0f;
            uint32_t pg_n = 0u;
            for (uint32_t py = 2u; py + 2u < h20; ++py) {
                for (uint32_t px = 2u; px + 2u < w20; ++px) {
                    const size_t i = static_cast<size_t>(py) * w20 + px;
                    if (tag_20c[i] == 1 &&
                        tag_20c[i - 1u] == 1 && tag_20c[i + 1u] == 1 &&
                        tag_20c[i - w20] == 1 && tag_20c[i + w20] == 1) {
                        const float lC = luma20(px, py);
                        const float lAvg = 0.25f * (luma20(px - 1u, py) + luma20(px + 1u, py) + luma20(px, py - 1u) + luma20(px, py + 1u));
                        const float hf = std::abs(lC - lAvg);
                        REQUIRE(std::isfinite(hf), "X20c gold NaN/Inf");
                        gold_hf_sum += hf;
                        gold_hf_max = std::max(gold_hf_max, hf);
                        ++gold_n;
                    }
                    if (tr20c_part_glass[i] == 1) {
                        const float r = decode_fp16(p16[i * 4u + 0u]);
                        const float b = decode_fp16(p16[i * 4u + 2u]);
                        const float l = luma20(px, py);
                        REQUIRE(std::isfinite(l), "X20c particle-glass NaN/Inf");
                        pg_r_sum += r;
                        pg_b_sum += b;
                        pg_max_luma = std::max(pg_max_luma, l);
                        ++pg_n;
                    }
                }
            }
            const float gold_hf_avg = (gold_n > 0u) ? static_cast<float>(gold_hf_sum / gold_n) : 0.0f;
            const float pg_avg_r = (pg_n > 0u) ? static_cast<float>(pg_r_sum / pg_n) : 0.0f;
            const float pg_avg_b = (pg_n > 0u) ? static_cast<float>(pg_b_sum / pg_n) : 0.0f;
            std::printf("[Test X20c DuskGold&PartGlass] GoldMeanHF=%.4f MaxHF=%.4f (n=%u) | PartGlassAvgRB=(%.3f,%.3f) MaxLuma=%.3f (n=%u)\n",
                        gold_hf_avg, gold_hf_max, gold_n, pg_avg_r, pg_avg_b, pg_max_luma, pg_n);
            REQUIRE(gold_n >= 40u && pg_n >= 20u, "X20c ROIs too small");
            REQUIRE(gold_hf_avg < 0.045f && gold_hf_max < 0.14f,
                    "Dusk glossy gold block reflection beside cutout trapdoor must not sparkle/checkerboard");
            REQUIRE(pg_avg_b >= pg_avg_r && pg_max_luma < 0.85f,
                    "White translucent particle overlapping light-blue stained glass must preserve blue tint without opaque white blowout");
            metality_rt_scene_destroy(scene_20c);
        }

        // X20d: Retina Close-Up Glass-Pane Normal Stability (No 45-deg Diamond Artifacts)
        //       + Occluded Gold Specular Isolation & Anti-Flashbang Highlight Cap
        {
            // Part 1: 1536x864 Retina glass pane 1.36m from camera at wz = 6.4375 (fract(z) = 0.4375)
            const uint32_t wd1 = 1536u, hd1 = 864u;
            const MetalityTextureDesc td_d1c{wd1, hd1, 1, METALITY_FORMAT_RGBA16_FLOAT,
                                             METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED | METALITY_TEX_USAGE_STORAGE_WRITE};
            const MetalityTextureDesc td_d1d{wd1, hd1, 1, METALITY_FORMAT_DEPTH32_FLOAT,
                                             METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            const MetalityTextureDesc tr_d1c{wd1, hd1, 1u, METALITY_FORMAT_RGBA8_UNORM,
                                             METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            const MetalityTextureDesc tr_d1d{wd1, hd1, 1u, METALITY_FORMAT_DEPTH32_FLOAT,
                                             METALITY_TEX_USAGE_RENDER_TARGET | METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle ctex_d1 = metality_texture_create(ctx, &td_d1c);
            MetalityTextureHandle dtex_d1 = metality_texture_create(ctx, &td_d1d);
            MetalityTextureHandle trcol_d1 = metality_texture_create(ctx, &tr_d1c);
            MetalityTextureHandle trdep_d1 = metality_texture_create(ctx, &tr_d1d);
            void* rb_d1_ptr = nullptr;
            MetalityBufferHandle rb_d1_buf = metality_buffer_alloc_shared(ctx, static_cast<size_t>(wd1) * hd1 * 8u, false, &rb_d1_ptr, nullptr);
            REQUIRE(ctex_d1 && dtex_d1 && trcol_d1 && trdep_d1 && rb_d1_buf && rb_d1_ptr, "Failed to alloc X20d Part1 targets");

            MetalityRtSceneHandle scene_d1 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_d1 != nullptr, "Failed to create X20d Part1 scene");
            std::vector<uint16_t> blocks_d1(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 9; ++py) {
                for (int px = 1; px <= 16; ++px) {
                    blocks_d1[pad_idx(px, py, 2)] = 3u; // interior neutral backdrop wall wz=1..2
                }
            }
            for (int py = 2; py <= 6; ++py) {
                for (int px = 6; px <= 11; ++px) {
                    blocks_d1[pad_idx(px, py, 7)] = 4u; // light-blue glass pane at wz=6..7
                }
            }
            MetalityChunkSectionInput in_d1{};
            in_d1.block_material_ids = blocks_d1.data();
            in_d1.packed_light = light.data();
            in_d1.biome_tint_rgb = tint.data();
            in_d1.palette_table = pal_20.data();
            in_d1.palette_size = static_cast<uint32_t>(pal_20.size());
            in_d1.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_d1, &mout_20), "X20d Part1 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_d1, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20d Part1 scene update failed");
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_d1, hcx, hcz, hmap_20.data());
                }
            }
            const float cxd1 = 8.0f, cyd1 = 66.8f, czd1 = 7.8f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_d1, cxd1, cyd1, czd1), "X20d Part1 TLAS failed");

            const std::vector<TestAabbBox> boxes_d1 = {
                {0.0f, 64.0f, 1.0f, 16.0f, 73.0f, 2.0f, 0.38f, 0.40f, 0.44f, 1},
            };
            std::vector<uint16_t> col_d1;
            std::vector<float> dep_d1;
            std::vector<int> tag_d1;
            rasterize_aabb_scene(wd1, hd1, fov20, 0.05f, cxd1, cyd1, czd1, boxes_d1, col_d1, dep_d1, tag_d1);

            std::vector<uint8_t> trd1_rgba(static_cast<size_t>(wd1) * hd1 * 4u, 0u);
            std::vector<float> trd1_dep = dep_d1;
            std::vector<uint8_t> d1_roi(static_cast<size_t>(wd1) * hd1, 0u);
            const float tz_pane = czd1 - 6.4375f; // 1.3625m distance -> fract(z) == 0.4375
            const float d_pane = 0.05f / tz_pane;
            for (uint32_t py = 0; py < hd1; ++py) {
                const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(hd1) * 2.0f - 1.0f) / f20;
                const float wy = cyd1 + dy * tz_pane;
                if (wy < 65.1f || wy > 69.5f) continue;
                for (uint32_t px = 0; px < wd1; ++px) {
                    const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(wd1) * 2.0f - 1.0f) * (aspect20 / f20);
                    const float wx = cxd1 + dx * tz_pane;
                    if (wx < 5.5f || wx > 10.5f) continue;
                    const size_t pidx = static_cast<size_t>(py) * wd1 + px;
                    const float ga = 0.42f;
                    trd1_rgba[pidx * 4u + 0u] = static_cast<uint8_t>(std::lround(0.45f * ga * 255.0f));
                    trd1_rgba[pidx * 4u + 1u] = static_cast<uint8_t>(std::lround(0.72f * ga * 255.0f));
                    trd1_rgba[pidx * 4u + 2u] = static_cast<uint8_t>(std::lround(0.95f * ga * 255.0f));
                    trd1_rgba[pidx * 4u + 3u] = static_cast<uint8_t>(std::lround(ga * 255.0f));
                    trd1_dep[pidx] = d_pane;
                    // Cover center square (0.4375..0.5625) AND surrounding 45-degree diagonals
                    if (wx >= 7.60f && wx <= 8.40f && wy >= 66.40f && wy <= 67.20f) {
                        d1_roi[pidx] = 1u;
                    }
                }
            }
            metality_texture_upload_region(ctx, trcol_d1, 0, 0, 0, wd1, hd1, trd1_rgba.data(), wd1 * 4u);
            metality_texture_upload_region(ctx, trdep_d1, 0, 0, 0, wd1, hd1, trd1_dep.data(), wd1 * 4u);

            auto eval_d1_pane = [&](MetalityPackHandle pk, const char* pname) {
                metality_pack_set_translucent_layer(ctx, pk, trcol_d1, trdep_d1);
                for (int rep = 0; rep < 2; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cxd1, cyd1, czd1, 0.35f, 0.72f, 0.60f);
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    fu.width = wd1; fu.height = hd1;
                    fu.user_params[0] = 0.94f;
                    fu.lighting_params[0] = 1.10f;
                    fu.surface_params[2] = 1.35f;
                    fu.surface_params[3] = 1.30f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_d1, 0, 0, 0, wd1, hd1, col_d1.data(), wd1 * 8u);
                    metality_texture_upload_region(ctx, dtex_d1, 0, 0, 0, wd1, hd1, dep_d1.data(), wd1 * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_d1, ctex_d1, dtex_d1, &fu), "X20d Part1 execute failed");
                    if (rep == 1) {
                        metality_cmd_copy_texture_to_buffer(ctx, ctex_d1, rb_d1_buf, 0, wd1 * 8u, wd1, hd1);
                    }
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20d Part1 timeout");
                }
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);

                const uint16_t* p16 = static_cast<const uint16_t*>(rb_d1_ptr);
                auto luma_d1 = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * wd1 + x;
                    return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                float max_step = 0.0f, min_l = 1e9f, max_l = 0.0f;
                uint32_t roi_n = 0u;
                for (uint32_t py = 2u; py + 2u < hd1; ++py) {
                    for (uint32_t px = 2u; px + 2u < wd1; ++px) {
                        const size_t i = static_cast<size_t>(py) * wd1 + px;
                        if (d1_roi[i] == 0u) continue;
                        const float lc = luma_d1(px, py);
                        REQUIRE(std::isfinite(lc), "X20d Part1 NaN/Inf");
                        min_l = std::min(min_l, lc);
                        max_l = std::max(max_l, lc);
                        ++roi_n;
                        if (d1_roi[i + 1u]) max_step = std::max(max_step, std::fabs(luma_d1(px + 1u, py) - lc));
                        if (d1_roi[i + wd1]) max_step = std::max(max_step, std::fabs(luma_d1(px, py + 1u) - lc));
                    }
                }
                std::printf("[Test X20d GlassPane1536 %-6s] MaxAdjStep=%.4f | Spread=%.4f (%.3f..%.3f n=%u)\n",
                            pname, max_step, max_l - min_l, min_l, max_l, roi_n);
                REQUIRE(roi_n >= 2000u && max_step < 0.035f && (max_l - min_l) < 0.14f,
                        "Retina close-up glass pane must have smooth reconstructed normals without 45-deg diamond lattice");
            };
            eval_d1_pane(pack_dusk, "Dusk");
            eval_d1_pane(pack_zenith, "Zenith");
            metality_rt_scene_destroy(scene_d1);
            metality_buffer_retire(ctx, rb_d1_buf);
            metality_texture_destroy(ctx, trcol_d1);
            metality_texture_destroy(ctx, trdep_d1);
            metality_texture_destroy(ctx, ctex_d1);
            metality_texture_destroy(ctx, dtex_d1);

            // Part 2: Occluded Behind-Wall Specular Isolation + Gold Hue & Highlight Cap (Dusk ULTRA-like overrides)
            MetalityRtSceneHandle scene_d2 = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_d2 != nullptr, "Failed to create X20d Part2 scene");
            std::vector<uint16_t> blocks_d2(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 9; ++py) {
                for (int px = 4; px <= 13; ++px) {
                    blocks_d2[pad_idx(px, py, 6)] = 5u; // gold_block wall wz=5..6
                }
            }
            MetalityChunkSectionInput in_d2{};
            in_d2.block_material_ids = blocks_d2.data();
            in_d2.packed_light = light.data();
            in_d2.biome_tint_rgb = tint.data();
            in_d2.palette_table = pal_20.data();
            in_d2.palette_size = static_cast<uint32_t>(pal_20.size());
            in_d2.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_d2, &mout_20), "X20d Part2 meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_d2, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20d Part2 scene update failed");
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_d2, hcx, hcz, hmap_20.data());
                }
            }
            const float d2_lights[2 * 8] = {
                6.0f, 66.8f, 4.2f, 60.0f, 1.0f, 1.0f, 1.0f, 0.55f, // OCCLUDED behind gold wall
                10.0f, 66.8f, 7.4f, 45.0f, 1.0f, 0.96f, 0.88f, 0.55f, // VISIBLE in front on right side
            };
            metality_rt_scene_set_dynamic_lights(scene_d2, d2_lights, 2u);
            const float cxd2 = 8.0f, cyd2 = 66.8f, czd2 = 9.8f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_d2, cxd2, cyd2, czd2), "X20d Part2 TLAS failed");

            const std::vector<TestAabbBox> boxes_d2 = {
                {3.0f, 64.0f, 5.0f, 13.0f, 72.0f, 6.0f, 0.94f, 0.78f, 0.24f, 1},
            };
            std::vector<uint16_t> col_d2;
            std::vector<float> dep_d2;
            std::vector<int> tag_d2;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxd2, cyd2, czd2, boxes_d2, col_d2, dep_d2, tag_d2);

            MetalityWorldFrameUniforms fu2 = make_high_uniforms(cxd2, cyd2, czd2, 0.25f, 0.78f, 0.56f);
            fu2.width = w20; fu2.height = h20;
            fu2.user_params[0] = 0.94f;
            fu2.lighting_params[0] = 1.10f;
            fu2.lighting_params[3] = 0.78f;
            fu2.surface_params[2] = 1.35f;
            fu2.surface_params[3] = 1.30f;
            metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
            const uint64_t fid2 = metality_begin_frame(ctx);
            metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_d2.data(), w20 * 8u);
            metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_d2.data(), w20 * 4u);
            REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_d2, ctex_20, dtex_20, &fu2), "X20d Part2 execute failed");
            metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
            metality_end_frame(ctx, false);
            REQUIRE(metality_wait_frame_complete(ctx, fid2, 4000), "X20d Part2 timeout");

            const uint16_t* p16_2 = static_cast<const uint16_t*>(rb20_ptr);
            const float tz_gold = czd2 - 6.0f;
            double occ_l_sum = 0.0, vis_r_sum = 0.0, vis_b_sum = 0.0;
            float occ_max_l = 0.0f, gold_max_l = 0.0f;
            uint32_t occ_n = 0u, vis_n = 0u;
            for (uint32_t py = 2u; py + 2u < h20; ++py) {
                const float wy = cyd2 + (((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20) * tz_gold;
                if (wy < 65.8f || wy > 67.8f) continue;
                for (uint32_t px = 2u; px + 2u < w20; ++px) {
                    const size_t i = static_cast<size_t>(py) * w20 + px;
                    if (tag_d2[i] != 1) continue;
                    const float wx = cxd2 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_gold;
                    const float r = decode_fp16(p16_2[i * 4u + 0u]);
                    const float g = decode_fp16(p16_2[i * 4u + 1u]);
                    const float b = decode_fp16(p16_2[i * 4u + 2u]);
                    const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                    REQUIRE(std::isfinite(lum), "X20d Part2 NaN/Inf");
                    gold_max_l = std::max(gold_max_l, lum);
                    if (wx >= 5.5f && wx <= 6.7f) {
                        occ_l_sum += lum;
                        occ_max_l = std::max(occ_max_l, lum);
                        ++occ_n;
                    } else if (wx >= 8.6f && wx <= 10.6f) {
                        vis_r_sum += r;
                        vis_b_sum += b;
                        ++vis_n;
                    }
                }
            }
            const float occ_avg = (occ_n > 0u) ? static_cast<float>(occ_l_sum / occ_n) : 1.0f;
            const float vis_avg_r = (vis_n > 0u) ? static_cast<float>(vis_r_sum / vis_n) : 0.0f;
            const float vis_avg_b = (vis_n > 0u) ? static_cast<float>(vis_b_sum / vis_n) : 1.0f;
            std::printf("[Test X20d GoldSpecCap] OcclAvg=%.3f Max=%.3f(n=%u) | FrontGoldRB=(%.3f,%.3f n=%u) GlobalMaxL=%.3f\n",
                        occ_avg, occ_max_l, occ_n, vis_avg_r, vis_avg_b, vis_n, gold_max_l);
            REQUIRE(occ_n >= 40u && vis_n >= 40u, "X20d Part2 ROIs too small");
            REQUIRE(occ_max_l < 0.82f && vis_avg_r > vis_avg_b * 1.25f && gold_max_l < 0.92f,
                    "Occluded light must not punch specular orbs through gold wall, and visible specular must keep warm gold hue without blinding whiteout");
            metality_rt_scene_destroy(scene_d2);
        }

        // X20e: Dusk All-Angle Head-On Gold Reflection + Soft Specular Silhouette + Single-Layer Smooth Floor Shadow
        {
            std::vector<MetalityBlockMaterialEntry> pal_20e = pal_20;
            pal_20e.resize(7);
            for (int f = 0; f < 6; ++f) pal_20e[6].face_sprites[f] = 2;
            pal_20e[6].layer = METALITY_LAYER_SOLID;
            pal_20e[6].is_opaque_full_cube = 1;
            pal_20e[6].wave_tag = 6;       // sea lantern chandelier
            pal_20e[6].emissive_level = 15;
            pal_20e[6].alpha = 255;

            // Part 1: Head-on (0 deg) reflection on gold_block facing open skylight/chandelier behind camera (upper) vs dark wall (lower)
            {
                MetalityRtSceneHandle scene_e1 = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_e1 != nullptr, "Failed to create X20e Part1 scene");
                std::vector<uint16_t> b_e1(METALITY_PADDED_VOLUME, 0u);
                for (int py = 1; py <= 9; ++py) {
                    for (int px = 4; px <= 13; ++px) {
                        b_e1[pad_idx(px, py, 6)] = 5u; // front gold wall wz=5..6
                    }
                }
                // Enclosed ceiling above z=5..10, open sky bay behind z=10..15, dark stone back wall lower z=11..12
                for (int pz = 6; pz <= 11; ++pz) {
                    for (int px = 4; px <= 13; ++px) {
                        b_e1[pad_idx(px, 9, pz)] = 1u; // stone roof wy=72..73
                    }
                }
                for (int py = 1; py <= 5; ++py) {
                    for (int px = 4; px <= 13; ++px) {
                        b_e1[pad_idx(px, py, 12)] = 1u; // lower dark rear wall wy=64..69, wz=11..12
                    }
                }
                b_e1[pad_idx(9, 7, 11)] = 6u; // bright sea lantern at (8..9, 70..71, 10..11) behind/above camera

                MetalityChunkSectionInput in_e1{};
                in_e1.block_material_ids = b_e1.data();
                in_e1.packed_light = light.data();
                in_e1.biome_tint_rgb = tint.data();
                in_e1.palette_table = pal_20e.data();
                in_e1.palette_size = static_cast<uint32_t>(pal_20e.size());
                in_e1.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_e1, &mout_20), "X20e Part1 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_e1, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X20e Part1 scene update failed");
                std::array<uint16_t, 256> hmap_e1 = hmap_20;
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        hmap_e1[z * 16 + x] = static_cast<uint16_t>(((z >= 5 && z <= 10) ? 72 : 64) + 1024);
                    }
                }
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_e1, hcx, hcz, (hcx == 0 && hcz == 0) ? hmap_e1.data() : hmap_20.data());
                    }
                }
                const float e1_lights[1 * 8] = {
                    8.5f, 70.5f, 10.5f, 45.0f, 0.85f, 0.96f, 1.0f, 0.55f,
                };
                metality_rt_scene_set_dynamic_lights(scene_e1, e1_lights, 1u);
                const float cxe1 = 8.0f, cye1 = 66.8f, cze1 = 8.4f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_e1, cxe1, cye1, cze1), "X20e Part1 TLAS failed");

                const std::vector<TestAabbBox> boxes_e1 = {
                    {3.0f, 64.0f, 5.0f, 13.0f, 72.0f, 6.0f, 0.94f, 0.78f, 0.24f, 1},
                };
                std::vector<uint16_t> col_e1;
                std::vector<float> dep_e1;
                std::vector<int> tag_e1;
                rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxe1, cye1, cze1, boxes_e1, col_e1, dep_e1, tag_e1);

                MetalityWorldFrameUniforms fu = make_high_uniforms(cxe1, cye1, cze1, 0.25f, 0.78f, -0.56f);
                fu.width = w20; fu.height = h20;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 0.94f;
                fu.lighting_params[0] = 1.10f;
                fu.lighting_params[3] = 0.78f;
                fu.surface_params[2] = 1.35f;
                fu.surface_params[3] = 1.30f;
                metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_e1.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_e1.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_e1, ctex_20, dtex_20, &fu), "X20e Part1 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20e Part1 timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                auto luma_e1 = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w20 + x;
                    return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                double up_sum = 0.0, lo_sum = 0.0, r_sum = 0.0, b_sum = 0.0, hf_sum = 0.0;
                float max_l = 0.0f;
                uint32_t up_n = 0u, lo_n = 0u, all_n = 0u;
                const float tz_g = cze1 - 6.0f;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float wy = cye1 + (((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20) * tz_g;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t i = static_cast<size_t>(py) * w20 + px;
                        if (tag_e1[i] != 1) continue;
                        const float wx = cxe1 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_g;
                        if (wx < 6.4f || wx > 9.6f) continue;
                        const float r = decode_fp16(p16[i * 4u + 0u]);
                        const float b = decode_fp16(p16[i * 4u + 2u]);
                        const float l = luma_e1(px, py);
                        REQUIRE(std::isfinite(l), "X20e Part1 NaN/Inf");
                        max_l = std::max(max_l, l);
                        r_sum += r;
                        b_sum += b;
                        const float lAvg = 0.25f * (luma_e1(px - 1u, py) + luma_e1(px + 1u, py) + luma_e1(px, py - 1u) + luma_e1(px, py + 1u));
                        hf_sum += std::abs(l - lAvg);
                        ++all_n;
                        if (wy >= 67.35f && wy <= 68.30f) {
                            up_sum += l;
                            ++up_n;
                        } else if (wy >= 65.30f && wy <= 66.20f) {
                            lo_sum += l;
                            ++lo_n;
                        }
                    }
                }
                const float up_avg = up_n ? static_cast<float>(up_sum / up_n) : 0.0f;
                const float lo_avg = lo_n ? static_cast<float>(lo_sum / lo_n) : 1.0f;
                const float avg_r = all_n ? static_cast<float>(r_sum / all_n) : 0.0f;
                const float avg_b = all_n ? static_cast<float>(b_sum / all_n) : 1.0f;
                const float mean_hf = all_n ? static_cast<float>(hf_sum / all_n) : 1.0f;
                std::printf("[Test X20e HeadOnGold ] UpRefl=%.3f(n=%u) vs LoRefl=%.3f(n=%u) | RB=(%.3f,%.3f) MeanHF=%.4f MaxL=%.3f\n",
                            up_avg, up_n, lo_avg, lo_n, avg_r, avg_b, mean_hf, max_l);
                REQUIRE(up_n >= 40u && lo_n >= 40u, "X20e Part1 ROIs too small");
                REQUIRE(up_avg > lo_avg * 1.18f && avg_r > avg_b * 1.25f && mean_hf < 0.045f && max_l < 0.92f,
                        "Head-on 0-deg gold block must reflect overhead skylight/chandelier vs dark rear wall with warm gold hue");
                metality_rt_scene_destroy(scene_e1);
            }

            // Part 2: Gold Specular Edge Smoothness (no 1px binary rectangle cutout + no whiteout orb)
            {
                MetalityRtSceneHandle scene_e2 = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_e2 != nullptr, "Failed to create X20e Part2 scene");
                std::vector<uint16_t> b_e2(METALITY_PADDED_VOLUME, 0u);
                for (int py = 1; py <= 8; ++py) {
                    for (int px = 5; px <= 12; ++px) {
                        b_e2[pad_idx(px, py, 5)] = 5u; // gold wall wz=4..5
                    }
                }
                for (int py = 5; py <= 6; ++py) {
                    for (int px = 8; px <= 9; ++px) {
                        for (int pz = 6; pz <= 8; ++pz) {
                            b_e2[pad_idx(px, py, pz)] = 1u; // protruding stone beam partial occluder
                        }
                    }
                }
                for (int pz = 5; pz <= 11; ++pz) {
                    for (int px = 5; px <= 12; ++px) {
                        b_e2[pad_idx(px, 9, pz)] = 1u; // indoor lobby ceiling
                    }
                }
                MetalityChunkSectionInput in_e2{};
                in_e2.block_material_ids = b_e2.data();
                in_e2.packed_light = light.data();
                in_e2.biome_tint_rgb = tint.data();
                in_e2.palette_table = pal_20e.data();
                in_e2.palette_size = static_cast<uint32_t>(pal_20e.size());
                in_e2.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_e2, &mout_20), "X20e Part2 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_e2, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X20e Part2 scene update failed");
                std::array<uint16_t, 256> hmap_e2{};
                hmap_e2.fill(static_cast<uint16_t>(72 + 1024));
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_e2, hcx, hcz, hmap_e2.data());
                    }
                }
                const float e2_lights[1 * 8] = {
                    8.5f, 69.8f, 9.5f, 75.0f, 1.0f, 0.96f, 0.90f, 0.65f,
                };
                metality_rt_scene_set_dynamic_lights(scene_e2, e2_lights, 1u);
                const float cxe2 = 8.0f, cye2 = 66.5f, cze2 = 8.8f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_e2, cxe2, cye2, cze2), "X20e Part2 TLAS failed");

                const std::vector<TestAabbBox> boxes_e2 = {
                    {4.0f, 64.0f, 4.0f, 12.0f, 71.0f, 5.0f, 0.94f, 0.78f, 0.24f, 1},
                };
                std::vector<uint16_t> col_e2;
                std::vector<float> dep_e2;
                std::vector<int> tag_e2;
                rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxe2, cye2, cze2, boxes_e2, col_e2, dep_e2, tag_e2);

                MetalityWorldFrameUniforms fu = make_high_uniforms(cxe2, cye2, cze2, 0.25f, 0.78f, -0.56f);
                fu.width = w20; fu.height = h20;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 0.94f;
                fu.lighting_params[0] = 1.10f;
                fu.lighting_params[3] = 0.78f;
                fu.surface_params[2] = 1.35f;
                fu.surface_params[3] = 1.30f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_e2.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_e2.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_e2, ctex_20, dtex_20, &fu), "X20e Part2 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20e Part2 timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                auto luma_e2 = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w20 + x;
                    return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                float max_step = 0.0f, max_l = 0.0f, best_wx = 0.0f, best_wy = 0.0f;
                double r_sum = 0.0, b_sum = 0.0;
                uint32_t roi_n = 0u;
                const float tz_g2 = cze2 - 5.0f;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float wy = cye2 + (((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20) * tz_g2;
                    if (wy < 65.5f || wy > 67.05f) continue;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t i = static_cast<size_t>(py) * w20 + px;
                        if (tag_e2[i] != 1) continue;
                        const float wx = cxe2 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_g2;
                        if (wx < 5.5f || wx > 10.5f) continue;
                        const float l = luma_e2(px, py);
                        REQUIRE(std::isfinite(l), "X20e Part2 NaN/Inf");
                        max_l = std::max(max_l, l);
                        r_sum += decode_fp16(p16[i * 4u + 0u]);
                        b_sum += decode_fp16(p16[i * 4u + 2u]);
                        if (tag_e2[i + 1u] == 1) {
                            const float s = std::fabs(luma_e2(px + 1u, py) - l);
                            if (s > max_step) { max_step = s; best_wx = wx; best_wy = wy; }
                        }
                        if (tag_e2[i + w20] == 1) {
                            const float s = std::fabs(luma_e2(px, py + 1u) - l);
                            if (s > max_step) { max_step = s; best_wx = wx; best_wy = wy; }
                        }
                        ++roi_n;
                    }
                }
                const float avg_r = roi_n ? static_cast<float>(r_sum / roi_n) : 0.0f;
                const float avg_b = roi_n ? static_cast<float>(b_sum / roi_n) : 1.0f;
                std::printf("[Test X20e GoldSpecEdge] MaxAdjStep=%.4f@(%.2f,%.2f) MaxLuma=%.3f RB=(%.3f,%.3f n=%u)\n",
                            max_step, best_wx, best_wy, max_l, avg_r, avg_b, roi_n);
                REQUIRE(roi_n >= 200u, "X20e Part2 ROI too small");
                REQUIRE(max_step < 0.045f && max_l < 0.90f && avg_r > avg_b * 1.20f,
                        "Gold specular silhouette across beam edge must transition smoothly without 1px binary cliffs or whiteout orb");
                metality_rt_scene_destroy(scene_e2);
            }

            // Part 3: Smooth Single-Layer Indoor Floor Shadow Under Ledge + Stained Glass + Sealed Wall
            {
                MetalityRtSceneHandle scene_e3 = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_e3 != nullptr, "Failed to create X20e Part3 scene");
                std::vector<uint16_t> b_e3(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 15; ++pz) {
                    for (int px = 1; px <= 15; ++px) {
                        b_e3[pad_idx(px, 1, pz)] = 1u; // indoor stone floor wy=64..65
                        b_e3[pad_idx(px, 8, pz)] = 1u; // indoor stone ceiling wy=71..72
                    }
                }
                for (int px = 6; px <= 11; ++px) {
                    b_e3[pad_idx(px, 4, 8)] = 1u; // stone ledge wy=67..68, wz=7..8
                    b_e3[pad_idx(px, 5, 8)] = 4u; // light-blue stained glass railing atop ledge wy=68..69
                }
                for (int py = 2; py <= 7; ++py) {
                    for (int px = 1; px <= 15; ++px) {
                        b_e3[pad_idx(px, py, 3)] = 1u; // solid closed back wall wz=2..3 isolating hidden behind-wall lamp
                    }
                }
                MetalityChunkSectionInput in_e3{};
                in_e3.block_material_ids = b_e3.data();
                in_e3.packed_light = light.data();
                in_e3.biome_tint_rgb = tint.data();
                in_e3.palette_table = pal_20e.data();
                in_e3.palette_size = static_cast<uint32_t>(pal_20e.size());
                in_e3.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_e3, &mout_20), "X20e Part3 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_e3, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X20e Part3 scene update failed");
                std::array<uint16_t, 256> hmap_e3{};
                hmap_e3.fill(static_cast<uint16_t>(72 + 1024));
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_e3, hcx, hcz, hmap_e3.data());
                    }
                }
                const float e3_lights[3 * 8] = {
                    6.5f, 69.5f, 6.5f, 55.0f, 0.90f, 0.96f, 1.0f, 0.55f,
                    9.5f, 69.5f, 6.5f, 55.0f, 0.90f, 0.96f, 1.0f, 0.55f,
                    8.0f, 66.0f, 1.5f, 70.0f, 1.0f, 0.45f, 0.15f, 0.50f, // hidden behind solid wz=2..3 wall
                };
                metality_rt_scene_set_dynamic_lights(scene_e3, e3_lights, 3u);
                const float cxe3 = 8.0f, cye3 = 67.5f, cze3 = 13.0f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_e3, cxe3, cye3, cze3), "X20e Part3 TLAS failed");

                const std::vector<TestAabbBox> boxes_e3 = {
                    {1.0f, 64.0f, 3.0f, 15.0f, 65.0f, 15.0f, 0.56f, 0.57f, 0.60f, 1}, // floor
                    {1.0f, 65.0f, 2.0f, 15.0f, 71.0f,  3.0f, 0.45f, 0.46f, 0.48f, 2}, // closed back wall
                };
                std::vector<uint16_t> col_e3;
                std::vector<float> dep_e3;
                std::vector<int> tag_e3;
                rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxe3, cye3, cze3, boxes_e3, col_e3, dep_e3, tag_e3);

                MetalityWorldFrameUniforms fu = make_high_uniforms(cxe3, cye3, cze3, 0.35f, 0.72f, 0.60f);
                fu.width = w20; fu.height = h20;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 0.94f;
                fu.lighting_params[0] = 1.10f;
                fu.lighting_params[3] = 0.78f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_e3.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_e3.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_e3, ctex_20, dtex_20, &fu), "X20e Part3 execute failed");
                metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20e Part3 timeout");

                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                auto luma_e3 = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w20 + x;
                    return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                float max_fstep = 0.0f;
                double f_sum = 0.0, w_r_sum = 0.0, w_b_sum = 0.0;
                uint32_t f_n = 0u, w_n = 0u;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t i = static_cast<size_t>(py) * w20 + px;
                        const float l = luma_e3(px, py);
                        REQUIRE(std::isfinite(l), "X20e Part3 NaN/Inf");
                        if (tag_e3[i] == 1) {
                            const float ndc_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f;
                            const float tz_f = (65.0f - cye3) * f20 / std::min(ndc_y, -1e-4f);
                            const float wz_f = cze3 - tz_f;
                            const float wx_f = cxe3 + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_f;
                            if (wz_f >= 4.0f && wz_f <= 10.5f && wx_f >= 5.0f && wx_f <= 11.0f) {
                                f_sum += l;
                                ++f_n;
                                if (tag_e3[i + 1u] == 1) max_fstep = std::max(max_fstep, std::fabs(luma_e3(px + 1u, py) - l));
                                if (tag_e3[i + w20] == 1) max_fstep = std::max(max_fstep, std::fabs(luma_e3(px, py + 1u) - l));
                            }
                        } else if (tag_e3[i] == 2) {
                            w_r_sum += decode_fp16(p16[i * 4u + 0u]);
                            w_b_sum += decode_fp16(p16[i * 4u + 2u]);
                            ++w_n;
                        }
                    }
                }
                const float f_avg = f_n ? static_cast<float>(f_sum / f_n) : 0.0f;
                const float w_avg_r = w_n ? static_cast<float>(w_r_sum / w_n) : 1.0f;
                const float w_avg_b = w_n ? static_cast<float>(w_b_sum / w_n) : 0.0f;
                std::printf("[Test X20e FloorShadow] MaxFloorStep=%.4f AvgFloor=%.3f(n=%u) | SealedWallRB=(%.3f,%.3f n=%u)\n",
                            max_fstep, f_avg, f_n, w_avg_r, w_avg_b, w_n);
                REQUIRE(f_n >= 100u && w_n >= 100u, "X20e Part3 ROIs too small");
                REQUIRE(max_fstep < 0.045f && f_avg >= 0.040f && w_avg_b * 1.10f >= w_avg_r,
                        "Indoor floor shadow must be single-layer smooth without banding or solid-wall orange light leak");
                metality_rt_scene_destroy(scene_e3);
            }
        }

        // X20f: Translucent Glass SSR Zero Concentric Back-Face Arcs + Continuous Grazing Canopy Reflection
        {
            auto rasterize_pitched_scene = [&](float pitch_rad,
                                               float cx, float cy, float cz,
                                               const std::vector<TestAabbBox>& oboxes,
                                               float gy, float gx0, float gx1, float gz0, float gz1,
                                               uint8_t glass_r8, uint8_t glass_g8, uint8_t glass_b8, uint8_t glass_a8,
                                               std::vector<uint16_t>& out_col,
                                               std::vector<float>& out_dep,
                                               std::vector<uint8_t>& out_tr_rgba,
                                               std::vector<float>& out_tr_dep,
                                               std::vector<uint8_t>& out_glass_roi,
                                               float (&out_view_rot)[16],
                                               float (&out_inv_view_rot)[16]) {
                const float cp = std::cos(pitch_rad);
                const float sp = std::sin(pitch_rad);
                // Column-major view_rot = transpose(inv_view_rot), vfwd = (0, sp, -cp), vup = (0, cp, sp)
                const float vr[16] = {
                    1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f,   cp,  -sp, 0.0f,
                    0.0f,   sp,   cp, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f
                };
                const float ivr[16] = {
                    1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f,   cp,   sp, 0.0f,
                    0.0f,  -sp,   cp, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f
                };
                std::memcpy(out_view_rot, vr, sizeof(vr));
                std::memcpy(out_inv_view_rot, ivr, sizeof(ivr));

                const size_t n_px = static_cast<size_t>(w20) * h20;
                out_col.resize(n_px * 4u);
                out_dep.resize(n_px);
                out_tr_rgba.assign(n_px * 4u, 0u);
                out_tr_dep.resize(n_px);
                out_glass_roi.assign(n_px, 0u);

                const float z_near = 0.05f;
                const uint16_t sky_rh = encode_fp16(0.22f);
                const uint16_t sky_gh = encode_fp16(0.42f);
                const uint16_t sky_bh = encode_fp16(0.86f);
                const uint16_t one_h = encode_fp16(1.0f);

                for (uint32_t py = 0; py < h20; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                    for (uint32_t px = 0; px < w20; ++px) {
                        const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                        const float wx_dir = ivr[0] * dx + ivr[4] * dy - ivr[8];
                        const float wy_dir = ivr[1] * dx + ivr[5] * dy - ivr[9];
                        const float wz_dir = ivr[2] * dx + ivr[6] * dy - ivr[10];

                        float best_t = 1e9f;
                        int best_idx = -1;
                        for (size_t bi = 0; bi < oboxes.size(); ++bi) {
                            const TestAabbBox& b = oboxes[bi];
                            float tmin = z_near, tmax = best_t;
                            auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir;
                                float t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0);
                                tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            if (slab(cx, wx_dir, b.x0, b.x1) && slab(cy, wy_dir, b.y0, b.y1) && slab(cz, wz_dir, b.z0, b.z1)) {
                                if (tmin < best_t) {
                                    best_t = tmin;
                                    best_idx = static_cast<int>(bi);
                                }
                            }
                        }

                        const size_t pidx = static_cast<size_t>(py) * w20 + px;
                        const float o_depth = (best_idx >= 0) ? (z_near / best_t) : 0.0f;
                        out_dep[pidx] = o_depth;
                        out_tr_dep[pidx] = o_depth;
                        if (best_idx >= 0) {
                            const TestAabbBox& b = oboxes[static_cast<size_t>(best_idx)];
                            out_col[pidx * 4u + 0u] = encode_fp16(b.r);
                            out_col[pidx * 4u + 1u] = encode_fp16(b.g);
                            out_col[pidx * 4u + 2u] = encode_fp16(b.b);
                            out_col[pidx * 4u + 3u] = one_h;
                        } else {
                            out_col[pidx * 4u + 0u] = sky_rh;
                            out_col[pidx * 4u + 1u] = sky_gh;
                            out_col[pidx * 4u + 2u] = sky_bh;
                            out_col[pidx * 4u + 3u] = one_h;
                        }

                        if (wy_dir < -1e-5f) {
                            const float tg = (gy - cy) / wy_dir;
                            if (tg > 0.20f && tg < best_t - 1e-4f) {
                                const float gx = cx + wx_dir * tg;
                                const float gz = cz + wz_dir * tg;
                                if (gx >= gx0 && gx <= gx1 && gz >= gz0 && gz <= gz1) {
                                    out_tr_dep[pidx] = z_near / tg;
                                    out_tr_rgba[pidx * 4u + 0u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_r8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 1u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_g8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 2u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_b8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 3u] = glass_a8;
                                    if (gx >= gx0 + 0.35f && gx <= gx1 - 0.35f && gz >= gz0 + 0.20f && gz <= gz1 - 0.20f) {
                                        out_glass_roi[pidx] = 1u;
                                    }
                                }
                            }
                        }
                    }
                }
            };

            // Part 1: Zero Concentric Back-Face Arcs on Stained Glass near Foreground Overhang
            {
                MetalityRtSceneHandle scene_f1 = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_f1 != nullptr, "Failed to create X20f Part1 scene");
                std::vector<uint16_t> b_f1(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        b_f1[pad_idx(px, 1, pz)] = 1u; // floor y=63..64
                    }
                }
                for (int pz = 8; pz <= 10; ++pz) {
                    for (int px = 6; px <= 11; ++px) {
                        b_f1[pad_idx(px, 2, pz)] = 4u; // glass block vy=1 (wy=64..65)
                    }
                }
                for (int py = 3; py <= 5; ++py) {
                    for (int px = 5; px <= 12; ++px) {
                        b_f1[pad_idx(px, py, 10)] = 1u; // foreground overhang wz=9
                    }
                }
                MetalityChunkSectionInput in_f1{};
                in_f1.block_material_ids = b_f1.data();
                in_f1.packed_light = light.data();
                in_f1.biome_tint_rgb = tint.data();
                in_f1.palette_table = pal_20.data();
                in_f1.palette_size = static_cast<uint32_t>(pal_20.size());
                in_f1.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_f1, &mout_20), "X20f Part1 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_f1, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X20f Part1 scene update failed");
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_f1, hcx, hcz, hmap_20.data());
                    }
                }
                const float f1_lights[1 * 8] = {
                    8.0f, 66.8f, 9.75f, 90.0f, 1.0f, 0.98f, 0.94f, 0.65f,
                };
                metality_rt_scene_set_dynamic_lights(scene_f1, f1_lights, 1u);
                const float cxf1 = 8.0f, cyf1 = 66.4f, czf1 = 10.0f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_f1, cxf1, cyf1, czf1), "X20f Part1 TLAS failed");

                const std::vector<TestAabbBox> oboxes_f1 = {
                    {4.0f, 65.8f, 8.8f, 12.0f, 68.0f, 9.3f, 0.96f, 0.96f, 0.96f, 1}, // bright foreground overhang
                    {2.0f, 63.0f, 2.0f, 14.0f, 64.0f, 14.0f, 0.14f, 0.14f, 0.16f, 2}, // dark floor below
                };
                std::vector<uint16_t> col_f1;
                std::vector<float> dep_f1, tr_dep_f1;
                std::vector<uint8_t> tr_rgba_f1, roi_f1;
                float vr_f1[16]{}, ivr_f1[16]{};
                rasterize_pitched_scene(-40.0f * (3.14159265f / 180.0f), cxf1, cyf1, czf1, oboxes_f1,
                                        65.0f, 5.5f, 10.5f, 6.8f, 9.2f,
                                        230u, 198u, 72u, 130u,
                                        col_f1, dep_f1, tr_rgba_f1, tr_dep_f1, roi_f1, vr_f1, ivr_f1);

                metality_texture_upload_region(ctx, tr20_col, 0, 0, 0, w20, h20, tr_rgba_f1.data(), w20 * 4u);
                metality_texture_upload_region(ctx, tr20_dep, 0, 0, 0, w20, h20, tr_dep_f1.data(), w20 * 4u);

                auto eval_f1 = [&](MetalityPackHandle pk, const char* pname) {
                    metality_pack_set_translucent_layer(ctx, pk, tr20_col, tr20_dep);
                    for (int rep = 0; rep < 2; ++rep) {
                        MetalityWorldFrameUniforms fu = make_high_uniforms(cxf1, cyf1, czf1, 0.25f, 0.78f, -0.56f);
                        fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                        fu.width = w20; fu.height = h20;
                        fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                        fu.user_params[0] = 0.94f;
                        fu.lighting_params[0] = 1.10f;
                        fu.surface_params[2] = 1.35f;
                        fu.surface_params[3] = 1.30f;
                        std::memcpy(fu.view_rot, vr_f1, sizeof(vr_f1));
                        std::memcpy(fu.inv_view_rot, ivr_f1, sizeof(ivr_f1));
                        for (int c = 0; c < 4; ++c) {
                            for (int r = 0; r < 4; ++r) {
                                float pvp = 0.0f, ivp = 0.0f;
                                for (int k = 0; k < 4; ++k) {
                                    pvp += fu.proj[k * 4 + r] * vr_f1[c * 4 + k];
                                    ivp += ivr_f1[k * 4 + r] * fu.inv_proj[c * 4 + k];
                                }
                                fu.prev_view_proj[c * 4 + r] = pvp;
                                fu.inv_view_proj[c * 4 + r] = ivp;
                            }
                        }
                        const uint64_t fid = metality_begin_frame(ctx);
                        metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_f1.data(), w20 * 8u);
                        metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_f1.data(), w20 * 4u);
                        REQUIRE(metality_pack_execute(ctx, pk, scene_f1, ctex_20, dtex_20, &fu), "X20f Part1 execute failed");
                        if (rep == 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                        metality_end_frame(ctx, false);
                        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20f Part1 timeout");
                    }
                    metality_pack_set_translucent_layer(ctx, pk, 0, 0);

                    const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                    auto luma_f1 = [&](uint32_t x, uint32_t y) -> float {
                        const size_t i = static_cast<size_t>(y) * w20 + x;
                        return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    };
                    float max_step = 0.0f;
                    uint32_t roi_n = 0u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        for (uint32_t px = 2u; px + 2u < w20; ++px) {
                            const size_t i = static_cast<size_t>(py) * w20 + px;
                            if (roi_f1[i] == 0u) continue;
                            const float lc = luma_f1(px, py);
                            REQUIRE(std::isfinite(lc), "X20f Part1 NaN/Inf");
                            if (roi_f1[i + 1u]) max_step = std::max(max_step, std::fabs(luma_f1(px + 1u, py) - lc));
                            if (roi_f1[i + w20]) max_step = std::max(max_step, std::fabs(luma_f1(px, py + 1u) - lc));
                            ++roi_n;
                        }
                    }
                    std::printf("[Test X20f GlassNoArcs %-6s] MaxAdjStep=%.4f (n=%u)\n", pname, max_step, roi_n);
                    REQUIRE(roi_n >= 1000u && max_step < 0.035f,
                            "Translucent glass SSR must never produce concentric back-face striping behind foreground overhangs");
                };
                eval_f1(pack_dusk, "Dusk");
                eval_f1(pack_zenith, "Zenith");
                metality_rt_scene_destroy(scene_f1);
            }

            // Part 2: Continuous Grazing Overhanging Canopy Reflection on Stained Glass (Zero Chevron Holes)
            {
                MetalityRtSceneHandle scene_f2 = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_f2 != nullptr, "Failed to create X20f Part2 scene");
                std::vector<MetalityBlockMaterialEntry> pal_20f = pal_20;
                pal_20f[4].wave_tag = 8;
                pal_20f[4].emissive_level = 0; // clear/white glass (neutral tint)
                std::vector<uint16_t> b_f2(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        b_f2[pad_idx(px, 1, pz)] = 1u; // solid stone floor wy=64..65
                        if (px >= 6 && px <= 11 && pz >= 7 && pz <= 10) {
                            b_f2[pad_idx(px, 2, pz)] = 4u; // glass block wy=65..66
                        }
                        b_f2[pad_idx(px, 5, pz)] = 1u; // wide overhead canopy wy=68..69
                    }
                }
                MetalityChunkSectionInput in_f2{};
                in_f2.block_material_ids = b_f2.data();
                in_f2.packed_light = light.data();
                in_f2.biome_tint_rgb = tint.data();
                in_f2.palette_table = pal_20f.data();
                in_f2.palette_size = static_cast<uint32_t>(pal_20f.size());
                in_f2.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_f2, &mout_20), "X20f Part2 meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_f2, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X20f Part2 scene update failed");
                std::array<uint16_t, 256> hmap_f2{};
                hmap_f2.fill(static_cast<uint16_t>(68 + 1024));
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_f2, hcx, hcz, (hcx == 0 && hcz == 0) ? hmap_f2.data() : hmap_20.data());
                    }
                }
                const float f2_lights[1 * 8] = {
                    8.0f, 66.9f, 5.2f, 95.0f, 1.0f, 0.34f, 0.12f, 0.65f,
                };
                metality_rt_scene_set_dynamic_lights(scene_f2, f2_lights, 1u);
                const float cxf2 = 8.0f, cyf2 = 67.0f, czf2 = 10.6f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_f2, cxf2, cyf2, czf2), "X20f Part2 TLAS failed");

                const std::vector<TestAabbBox> oboxes_f2 = {
                    {-2.0f, 68.0f, -2.0f, 18.0f, 69.0f, 10.2f, 0.96f, 0.24f, 0.10f, 1}, // bright warm overhanging canopy
                    {-2.0f, 64.0f, -2.0f, 18.0f, 65.0f, 16.0f, 0.14f, 0.14f, 0.14f, 2}, // neutral dark floor
                };
                std::vector<uint16_t> col_f2;
                std::vector<float> dep_f2, tr_dep_f2;
                std::vector<uint8_t> tr_rgba_f2, roi_f2;
                float vr_f2[16]{}, ivr_f2[16]{};
                rasterize_pitched_scene(-16.0f * (3.14159265f / 180.0f), cxf2, cyf2, czf2, oboxes_f2,
                                        66.0f, 5.5f, 10.5f, 7.2f, 9.2f,
                                        225u, 225u, 225u, 96u,
                                        col_f2, dep_f2, tr_rgba_f2, tr_dep_f2, roi_f2, vr_f2, ivr_f2);

                metality_texture_upload_region(ctx, tr20_col, 0, 0, 0, w20, h20, tr_rgba_f2.data(), w20 * 4u);
                metality_texture_upload_region(ctx, tr20_dep, 0, 0, 0, w20, h20, tr_dep_f2.data(), w20 * 4u);

                auto eval_f2 = [&](MetalityPackHandle pk, const char* pname) {
                    metality_pack_set_translucent_layer(ctx, pk, tr20_col, tr20_dep);
                    for (int rep = 0; rep < 2; ++rep) {
                        MetalityWorldFrameUniforms fu = make_high_uniforms(cxf2, cyf2, czf2, 0.25f, 0.78f, -0.56f);
                        fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                        fu.width = w20; fu.height = h20;
                        fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                        fu.user_params[0] = 0.94f;
                        fu.lighting_params[0] = 1.10f;
                        fu.surface_params[2] = 1.35f;
                        fu.surface_params[3] = 1.30f;
                        std::memcpy(fu.view_rot, vr_f2, sizeof(vr_f2));
                        std::memcpy(fu.inv_view_rot, ivr_f2, sizeof(ivr_f2));
                        for (int c = 0; c < 4; ++c) {
                            for (int r = 0; r < 4; ++r) {
                                float pvp = 0.0f, ivp = 0.0f;
                                for (int k = 0; k < 4; ++k) {
                                    pvp += fu.proj[k * 4 + r] * vr_f2[c * 4 + k];
                                    ivp += ivr_f2[k * 4 + r] * fu.inv_proj[c * 4 + k];
                                }
                                fu.prev_view_proj[c * 4 + r] = pvp;
                                fu.inv_view_proj[c * 4 + r] = ivp;
                            }
                        }
                        const uint64_t fid = metality_begin_frame(ctx);
                        metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_f2.data(), w20 * 8u);
                        metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_f2.data(), w20 * 4u);
                        REQUIRE(metality_pack_execute(ctx, pk, scene_f2, ctex_20, dtex_20, &fu), "X20f Part2 execute failed");
                        if (rep == 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                        metality_end_frame(ctx, false);
                        REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20f Part2 timeout");
                    }
                    metality_pack_set_translucent_layer(ctx, pk, 0, 0);

                    const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                    auto luma_f2 = [&](uint32_t x, uint32_t y) -> float {
                        const size_t i = static_cast<size_t>(y) * w20 + x;
                        return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    };
                    float max_step = 0.0f;
                    uint32_t best_px = 0u, best_py = 0u;
                    double r_sum = 0.0, b_sum = 0.0;
                    uint32_t roi_n = 0u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        for (uint32_t px = 2u; px + 2u < w20; ++px) {
                            const size_t i = static_cast<size_t>(py) * w20 + px;
                            if (roi_f2[i] == 0u) continue;
                            const float lc = luma_f2(px, py);
                            REQUIRE(std::isfinite(lc), "X20f Part2 NaN/Inf");
                            if (roi_f2[i + 1u]) {
                                const float s = std::fabs(luma_f2(px + 1u, py) - lc);
                                if (s > max_step) { max_step = s; best_px = px; best_py = py; }
                            }
                            if (roi_f2[i + w20]) {
                                const float s = std::fabs(luma_f2(px, py + 1u) - lc);
                                if (s > max_step) { max_step = s; best_px = px; best_py = py; }
                            }
                            r_sum += decode_fp16(p16[i * 4u + 0u]);
                            b_sum += decode_fp16(p16[i * 4u + 2u]);
                            ++roi_n;
                        }
                    }
                    const float avg_r = roi_n ? static_cast<float>(r_sum / roi_n) : 0.0f;
                    const float avg_b = roi_n ? static_cast<float>(b_sum / roi_n) : 1.0f;
                    std::printf("[Test X20f GlassCanopyRefl %-6s] MaxAdjStep=%.4f@(%u,%u) (n=%u) | BandRB=(%.3f,%.3f)\n",
                                pname, max_step, best_px, best_py, roi_n, avg_r, avg_b);
                    REQUIRE(roi_n >= 1000u && max_step < 0.045f && avg_r > avg_b * 1.15f,
                            "Grazing overhead canopy reflection on glass must be continuous without stepped chevron dropouts");
                };
                eval_f2(pack_dusk, "Dusk");
                eval_f2(pack_zenith, "Zenith");
                metality_rt_scene_destroy(scene_f2);
            }
        }

        // X20g: Dusk Zero Indoor Point-Light Shadows + Moody Non-Overexposed Lobby Atmosphere (Dusk & Zenith)
        {
            std::vector<MetalityBlockMaterialEntry> pal_20g = pal_20;
            pal_20g.resize(7);
            for (int f = 0; f < 6; ++f) pal_20g[6].face_sprites[f] = 2;
            pal_20g[6].layer = METALITY_LAYER_SOLID;
            pal_20g[6].is_opaque_full_cube = 1;
            pal_20g[6].wave_tag = 6;
            pal_20g[6].emissive_level = 15;
            pal_20g[6].alpha = 255;

            MetalityRtSceneHandle scene_g = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_g != nullptr, "Failed to create X20g scene");
            std::vector<uint16_t> b_g(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 15; ++pz) {
                for (int px = 1; px <= 15; ++px) {
                    b_g[pad_idx(px, 1, pz)] = 1u; // indoor stone floor wy=64..65
                    b_g[pad_idx(px, 8, pz)] = 1u; // indoor stone ceiling wy=71..72
                }
            }
            for (int px = 8; px <= 10; ++px) {
                b_g[pad_idx(px, 2, 8)] = 1u; // 1-block opaque stone railing wx=7..10, wy=65..66, wz=7..8
                b_g[pad_idx(px, 3, 8)] = 4u; // light-blue stained glass balustrade atop railing wy=66..67
            }
            MetalityChunkSectionInput in_g{};
            in_g.block_material_ids = b_g.data();
            in_g.packed_light = light.data();
            in_g.biome_tint_rgb = tint.data();
            in_g.palette_table = pal_20g.data();
            in_g.palette_size = static_cast<uint32_t>(pal_20g.size());
            in_g.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_g, &mout_20), "X20g meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_g, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20g scene update failed");
            std::array<uint16_t, 256> hmap_g{};
            hmap_g.fill(static_cast<uint16_t>(72 + 1024));
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_g, hcx, hcz, hmap_g.data());
                }
            }
            // Mirror-symmetric overhead chandelier at (6.5, 69.2, 5.5): left wx=4.5 is clear, right wx=8.5 is behind opaque railing wx=7..10
            const float g_lights[1 * 8] = {
                6.5f, 69.2f, 5.5f, 55.0f, 0.90f, 0.95f, 0.92f, 0.55f,
            };
            metality_rt_scene_set_dynamic_lights(scene_g, g_lights, 1u);
            const float cxg = 6.5f, cyg = 67.2f, czg = 12.8f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_g, cxg, cyg, czg), "X20g TLAS failed");

            const std::vector<TestAabbBox> boxes_g = {
                {1.0f, 64.0f, 1.0f, 15.0f, 65.0f, 15.0f, 0.56f, 0.57f, 0.60f, 1}, // floor
                {7.0f, 65.0f, 7.0f, 10.0f, 66.0f,  8.0f, 0.44f, 0.45f, 0.48f, 2}, // opaque railing
                {1.0f, 71.0f, 1.0f, 15.0f, 72.0f, 15.0f, 0.54f, 0.55f, 0.58f, 3}, // recessed ceiling
            };
            std::vector<uint16_t> col_g;
            std::vector<float> dep_g;
            std::vector<int> tag_g;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxg, cyg, czg, boxes_g, col_g, dep_g, tag_g);

            auto eval_x20g = [&](MetalityPackHandle pk, const char* pname, bool expect_rt_shadow) {
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cxg, cyg, czg, 0.35f, 0.72f, 0.60f);
                    fu.width = w20; fu.height = h20;
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                    fu.user_params[0] = 0.94f;
                    fu.lighting_params[0] = 1.10f;
                    fu.lighting_params[3] = 0.78f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_g.data(), w20 * 8u);
                    metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_g.data(), w20 * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_g, ctex_20, dtex_20, &fu), "X20g execute failed");
                    if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20g timeout");
                }

                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                auto luma_g = [&](uint32_t x, uint32_t y) -> float {
                    const size_t i = static_cast<size_t>(y) * w20 + x;
                    return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                };
                double unocc_sum = 0.0, occ_sum = 0.0, floor_sum = 0.0, ceil_sum = 0.0;
                uint32_t unocc_n = 0u, occ_n = 0u, floor_n = 0u, ceil_n = 0u;
                float max_floor_step = 0.0f;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float ndc_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t i = static_cast<size_t>(py) * w20 + px;
                        const float l = luma_g(px, py);
                        REQUIRE(std::isfinite(l), "X20g NaN/Inf");
                        if (tag_g[i] == 1 && ndc_y < -1e-4f) {
                            const float tz_f = (65.0f - cyg) * f20 / ndc_y;
                            const float wz_f = czg - tz_f;
                            const float wx_f = cxg + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_f;
                            floor_sum += l;
                            ++floor_n;
                            if (wz_f >= 8.15f && wz_f <= 8.70f) {
                                if (tag_g[i + 1u] == 1) max_floor_step = std::max(max_floor_step, std::fabs(luma_g(px + 1u, py) - l));
                                if (wx_f >= 3.8f && wx_f <= 5.2f) {
                                    unocc_sum += l;
                                    ++unocc_n;
                                } else if (wx_f >= 7.8f && wx_f <= 9.2f) {
                                    occ_sum += l;
                                    ++occ_n;
                                }
                            }
                        } else if (tag_g[i] == 3) {
                            ceil_sum += l;
                            ++ceil_n;
                        }
                    }
                }
                const float unocc_avg = unocc_n ? static_cast<float>(unocc_sum / unocc_n) : 0.0f;
                const float occ_avg = occ_n ? static_cast<float>(occ_sum / occ_n) : 0.0f;
                const float floor_avg = floor_n ? static_cast<float>(floor_sum / floor_n) : 0.0f;
                const float ceil_avg = ceil_n ? static_cast<float>(ceil_sum / ceil_n) : 0.0f;
                std::printf("[Test X20g LobbyAtmos %-6s] UnoccFloor=%.3f(n=%u) RailingConeFloor=%.3f(n=%u) Ratio=%.2fx | FloorAvg=%.3f CeilAvg=%.3f MaxStep=%.4f\n",
                            pname, unocc_avg, unocc_n, occ_avg, occ_n, unocc_avg / std::max(occ_avg, 1e-4f),
                            floor_avg, ceil_avg, max_floor_step);
                REQUIRE(unocc_n >= 40u && occ_n >= 40u && floor_n >= 400u && ceil_n >= 400u,
                        "X20g ROIs too small");
                REQUIRE(ceil_avg < 0.36f && floor_avg >= 0.12f && floor_avg <= 0.60f,
                        "Indoor lobby ceiling must keep moody dark depth and stone floor must stay comfortable/non-overexposed");
                if (expect_rt_shadow) {
                    REQUIRE(unocc_avg > occ_avg * 1.20f,
                            "Zenith must retain crisp RT point-light shadow cast by indoor opaque railing");
                } else {
                    REQUIRE((unocc_avg / std::max(occ_avg, 1e-4f)) < 1.18f && max_floor_step < 0.030f,
                            "Dusk must render smooth zero-shadow radial point light without casting opaque railing floor shadow");
                }
            };
            eval_x20g(pack_dusk, "Dusk", false);
            eval_x20g(pack_zenith, "Zenith", true);
            metality_rt_scene_destroy(scene_g);
        }

        // X20h: Dusk Indoor Sculpted Depth (Ceiling Coffer AO, Focused Light Pools & Sealed Wall Isolation)
        {
            MetalityRtSceneHandle scene_h = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_h != nullptr, "Failed to create X20h scene");
            std::vector<uint16_t> b_h(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 15; ++pz) {
                for (int px = 1; px <= 15; ++px) {
                    b_h[pad_idx(px, 1, pz)] = 1u; // floor wy=64..65
                    const bool in_coffer = (px >= 7 && px <= 8 && pz >= 6 && pz <= 8);
                    b_h[pad_idx(px, in_coffer ? 8 : 7, pz)] = 3u; // beam ceiling wy=70..71 vs recessed 2x2 coffer wy=71..72
                    if (in_coffer) {
                        b_h[pad_idx(px, 9, pz)] = 1u;
                    }
                }
            }
            for (int py = 2; py <= 6; ++py) {
                for (int px = 1; px <= 15; ++px) {
                    b_h[pad_idx(px, py, 4)] = 1u; // 5-block-tall solid dividing wall wz=3..4
                }
            }
            MetalityChunkSectionInput in_h{};
            in_h.block_material_ids = b_h.data();
            in_h.packed_light = light.data();
            in_h.biome_tint_rgb = tint.data();
            in_h.palette_table = pal_20.data();
            in_h.palette_size = static_cast<uint32_t>(pal_20.size());
            in_h.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_h, &mout_20), "X20h meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_h, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20h scene update failed");
            std::array<uint16_t, 256> hmap_h{};
            hmap_h.fill(static_cast<uint16_t>(72 + 1024));
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_h, hcx, hcz, hmap_h.data());
                }
            }
            const float h_lights[2 * 8] = {
                4.2f, 67.8f, 9.2f, 42.0f, 1.00f, 0.88f, 0.74f, 0.55f, // visible chandelier on left side
                8.0f, 67.0f, 1.8f, 65.0f, 1.00f, 0.35f, 0.08f, 0.55f, // hidden orange lamp behind solid wall wz=3..4
            };
            metality_rt_scene_set_dynamic_lights(scene_h, h_lights, 2u);
            const float cxh = 8.0f, cyh = 67.2f, czh = 13.5f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_h, cxh, cyh, czh), "X20h TLAS failed");

            const std::vector<TestAabbBox> boxes_h = {
                {1.0f, 64.0f, 4.0f, 15.0f, 65.0f, 15.0f, 0.56f, 0.57f, 0.60f, 1}, // floor
                {1.0f, 70.0f, 4.0f,  6.0f, 71.0f, 15.0f, 0.72f, 0.72f, 0.74f, 2}, // beam left
                {8.0f, 70.0f, 4.0f, 15.0f, 71.0f, 15.0f, 0.72f, 0.72f, 0.74f, 2}, // beam right
                {6.0f, 70.0f, 4.0f,  8.0f, 71.0f,  5.0f, 0.72f, 0.72f, 0.74f, 2}, // beam rear
                {6.0f, 70.0f, 8.0f,  8.0f, 71.0f, 15.0f, 0.72f, 0.72f, 0.74f, 2}, // beam front
                {6.0f, 71.0f, 5.0f,  8.0f, 72.0f,  8.0f, 0.72f, 0.72f, 0.74f, 4}, // recessed 2x3 coffer underside
                {1.0f, 65.0f, 3.0f, 15.0f, 70.0f,  4.0f, 0.48f, 0.49f, 0.52f, 3}, // solid dividing wall
            };
            std::vector<uint16_t> col_h;
            std::vector<float> dep_h;
            std::vector<int> tag_h;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxh, cyh, czh, boxes_h, col_h, dep_h, tag_h);

            metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
            for (int rep = 0; rep < 3; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cxh, cyh, czh, 0.35f, 0.72f, 0.60f);
                fu.width = w20; fu.height = h20;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 0.94f;
                fu.lighting_params[0] = 1.10f;
                fu.lighting_params[3] = 0.78f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_h.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_h.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_h, ctex_20, dtex_20, &fu), "X20h execute failed");
                if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20h timeout");
            }

            const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
            auto luma_h = [&](uint32_t x, uint32_t y) -> float {
                const size_t i = static_cast<size_t>(y) * w20 + x;
                return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
            };
            double beam_sum = 0.0, coffer_sum = 0.0, near_sum = 0.0, far_sum = 0.0, sealed_sum = 0.0, sealed_r_sum = 0.0, sealed_b_sum = 0.0;
            uint32_t beam_n = 0u, coffer_n = 0u, near_n = 0u, far_n = 0u, sealed_n = 0u;
            for (uint32_t py = 2u; py + 2u < h20; ++py) {
                const float ndc_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f;
                for (uint32_t px = 2u; px + 2u < w20; ++px) {
                    const size_t i = static_cast<size_t>(py) * w20 + px;
                    const float l = luma_h(px, py);
                    REQUIRE(std::isfinite(l), "X20h NaN/Inf");
                    if (tag_h[i] == 2 && ndc_y > 1e-4f) {
                        const float tz_b = (70.0f - cyh) * f20 / ndc_y;
                        const float wz_b = czh - tz_b;
                        const float wx_b = cxh + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_b;
                        if (wz_b >= 6.0f && wz_b <= 9.0f && wx_b >= 2.5f && wx_b <= 5.2f) {
                            beam_sum += l;
                            ++beam_n;
                        }
                    } else if (tag_h[i] == 4) {
                        coffer_sum += l;
                        ++coffer_n;
                    } else if (tag_h[i] == 1 && ndc_y < -1e-4f) {
                        const float tz_f = (65.0f - cyh) * f20 / ndc_y;
                        const float wz_f = czh - tz_f;
                        const float wx_f = cxh + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_f;
                        if (wx_f >= 3.0f && wx_f <= 5.5f && wz_f >= 8.0f && wz_f <= 10.5f) {
                            near_sum += l;
                            ++near_n;
                        } else if (wx_f >= 11.0f && wx_f <= 13.5f && wz_f >= 4.5f && wz_f <= 6.5f) {
                            far_sum += l;
                            ++far_n;
                        } else if (wx_f >= 7.0f && wx_f <= 10.5f && wz_f >= 4.2f && wz_f <= 5.6f) {
                            sealed_sum += l;
                            sealed_r_sum += decode_fp16(p16[i * 4u + 0u]);
                            sealed_b_sum += decode_fp16(p16[i * 4u + 2u]);
                            ++sealed_n;
                        }
                    }
                }
            }
            const float beam_avg = beam_n ? static_cast<float>(beam_sum / beam_n) : 0.0f;
            const float coffer_avg = coffer_n ? static_cast<float>(coffer_sum / coffer_n) : 1.0f;
            const float near_avg = near_n ? static_cast<float>(near_sum / near_n) : 0.0f;
            const float far_avg = far_n ? static_cast<float>(far_sum / far_n) : 1.0f;
            const float sealed_avg = sealed_n ? static_cast<float>(sealed_sum / sealed_n) : 1.0f;
            const float sealed_r = sealed_n ? static_cast<float>(sealed_r_sum / sealed_n) : 1.0f;
            const float sealed_b = sealed_n ? static_cast<float>(sealed_b_sum / sealed_n) : 0.0f;
            std::printf("[Test X20h DuskIndoorDepth] Coffer=%.3f(n=%u) vs Beam=%.3f(n=%u) (%.2fx) | NearFloor=%.3f(n=%u) vs FarCorner=%.3f(n=%u) (%.2fx) | SealedFloor=(L=%.3f RB=%.3f/%.3f n=%u)\n",
                        coffer_avg, coffer_n, beam_avg, beam_n, coffer_avg / std::max(beam_avg, 1e-4f),
                        near_avg, near_n, far_avg, far_n, near_avg / std::max(far_avg, 1e-4f),
                        sealed_avg, sealed_r, sealed_b, sealed_n);
            REQUIRE(coffer_n >= 40u && beam_n >= 40u && near_n >= 40u && far_n >= 40u && sealed_n >= 40u,
                    "X20h ROIs too small");
            REQUIRE(coffer_avg < beam_avg * 0.80f,
                    "Dusk recessed ceiling coffer must be distinctly darker than surrounding ceiling beams");
            REQUIRE(near_avg > far_avg * 1.45f,
                    "Dusk indoor floor light pool must transition strongly to moody dark far corners");
            REQUIRE(sealed_r < sealed_b * 1.45f && sealed_avg < near_avg * 0.75f,
                    "Dusk solid dividing wall must block hidden back-room orange light");
            metality_rt_scene_destroy(scene_h);
        }

        // X20i: Dusk OBB Fallback Entity Shadow + Shared Real-Model 1536x1536 Alpha-Cutout Entity Shadow Map (Dusk & Zenith)
        {
            MetalityRtSceneHandle scene_i = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_i != nullptr, "Failed to create X20i scene");
            std::vector<uint16_t> b_i(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 15; ++pz) {
                for (int px = 1; px <= 15; ++px) {
                    b_i[pad_idx(px, 1, pz)] = 1u; // sunlit snow floor wy=64..65
                }
            }
            MetalityChunkSectionInput in_i{};
            in_i.block_material_ids = b_i.data();
            in_i.packed_light = light.data();
            in_i.biome_tint_rgb = tint.data();
            in_i.palette_table = pal_20.data();
            in_i.palette_size = static_cast<uint32_t>(pal_20.size());
            in_i.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_i, &mout_20), "X20i meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_i, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20i scene update failed");
            std::array<uint16_t, 256> hmap_i{};
            hmap_i.fill(static_cast<uint16_t>(65 + 1024));
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_i, hcx, hcz, hmap_i.data());
                }
            }
            const float cxi = 8.0f, cyi = 67.2f, czi = 12.2f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cxi, cyi, czi), "X20i TLAS failed");

            const std::vector<TestAabbBox> boxes_i = {
                {1.0f, 64.0f, 1.0f, 15.0f, 65.0f, 15.0f, 0.94f, 0.94f, 0.96f, 1},
            };
            std::vector<uint16_t> col_i;
            std::vector<float> dep_i;
            std::vector<int> tag_i;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxi, cyi, czi, boxes_i, col_i, dep_i, tag_i);

            auto eval_x20i_floor_rois = [&](double& out_left, double& out_right, double& out_sun) {
                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                double ls = 0.0, rs = 0.0, ss = 0.0;
                uint32_t ln = 0u, rn = 0u, sn = 0u;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float ndc_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f;
                    if (ndc_y >= -1e-4f) continue;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t idx = static_cast<size_t>(py) * w20 + px;
                        if (tag_i[idx] != 1) continue;
                        const float tz = (65.0f - cyi) * f20 / ndc_y;
                        const float wz = czi - tz;
                        const float wx = cxi + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz;
                        const float lum = 0.2126f * decode_fp16(p16[idx * 4u + 0u])
                                        + 0.7152f * decode_fp16(p16[idx * 4u + 1u])
                                        + 0.0722f * decode_fp16(p16[idx * 4u + 2u]);
                        REQUIRE(std::isfinite(lum), "X20i NaN/Inf");
                        if (wz >= 7.8f && wz <= 8.8f) {
                            if (wx >= 6.9f && wx <= 7.7f) { ls += lum; ++ln; }
                            else if (wx >= 8.3f && wx <= 9.1f) { rs += lum; ++rn; }
                            else if (wx >= 10.6f && wx <= 12.2f) { ss += lum; ++sn; }
                        }
                    }
                }
                REQUIRE(ln >= 15u && rn >= 15u && sn >= 20u, "X20i floor ROIs too small");
                out_left = ls / ln;
                out_right = rs / rn;
                out_sun = ss / sn;
            };

            // Part (a): Dusk OBB fallback shadow (0 real mesh draws)
            metality_rt_scene_set_entity_mesh_draws(scene_i, nullptr, 0u);
            const float obb_i[8] = {
                7.3f, 66.02f, 7.5f, 0.55f, 1.05f, 0.55f, 0.0f, 0.0f
            };
            metality_rt_scene_set_entity_shadows(scene_i, obb_i, 1u);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cxi, cyi, czi), "X20i OBB TLAS failed");
            metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
            for (int rep = 0; rep < 2; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cxi, cyi, czi, 0.0f, 0.72f, -0.55f);
                fu.width = w20; fu.height = h20;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_i.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_i.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_i, ctex_20, dtex_20, &fu), "X20i OBB Dusk execute failed");
                if (rep == 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20i OBB Dusk timeout");
            }
            double obb_l = 0.0, obb_r = 0.0, obb_sun = 0.0;
            eval_x20i_floor_rois(obb_l, obb_r, obb_sun);
            std::printf("[Test X20i DuskObbFallback] Shadowed=%.3f vs Sunlit=%.3f (%.2fx)\n",
                        obb_l, obb_sun, obb_l / std::max(obb_sun, 1e-4));
            REQUIRE(obb_l < obb_sun * 0.65, "Dusk OBB entity fallback shadow must darken sunlit snow");

            // Part (b): Real GPU 36B Entity Mesh + Half-Opaque/Half-Cutout Skin Texture in BOTH Dusk & Zenith
            metality_rt_scene_set_entity_shadows(scene_i, nullptr, 0u);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cxi, cyi, czi), "X20i real-mesh clear TLAS failed");
            struct alignas(4) TestEntityVert36 {
                float x, y, z;
                uint32_t col;
                float u, v;
                uint32_t ov_lm;
                uint32_t nrm;
                uint32_t pad_extra;
            };
            static_assert(sizeof(TestEntityVert36) == 36, "Entity vertex stride must be 36B");
            void* vb_ent_ptr = nullptr;
            MetalityBufferHandle vb_ent = metality_buffer_alloc_shared(ctx, 12u * sizeof(TestEntityVert36), false, &vb_ent_ptr, nullptr);
            void* ib_ent_ptr = nullptr;
            MetalityBufferHandle ib_ent = metality_buffer_alloc_shared(ctx, 12u * sizeof(uint16_t), false, &ib_ent_ptr, nullptr);
            REQUIRE(vb_ent != 0 && vb_ent_ptr != nullptr && ib_ent != 0 && ib_ent_ptr != nullptr, "X20i entity buffers failed");
            auto* ev = static_cast<TestEntityVert36*>(vb_ent_ptr);
            // Panel 0 (left opaque u=0.1..0.4): rel x in [6.8-cxi, 7.8-cxi], rel y in [65.0-cyi, 67.2-cyi], rel z = 7.5-czi
            // Panel 1 (right alpha=0 cutout u=0.6..0.9): rel x in [8.2-cxi, 9.2-cxi], rel y in [65.0-cyi, 67.2-cyi], rel z = 7.5-czi
            const float ry0 = 65.0f - cyi, ry1 = 67.2f - cyi, rz0 = 7.5f - czi;
            ev[0] = {6.8f - cxi, ry0, rz0, 0xFFFFFFFFu, 0.10f, 0.0f, 0u, 0u, 0u};
            ev[1] = {7.8f - cxi, ry0, rz0, 0xFFFFFFFFu, 0.40f, 0.0f, 0u, 0u, 0u};
            ev[2] = {7.8f - cxi, ry1, rz0, 0xFFFFFFFFu, 0.40f, 1.0f, 0u, 0u, 0u};
            ev[3] = {6.8f - cxi, ry1, rz0, 0xFFFFFFFFu, 0.10f, 1.0f, 0u, 0u, 0u};
            ev[4] = {8.2f - cxi, ry0, rz0, 0xFFFFFFFFu, 0.60f, 0.0f, 0u, 0u, 0u};
            ev[5] = {9.2f - cxi, ry0, rz0, 0xFFFFFFFFu, 0.90f, 0.0f, 0u, 0u, 0u};
            ev[6] = {9.2f - cxi, ry1, rz0, 0xFFFFFFFFu, 0.90f, 1.0f, 0u, 0u, 0u};
            ev[7] = {8.2f - cxi, ry1, rz0, 0xFFFFFFFFu, 0.60f, 1.0f, 0u, 0u, 0u};
            auto* ei = static_cast<uint16_t*>(ib_ent_ptr);
            const uint16_t q_indices[12] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
            std::memcpy(ei, q_indices, sizeof(q_indices));

            const MetalityTextureDesc skin_desc{4u, 2u, 1u, METALITY_FORMAT_RGBA8_UNORM, METALITY_TEX_USAGE_SAMPLED};
            MetalityTextureHandle skin_tex = metality_texture_create(ctx, &skin_desc);
            REQUIRE(skin_tex != 0, "X20i skin tex failed");
            const uint32_t skin_px[8] = {
                0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0x00000000u,
                0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0x00000000u
            };

            MetalityEntityMeshDraw ent_draw{};
            ent_draw.model_view[0] = 1.0f; ent_draw.model_view[5] = 1.0f; ent_draw.model_view[10] = 1.0f; ent_draw.model_view[15] = 1.0f;
            ent_draw.tex_mat[0] = 1.0f; ent_draw.tex_mat[5] = 1.0f; ent_draw.tex_mat[10] = 1.0f; ent_draw.tex_mat[15] = 1.0f;
            ent_draw.model_offset[3] = 0.10f; // cutout alpha_ref = 0.10
            ent_draw.vb0_handle = vb_ent;
            ent_draw.ib_handle = ib_ent;
            ent_draw.tex0_handle = skin_tex;
            ent_draw.index_count = 12u;
            ent_draw.instance_count = 1u;
            ent_draw.stride = 36u;
            ent_draw.pos_offset = 0u;
            ent_draw.uv_offset = 16u;
            ent_draw.flags = 1u; // uint16 index buffer
            metality_rt_scene_set_entity_mesh_draws(scene_i, &ent_draw, 1u);

            for (int pIdx = 0; pIdx < 2; ++pIdx) {
                MetalityPackHandle pk = (pIdx == 0) ? pack_dusk : pack_zenith;
                const char* pname = (pIdx == 0) ? "Dusk" : "Zenith";
                const int reps = (pIdx == 0) ? 2 : 3;
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
                for (int rep = 0; rep < reps; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cxi, cyi, czi, 0.0f, 0.72f, -0.55f);
                    fu.width = w20; fu.height = h20;
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, skin_tex, 0, 0, 0, 4u, 2u, skin_px, 16u);
                    metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_i.data(), w20 * 8u);
                    metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_i.data(), w20 * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_i, ctex_20, dtex_20, &fu), "X20i real mesh execute failed");
                    if (rep == reps - 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20i real mesh timeout");
                }
                double opq_l = 0.0, cut_l = 0.0, sun_l = 0.0;
                eval_x20i_floor_rois(opq_l, cut_l, sun_l);
                std::printf("[Test X20i RealEntityMap %-6s] OpaqueHalf=%.3f CutoutAlpha0=%.3f Sunlit=%.3f (%.2fx / %.2fx)\n",
                            pname, opq_l, cut_l, sun_l, opq_l / std::max(sun_l, 1e-4), cut_l / std::max(sun_l, 1e-4));
                REQUIRE(opq_l < sun_l * 0.66 && cut_l > sun_l * 0.85,
                        "Real entity shadow map must shadow opaque geometry while alpha-0 cutout stays sunlit in both Dusk and Zenith");
            }

            // Part (c): Flying 10m High OBB Fallback Shadow (Dusk)
            metality_rt_scene_set_entity_mesh_draws(scene_i, nullptr, 0u);
            const float obb_i_hi[8] = {
                7.3f, 75.0f, 0.66f, 0.55f, 1.05f, 0.55f, 0.0f, 0.0f
            };
            metality_rt_scene_set_entity_shadows(scene_i, obb_i_hi, 1u);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cxi, cyi, czi), "X20i high-alt OBB TLAS failed");
            metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
            for (int rep = 0; rep < 2; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cxi, cyi, czi, 0.0f, 0.72f, -0.55f);
                fu.width = w20; fu.height = h20;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_i.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_i.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_i, ctex_20, dtex_20, &fu), "X20i high-alt OBB Dusk execute failed");
                if (rep == 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20i high-alt OBB Dusk timeout");
            }
            double obb_hi_l = 0.0, obb_hi_r = 0.0, obb_hi_sun = 0.0;
            eval_x20i_floor_rois(obb_hi_l, obb_hi_r, obb_hi_sun);
            std::printf("[Test X20i HighAltObb  Dusk  ] Shadowed=%.3f vs Sunlit=%.3f (%.2fx)\n",
                        obb_hi_l, obb_hi_sun, obb_hi_l / std::max(obb_hi_sun, 1e-4));
            REQUIRE(obb_hi_l < obb_hi_sun * 0.65, "Flying entity 10m above ground must still cast OBB shadow");

            // Part (d): Flying 10m High Real 3D Skin Shadow Map (Dusk & Zenith)
            metality_rt_scene_set_entity_shadows(scene_i, nullptr, 0u);
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_i, cxi, cyi, czi), "X20i high-alt real-mesh clear TLAS failed");
            const float ry0_hi = 73.9f - cyi, ry1_hi = 76.2f - cyi, rz0_hi = 0.66f - czi;
            ev[0] = {6.8f - cxi, ry0_hi, rz0_hi, 0xFFFFFFFFu, 0.10f, 0.0f, 0u, 0u, 0u};
            ev[1] = {7.8f - cxi, ry0_hi, rz0_hi, 0xFFFFFFFFu, 0.40f, 0.0f, 0u, 0u, 0u};
            ev[2] = {7.8f - cxi, ry1_hi, rz0_hi, 0xFFFFFFFFu, 0.40f, 1.0f, 0u, 0u, 0u};
            ev[3] = {6.8f - cxi, ry1_hi, rz0_hi, 0xFFFFFFFFu, 0.10f, 1.0f, 0u, 0u, 0u};
            ev[4] = {8.2f - cxi, ry0_hi, rz0_hi, 0xFFFFFFFFu, 0.60f, 0.0f, 0u, 0u, 0u};
            ev[5] = {9.2f - cxi, ry0_hi, rz0_hi, 0xFFFFFFFFu, 0.90f, 0.0f, 0u, 0u, 0u};
            ev[6] = {9.2f - cxi, ry1_hi, rz0_hi, 0xFFFFFFFFu, 0.90f, 1.0f, 0u, 0u, 0u};
            ev[7] = {8.2f - cxi, ry1_hi, rz0_hi, 0xFFFFFFFFu, 0.60f, 1.0f, 0u, 0u, 0u};
            metality_rt_scene_set_entity_mesh_draws(scene_i, &ent_draw, 1u);
            for (int pIdx = 0; pIdx < 2; ++pIdx) {
                MetalityPackHandle pk = (pIdx == 0) ? pack_dusk : pack_zenith;
                const char* pname = (pIdx == 0) ? "Dusk" : "Zenith";
                const int reps = (pIdx == 0) ? 2 : 3;
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
                for (int rep = 0; rep < reps; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cxi, cyi, czi, 0.0f, 0.72f, -0.55f);
                    fu.width = w20; fu.height = h20;
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, skin_tex, 0, 0, 0, 4u, 2u, skin_px, 16u);
                    metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_i.data(), w20 * 8u);
                    metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_i.data(), w20 * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_i, ctex_20, dtex_20, &fu), "X20i high-alt real mesh execute failed");
                    if (rep == reps - 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20i high-alt real mesh timeout");
                }
                double opq_hi_l = 0.0, cut_hi_l = 0.0, sun_hi_l = 0.0;
                eval_x20i_floor_rois(opq_hi_l, cut_hi_l, sun_hi_l);
                std::printf("[Test X20i HighAltRealMap %-6s] OpaqueHalf=%.3f CutoutAlpha0=%.3f Sunlit=%.3f (%.2fx / %.2fx)\n",
                            pname, opq_hi_l, cut_hi_l, sun_hi_l, opq_hi_l / std::max(sun_hi_l, 1e-4), cut_hi_l / std::max(sun_hi_l, 1e-4));
                REQUIRE(opq_hi_l < sun_hi_l * 0.66 && cut_hi_l > sun_hi_l * 0.85,
                        "Flying entity 10m above ground must cast accurate real skin shadow onto ground in both Dusk and Zenith");
            }
            metality_rt_scene_set_entity_mesh_draws(scene_i, nullptr, 0u);
            metality_buffer_retire(ctx, vb_ent);
            metality_buffer_retire(ctx, ib_ent);
            metality_texture_destroy(ctx, skin_tex);
            metality_rt_scene_destroy(scene_i);
        }

        // X20j: Luminous Emitter Bloom Halo (Both Dusk & Zenith) + Gold Wall No-Leak Coherence (Dusk)
        {
            std::vector<MetalityBlockMaterialEntry> pal_20j = pal_20;
            pal_20j.resize(7);
            for (int f = 0; f < 6; ++f) pal_20j[6].face_sprites[f] = 2;
            pal_20j[6].layer = METALITY_LAYER_SOLID;
            pal_20j[6].is_opaque_full_cube = 1;
            pal_20j[6].wave_tag = 6; // sea_lantern
            pal_20j[6].emissive_level = 15;
            pal_20j[6].alpha = 255;

            MetalityRtSceneHandle scene_j = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_j != nullptr, "Failed to create X20j scene");
            std::vector<uint16_t> b_j(METALITY_PADDED_VOLUME, 0u);
            for (int py = 1; py <= 8; ++py) {
                for (int px = 3; px <= 13; ++px) {
                    if (px <= 6) {
                        b_j[pad_idx(px, py, 6)] = 5u; // left gold pillar wall wz=5..6
                    } else if (px == 10 && py == 4) {
                        b_j[pad_idx(px, py, 6)] = 6u; // exposed sea_lantern at wx=9..10, wy=67..68, wz=5..6
                    } else {
                        b_j[pad_idx(px, py, 6)] = 1u; // dark stone wall
                    }
                }
            }
            for (int pz = 5; pz <= 14; ++pz) {
                for (int px = 3; px <= 13; ++px) {
                    b_j[pad_idx(px, 1, pz)] = 1u;
                    b_j[pad_idx(px, 8, pz)] = 1u; // enclosed ceiling
                }
            }
            MetalityChunkSectionInput in_j{};
            in_j.block_material_ids = b_j.data();
            in_j.packed_light = light.data();
            in_j.biome_tint_rgb = tint.data();
            in_j.palette_table = pal_20j.data();
            in_j.palette_size = static_cast<uint32_t>(pal_20j.size());
            in_j.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_j, &mout_20), "X20j meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_j, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X20j scene update failed");
            std::array<uint16_t, 256> hmap_j{};
            hmap_j.fill(static_cast<uint16_t>(71 + 1024));
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_j, hcx, hcz, hmap_j.data());
                }
            }
            const float j_lights[2 * 8] = {
                4.5f, 67.5f, 4.2f, 65.0f, 1.00f, 1.00f, 1.00f, 0.55f, // occluded white lamp BEHIND gold wall
                9.5f, 67.5f, 6.45f, 34.0f, 1.00f, 0.90f, 0.78f, 0.50f, // exposed sea_lantern in front
            };
            metality_rt_scene_set_dynamic_lights(scene_j, j_lights, 2u);
            const float cxj = 7.0f, cyj = 67.2f, czj = 10.6f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_j, cxj, cyj, czj), "X20j TLAS failed");

            const std::vector<TestAabbBox> boxes_j = {
                {2.0f, 64.0f, 5.0f, 6.0f, 71.0f, 6.0f, 0.94f, 0.78f, 0.24f, 1}, // gold wall
                {6.0f, 64.0f, 5.0f, 13.0f, 71.0f, 6.0f, 0.26f, 0.27f, 0.30f, 2}, // dark stone wall
                {9.0f, 67.0f, 5.98f, 10.0f, 68.0f, 6.02f, 0.84f, 0.91f, 0.90f, 3}, // sea lantern face
            };
            std::vector<uint16_t> col_j;
            std::vector<float> dep_j;
            std::vector<int> tag_j;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cxj, cyj, czj, boxes_j, col_j, dep_j, tag_j);

            for (int pIdx = 0; pIdx < 2; ++pIdx) {
                MetalityPackHandle pk = (pIdx == 0) ? pack_dusk : pack_zenith;
                const char* pname = (pIdx == 0) ? "Dusk" : "Zenith";
                const int reps = (pIdx == 0) ? 2 : 3;
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
                for (int rep = 0; rep < reps; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cxj, cyj, czj, -0.35f, -0.45f, 0.25f);
                    fu.width = w20; fu.height = h20;
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                    fu.user_params[0] = 1.05f;
                    fu.tonemap_params[3] = 1.24f;
                    fu.lighting_params[0] = 1.15f;
                    fu.lighting_params[2] = 1.38f;
                    fu.lighting_params[3] = 0.78f;
                    fu.surface_params[2] = 1.35f;
                    fu.surface_params[3] = 1.30f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_j.data(), w20 * 8u);
                    metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_j.data(), w20 * 4u);
                    REQUIRE(metality_pack_execute(ctx, pk, scene_j, ctex_20, dtex_20, &fu), "X20j execute failed");
                    if (rep == reps - 1) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X20j timeout");
                }
                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                const float tz_wall = czj - 6.0f;
                double lan_l_sum = 0.0, lan_r_sum = 0.0, lan_b_sum = 0.0;
                double halo_sum = 0.0, outer_halo_sum = 0.0, far_sum = 0.0;
                float gold_max_l = 0.0f, gold_max_step = 0.0f;
                uint32_t lan_n = 0u, halo_n = 0u, outer_halo_n = 0u, far_n = 0u, gold_n = 0u;
                std::vector<float> lgrid(static_cast<size_t>(w20) * h20, 0.0f);
                for (size_t idx = 0; idx < static_cast<size_t>(w20) * h20; ++idx) {
                    const float l = 0.2126f * decode_fp16(p16[idx * 4u + 0u])
                                  + 0.7152f * decode_fp16(p16[idx * 4u + 1u])
                                  + 0.0722f * decode_fp16(p16[idx * 4u + 2u]);
                    REQUIRE(std::isfinite(l), "X20j NaN/Inf");
                    lgrid[idx] = l;
                }
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float wy = cyj + (((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20) * tz_wall;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t idx = static_cast<size_t>(py) * w20 + px;
                        const float wx = cxj + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz_wall;
                        const float l = lgrid[idx];
                        if (tag_j[idx] == 3) {
                            lan_l_sum += l;
                            lan_r_sum += decode_fp16(p16[idx * 4u + 0u]);
                            lan_b_sum += decode_fp16(p16[idx * 4u + 2u]);
                            ++lan_n;
                        } else if (tag_j[idx] == 2) {
                            const float d2 = (wx - 9.5f) * (wx - 9.5f) + (wy - 67.5f) * (wy - 67.5f);
                            if (d2 >= 0.45f * 0.45f && d2 <= 1.20f * 1.20f) {
                                halo_sum += l;
                                ++halo_n;
                            } else if (d2 >= 1.25f * 1.25f && d2 <= 1.95f * 1.95f) {
                                outer_halo_sum += l;
                                ++outer_halo_n;
                            } else if (wx >= 6.4f && wx <= 7.2f && (wy <= 66.2f || wy >= 68.8f)) {
                                far_sum += l;
                                ++far_n;
                            }
                        } else if (tag_j[idx] == 1 && wx >= 3.2f && wx <= 5.6f && wy >= 66.2f && wy <= 68.4f) {
                            gold_max_l = std::max(gold_max_l, l);
                            ++gold_n;
                            if (tag_j[idx + 1u] == 1) gold_max_step = std::max(gold_max_step, std::fabs(l - lgrid[idx + 1u]));
                            if (tag_j[idx + w20] == 1) gold_max_step = std::max(gold_max_step, std::fabs(l - lgrid[idx + w20]));
                        }
                    }
                }
                const float lan_avg = lan_n ? static_cast<float>(lan_l_sum / lan_n) : 0.0f;
                const float lan_r = lan_n ? static_cast<float>(lan_r_sum / lan_n) : 0.0f;
                const float lan_b = lan_n ? static_cast<float>(lan_b_sum / lan_n) : 1.0f;
                const float halo_avg = halo_n ? static_cast<float>(halo_sum / halo_n) : 0.0f;
                const float outer_halo_avg = outer_halo_n ? static_cast<float>(outer_halo_sum / outer_halo_n) : 0.0f;
                const float far_avg = far_n ? static_cast<float>(far_sum / far_n) : 1.0f;
                std::printf("[Test X20j EmitBloom&Gold %-6s] LanternL=%.3f RB=(%.3f,%.3f n=%u) | HaloRing=%.3f(n=%u) OuterHalo=%.3f(n=%u) vs FarStone=%.3f(n=%u) (%.2fx / %.2fx) | GoldMaxL=%.3f MaxStep=%.4f(n=%u)\n",
                            pname, lan_avg, lan_r, lan_b, lan_n, halo_avg, halo_n, outer_halo_avg, outer_halo_n, far_avg, far_n,
                            halo_avg / std::max(far_avg, 1e-4f), outer_halo_avg / std::max(far_avg, 1e-4f),
                            gold_max_l, gold_max_step, gold_n);
                REQUIRE(lan_n >= 16u && halo_n >= 20u && outer_halo_n >= 20u && far_n >= 15u && gold_n >= 20u, "X20j ROIs too small");
                REQUIRE(lan_avg > 0.78f && lan_r >= lan_b * 0.65f,
                        "Sea lantern emitter must glow brightly with pearl-ivory balance in both Dusk and Zenith");
                REQUIRE(halo_avg > far_avg * 1.35f && outer_halo_avg > far_avg * 1.15f,
                        "Emitter bloom halo and near light pool must stand out strongly over dark unlit wall");
                if (pIdx == 0) {
                    REQUIRE(gold_max_l < 0.85f && gold_max_step < 0.18f,
                            "Dusk gold wall must block hidden back-room specular orb and maintain smooth coherent reflections");
                }
            }
            metality_rt_scene_destroy(scene_j);
        }

        // =====================================================================
        // Test X22: Steep-Angle Glass Reflection, Close-Range Guard & Jumping No-White-Ghost
        // =====================================================================
        {
            auto rasterize_x22_scene = [&](float pitch_rad,
                                           float cx, float cy, float cz,
                                           const std::vector<TestAabbBox>& oboxes,
                                           float gy, float gx0, float gx1, float gz0, float gz1,
                                           uint8_t glass_r8, uint8_t glass_g8, uint8_t glass_b8, uint8_t glass_a8,
                                           std::vector<uint16_t>& out_col,
                                           std::vector<float>& out_dep,
                                           std::vector<uint8_t>& out_tr_rgba,
                                           std::vector<float>& out_tr_dep,
                                           std::vector<uint8_t>& out_glass_roi,
                                           float (&out_view_rot)[16],
                                           float (&out_inv_view_rot)[16]) {
                const float cp = std::cos(pitch_rad);
                const float sp = std::sin(pitch_rad);
                const float vr[16] = {
                    1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f,   cp,  -sp, 0.0f,
                    0.0f,   sp,   cp, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f
                };
                const float ivr[16] = {
                    1.0f, 0.0f, 0.0f, 0.0f,
                    0.0f,   cp,   sp, 0.0f,
                    0.0f,  -sp,   cp, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f
                };
                std::memcpy(out_view_rot, vr, sizeof(vr));
                std::memcpy(out_inv_view_rot, ivr, sizeof(ivr));

                const size_t n_px = static_cast<size_t>(w20) * h20;
                out_col.resize(n_px * 4u);
                out_dep.resize(n_px);
                out_tr_rgba.assign(n_px * 4u, 0u);
                out_tr_dep.resize(n_px);
                out_glass_roi.assign(n_px, 0u);

                const float z_near = 0.05f;
                const uint16_t sky_rh = encode_fp16(0.24f);
                const uint16_t sky_gh = encode_fp16(0.46f);
                const uint16_t sky_bh = encode_fp16(0.88f);
                const uint16_t one_h = encode_fp16(1.0f);

                for (uint32_t py = 0; py < h20; ++py) {
                    const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                    for (uint32_t px = 0; px < w20; ++px) {
                        const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                        const float wx_dir = ivr[0] * dx + ivr[4] * dy - ivr[8];
                        const float wy_dir = ivr[1] * dx + ivr[5] * dy - ivr[9];
                        const float wz_dir = ivr[2] * dx + ivr[6] * dy - ivr[10];

                        float best_t = 1e9f;
                        int best_idx = -1;
                        for (size_t bi = 0; bi < oboxes.size(); ++bi) {
                            const TestAabbBox& b = oboxes[bi];
                            float tmin = z_near, tmax = best_t;
                            auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir;
                                float t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0);
                                tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            if (slab(cx, wx_dir, b.x0, b.x1) && slab(cy, wy_dir, b.y0, b.y1) && slab(cz, wz_dir, b.z0, b.z1)) {
                                if (tmin < best_t) {
                                    best_t = tmin;
                                    best_idx = static_cast<int>(bi);
                                }
                            }
                        }

                        const size_t pidx = static_cast<size_t>(py) * w20 + px;
                        const float o_depth = (best_idx >= 0) ? (z_near / best_t) : 0.0f;
                        out_dep[pidx] = o_depth;
                        out_tr_dep[pidx] = o_depth;
                        if (best_idx >= 0) {
                            const TestAabbBox& b = oboxes[static_cast<size_t>(best_idx)];
                            out_col[pidx * 4u + 0u] = encode_fp16(b.r);
                            out_col[pidx * 4u + 1u] = encode_fp16(b.g);
                            out_col[pidx * 4u + 2u] = encode_fp16(b.b);
                            out_col[pidx * 4u + 3u] = one_h;
                        } else {
                            out_col[pidx * 4u + 0u] = sky_rh;
                            out_col[pidx * 4u + 1u] = sky_gh;
                            out_col[pidx * 4u + 2u] = sky_bh;
                            out_col[pidx * 4u + 3u] = one_h;
                        }

                        if (wy_dir < -1e-5f) {
                            const float tg = (gy - cy) / wy_dir;
                            if (tg > 0.12f && tg < best_t - 1e-4f) {
                                const float gx = cx + wx_dir * tg;
                                const float gz = cz + wz_dir * tg;
                                if (gx >= gx0 && gx <= gx1 && gz >= gz0 && gz <= gz1) {
                                    out_tr_dep[pidx] = z_near / tg;
                                    out_tr_rgba[pidx * 4u + 0u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_r8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 1u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_g8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 2u] = static_cast<uint8_t>((static_cast<uint32_t>(glass_b8) * glass_a8 + 127u) / 255u);
                                    out_tr_rgba[pidx * 4u + 3u] = glass_a8;
                                    if (gx >= gx0 + 0.25f && gx <= gx1 - 0.25f && gz >= gz0 + 0.15f && gz <= gz1 - 0.15f) {
                                        out_glass_roi[pidx] = 1u;
                                    }
                                }
                            }
                        }
                    }
                }
            };

            auto run_x22_frame = [&](MetalityPackHandle pk,
                                     MetalityRtSceneHandle sc,
                                     float cx, float cy, float cz,
                                     const float (&vr)[16],
                                     const float (&ivr)[16],
                                     const std::vector<uint16_t>& col,
                                     const std::vector<float>& dep,
                                     const std::vector<uint8_t>& tr_rgba,
                                     const std::vector<float>& tr_dep,
                                     int frame_idx,
                                     bool copy_rb,
                                     float sun_z = -0.58f) {
                metality_texture_upload_region(ctx, tr20_col, 0, 0, 0, w20, h20, tr_rgba.data(), w20 * 4u);
                metality_texture_upload_region(ctx, tr20_dep, 0, 0, 0, w20, h20, tr_dep.data(), w20 * 4u);
                metality_pack_set_translucent_layer(ctx, pk, tr20_col, tr20_dep);
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx, cy, cz, 0.22f, 0.78f, sun_z);
                fu.cam_world_pos[3] = static_cast<float>(frame_idx);
                fu.width = w20; fu.height = h20;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 0.95f;
                fu.lighting_params[0] = 1.10f;
                fu.surface_params[2] = 1.35f;
                fu.surface_params[3] = 1.30f;
                std::memcpy(fu.view_rot, vr, sizeof(vr));
                std::memcpy(fu.inv_view_rot, ivr, sizeof(ivr));
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        float pvp = 0.0f, ivp = 0.0f;
                        for (int k = 0; k < 4; ++k) {
                            pvp += fu.proj[k * 4 + r] * vr[c * 4 + k];
                            ivp += ivr[k * 4 + r] * fu.inv_proj[c * 4 + k];
                        }
                        fu.prev_view_proj[c * 4 + r] = pvp;
                        fu.inv_view_proj[c * 4 + r] = ivp;
                    }
                }
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pk, sc, ctex_20, dtex_20, &fu), "X22 execute failed");
                if (copy_rb) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X22 timeout");
                metality_pack_set_translucent_layer(ctx, pk, 0, 0);
            };

            // X22a: Steep-angle (-50 deg) glass floor reflection of opposite pillar
            {
                MetalityRtSceneHandle scene_22a = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_22a != nullptr, "Failed to create X22a scene");
                std::vector<MetalityBlockMaterialEntry> pal_22a = pal_20;
                pal_22a[4].wave_tag = 8;
                pal_22a[4].emissive_level = 0;
                std::vector<uint16_t> b_22a(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        b_22a[pad_idx(px, 1, pz)] = 1u;
                        if (px >= 5 && px <= 12 && pz >= 6 && pz <= 11) {
                            b_22a[pad_idx(px, 2, pz)] = 4u; // glass wy=65..66 (top gy=66)
                        }
                    }
                }
                for (int py = 3; py <= 9; ++py) {
                    b_22a[pad_idx(8, py, 6)] = 5u;
                    b_22a[pad_idx(9, py, 6)] = 5u;
                }
                MetalityChunkSectionInput in_22a{};
                in_22a.block_material_ids = b_22a.data();
                in_22a.packed_light = light.data();
                in_22a.biome_tint_rgb = tint.data();
                in_22a.palette_table = pal_22a.data();
                in_22a.palette_size = static_cast<uint32_t>(pal_22a.size());
                in_22a.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_22a, &mout_20), "X22a meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_22a, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X22a update failed");
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_22a, hcx, hcz, hmap_20.data());
                    }
                }
                const float cx22a = 8.0f, cy22a = 68.5f, cz22a = 9.2f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_22a, cx22a, cy22a, cz22a), "X22a TLAS failed");

                const std::vector<TestAabbBox> oboxes_22a = {
                    {7.2f, 66.0f, 5.2f, 8.8f, 72.0f, 6.2f, 0.96f, 0.24f, 0.08f, 1}, // bright warm pillar
                    {-2.0f, 64.0f, -2.0f, 18.0f, 65.0f, 18.0f, 0.12f, 0.12f, 0.14f, 2}, // dark floor
                };
                std::vector<uint16_t> col_a;
                std::vector<float> dep_a, tr_dep_a;
                std::vector<uint8_t> tr_rgba_a, roi_a;
                float vr_a[16]{}, ivr_a[16]{};
                rasterize_x22_scene(-50.0f * (3.14159265f / 180.0f), cx22a, cy22a, cz22a, oboxes_22a,
                                    66.0f, 5.2f, 10.8f, 6.4f, 9.6f,
                                    220u, 224u, 232u, 96u,
                                    col_a, dep_a, tr_rgba_a, tr_dep_a, roi_a, vr_a, ivr_a);

                const char* pnames[2] = {"Dusk", "Zenith"};
                MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                for (int pi = 0; pi < 2; ++pi) {
                    run_x22_frame(pks[pi], scene_22a, cx22a, cy22a, cz22a, vr_a, ivr_a, col_a, dep_a, tr_rgba_a, tr_dep_a, 1, false);
                    run_x22_frame(pks[pi], scene_22a, cx22a, cy22a, cz22a, vr_a, ivr_a, col_a, dep_a, tr_rgba_a, tr_dep_a, 2, true);
                    const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                    double pil_r = 0.0, pil_b = 0.0, side_r = 0.0, side_b = 0.0;
                    uint32_t pil_n = 0u, side_n = 0u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        for (uint32_t px = 2u; px + 2u < w20; ++px) {
                            const size_t idx = static_cast<size_t>(py) * w20 + px;
                            if (roi_a[idx] == 0u) continue;
                            const float r = decode_fp16(p16[idx * 4u + 0u]);
                            const float b = decode_fp16(p16[idx * 4u + 2u]);
                            REQUIRE(std::isfinite(r) && std::isfinite(b), "X22a NaN/Inf");
                            if (px >= w20 / 2u - 12u && px <= w20 / 2u + 12u && py >= h20 / 3u) {
                                pil_r += r; pil_b += b; ++pil_n;
                            } else if (px <= w20 / 2u - 36u || px >= w20 / 2u + 36u) {
                                side_r += r; side_b += b; ++side_n;
                            }
                        }
                    }
                    const float p_rb = pil_n ? static_cast<float>((pil_r - pil_b) / pil_n) : 0.0f;
                    const float s_rb = side_n ? static_cast<float>((side_r - side_b) / side_n) : 0.0f;
                    std::printf("[Test X22a SteepAngle -50deg %-6s] Pillar(dRB=%.4f n=%u) vs SideSky(dRB=%.4f n=%u)\n",
                                pnames[pi], p_rb, pil_n, s_rb, side_n);
                    REQUIRE(pil_n >= 200u && side_n >= 200u && p_rb > s_rb + 0.030f,
                            "Steep -50 deg glass reflection must preserve visible pillar reflection instead of dropping out");
                }
                metality_rt_scene_destroy(scene_22a);
            }

            // X22b: Jumping dark character 1.2m above glass against bright sky (zero white ghost echo)
            {
                MetalityRtSceneHandle scene_22b = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_22b != nullptr, "Failed to create X22b scene");
                std::vector<MetalityBlockMaterialEntry> pal_22b = pal_20;
                pal_22b[4].wave_tag = 8;
                pal_22b[4].emissive_level = 0;
                std::vector<uint16_t> b_22b(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        b_22b[pad_idx(px, 1, pz)] = 1u;
                        if (px >= 5 && px <= 12 && pz >= 6 && pz <= 11) {
                            b_22b[pad_idx(px, 2, pz)] = 4u;
                        }
                    }
                }
                MetalityChunkSectionInput in_22b{};
                in_22b.block_material_ids = b_22b.data();
                in_22b.packed_light = light.data();
                in_22b.biome_tint_rgb = tint.data();
                in_22b.palette_table = pal_22b.data();
                in_22b.palette_size = static_cast<uint32_t>(pal_22b.size());
                in_22b.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_22b, &mout_20), "X22b meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_22b, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X22b update failed");
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_22b, hcx, hcz, hmap_20.data());
                    }
                }
                const float cx22b = 8.0f, cy22b = 67.6f, cz22b = 11.2f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_22b, cx22b, cy22b, cz22b), "X22b TLAS failed");

                const std::vector<TestAabbBox> oboxes_b0 = {
                    {7.6f, 66.2f, 6.8f, 8.4f, 68.0f, 7.2f, 0.08f, 0.10f, 0.14f, 1}, // pre-jump player
                    {-2.0f, 64.0f, -2.0f, 18.0f, 65.0f, 18.0f, 0.08f, 0.08f, 0.10f, 2},
                };
                const std::vector<TestAabbBox> oboxes_b1 = {
                    {7.6f, 67.4f, 6.8f, 8.4f, 69.2f, 7.2f, 0.08f, 0.10f, 0.14f, 1}, // mid-jump player (+1.2m)
                    {-2.0f, 64.0f, -2.0f, 18.0f, 65.0f, 18.0f, 0.08f, 0.08f, 0.10f, 2},
                };
                std::vector<uint16_t> col_b0, col_b1;
                std::vector<float> dep_b0, dep_b1, tr_dep_b0, tr_dep_b1;
                std::vector<uint8_t> tr_rgba_b0, tr_rgba_b1, roi_b0, roi_b1;
                float vr_b[16]{}, ivr_b[16]{};
                rasterize_x22_scene(-14.0f * (3.14159265f / 180.0f), cx22b, cy22b, cz22b, oboxes_b0,
                                    66.0f, 5.2f, 10.8f, 6.4f, 10.2f,
                                    215u, 222u, 232u, 85u,
                                    col_b0, dep_b0, tr_rgba_b0, tr_dep_b0, roi_b0, vr_b, ivr_b);
                rasterize_x22_scene(-14.0f * (3.14159265f / 180.0f), cx22b, cy22b, cz22b, oboxes_b1,
                                    66.0f, 5.2f, 10.8f, 6.4f, 10.2f,
                                    215u, 222u, 232u, 85u,
                                    col_b1, dep_b1, tr_rgba_b1, tr_dep_b1, roi_b1, vr_b, ivr_b);

                const char* pnames[2] = {"Dusk", "Zenith"};
                MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                for (int pi = 0; pi < 2; ++pi) {
                    run_x22_frame(pks[pi], scene_22b, cx22b, cy22b, cz22b, vr_b, ivr_b, col_b0, dep_b0, tr_rgba_b0, tr_dep_b0, 1, false);
                    run_x22_frame(pks[pi], scene_22b, cx22b, cy22b, cz22b, vr_b, ivr_b, col_b1, dep_b1, tr_rgba_b1, tr_dep_b1, 2, true);
                    const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                    float gap_max_l = 0.0f, gap_max_step = 0.0f;
                    double body_sum = 0.0, side_sum = 0.0;
                    uint32_t body_n = 0u, side_n = 0u, gap_n = 0u;
                    auto luma22 = [&](uint32_t x, uint32_t y) -> float {
                        const size_t i = static_cast<size_t>(y) * w20 + x;
                        return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    };
                    uint32_t min_gpy = h20, max_gpy = 0u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        const size_t idx = static_cast<size_t>(py) * w20 + (w20 / 2u);
                        if (roi_b1[idx] != 0u) {
                            min_gpy = std::min(min_gpy, py);
                            max_gpy = std::max(max_gpy, py);
                        }
                    }
                    const uint32_t split_py = min_gpy + (max_gpy - min_gpy) * 45u / 100u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        for (uint32_t px = 2u; px + 2u < w20; ++px) {
                            const size_t idx = static_cast<size_t>(py) * w20 + px;
                            if (roi_b1[idx] == 0u) continue;
                            const float l = luma22(px, py);
                            REQUIRE(std::isfinite(l), "X22b NaN/Inf");
                            if (px >= w20 / 2u - 10u && px <= w20 / 2u + 10u) {
                                if (py <= split_py) {
                                    gap_max_l = std::max(gap_max_l, l);
                                    if (roi_b1[idx + 1u]) gap_max_step = std::max(gap_max_step, std::fabs(luma22(px + 1u, py) - l));
                                    if (roi_b1[idx + w20]) gap_max_step = std::max(gap_max_step, std::fabs(luma22(px, py + 1u) - l));
                                    ++gap_n;
                                } else {
                                    body_sum += l;
                                    ++body_n;
                                }
                            } else if (px <= w20 / 2u - 34u || px >= w20 / 2u + 34u) {
                                side_sum += l;
                                ++side_n;
                            }
                        }
                    }
                    const float body_avg = body_n ? static_cast<float>(body_sum / body_n) : 0.0f;
                    const float side_avg = side_n ? static_cast<float>(side_sum / side_n) : 1.0f;
                    std::printf("[Test X22b JumpNoGhost %-6s] BodyReflL=%.3f(n=%u) vs SideL=%.3f(n=%u) | GapMaxL=%.3f GapMaxStep=%.4f(n=%u)\n",
                                pnames[pi], body_avg, body_n, side_avg, side_n, gap_max_l, gap_max_step, gap_n);
                    REQUIRE(gap_n >= 120u && body_n >= 120u && side_n >= 150u, "X22b ROIs too small");
                    REQUIRE(gap_max_step < 0.048f && gap_max_l < 0.45f,
                            "Jumping character silhouette air-gap must NOT produce bright white SSR/temporal ghosting");
                }
                metality_rt_scene_destroy(scene_22b);
            }

            // X22c: Close-range (0.38m) facing glass must stay smooth with zero close-up blowout
            {
                MetalityRtSceneHandle scene_22c = metality_rt_scene_create(ctx, 16u, false);
                REQUIRE(scene_22c != nullptr, "Failed to create X22c scene");
                std::vector<MetalityBlockMaterialEntry> pal_22c = pal_20;
                pal_22c[4].wave_tag = 8;
                pal_22c[4].emissive_level = 0;
                std::vector<uint16_t> b_22c(METALITY_PADDED_VOLUME, 0u);
                for (int pz = 1; pz <= 16; ++pz) {
                    for (int px = 1; px <= 16; ++px) {
                        b_22c[pad_idx(px, 1, pz)] = 1u;
                        if (px >= 5 && px <= 12 && pz >= 6 && pz <= 11) {
                            b_22c[pad_idx(px, 2, pz)] = 4u;
                        }
                    }
                }
                MetalityChunkSectionInput in_22c{};
                in_22c.block_material_ids = b_22c.data();
                in_22c.packed_light = light.data();
                in_22c.biome_tint_rgb = tint.data();
                in_22c.palette_table = pal_22c.data();
                in_22c.palette_size = static_cast<uint32_t>(pal_22c.size());
                in_22c.enable_greedy_merge = 1;
                REQUIRE(metality_mesh_chunk_section_neon(&in_22c, &mout_20), "X22c meshing failed");
                REQUIRE(metality_rt_scene_update_section_v2(
                            ctx, scene_22c, 0, 4, 0,
                            q_s20.data(), mout_20.solid_quad_count,
                            q_c20.data(), mout_20.cutout_quad_count,
                            q_t20.data(), mout_20.translucent_quad_count),
                        "X22c update failed");
                for (int hcz = -2; hcz <= 2; ++hcz) {
                    for (int hcx = -2; hcx <= 2; ++hcx) {
                        metality_rt_scene_set_chunk_heightmap(scene_22c, hcx, hcz, hmap_20.data());
                    }
                }
                const float cx22c = 8.0f, cy22c = 66.38f, cz22c = 8.8f;
                REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_22c, cx22c, cy22c, cz22c), "X22c TLAS failed");
                const std::vector<TestAabbBox> oboxes_22c = {
                    {-2.0f, 64.0f, -2.0f, 18.0f, 65.0f, 18.0f, 0.10f, 0.10f, 0.12f, 1},
                };
                std::vector<uint16_t> col_c;
                std::vector<float> dep_c, tr_dep_c;
                std::vector<uint8_t> tr_rgba_c, roi_c;
                float vr_c[16]{}, ivr_c[16]{};
                rasterize_x22_scene(-38.0f * (3.14159265f / 180.0f), cx22c, cy22c, cz22c, oboxes_22c,
                                    66.0f, 5.2f, 10.8f, 6.4f, 9.6f,
                                    215u, 222u, 232u, 85u,
                                    col_c, dep_c, tr_rgba_c, tr_dep_c, roi_c, vr_c, ivr_c);

                const char* pnames[2] = {"Dusk", "Zenith"};
                MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                for (int pi = 0; pi < 2; ++pi) {
                    run_x22_frame(pks[pi], scene_22c, cx22c, cy22c, cz22c, vr_c, ivr_c, col_c, dep_c, tr_rgba_c, tr_dep_c, 1, false);
                    run_x22_frame(pks[pi], scene_22c, cx22c, cy22c, cz22c, vr_c, ivr_c, col_c, dep_c, tr_rgba_c, tr_dep_c, 2, true);
                    const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                    float max_step = 0.0f;
                    double l_sum = 0.0;
                    uint32_t roi_n = 0u;
                    auto luma22c = [&](uint32_t x, uint32_t y) -> float {
                        const size_t i = static_cast<size_t>(y) * w20 + x;
                        return 0.2126f * decode_fp16(p16[i * 4u]) + 0.7152f * decode_fp16(p16[i * 4u + 1u]) + 0.0722f * decode_fp16(p16[i * 4u + 2u]);
                    };
                    uint32_t max_px = 0u, max_py = 0u;
                    for (uint32_t py = 2u; py + 2u < h20; ++py) {
                        for (uint32_t px = 2u; px + 2u < w20; ++px) {
                            const size_t idx = static_cast<size_t>(py) * w20 + px;
                            if (roi_c[idx] == 0u) continue;
                            const float l = luma22c(px, py);
                            REQUIRE(std::isfinite(l), "X22c NaN/Inf");
                            if (roi_c[idx + 1u]) {
                                const float s = std::fabs(luma22c(px + 1u, py) - l);
                                if (s > max_step) { max_step = s; max_px = px; max_py = py; }
                            }
                            if (roi_c[idx + w20]) {
                                const float s = std::fabs(luma22c(px, py + 1u) - l);
                                if (s > max_step) { max_step = s; max_px = px; max_py = py; }
                            }
                            l_sum += l;
                            ++roi_n;
                        }
                    }
                    const float avg_l = roi_n ? static_cast<float>(l_sum / roi_n) : 0.0f;
                    std::printf("[Test X22c Close0.38m %-6s] AvgL=%.3f MaxAdjStep=%.4f@(%u,%u)(L=%.4f, R=%.4f, U=%.4f tGlass=%.2f n=%u)\n",
                                pnames[pi], avg_l, max_step, max_px, max_py,
                                luma22c(max_px, max_py), luma22c(max_px + 1u, max_py), luma22c(max_px, max_py + 1u),
                                0.05f / std::max(tr_dep_c[static_cast<size_t>(max_py) * w20 + max_px], 1e-5f), roi_n);
                    REQUIRE(roi_n >= 400u && max_step < 0.055f && avg_l < 0.45f,
                            "Close-range (0.38m) glass view must stay smooth with zero spurious SSR self-hit spikes");
                }
                metality_rt_scene_destroy(scene_22c);
            }

            // =================================================================
            // Test X23: Far Angled Vertical Glass Continuity & Thin-Entity/Pillar Floor SSR
            // =================================================================
            {
                auto make_yaw_pitch_basis = [&](float yaw_rad, float pitch_rad,
                                                float (&out_vr)[16], float (&out_ivr)[16],
                                                float& fx, float& fy, float& fz,
                                                float& rx, float& ry, float& rz,
                                                float& ux, float& uy, float& uz) {
                    const float cy_r = std::cos(yaw_rad), sy_r = std::sin(yaw_rad);
                    const float cp = std::cos(pitch_rad), sp = std::sin(pitch_rad);
                    fx = sy_r * cp;  fy = sp;  fz = -cy_r * cp;
                    rx = cy_r;       ry = 0.0f; rz = sy_r;
                    ux = ry * fz - rz * fy;
                    uy = rz * fx - rx * fz;
                    uz = rx * fy - ry * fx;
                    const float ivr[16] = {
                         rx,  ry,  rz, 0.0f,
                         ux,  uy,  uz, 0.0f,
                        -fx, -fy, -fz, 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f
                    };
                    const float vr[16] = {
                        rx, ux, -fx, 0.0f,
                        ry, uy, -fy, 0.0f,
                        rz, uz, -fz, 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f
                    };
                    std::memcpy(out_vr, vr, sizeof(vr));
                    std::memcpy(out_ivr, ivr, sizeof(ivr));
                };

                // X23a: Far angled vertical glass (~29m away) whose reflView.z crosses 0 diagonally
                {
                    MetalityRtSceneHandle scene_23a = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_23a != nullptr, "Failed to create X23a scene");
                    std::vector<MetalityBlockMaterialEntry> pal_23a = pal_20;
                    pal_23a[4].wave_tag = 8;
                    pal_23a[4].emissive_level = 0;
                    // Populate vertical glass wall at wx=22 (local x=6 -> px=7) in chunks (1,4,-3..-1)
                    for (int cz_i = -3; cz_i <= -1; ++cz_i) {
                        std::vector<uint16_t> b_23a(METALITY_PADDED_VOLUME, 0u);
                        for (int pz = 1; pz <= 16; ++pz) {
                            const int wz = cz_i * 16 + (pz - 1);
                            for (int py = 1; py <= 16; ++py) {
                                const int wy = 64 + (py - 1);
                                if (wy == 64 && cz_i == -1) {
                                    for (int px = 1; px <= 16; ++px) b_23a[pad_idx(px, py, pz)] = 1u;
                                }
                                if (wy >= 64 && wy <= 78 && wz >= -29 && wz <= -15) {
                                    b_23a[pad_idx(7, py, pz)] = 4u;
                                }
                            }
                        }
                        MetalityChunkSectionInput in_23a{};
                        in_23a.block_material_ids = b_23a.data();
                        in_23a.packed_light = light.data();
                        in_23a.biome_tint_rgb = tint.data();
                        in_23a.palette_table = pal_23a.data();
                        in_23a.palette_size = static_cast<uint32_t>(pal_23a.size());
                        in_23a.enable_greedy_merge = 1;
                        REQUIRE(metality_mesh_chunk_section_neon(&in_23a, &mout_20), "X23a meshing failed");
                        REQUIRE(metality_rt_scene_update_section_v2(
                                    ctx, scene_23a, 1, 4, cz_i,
                                    q_s20.data(), mout_20.solid_quad_count,
                                    q_c20.data(), mout_20.cutout_quad_count,
                                    q_t20.data(), mout_20.translucent_quad_count),
                                "X23a update failed");
                    }
                    for (int hcz = -4; hcz <= 4; ++hcz) {
                        for (int hcx = -4; hcx <= 4; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_23a, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx23a = 0.0f, cy23a = 68.0f, cz23a = 0.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_23a, cx23a, cy23a, cz23a), "X23a TLAS failed");

                    float vr_23a[16]{}, ivr_23a[16]{};
                    float fx, fy, fz, rx, ry, rz, ux, uy, uz;
                    const float yaw23a = 48.0f * (3.14159265f / 180.0f);
                    const float pitch23a = 10.0f * (3.14159265f / 180.0f);
                    make_yaw_pitch_basis(yaw23a, pitch23a, vr_23a, ivr_23a,
                                         fx, fy, fz, rx, ry, rz, ux, uy, uz);

                    // Bright crimson opaque wall whose front +z face (z=-33) faces both camera & reflected rays (no BVH/voxel geometry)
                    const TestAabbBox red_wall{-6.0f, 60.0f, -35.0f, 20.0f, 74.5f, -33.0f, 0.96f, 0.14f, 0.06f, 1};
                    const float gx = 22.0f, gy0 = 64.0f, gy1 = 78.0f, gz0 = -29.0f, gz1 = -15.0f;
                    const uint8_t gr8 = 210u, gg8 = 216u, gb8 = 228u, ga8 = 84u;

                    const size_t n_px = static_cast<size_t>(w20) * h20;
                    std::vector<uint16_t> col_23a(n_px * 4u);
                    std::vector<float> dep_23a(n_px), tr_dep_23a(n_px);
                    std::vector<uint8_t> tr_rgba_23a(n_px * 4u, 0u);
                    std::vector<int8_t> glass_side_23a(n_px, 0); // -1 = reflView.z < -0.02, +1 = reflView.z > +0.02

                    const float z_near = 0.05f;
                    const uint16_t sky_rh = encode_fp16(0.24f), sky_gh = encode_fp16(0.46f), sky_bh = encode_fp16(0.88f), one_h = encode_fp16(1.0f);
                    for (uint32_t py = 0; py < h20; ++py) {
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                        for (uint32_t px = 0; px < w20; ++px) {
                            const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                            const float wx_dir = ivr_23a[0] * dx + ivr_23a[4] * dy - ivr_23a[8];
                            const float wy_dir = ivr_23a[1] * dx + ivr_23a[5] * dy - ivr_23a[9];
                            const float wz_dir = ivr_23a[2] * dx + ivr_23a[6] * dy - ivr_23a[10];

                            float best_t = 1e9f;
                            auto slab = [&](float orig, float dir, float bmin, float bmax, float& tmin, float& tmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir, t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0); tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            float tmin = z_near, tmax = best_t;
                            bool hit_wall = slab(cx23a, wx_dir, red_wall.x0, red_wall.x1, tmin, tmax)
                                         && slab(cy23a, wy_dir, red_wall.y0, red_wall.y1, tmin, tmax)
                                         && slab(cz23a, wz_dir, red_wall.z0, red_wall.z1, tmin, tmax);
                            if (hit_wall) best_t = tmin;

                            const size_t pidx = static_cast<size_t>(py) * w20 + px;
                            const float o_depth = hit_wall ? (z_near / best_t) : 0.0f;
                            dep_23a[pidx] = o_depth;
                            tr_dep_23a[pidx] = o_depth;
                            if (hit_wall) {
                                col_23a[pidx * 4u + 0u] = encode_fp16(red_wall.r);
                                col_23a[pidx * 4u + 1u] = encode_fp16(red_wall.g);
                                col_23a[pidx * 4u + 2u] = encode_fp16(red_wall.b);
                                col_23a[pidx * 4u + 3u] = one_h;
                            } else {
                                col_23a[pidx * 4u + 0u] = sky_rh;
                                col_23a[pidx * 4u + 1u] = sky_gh;
                                col_23a[pidx * 4u + 2u] = sky_bh;
                                col_23a[pidx * 4u + 3u] = one_h;
                            }

                            if (wx_dir > 1e-5f) {
                                const float tg = (gx - cx23a) / wx_dir;
                                if (tg > 0.2f && tg < best_t - 1e-4f) {
                                    const float hy = cy23a + wy_dir * tg;
                                    const float hz = cz23a + wz_dir * tg;
                                    if (hy >= gy0 && hy <= gy1 && hz >= gz0 && hz <= gz1) {
                                        tr_dep_23a[pidx] = z_near / tg;
                                        tr_rgba_23a[pidx * 4u + 0u] = static_cast<uint8_t>((static_cast<uint32_t>(gr8) * ga8 + 127u) / 255u);
                                        tr_rgba_23a[pidx * 4u + 1u] = static_cast<uint8_t>((static_cast<uint32_t>(gg8) * ga8 + 127u) / 255u);
                                        tr_rgba_23a[pidx * 4u + 2u] = static_cast<uint8_t>((static_cast<uint32_t>(gb8) * ga8 + 127u) / 255u);
                                        tr_rgba_23a[pidx * 4u + 3u] = ga8;
                                        if (hz >= gz0 + 1.0f && hz <= gz1 - 2.0f) {
                                            if (hy >= 64.8f && hy <= 70.5f) {
                                                const float inv_len = 1.0f / std::sqrt(wx_dir * wx_dir + wy_dir * wy_dir + wz_dir * wz_dir);
                                                const float rvx = -wx_dir * inv_len, rvy = wy_dir * inv_len, rvz = wz_dir * inv_len;
                                                const float refl_vz = -(rvx * fx + rvy * fy + rvz * fz);
                                                if (refl_vz < -0.02f) glass_side_23a[pidx] = -1;
                                                else if (refl_vz > 0.02f) glass_side_23a[pidx] = 1;
                                            } else if (hy >= 75.5f && hy <= 77.2f) {
                                                glass_side_23a[pidx] = 2;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    const char* pnames[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks[pi], scene_23a, cx23a, cy23a, cz23a, vr_23a, ivr_23a, col_23a, dep_23a, tr_rgba_23a, tr_dep_23a, 1, false, 0.58f);
                        run_x22_frame(pks[pi], scene_23a, cx23a, cy23a, cz23a, vr_23a, ivr_23a, col_23a, dep_23a, tr_rgba_23a, tr_dep_23a, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double neg_sum = 0.0, pos_sum = 0.0, sky_sum = 0.0;
                        uint32_t neg_n = 0u, pos_n = 0u, sky_n = 0u;
                        for (size_t idx = 0; idx < n_px; ++idx) {
                            if (glass_side_23a[idx] == 0) continue;
                            const float r = decode_fp16(p16[idx * 4u + 0u]);
                            const float b = decode_fp16(p16[idx * 4u + 2u]);
                            REQUIRE(std::isfinite(r) && std::isfinite(b), "X23a NaN/Inf");
                            if (glass_side_23a[idx] == -1) { neg_sum += (r - b); ++neg_n; }
                            else if (glass_side_23a[idx] == 1) { pos_sum += (r - b); ++pos_n; }
                            else if (glass_side_23a[idx] == 2) { sky_sum += (r - b); ++sky_n; }
                        }
                        const float neg_drb = neg_n ? static_cast<float>(neg_sum / neg_n) : 0.0f;
                        const float pos_drb = pos_n ? static_cast<float>(pos_sum / pos_n) : 0.0f;
                        const float sky_drb = sky_n ? static_cast<float>(sky_sum / sky_n) : 0.0f;
                        std::printf("[Test X23a FarGlassSplit %-6s] NegSide(dRB=%.4f n=%u) PosSide(dRB=%.4f n=%u) vs SkySide(dRB=%.4f n=%u) diff=%.4f\n",
                                    pnames[pi], neg_drb, neg_n, pos_drb, pos_n, sky_drb, sky_n, std::fabs(neg_drb - pos_drb));
                        REQUIRE(neg_n >= 40u && pos_n >= 40u && sky_n >= 40u
                                && neg_drb > sky_drb + 0.028f && pos_drb > sky_drb + 0.028f && std::fabs(neg_drb - pos_drb) < 0.030f,
                                "Far angled vertical glass must reflect continuously across reflView.z==0 with zero diagonal split");
                    }
                    metality_rt_scene_destroy(scene_23a);
                }

                // X23b: Medium-distance pitched glass floor reflecting thin 0.6m player & 1.0m pillar purely via SSR (no BVH geometry)
                {
                    MetalityRtSceneHandle scene_23b = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_23b != nullptr, "Failed to create X23b scene");
                    std::vector<MetalityBlockMaterialEntry> pal_23b = pal_20;
                    pal_23b[4].wave_tag = 8;
                    pal_23b[4].emissive_level = 0;
                    std::vector<uint16_t> b_23b(METALITY_PADDED_VOLUME, 0u);
                    for (int pz = 1; pz <= 16; ++pz) {
                        for (int px = 1; px <= 16; ++px) {
                            b_23b[pad_idx(px, 1, pz)] = 1u;
                            if (px >= 4 && px <= 13 && pz >= 3 && pz <= 14) {
                                b_23b[pad_idx(px, 2, pz)] = 4u; // glass vy=1 (top y=66.0)
                            }
                        }
                    }
                    MetalityChunkSectionInput in_23b{};
                    in_23b.block_material_ids = b_23b.data();
                    in_23b.packed_light = light.data();
                    in_23b.biome_tint_rgb = tint.data();
                    in_23b.palette_table = pal_23b.data();
                    in_23b.palette_size = static_cast<uint32_t>(pal_23b.size());
                    in_23b.enable_greedy_merge = 1;
                    REQUIRE(metality_mesh_chunk_section_neon(&in_23b, &mout_20), "X23b meshing failed");
                    REQUIRE(metality_rt_scene_update_section_v2(
                                ctx, scene_23b, 0, 4, 0,
                                q_s20.data(), mout_20.solid_quad_count,
                                q_c20.data(), mout_20.cutout_quad_count,
                                q_t20.data(), mout_20.translucent_quad_count),
                            "X23b update failed");
                    for (int hcz = -2; hcz <= 2; ++hcz) {
                        for (int hcx = -2; hcx <= 2; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_23b, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx23b = 8.0f, cy23b = 69.2f, cz23b = 15.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_23b, cx23b, cy23b, cz23b), "X23b TLAS failed");

                    const std::vector<TestAabbBox> oboxes_23b = {
                        {7.7f, 66.0f, 1.4f, 8.3f, 68.0f, 2.0f, 0.96f, 0.24f, 0.06f, 1},   // thin 0.6m entity/player (~13.3m away)
                        {10.0f, 66.0f, 1.2f, 11.0f, 74.0f, 2.2f, 0.95f, 0.22f, 0.08f, 2}, // 1.0m wide pillar (~13.3m away)
                        {-4.0f, 64.0f, -4.0f, 20.0f, 65.0f, 20.0f, 0.14f, 0.15f, 0.18f, 3},
                    };
                    std::vector<uint16_t> col_b;
                    std::vector<float> dep_b, tr_dep_b;
                    std::vector<uint8_t> tr_rgba_b, roi_b;
                    float vr_23b[16]{}, ivr_23b[16]{};
                    rasterize_x22_scene(-30.0f * (3.14159265f / 180.0f), cx23b, cy23b, cz23b, oboxes_23b,
                                        66.0f, 3.0f, 13.0f, 2.5f, 13.5f,
                                        218u, 224u, 232u, 90u,
                                        col_b, dep_b, tr_rgba_b, tr_dep_b, roi_b, vr_23b, ivr_23b);

                    const char* pnames[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks[pi], scene_23b, cx23b, cy23b, cz23b, vr_23b, ivr_23b, col_b, dep_b, tr_rgba_b, tr_dep_b, 1, false, 0.58f);
                        run_x22_frame(pks[pi], scene_23b, cx23b, cy23b, cz23b, vr_23b, ivr_23b, col_b, dep_b, tr_rgba_b, tr_dep_b, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double ent_sum = 0.0, pil_sum = 0.0, sky_sum = 0.0;
                        uint32_t ent_n = 0u, pil_n = 0u, sky_n = 0u;
                        for (uint32_t py = 2u; py + 2u < h20; ++py) {
                            const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                            for (uint32_t px = 2u; px + 2u < w20; ++px) {
                                const size_t idx = static_cast<size_t>(py) * w20 + px;
                                if (roi_b[idx] == 0u) continue;
                                const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                                const float wx_dir = ivr_23b[0] * dx + ivr_23b[4] * dy - ivr_23b[8];
                                const float wy_dir = ivr_23b[1] * dx + ivr_23b[5] * dy - ivr_23b[9];
                                const float wz_dir = ivr_23b[2] * dx + ivr_23b[6] * dy - ivr_23b[10];
                                if (wy_dir >= -1e-4f) continue;
                                const float tg = (66.0f - cy23b) / wy_dir;
                                const float gx = cx23b + wx_dir * tg;
                                const float gz = cz23b + wz_dir * tg;
                                const float r = decode_fp16(p16[idx * 4u + 0u]);
                                const float b = decode_fp16(p16[idx * 4u + 2u]);
                                REQUIRE(std::isfinite(r) && std::isfinite(b), "X23b NaN/Inf");
                                const float px_at_pil = cx23b + (gx - cx23b) * (cz23b - 2.2f) / std::max(cz23b - gz, 0.5f);
                                if (gx >= 7.70f && gx <= 8.30f && gz >= 2.8f && gz <= 6.8f) {
                                    ent_sum += (r - b); ++ent_n;
                                } else if (px_at_pil >= 10.10f && px_at_pil <= 10.90f && gz >= 2.8f && gz <= 6.4f) {
                                    pil_sum += (r - b); ++pil_n;
                                } else if (gx >= 4.20f && gx <= 6.20f && gz >= 2.8f && gz <= 8.2f) {
                                    sky_sum += (r - b); ++sky_n;
                                }
                            }
                        }
                        const float ent_drb = ent_n ? static_cast<float>(ent_sum / ent_n) : 0.0f;
                        const float pil_drb = pil_n ? static_cast<float>(pil_sum / pil_n) : 0.0f;
                        const float sky_drb = sky_n ? static_cast<float>(sky_sum / sky_n) : 0.0f;
                        std::printf("[Test X23b FloorSSR %-6s] Thin0.6m(dRB=%.4f n=%u) Pillar(dRB=%.4f n=%u) vs SideSky(dRB=%.4f n=%u)\n",
                                    pnames[pi], ent_drb, ent_n, pil_drb, pil_n, sky_drb, sky_n);
                        REQUIRE(ent_n >= 16u && pil_n >= 40u && sky_n >= 80u
                                && ent_drb > sky_drb + 0.025f && pil_drb > sky_drb + 0.030f,
                                "Pitched glass floor SSR must reflect both thin 0.6m player and pillar at medium range");
                    }
                    metality_rt_scene_destroy(scene_23b);
                }
            }

            // =================================================================
            // Test X24: Live Black-Glass Shadow Split / Unloaded Pop-in & Floor Distortion/Edge SSR
            // =================================================================
            {
                auto make_yaw_pitch_24 = [&](float yaw_rad, float pitch_rad,
                                             float (&out_vr)[16], float (&out_ivr)[16]) {
                    const float cy_r = std::cos(yaw_rad), sy_r = std::sin(yaw_rad);
                    const float cp = std::cos(pitch_rad), sp = std::sin(pitch_rad);
                    const float fx = sy_r * cp, fy = sp, fz = -cy_r * cp;
                    const float rx = cy_r, ry = 0.0f, rz = sy_r;
                    const float ux = ry * fz - rz * fy;
                    const float uy = rz * fx - rx * fz;
                    const float uz = rx * fy - ry * fx;
                    const float ivr[16] = {
                         rx,  ry,  rz, 0.0f,
                         ux,  uy,  uz, 0.0f,
                        -fx, -fy, -fz, 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f
                    };
                    const float vr[16] = {
                        rx, ux, -fx, 0.0f,
                        ry, uy, -fy, 0.0f,
                        rz, uz, -fz, 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f
                    };
                    std::memcpy(out_vr, vr, sizeof(vr));
                    std::memcpy(out_ivr, ivr, sizeof(ivr));
                };

                // X24a Part 1: Far black stained-glass wall split by diagonal tower shadow
                {
                    MetalityRtSceneHandle scene_24a1 = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_24a1 != nullptr, "Failed to create X24a1 scene");
                    std::vector<MetalityBlockMaterialEntry> pal_24a = pal_20;
                    pal_24a.resize(6);
                    pal_24a[4].wave_tag = 8;
                    pal_24a[4].emissive_level = 14; // black stained glass
                    for (int f = 0; f < 6; ++f) pal_24a[5].face_sprites[f] = 1;
                    pal_24a[5].layer = METALITY_LAYER_SOLID;
                    pal_24a[5].is_opaque_full_cube = 1;
                    pal_24a[5].wave_tag = 5;
                    pal_24a[5].emissive_level = 12; // uniformly self-lit interior wall behind glass
                    pal_24a[5].alpha = 255;
                    for (int cz_i = -2; cz_i <= -1; ++cz_i) {
                        for (int cx_i = -1; cx_i <= 0; ++cx_i) {
                            std::vector<uint16_t> b(METALITY_PADDED_VOLUME, 0u);
                            for (int pz = 1; pz <= 16; ++pz) {
                                const int wz = cz_i * 16 + (pz - 1);
                                for (int px = 1; px <= 16; ++px) {
                                    const int wx = cx_i * 16 + (px - 1);
                                    for (int py = 1; py <= 16; ++py) {
                                        const int wy = 64 + (py - 1);
                                        if (wz == -28 && wx >= -8 && wx <= 8 && wy >= 64 && wy <= 77) {
                                            b[pad_idx(px, py, pz)] = 4u; // vertical black glass facade
                                        }
                                        if ((wz == -31 || wz == -32) && wx >= -9 && wx <= 9 && wy >= 64 && wy <= 78) {
                                            b[pad_idx(px, py, pz)] = 5u; // self-lit interior wall behind glass
                                        }
                                        if (wx >= 2 && wx <= 7 && wz >= -24 && wz <= -20 && wy >= 64 && wy <= 78) {
                                            b[pad_idx(px, py, pz)] = 1u; // diagonal shadow-casting tower
                                        }
                                    }
                                }
                            }
                            MetalityChunkSectionInput in_b{};
                            in_b.block_material_ids = b.data();
                            in_b.packed_light = light.data();
                            in_b.biome_tint_rgb = tint.data();
                            in_b.palette_table = pal_24a.data();
                            in_b.palette_size = static_cast<uint32_t>(pal_24a.size());
                            in_b.enable_greedy_merge = 1;
                            REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout_20), "X24a1 meshing failed");
                            REQUIRE(metality_rt_scene_update_section_v2(
                                        ctx, scene_24a1, cx_i, 4, cz_i,
                                        q_s20.data(), mout_20.solid_quad_count,
                                        q_c20.data(), mout_20.cutout_quad_count,
                                        q_t20.data(), mout_20.translucent_quad_count),
                                    "X24a1 update failed");
                        }
                    }
                    for (int hcz = -3; hcz <= 3; ++hcz) {
                        for (int hcx = -3; hcx <= 3; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_24a1, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx24a1 = -2.0f, cy24a1 = 68.0f, cz24a1 = 2.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_24a1, cx24a1, cy24a1, cz24a1), "X24a1 TLAS failed");

                    float vr_24a1[16]{}, ivr_24a1[16]{};
                    make_yaw_pitch_24(4.0f * (3.14159265f / 180.0f), 6.0f * (3.14159265f / 180.0f), vr_24a1, ivr_24a1);
                    const TestAabbBox red_interior{-9.0f, 63.0f, -33.0f, 9.0f, 78.0f, -31.0f, 0.90f, 0.22f, 0.18f, 1};
                    const size_t n_px = static_cast<size_t>(w20) * h20;
                    std::vector<uint16_t> col_a1(n_px * 4u);
                    std::vector<float> dep_a1(n_px), tr_dep_a1(n_px);
                    std::vector<uint8_t> tr_rgba_a1(n_px * 4u, 0u);
                    std::vector<int8_t> zone_a1(n_px, 0); // -1 = tower-shadowed glass, +1 = sunlit glass
                    const float z_near = 0.05f;
                    const uint16_t one_h = encode_fp16(1.0f);
                    for (uint32_t py = 0; py < h20; ++py) {
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                        for (uint32_t px = 0; px < w20; ++px) {
                            const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                            const float wx_dir = ivr_24a1[0] * dx + ivr_24a1[4] * dy - ivr_24a1[8];
                            const float wy_dir = ivr_24a1[1] * dx + ivr_24a1[5] * dy - ivr_24a1[9];
                            const float wz_dir = ivr_24a1[2] * dx + ivr_24a1[6] * dy - ivr_24a1[10];
                            float best_t = 1e9f;
                            float tmin = z_near, tmax = best_t;
                            auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir, t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0); tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            bool hit_in = slab(cx24a1, wx_dir, red_interior.x0, red_interior.x1)
                                       && slab(cy24a1, wy_dir, red_interior.y0, red_interior.y1)
                                       && slab(cz24a1, wz_dir, red_interior.z0, red_interior.z1);
                            if (hit_in) best_t = tmin;
                            const size_t pidx = static_cast<size_t>(py) * w20 + px;
                            const float o_depth = hit_in ? (z_near / best_t) : 0.0f;
                            dep_a1[pidx] = o_depth;
                            tr_dep_a1[pidx] = o_depth;
                            if (hit_in) {
                                col_a1[pidx * 4u + 0u] = encode_fp16(red_interior.r);
                                col_a1[pidx * 4u + 1u] = encode_fp16(red_interior.g);
                                col_a1[pidx * 4u + 2u] = encode_fp16(red_interior.b);
                                col_a1[pidx * 4u + 3u] = one_h;
                            } else {
                                col_a1[pidx * 4u + 0u] = encode_fp16(0.24f);
                                col_a1[pidx * 4u + 1u] = encode_fp16(0.46f);
                                col_a1[pidx * 4u + 2u] = encode_fp16(0.88f);
                                col_a1[pidx * 4u + 3u] = one_h;
                            }
                            if (wz_dir < -1e-5f) {
                                const float tg = (-28.0f - cz24a1) / wz_dir;
                                if (tg > 0.2f && tg < best_t - 1e-4f) {
                                    const float wx = cx24a1 + wx_dir * tg;
                                    const float wy = cy24a1 + wy_dir * tg;
                                    if (wx >= -8.0f && wx <= 9.0f && wy >= 64.0f && wy <= 78.0f) {
                                        tr_dep_a1[pidx] = z_near / tg;
                                        const uint8_t a8 = 132u;
                                        tr_rgba_a1[pidx * 4u + 0u] = static_cast<uint8_t>((26u * a8 + 127u) / 255u);
                                        tr_rgba_a1[pidx * 4u + 1u] = static_cast<uint8_t>((26u * a8 + 127u) / 255u);
                                        tr_rgba_a1[pidx * 4u + 2u] = static_cast<uint8_t>((31u * a8 + 127u) / 255u);
                                        tr_rgba_a1[pidx * 4u + 3u] = a8;
                                        // Sun (0.55, 0.78, 0.58) from +X,+Y,+Z casts tower (x=2..7, y=64..78, z=-24..-20) shadow onto (-X,-Y) diagonal
                                        if (wx >= -3.0f && wx <= -0.2f && wy >= 65.0f && wy <= 68.5f) {
                                            zone_a1[pidx] = -1;
                                        } else if (wx >= -5.5f && wx <= -2.5f && wy >= 72.5f && wy <= 75.5f) {
                                            zone_a1[pidx] = 1;
                                        }
                                    }
                                }
                            }
                        }
                    }

                    const char* pnames[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks[pi], scene_24a1, cx24a1, cy24a1, cz24a1, vr_24a1, ivr_24a1, col_a1, dep_a1, tr_rgba_a1, tr_dep_a1, 1, false, 0.58f);
                        run_x22_frame(pks[pi], scene_24a1, cx24a1, cy24a1, cz24a1, vr_24a1, ivr_24a1, col_a1, dep_a1, tr_rgba_a1, tr_dep_a1, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double sr = 0.0, sb = 0.0, hr = 0.0, hb = 0.0;
                        uint32_t sn = 0u, hn = 0u;
                        for (size_t idx = 0; idx < n_px; ++idx) {
                            if (zone_a1[idx] == 0) continue;
                            const float r = decode_fp16(p16[idx * 4u + 0u]);
                            const float b = decode_fp16(p16[idx * 4u + 2u]);
                            REQUIRE(std::isfinite(r) && std::isfinite(b), "X24a1 NaN/Inf");
                            if (zone_a1[idx] == 1) { sr += r; sb += b; ++sn; }
                            else { hr += r; hb += b; ++hn; }
                        }
                        const float sun_r = sn ? static_cast<float>(sr / sn) : 0.0f;
                        const float sun_b = sn ? static_cast<float>(sb / sn) : 0.0f;
                        const float shd_r = hn ? static_cast<float>(hr / hn) : 0.0f;
                        const float shd_b = hn ? static_cast<float>(hb / hn) : 0.0f;
                        const float b_diff = std::fabs(sun_b - shd_b);
                        const float rb_diff = std::fabs((sun_r - sun_b) - (shd_r - shd_b));
                        std::printf("[Test X24a1 BlackGlassShadow %-6s] SunRB=(%.3f,%.3f n=%u) vs ShdRB=(%.3f,%.3f n=%u) | dB=%.4f dRB=%.4f\n",
                                    pnames[pi], sun_r, sun_b, sn, shd_r, shd_b, hn, b_diff, rb_diff);
                        REQUIRE(sn >= 40u && hn >= 40u && b_diff < 0.045f && rb_diff < 0.045f,
                                "Far black stained glass must not produce a diagonal sky-reflection split across shadow edges");
                    }
                    metality_rt_scene_destroy(scene_24a1);
                }

                // X24a Part 2: Unloaded voxel-ring stained glass (~30m) must still reflect instead of popping ("waxing")
                {
                    MetalityRtSceneHandle scene_24a2 = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_24a2 != nullptr, "Failed to create X24a2 scene");
                    // Only populate floor far from the glass facade at wx=24 so the facade's own chunk has voxelGrid == 0 (unloaded Pass C ring)
                    std::vector<uint16_t> b_empty_floor(METALITY_PADDED_VOLUME, 0u);
                    for (int pz = 1; pz <= 16; ++pz) {
                        for (int px = 1; px <= 16; ++px) b_empty_floor[pad_idx(px, 1, pz)] = 1u;
                    }
                    MetalityChunkSectionInput in_24a2{};
                    in_24a2.block_material_ids = b_empty_floor.data();
                    in_24a2.packed_light = light.data();
                    in_24a2.biome_tint_rgb = tint.data();
                    in_24a2.palette_table = pal_20.data();
                    in_24a2.palette_size = static_cast<uint32_t>(pal_20.size());
                    in_24a2.enable_greedy_merge = 1;
                    REQUIRE(metality_mesh_chunk_section_neon(&in_24a2, &mout_20), "X24a2 meshing failed");
                    REQUIRE(metality_rt_scene_update_section_v2(
                                ctx, scene_24a2, 0, 4, 0,
                                q_s20.data(), mout_20.solid_quad_count,
                                q_c20.data(), mout_20.cutout_quad_count,
                                q_t20.data(), mout_20.translucent_quad_count),
                            "X24a2 update failed");
                    for (int hcz = -3; hcz <= 3; ++hcz) {
                        for (int hcx = -3; hcx <= 3; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_24a2, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx24a2 = 0.0f, cy24a2 = 68.0f, cz24a2 = 0.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_24a2, cx24a2, cy24a2, cz24a2), "X24a2 TLAS failed");

                    float vr_24a2[16]{}, ivr_24a2[16]{};
                    make_yaw_pitch_24(48.0f * (3.14159265f / 180.0f), 10.0f * (3.14159265f / 180.0f), vr_24a2, ivr_24a2);
                    const TestAabbBox red_wall_a2{-6.0f, 60.0f, -35.0f, 20.0f, 74.5f, -33.0f, 0.96f, 0.14f, 0.06f, 1};
                    const size_t n_px = static_cast<size_t>(w20) * h20;
                    std::vector<uint16_t> col_a2(n_px * 4u);
                    std::vector<float> dep_a2(n_px), tr_dep_a2(n_px);
                    std::vector<uint8_t> tr_rgba_a2(n_px * 4u, 0u);
                    std::vector<int8_t> zone_a2(n_px, 0); // 1 = reflects crimson wall, 2 = reflects sky
                    const float z_near = 0.05f;
                    const uint16_t one_h = encode_fp16(1.0f);
                    for (uint32_t py = 0; py < h20; ++py) {
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                        for (uint32_t px = 0; px < w20; ++px) {
                            const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                            const float wx_dir = ivr_24a2[0] * dx + ivr_24a2[4] * dy - ivr_24a2[8];
                            const float wy_dir = ivr_24a2[1] * dx + ivr_24a2[5] * dy - ivr_24a2[9];
                            const float wz_dir = ivr_24a2[2] * dx + ivr_24a2[6] * dy - ivr_24a2[10];
                            float best_t = 1e9f;
                            float tmin = z_near, tmax = best_t;
                            auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir, t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0); tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            bool hit_rw = slab(cx24a2, wx_dir, red_wall_a2.x0, red_wall_a2.x1)
                                       && slab(cy24a2, wy_dir, red_wall_a2.y0, red_wall_a2.y1)
                                       && slab(cz24a2, wz_dir, red_wall_a2.z0, red_wall_a2.z1);
                            if (hit_rw) best_t = tmin;
                            const size_t pidx = static_cast<size_t>(py) * w20 + px;
                            const float o_depth = hit_rw ? (z_near / best_t) : 0.0f;
                            dep_a2[pidx] = o_depth;
                            tr_dep_a2[pidx] = o_depth;
                            if (hit_rw) {
                                col_a2[pidx * 4u + 0u] = encode_fp16(red_wall_a2.r);
                                col_a2[pidx * 4u + 1u] = encode_fp16(red_wall_a2.g);
                                col_a2[pidx * 4u + 2u] = encode_fp16(red_wall_a2.b);
                                col_a2[pidx * 4u + 3u] = one_h;
                            } else {
                                col_a2[pidx * 4u + 0u] = encode_fp16(0.24f);
                                col_a2[pidx * 4u + 1u] = encode_fp16(0.46f);
                                col_a2[pidx * 4u + 2u] = encode_fp16(0.88f);
                                col_a2[pidx * 4u + 3u] = one_h;
                            }
                            if (wx_dir > 1e-5f) {
                                const float tg = (22.0f - cx24a2) / wx_dir;
                                if (tg > 0.2f && tg < best_t - 1e-4f) {
                                    const float hy = cy24a2 + wy_dir * tg;
                                    const float hz = cz24a2 + wz_dir * tg;
                                    if (hy >= 64.0f && hy <= 78.0f && hz >= -29.0f && hz <= -15.0f) {
                                        tr_dep_a2[pidx] = z_near / tg;
                                        const uint8_t a8 = 84u;
                                        tr_rgba_a2[pidx * 4u + 0u] = static_cast<uint8_t>((210u * a8 + 127u) / 255u);
                                        tr_rgba_a2[pidx * 4u + 1u] = static_cast<uint8_t>((216u * a8 + 127u) / 255u);
                                        tr_rgba_a2[pidx * 4u + 2u] = static_cast<uint8_t>((228u * a8 + 127u) / 255u);
                                        tr_rgba_a2[pidx * 4u + 3u] = a8;
                                        if (hz >= -27.5f && hz <= -17.5f) {
                                            if (hy >= 65.0f && hy <= 70.0f) zone_a2[pidx] = 1;
                                            else if (hy >= 75.5f && hy <= 77.2f) zone_a2[pidx] = 2;
                                        }
                                    }
                                }
                            }
                        }
                    }

                    const char* pnames[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks[pi], scene_24a2, cx24a2, cy24a2, cz24a2, vr_24a2, ivr_24a2, col_a2, dep_a2, tr_rgba_a2, tr_dep_a2, 1, false, 0.58f);
                        run_x22_frame(pks[pi], scene_24a2, cx24a2, cy24a2, cz24a2, vr_24a2, ivr_24a2, col_a2, dep_a2, tr_rgba_a2, tr_dep_a2, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double red_sum = 0.0, sky_sum = 0.0;
                        uint32_t red_n = 0u, sky_n = 0u;
                        for (size_t idx = 0; idx < n_px; ++idx) {
                            if (zone_a2[idx] == 0) continue;
                            const float r = decode_fp16(p16[idx * 4u + 0u]);
                            const float b = decode_fp16(p16[idx * 4u + 2u]);
                            REQUIRE(std::isfinite(r) && std::isfinite(b), "X24a2 NaN/Inf");
                            if (zone_a2[idx] == 1) { red_sum += (r - b); ++red_n; }
                            else { sky_sum += (r - b); ++sky_n; }
                        }
                        const float red_drb = red_n ? static_cast<float>(red_sum / red_n) : 0.0f;
                        const float sky_drb = sky_n ? static_cast<float>(sky_sum / sky_n) : 0.0f;
                        std::printf("[Test X24a2 UnloadedGlass %-6s] RedRefl(dRB=%.4f n=%u) vs SkyRefl(dRB=%.4f n=%u)\n",
                                    pnames[pi], red_drb, red_n, sky_drb, sky_n);
                        REQUIRE(red_n >= 80u && sky_n >= 40u && red_drb > sky_drb + 0.025f,
                                "Far glass outside streamed Pass-C voxel sections must still reflect without waxed pop-in");
                    }
                    metality_rt_scene_destroy(scene_24a2);
                }

                // X24b: Glass Floor Over Open Sky (Zero Shadow Blotch + Left-Border Pillar + 1x1x1 Parkour + Occluder Re-Entry)
                {
                    MetalityRtSceneHandle scene_24b = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_24b != nullptr, "Failed to create X24b scene");
                    std::vector<MetalityBlockMaterialEntry> pal_24b = pal_20;
                    pal_24b[4].wave_tag = 8;
                    pal_24b[4].emissive_level = 13; // neutral white/light-gray stained glass
                    for (int cz_i = 0; cz_i <= 1; ++cz_i) {
                        for (int cx_i = -1; cx_i <= 1; ++cx_i) {
                            std::vector<uint16_t> b(METALITY_PADDED_VOLUME, 0u);
                            for (int pz = 1; pz <= 16; ++pz) {
                                const int wz = cz_i * 16 + (pz - 1);
                                for (int px = 1; px <= 16; ++px) {
                                    const int wx = cx_i * 16 + (px - 1);
                                    if (wz >= 0 && wz <= 14 && wx >= -10 && wx <= 16) {
                                        b[pad_idx(px, 2, pz)] = 4u; // glass wy=65 (top y=66.0) over open sky (no stone beneath!)
                                    }
                                    // Overhead shadow caster (above wx=6..10, wz=7..10, wy=72..74) casting sun shadow onto open glass floor
                                    if (cx_i == 0 && cz_i == 0 && wx >= 6 && wx <= 10 && wz >= 7 && wz <= 10) {
                                        for (int py = 9; py <= 11; ++py) b[pad_idx(px, py, pz)] = 1u;
                                    }
                                }
                            }
                            MetalityChunkSectionInput in_b{};
                            in_b.block_material_ids = b.data();
                            in_b.packed_light = light.data();
                            in_b.biome_tint_rgb = tint.data();
                            in_b.palette_table = pal_24b.data();
                            in_b.palette_size = static_cast<uint32_t>(pal_24b.size());
                            in_b.enable_greedy_merge = 1;
                            REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout_20), "X24b meshing failed");
                            REQUIRE(metality_rt_scene_update_section_v2(
                                        ctx, scene_24b, cx_i, 4, cz_i,
                                        q_s20.data(), mout_20.solid_quad_count,
                                        q_c20.data(), mout_20.cutout_quad_count,
                                        q_t20.data(), mout_20.translucent_quad_count),
                                    "X24b update failed");
                        }
                    }
                    std::array<uint16_t, 256> hmap_24b{};
                    hmap_24b.fill(0u);
                    for (int lz = 7; lz <= 10; ++lz) {
                        for (int lx = 6; lx <= 10; ++lx) {
                            hmap_24b[static_cast<size_t>(lz) * 16u + static_cast<size_t>(lx)] = static_cast<uint16_t>(74 + 1024);
                        }
                    }
                    for (int hcz = -3; hcz <= 3; ++hcz) {
                        for (int hcx = -3; hcx <= 3; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_24b, hcx, hcz, (hcx == 0 && hcz == 0) ? hmap_24b.data() : hmap_20.data());
                        }
                    }
                    const float cx24b = 8.0f, cy24b = 68.2f, cz24b = 14.5f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_24b, cx24b, cy24b, cz24b), "X24b TLAS failed");

                    const std::vector<TestAabbBox> oboxes_24b = {
                        {-6.2f, 66.0f,  0.5f, -4.6f, 76.0f,  2.0f, 0.96f, 0.22f, 0.08f, 1}, // left-border pillar near uv.x ~ 0.05
                        { 9.5f, 70.0f,  0.5f, 10.5f, 71.0f,  1.5f, 0.96f, 0.24f, 0.06f, 2}, // floating 1x1x1 parkour block
                        { 6.0f, 66.0f,  3.2f, 10.0f, 67.3f,  4.0f, 0.26f, 0.28f, 0.32f, 3}, // foreground curb ledge
                        { 7.2f, 66.0f, -1.6f,  8.8f, 74.5f, -0.4f, 0.96f, 0.22f, 0.08f, 4}, // taller warm pillar behind curb
                    };
                    std::vector<uint16_t> col_b;
                    std::vector<float> dep_b, tr_dep_b;
                    std::vector<uint8_t> tr_rgba_b, roi_b;
                    float vr_24b[16]{}, ivr_24b[16]{};
                    rasterize_x22_scene(-14.0f * (3.14159265f / 180.0f), cx24b, cy24b, cz24b, oboxes_24b,
                                        66.0f, -9.0f, 15.0f, 0.2f, 13.5f,
                                        174u, 174u, 178u, 96u,
                                        col_b, dep_b, tr_rgba_b, tr_dep_b, roi_b, vr_24b, ivr_24b);

                    const char* pnames[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks[pi], scene_24b, cx24b, cy24b, cz24b, vr_24b, ivr_24b, col_b, dep_b, tr_rgba_b, tr_dep_b, 1, false, 0.58f);
                        run_x22_frame(pks[pi], scene_24b, cx24b, cy24b, cz24b, vr_24b, ivr_24b, col_b, dep_b, tr_rgba_b, tr_dep_b, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double shd_l = 0.0, sun_l = 0.0, border_rb = 0.0, park_rb = 0.0, bgpil_rb = 0.0, sky_rb = 0.0;
                        uint32_t shd_n = 0u, sun_n = 0u, border_n = 0u, park_n = 0u, bgpil_n = 0u, sky_n = 0u;
                        for (uint32_t py = 2u; py + 2u < h20; ++py) {
                            const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                            for (uint32_t px = 2u; px + 2u < w20; ++px) {
                                const size_t idx = static_cast<size_t>(py) * w20 + px;
                                if (roi_b[idx] == 0u) continue;
                                const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                                const float wx_dir = ivr_24b[0] * dx + ivr_24b[4] * dy - ivr_24b[8];
                                const float wy_dir = ivr_24b[1] * dx + ivr_24b[5] * dy - ivr_24b[9];
                                const float wz_dir = ivr_24b[2] * dx + ivr_24b[6] * dy - ivr_24b[10];
                                if (wy_dir >= -1e-4f) continue;
                                const float tg = (66.0f - cy24b) / wy_dir;
                                const float gx = cx24b + wx_dir * tg;
                                const float gz = cz24b + wz_dir * tg;
                                const float r = decode_fp16(p16[idx * 4u + 0u]);
                                const float g = decode_fp16(p16[idx * 4u + 1u]);
                                const float b = decode_fp16(p16[idx * 4u + 2u]);
                                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                                REQUIRE(std::isfinite(lum), "X24b NaN/Inf");

                                // Mirror point along reflected ray for parkour & bg pillar checks
                                const float rx_d = wx_dir, ry_d = -wy_dir, rz_d = wz_dir;
                                const float t_bord = (1.25f - gz) / std::min(rz_d, -1e-4f);
                                const float bx_at_bord = gx + rx_d * t_bord;
                                const float by_at_bord = 66.0f + ry_d * t_bord;
                                const float t_park = (1.0f - gz) / std::min(rz_d, -1e-4f);
                                const float px_at_park = gx + rx_d * t_park;
                                const float py_at_park = 66.0f + ry_d * t_park;
                                const float t_bg = (-1.0f - gz) / std::min(rz_d, -1e-4f);
                                const float px_at_bg = gx + rx_d * t_bg;
                                const float py_at_bg = 66.0f + ry_d * t_bg;

                                if (gx >= 5.2f && gx <= 7.8f && gz >= 4.2f && gz <= 6.2f) {
                                    shd_l += lum; ++shd_n; // directly under overhead block sun shadow over open sky
                                } else if (gx >= 1.2f && gx <= 3.6f && gz >= 4.2f && gz <= 6.2f) {
                                    sun_l += lum; ++sun_n; // adjacent sunlit open-sky glass floor
                                }
                                if (bx_at_bord >= -5.9f && bx_at_bord <= -4.9f && by_at_bord >= 66.5f && by_at_bord <= 74.0f) {
                                    border_rb += (r - b); ++border_n;
                                } else if (px_at_park >= 9.6f && px_at_park <= 10.4f && py_at_park >= 70.1f && py_at_park <= 70.9f) {
                                    park_rb += (r - b); ++park_n;
                                } else if (px_at_bg >= 7.5f && px_at_bg <= 8.5f && py_at_bg >= 68.8f && py_at_bg <= 73.5f) {
                                    bgpil_rb += (r - b); ++bgpil_n;
                                } else if (gx >= 11.5f && gx <= 13.8f && gz >= 2.0f && gz <= 6.5f) {
                                    sky_rb += (r - b); ++sky_n;
                                }
                            }
                        }
                        const float shd_avg = shd_n ? static_cast<float>(shd_l / shd_n) : 0.0f;
                        const float sun_avg = sun_n ? static_cast<float>(sun_l / sun_n) : 1.0f;
                        const float shd_ratio = shd_avg / std::max(sun_avg, 1e-4f);
                        const float bord_drb = border_n ? static_cast<float>(border_rb / border_n) : 0.0f;
                        const float park_drb = park_n ? static_cast<float>(park_rb / park_n) : 0.0f;
                        const float bg_drb = bgpil_n ? static_cast<float>(bgpil_rb / bgpil_n) : 0.0f;
                        const float sky_drb = sky_n ? static_cast<float>(sky_rb / sky_n) : 0.0f;
                        std::printf("[Test X24b FloorOpenSky %-6s] Shd/Sun=%.2f(%.3f/%.3f n=%u/%u) | BorderPillar(dRB=%.4f n=%u) Parkour1m(dRB=%.4f n=%u) BgBehindCurb(dRB=%.4f n=%u) vs Sky(dRB=%.4f n=%u)\n",
                                    pnames[pi], shd_ratio, shd_avg, sun_avg, shd_n, sun_n,
                                    bord_drb, border_n, park_drb, park_n, bg_drb, bgpil_n, sky_drb, sky_n);
                        REQUIRE(shd_n >= 40u && sun_n >= 40u && shd_ratio > 0.80f,
                                "Neutral glass floor over open sky must NOT stamp dark shadow blotches onto sky reflections");
                        REQUIRE(border_n >= 20u && park_n >= 16u && bgpil_n >= 30u && sky_n >= 60u,
                                "X24b reflection ROIs too small");
                        REQUIRE(bord_drb > sky_drb + 0.020f,
                                "Left screen-border pillar reflection must remain visible instead of being wiped by edgeFade");
                        REQUIRE(park_drb > sky_drb + 0.020f,
                                "Floating 1x1x1 parkour block must remain visible in glass floor SSR");
                        REQUIRE(bg_drb > sky_drb + 0.020f,
                                "Background pillar above foreground curb must reflect cleanly without foreground lockup");
                    }
                    metality_rt_scene_destroy(scene_24b);
                }

                // =================================================================
                // Test X25: 44m Glass Point-Light Continuity, Anti-Stipple SSR & 42m Parkour SSR
                // =================================================================
                {
                    // X25a: Angled shadowed stained-glass wall straddling dist=41.5m..46.5m + vertical SSR anti-stipple
                    MetalityRtSceneHandle scene_25a = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_25a != nullptr, "Failed to create X25a scene");
                    std::vector<MetalityBlockMaterialEntry> pal_25a = pal_20;
                    pal_25a.resize(5);
                    pal_25a[4].wave_tag = 8;
                    pal_25a[4].emissive_level = 2; // red stained glass
                    for (int cz_i = -4; cz_i <= 0; ++cz_i) {
                        for (int cx_i = -1; cx_i <= 1; ++cx_i) {
                            std::vector<uint16_t> b(METALITY_PADDED_VOLUME, 0u);
                            for (int pz = 1; pz <= 16; ++pz) {
                                const int wz = cz_i * 16 + (pz - 1);
                                for (int px = 1; px <= 16; ++px) {
                                    const int wx = cx_i * 16 + (px - 1);
                                    const int wall_z = static_cast<int>(std::round(-44.0f - 0.55f * static_cast<float>(wx)));
                                    for (int py = 1; py <= 16; ++py) {
                                        const int wy = 64 + (py - 1);
                                        if (wx >= -9 && wx <= 9 && wy >= 64 && wy <= 73 && wz == wall_z) {
                                            b[pad_idx(px, py, pz)] = 4u;
                                        }
                                        if (wx >= -12 && wx <= 12 && wy == 76 && wz >= -52 && wz <= -36) {
                                            b[pad_idx(px, py, pz)] = 1u; // opaque roof shading the glass wall
                                        }
                                    }
                                }
                            }
                            MetalityChunkSectionInput in_b{};
                            in_b.block_material_ids = b.data();
                            in_b.packed_light = light.data();
                            in_b.biome_tint_rgb = tint.data();
                            in_b.palette_table = pal_25a.data();
                            in_b.palette_size = static_cast<uint32_t>(pal_25a.size());
                            in_b.enable_greedy_merge = 1;
                            REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout_20), "X25a meshing failed");
                            REQUIRE(metality_rt_scene_update_section_v2(
                                        ctx, scene_25a, cx_i, 4, cz_i,
                                        q_s20.data(), mout_20.solid_quad_count,
                                        q_c20.data(), mout_20.cutout_quad_count,
                                        q_t20.data(), mout_20.translucent_quad_count),
                                    "X25a update failed");
                        }
                    }
                    std::array<uint16_t, 256> hmap_25a{};
                    hmap_25a.fill(static_cast<uint16_t>(77 + 1024));
                    for (int hcz = -4; hcz <= 2; ++hcz) {
                        for (int hcx = -3; hcx <= 3; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_25a, hcx, hcz, (hcz <= -2 && std::abs(hcx) <= 1) ? hmap_25a.data() : hmap_20.data());
                        }
                    }
                    // Symmetric pair of point lights sitting ~3m in front of the angled wall at both sides of dist=44m
                    const float lights_25a[16] = {
                        -3.5f, 68.5f, -39.0f, 40.0f, 1.0f, 0.72f, 0.25f, 0.6f,
                         3.5f, 68.5f, -43.0f, 40.0f, 1.0f, 0.72f, 0.25f, 0.6f
                    };
                    metality_rt_scene_set_dynamic_lights(scene_25a, lights_25a, 2u);
                    const float cx25a = 0.0f, cy25a = 68.5f, cz25a = 0.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_25a, cx25a, cy25a, cz25a), "X25a TLAS failed");

                    float vr_25a[16]{}, ivr_25a[16]{};
                    make_yaw_pitch_24(0.0f, 0.0f, vr_25a, ivr_25a);
                    const size_t n_px = static_cast<size_t>(w20) * h20;
                    std::vector<uint16_t> col_25a(n_px * 4u);
                    std::vector<float> dep_25a(n_px), tr_dep_25a(n_px);
                    std::vector<uint8_t> tr_rgba_25a(n_px * 4u, 0u);
                    std::vector<int8_t> zone_25a(n_px, 0); // -1 = dist [42.0,43.5], +1 = dist [44.5,46.0]
                    const float z_near = 0.05f;
                    const uint16_t one_h = encode_fp16(1.0f);
                    for (uint32_t py = 0; py < h20; ++py) {
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                        for (uint32_t px = 0; px < w20; ++px) {
                            const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                            const float wx_dir = dx;
                            const float wy_dir = dy;
                            const float wz_dir = -1.0f;
                            const size_t pidx = static_cast<size_t>(py) * w20 + px;
                            // Dark opaque wall behind at wz = -51.0f
                            const float tb = (-51.0f - cz25a) / wz_dir;
                            dep_25a[pidx] = z_near / tb;
                            tr_dep_25a[pidx] = dep_25a[pidx];
                            col_25a[pidx * 4u + 0u] = encode_fp16(0.06f);
                            col_25a[pidx * 4u + 1u] = encode_fp16(0.06f);
                            col_25a[pidx * 4u + 2u] = encode_fp16(0.07f);
                            col_25a[pidx * 4u + 3u] = one_h;
                            // Angled vertical glass plane: z = -44.0 - 0.55 * x  =>  t * (wz_dir + 0.55 * wx_dir) = -44.0
                            const float denom = wz_dir + 0.55f * wx_dir;
                            if (denom < -1e-4f) {
                                const float tg = -44.0f / denom;
                                if (tg > 5.0f && tg < tb - 0.1f) {
                                    const float wx = cx25a + wx_dir * tg;
                                    const float wy = cy25a + wy_dir * tg;
                                    const float wz = cz25a + wz_dir * tg;
                                    const float dist3d = std::sqrt(wx * wx + (wy - cy25a) * (wy - cy25a) + wz * wz);
                                    if (wx >= -8.0f && wx <= 8.0f && wy >= 65.5f && wy <= 72.0f) {
                                        tr_dep_25a[pidx] = z_near / tg;
                                        const uint8_t a8 = 160u;
                                        tr_rgba_25a[pidx * 4u + 0u] = static_cast<uint8_t>((210u * a8 + 127u) / 255u);
                                        tr_rgba_25a[pidx * 4u + 1u] = static_cast<uint8_t>((46u * a8 + 127u) / 255u);
                                        tr_rgba_25a[pidx * 4u + 2u] = static_cast<uint8_t>((46u * a8 + 127u) / 255u);
                                        tr_rgba_25a[pidx * 4u + 3u] = a8;
                                        if (wy >= 66.8f && wy <= 70.5f) {
                                            if (dist3d >= 41.8f && dist3d <= 43.4f) zone_25a[pidx] = -1;
                                            else if (dist3d >= 44.6f && dist3d <= 46.2f) zone_25a[pidx] = 1;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    const char* pnames25[2] = {"Dusk", "Zenith"};
                    MetalityPackHandle pks25[2] = {pack_dusk, pack_zenith};
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks25[pi], scene_25a, cx25a, cy25a, cz25a, vr_25a, ivr_25a, col_25a, dep_25a, tr_rgba_25a, tr_dep_25a, 1, false, 0.58f);
                        run_x22_frame(pks25[pi], scene_25a, cx25a, cy25a, cz25a, vr_25a, ivr_25a, col_25a, dep_25a, tr_rgba_25a, tr_dep_25a, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double near_l = 0.0, far_l = 0.0;
                        uint32_t near_n = 0u, far_n = 0u;
                        for (size_t idx = 0; idx < n_px; ++idx) {
                            if (zone_25a[idx] == 0) continue;
                            const float r = decode_fp16(p16[idx * 4u + 0u]);
                            const float g = decode_fp16(p16[idx * 4u + 1u]);
                            const float b = decode_fp16(p16[idx * 4u + 2u]);
                            const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                            REQUIRE(std::isfinite(lum), "X25a NaN/Inf");
                            if (zone_25a[idx] == -1) { near_l += lum; ++near_n; }
                            else { far_l += lum; ++far_n; }
                        }
                        const float n_avg = near_n ? static_cast<float>(near_l / near_n) : 0.0f;
                        const float f_avg = far_n ? static_cast<float>(far_l / far_n) : 0.0f;
                        const float ratio = f_avg / std::max(n_avg, 1e-4f);
                        std::printf("[Test X25a PtLight44m %-6s] Near42m=%.4f(n=%u) Far45m=%.4f(n=%u) ratio=%.3f\n",
                                    pnames25[pi], n_avg, near_n, f_avg, far_n, ratio);
                        REQUIRE(near_n >= 40u && far_n >= 40u, "X25a ROIs too small");
                        REQUIRE(ratio >= 0.72f && ratio <= 1.38f,
                                "Stained glass point lighting must remain continuous across 44m without a sharp sphere cutoff");
                    }
                    metality_rt_scene_destroy(scene_25a);

                    // X25a2: Anti-stipple SSR check on vertical dark glass reflecting a bright 1.5m cyan strip at ~18m
                    MetalityRtSceneHandle scene_25a2 = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_25a2 != nullptr, "Failed to create X25a2 scene");
                    std::vector<MetalityBlockMaterialEntry> pal_25a2 = pal_20;
                    pal_25a2[4].wave_tag = 8;
                    pal_25a2[4].emissive_level = 14; // black stained glass
                    for (int cz_i = -2; cz_i <= 0; ++cz_i) {
                        for (int cx_i = -1; cx_i <= 0; ++cx_i) {
                            std::vector<uint16_t> b(METALITY_PADDED_VOLUME, 0u);
                            for (int pz = 1; pz <= 16; ++pz) {
                                const int wz = cz_i * 16 + (pz - 1);
                                for (int px = 1; px <= 16; ++px) {
                                    const int wx = cx_i * 16 + (px - 1);
                                    for (int py = 1; py <= 16; ++py) {
                                        const int wy = 64 + (py - 1);
                                        if (wz == -20 && wx >= -8 && wx <= 8 && wy >= 64 && wy <= 74) {
                                            b[pad_idx(px, py, pz)] = 4u;
                                        }
                                    }
                                }
                            }
                            MetalityChunkSectionInput in_b{};
                            in_b.block_material_ids = b.data();
                            in_b.packed_light = light.data();
                            in_b.biome_tint_rgb = tint.data();
                            in_b.palette_table = pal_25a2.data();
                            in_b.palette_size = static_cast<uint32_t>(pal_25a2.size());
                            in_b.enable_greedy_merge = 1;
                            REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout_20), "X25a2 meshing failed");
                            REQUIRE(metality_rt_scene_update_section_v2(
                                        ctx, scene_25a2, cx_i, 4, cz_i,
                                        q_s20.data(), mout_20.solid_quad_count,
                                        q_c20.data(), mout_20.cutout_quad_count,
                                        q_t20.data(), mout_20.translucent_quad_count),
                                    "X25a2 update failed");
                        }
                    }
                    for (int hcz = -3; hcz <= 2; ++hcz) {
                        for (int hcx = -2; hcx <= 2; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_25a2, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx25a2 = 0.0f, cy25a2 = 68.0f, cz25a2 = 2.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_25a2, cx25a2, cy25a2, cz25a2), "X25a2 TLAS failed");
                    float vr_25a2[16]{}, ivr_25a2[16]{};
                    make_yaw_pitch_24(0.0f, 3.0f * (3.14159265f / 180.0f), vr_25a2, ivr_25a2);
                    const TestAabbBox cyan_band{-10.0f, 68.6f, -3.5f, 10.0f, 70.6f, -2.0f, 0.15f, 0.92f, 1.00f, 1};
                    std::vector<uint16_t> col_25a2(n_px * 4u);
                    std::vector<float> dep_25a2(n_px), tr_dep_25a2(n_px);
                    std::vector<uint8_t> tr_rgba_25a2(n_px * 4u, 0u);
                    std::vector<uint8_t> roi_25a2(n_px, 0u);
                    for (uint32_t py = 0; py < h20; ++py) {
                        const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                        for (uint32_t px = 0; px < w20; ++px) {
                            const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                            const float wx_dir = ivr_25a2[0] * dx + ivr_25a2[4] * dy - ivr_25a2[8];
                            const float wy_dir = ivr_25a2[1] * dx + ivr_25a2[5] * dy - ivr_25a2[9];
                            const float wz_dir = ivr_25a2[2] * dx + ivr_25a2[6] * dy - ivr_25a2[10];
                            float best_t = 1e9f;
                            float tmin = z_near, tmax = best_t;
                            auto slab = [&](float orig, float dir, float bmin, float bmax) -> bool {
                                if (std::fabs(dir) < 1e-8f) return orig >= bmin && orig <= bmax;
                                float t0 = (bmin - orig) / dir, t1 = (bmax - orig) / dir;
                                if (t0 > t1) std::swap(t0, t1);
                                tmin = std::max(tmin, t0); tmax = std::min(tmax, t1);
                                return tmax >= tmin;
                            };
                            bool hit_b = slab(cx25a2, wx_dir, cyan_band.x0, cyan_band.x1)
                                      && slab(cy25a2, wy_dir, cyan_band.y0, cyan_band.y1)
                                      && slab(cz25a2, wz_dir, cyan_band.z0, cyan_band.z1);
                            if (hit_b) best_t = tmin;
                            const size_t pidx = static_cast<size_t>(py) * w20 + px;
                            const float o_depth = hit_b ? (z_near / best_t) : 0.0f;
                            dep_25a2[pidx] = o_depth;
                            tr_dep_25a2[pidx] = o_depth;
                            if (hit_b) {
                                col_25a2[pidx * 4u + 0u] = encode_fp16(cyan_band.r);
                                col_25a2[pidx * 4u + 1u] = encode_fp16(cyan_band.g);
                                col_25a2[pidx * 4u + 2u] = encode_fp16(cyan_band.b);
                                col_25a2[pidx * 4u + 3u] = one_h;
                            } else {
                                col_25a2[pidx * 4u + 0u] = encode_fp16(0.03f);
                                col_25a2[pidx * 4u + 1u] = encode_fp16(0.03f);
                                col_25a2[pidx * 4u + 2u] = encode_fp16(0.04f);
                                col_25a2[pidx * 4u + 3u] = one_h;
                            }
                            if (!hit_b && wz_dir < -1e-5f) {
                                const float tg = (-20.0f - cz25a2) / wz_dir;
                                if (tg > 1.0f) {
                                    const float gx = cx25a2 + wx_dir * tg;
                                    const float gy = cy25a2 + wy_dir * tg;
                                    if (gx >= -7.0f && gx <= 7.0f && gy >= 65.0f && gy <= 73.0f) {
                                        tr_dep_25a2[pidx] = z_near / tg;
                                        const uint8_t a8 = 128u;
                                        tr_rgba_25a2[pidx * 4u + 0u] = static_cast<uint8_t>((24u * a8 + 127u) / 255u);
                                        tr_rgba_25a2[pidx * 4u + 1u] = static_cast<uint8_t>((24u * a8 + 127u) / 255u);
                                        tr_rgba_25a2[pidx * 4u + 2u] = static_cast<uint8_t>((28u * a8 + 127u) / 255u);
                                        tr_rgba_25a2[pidx * 4u + 3u] = a8;
                                        // Reflected point on z = -3.0 from glass at z = -20.0
                                        const float t_refl = 17.0f / std::max(-wz_dir, 1e-4f);
                                        const float ry = gy + wy_dir * t_refl;
                                        const float rx = gx + wx_dir * t_refl;
                                        if (rx >= -7.0f && rx <= 7.0f && ry >= 69.0f && ry <= 70.2f) {
                                            roi_25a2[pidx] = 1u;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks25[pi], scene_25a2, cx25a2, cy25a2, cz25a2, vr_25a2, ivr_25a2, col_25a2, dep_25a2, tr_rgba_25a2, tr_dep_25a2, 1, false, 0.58f);
                        run_x22_frame(pks25[pi], scene_25a2, cx25a2, cy25a2, cz25a2, vr_25a2, ivr_25a2, col_25a2, dep_25a2, tr_rgba_25a2, tr_dep_25a2, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double adj_sum = 0.0, refl_b_sum = 0.0;
                        float max_adj = 0.0f;
                        uint32_t adj_n = 0u, refl_n = 0u;
                        for (uint32_t py = 2u; py + 2u < h20; ++py) {
                            for (uint32_t px = 2u; px + 2u < w20; ++px) {
                                const size_t idx = static_cast<size_t>(py) * w20 + px;
                                if (roi_25a2[idx] == 0u) continue;
                                const float lC = 0.2126f * decode_fp16(p16[idx * 4u + 0u])
                                               + 0.7152f * decode_fp16(p16[idx * 4u + 1u])
                                               + 0.0722f * decode_fp16(p16[idx * 4u + 2u]);
                                refl_b_sum += decode_fp16(p16[idx * 4u + 2u]);
                                ++refl_n;
                                const size_t idxR = idx + 1u;
                                if (roi_25a2[idxR] != 0u) {
                                    const float lR = 0.2126f * decode_fp16(p16[idxR * 4u + 0u])
                                                   + 0.7152f * decode_fp16(p16[idxR * 4u + 1u])
                                                   + 0.0722f * decode_fp16(p16[idxR * 4u + 2u]);
                                    const float step = std::fabs(lC - lR);
                                    adj_sum += step;
                                    max_adj = std::max(max_adj, step);
                                    ++adj_n;
                                }
                            }
                        }
                        const float avg_adj = adj_n ? static_cast<float>(adj_sum / adj_n) : 1.0f;
                        const float avg_b = refl_n ? static_cast<float>(refl_b_sum / refl_n) : 0.0f;
                        std::printf("[Test X25a2 AntiStipple %-6s] AvgAdjStep=%.4f MaxAdj=%.4f AvgBlue=%.4f (n=%u)\n",
                                    pnames25[pi], avg_adj, max_adj, avg_b, adj_n);
                        REQUIRE(adj_n >= 20u && avg_b > 0.08f, "X25a2 cyan SSR band must reflect clearly");
                        REQUIRE(avg_adj < 0.035f && max_adj < 0.12f,
                                "Vertical glass SSR band must stay smooth with zero 1x1 IGN checkerboard stippling");
                    }
                    metality_rt_scene_destroy(scene_25a2);

                    // X25b: Far-range 42m floating 1x1x1 parkour SSR + Dusk scaffolding (tag=14,sub=0) voxel fallback
                    MetalityRtSceneHandle scene_25b = metality_rt_scene_create(ctx, 16u, false);
                    REQUIRE(scene_25b != nullptr, "Failed to create X25b scene");
                    std::vector<MetalityBlockMaterialEntry> pal_25b = pal_20;
                    pal_25b.resize(6);
                    pal_25b[4].wave_tag = 8;
                    pal_25b[4].emissive_level = 13; // white stained glass floor
                    pal_25b[5] = pal_25b[1];
                    pal_25b[5].is_opaque_full_cube = 0;
                    pal_25b[5].wave_tag = 14;
                    pal_25b[5].emissive_level = 0;  // sub=0: scaffolding / iron_bars / fence
                    for (int cz_i = -1; cz_i <= 1; ++cz_i) {
                        std::vector<uint16_t> b(METALITY_PADDED_VOLUME, 0u);
                        for (int pz = 1; pz <= 16; ++pz) {
                            const int wz = cz_i * 16 + (pz - 1);
                            for (int px = 1; px <= 16; ++px) {
                                const int wx = px - 1;
                                if (wz >= -10 && wz <= 10 && wx >= -8 && wx <= 8) {
                                    b[pad_idx(px, 2, pz)] = 4u; // glass top at y=66
                                }
                                if (wz >= -10 && wz <= -6 && wx >= 1 && wx <= 5) {
                                    b[pad_idx(px, 9, pz)] = 5u; // overhead scaffolding canopy at y=72 (voxel-only)
                                }
                            }
                        }
                        MetalityChunkSectionInput in_b{};
                        in_b.block_material_ids = b.data();
                        in_b.packed_light = light.data();
                        in_b.biome_tint_rgb = tint.data();
                        in_b.palette_table = pal_25b.data();
                        in_b.palette_size = static_cast<uint32_t>(pal_25b.size());
                        in_b.enable_greedy_merge = 1;
                        REQUIRE(metality_mesh_chunk_section_neon(&in_b, &mout_20), "X25b meshing failed");
                        REQUIRE(metality_rt_scene_update_section_v2(
                                    ctx, scene_25b, 0, 4, cz_i,
                                    q_s20.data(), mout_20.solid_quad_count,
                                    q_c20.data(), mout_20.cutout_quad_count,
                                    q_t20.data(), mout_20.translucent_quad_count),
                                "X25b update failed");
                    }
                    for (int hcz = -3; hcz <= 3; ++hcz) {
                        for (int hcx = -2; hcx <= 2; ++hcx) {
                            metality_rt_scene_set_chunk_heightmap(scene_25b, hcx, hcz, hmap_20.data());
                        }
                    }
                    const float cx25b = 0.0f, cy25b = 68.5f, cz25b = 12.0f;
                    REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_25b, cx25b, cy25b, cz25b), "X25b TLAS failed");
                    // Purely screen-space red 1x1x1 parkour block at ~42m ray distance from glass reflection point (0,66,-2.74)
                    const std::vector<TestAabbBox> oboxes_25b = {
                        {-0.5f, 72.5f, -44.5f, 0.5f, 73.5f, -43.5f, 0.96f, 0.16f, 0.10f, 1},
                    };
                    std::vector<uint16_t> col_25b;
                    std::vector<float> dep_25b, tr_dep_25b;
                    std::vector<uint8_t> tr_rgba_25b, roi_25b;
                    float vr_25b[16]{}, ivr_25b[16]{};
                    rasterize_x22_scene(-4.0f * (3.14159265f / 180.0f), cx25b, cy25b, cz25b, oboxes_25b,
                                        66.0f, -8.0f, 8.0f, -12.0f, 10.0f,
                                        174u, 174u, 178u, 96u,
                                        col_25b, dep_25b, tr_rgba_25b, tr_dep_25b, roi_25b, vr_25b, ivr_25b);
                    for (int pi = 0; pi < 2; ++pi) {
                        run_x22_frame(pks25[pi], scene_25b, cx25b, cy25b, cz25b, vr_25b, ivr_25b, col_25b, dep_25b, tr_rgba_25b, tr_dep_25b, 1, false, 0.58f);
                        run_x22_frame(pks25[pi], scene_25b, cx25b, cy25b, cz25b, vr_25b, ivr_25b, col_25b, dep_25b, tr_rgba_25b, tr_dep_25b, 2, true, 0.58f);
                        const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                        double park_rb = 0.0, sky_rb = 0.0, scaff_l = 0.0;
                        uint32_t park_n = 0u, sky_n = 0u, scaff_n = 0u;
                        for (uint32_t py = 2u; py + 2u < h20; ++py) {
                            const float dy = ((static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f) / f20;
                            for (uint32_t px = 2u; px + 2u < w20; ++px) {
                                const size_t idx = static_cast<size_t>(py) * w20 + px;
                                if (roi_25b[idx] == 0u) continue;
                                const float dx = ((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20);
                                const float wx_dir = ivr_25b[0] * dx + ivr_25b[4] * dy - ivr_25b[8];
                                const float wy_dir = ivr_25b[1] * dx + ivr_25b[5] * dy - ivr_25b[9];
                                const float wz_dir = ivr_25b[2] * dx + ivr_25b[6] * dy - ivr_25b[10];
                                if (wy_dir >= -1e-4f) continue;
                                const float tg = (66.0f - cy25b) / wy_dir;
                                const float gx = cx25b + wx_dir * tg;
                                const float gz = cz25b + wz_dir * tg;
                                const float r = decode_fp16(p16[idx * 4u + 0u]);
                                const float g = decode_fp16(p16[idx * 4u + 1u]);
                                const float b = decode_fp16(p16[idx * 4u + 2u]);
                                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                                REQUIRE(std::isfinite(lum), "X25b NaN/Inf");
                                const float t_park = (-44.0f - gz) / std::min(wz_dir, -1e-4f);
                                const float px_p = gx + wx_dir * t_park;
                                const float py_p = 66.0f + (-wy_dir) * t_park;
                                if (px_p >= -0.45f && px_p <= 0.45f && py_p >= 72.55f && py_p <= 73.45f) {
                                    park_rb += (r - b); ++park_n;
                                } else if (gx >= -5.5f && gx <= -3.0f && gz >= -5.0f && gz <= 2.0f) {
                                    sky_rb += (r - b); ++sky_n;
                                }
                                // Scaffolding reflection ROI (off-screen voxels at wy=72, wx=1..5, wz=-10..-6)
                                const float t_sc = (72.0f - 66.0f) / std::max(-wy_dir, 1e-4f);
                                const float sx_p = gx + wx_dir * t_sc;
                                const float sz_p = gz + wz_dir * t_sc;
                                if (sx_p >= 1.5f && sx_p <= 4.5f && sz_p >= -9.5f && sz_p <= -6.5f) {
                                    scaff_l += lum; ++scaff_n;
                                }
                            }
                        }
                        const float p_drb = park_n ? static_cast<float>(park_rb / park_n) : 0.0f;
                        const float s_drb = sky_n ? static_cast<float>(sky_rb / sky_n) : 0.0f;
                        const float sc_lum = scaff_n ? static_cast<float>(scaff_l / scaff_n) : 0.0f;
                        std::printf("[Test X25b Far42m&Scaff %-6s] Parkour42m(dRB=%.4f n=%u) vs Sky(dRB=%.4f n=%u) | ScaffL=%.3f(n=%u)\n",
                                    pnames25[pi], p_drb, park_n, s_drb, sky_n, sc_lum, scaff_n);
                        REQUIRE(park_n >= 4u && sky_n >= 40u, "X25b ROIs too small");
                        REQUIRE(p_drb > s_drb + 0.025f,
                                "Far 42m 1x1x1 floating parkour block must reflect cleanly in glass floor SSR");
                        if (pi == 0) {
                            REQUIRE(scaff_n >= 16u && sc_lum > 0.12f,
                                    "Dusk voxel scaffolding fallback must stay translucent-bright rather than solid dark gray");
                        }
                    }
                    metality_rt_scene_destroy(scene_25b);
                }
            }
        }

        // ---------------------------------------------------------------------
        // Regression Test X26: Dusk Indoor Sea-Lantern Continuity/Warmth + Map Blowout + Outdoor Eave Shadows
        // ---------------------------------------------------------------------
        {
            // X26a: Sea-lantern wall with 0.0625m offset item-frame map sign + indoor lobby floor
            MetalityRtSceneHandle scene_26a = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_26a != nullptr, "Failed to create X26a scene");
            std::vector<MetalityBlockMaterialEntry> pal_26a = pal_20;
            pal_26a.resize(7);
            pal_26a[6] = pal_26a[1];
            pal_26a[6].wave_tag = 6; // TAG_EMISSIVE_AQUA_SCULK (sea_lantern)
            pal_26a[6].emissive_level = 15;

            std::vector<uint16_t> b_26a(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 3; pz <= 15; ++pz) {
                for (int px = 2; px <= 14; ++px) {
                    b_26a[pad_idx(px, 1, pz)] = 1u; // floor wy=64..65
                    b_26a[pad_idx(px, 9, pz)] = 1u; // indoor roof wy=72..73
                }
            }
            for (int py = 2; py <= 8; ++py) {
                for (int px = 2; px <= 14; ++px) {
                    const bool is_lantern = (px >= 6 && px <= 11 && py >= 2 && py <= 4);
                    b_26a[pad_idx(px, py, 4)] = is_lantern ? 6u : 1u; // wall wz=3..4 with sea lantern panel behind map
                }
            }
            MetalityChunkSectionInput in_26a{};
            in_26a.block_material_ids = b_26a.data();
            in_26a.packed_light = light.data();
            in_26a.biome_tint_rgb = tint.data();
            in_26a.palette_table = pal_26a.data();
            in_26a.palette_size = static_cast<uint32_t>(pal_26a.size());
            in_26a.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_26a, &mout_20), "X26a meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_26a, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X26a scene update failed");
            std::array<uint16_t, 256> hmap_26a{};
            hmap_26a.fill(static_cast<uint16_t>(73 + 1024));
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    metality_rt_scene_set_chunk_heightmap(scene_26a, hcx, hcz, hmap_26a.data());
                }
            }
            // Add realistic indoor overhead sea lanterns (same RGB=1.00,0.89,0.77 as Mc263ShaderRuntime sea_lantern)
            const float l_26a[3 * 8] = {
                6.5f, 67.2f, 4.4f, 46.0f, 1.00f, 0.89f, 0.77f, 0.6f,
                9.5f, 67.2f, 4.4f, 46.0f, 1.00f, 0.89f, 0.77f, 0.6f,
                8.0f, 70.5f, 9.5f, 44.0f, 1.00f, 0.89f, 0.77f, 0.6f,
            };
            metality_rt_scene_set_dynamic_lights(scene_26a, l_26a, 3u);
            const float cx26a = 8.0f, cy26a = 67.0f, cz26a = 13.8f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_26a, cx26a, cy26a, cz26a), "X26a TLAS failed");

            const std::vector<TestAabbBox> boxes_26a = {
                {2.0f, 64.0f, 4.0f, 14.0f, 65.0f, 14.0f, 0.58f, 0.56f, 0.54f, 1},       // indoor floor (top wy=65.0)
                {2.0f, 65.0f, 3.0f, 14.0f, 72.0f,  4.0f, 0.42f, 0.43f, 0.46f, 2},       // back wall
                {5.5f, 65.2f, 4.02f, 10.5f, 67.8f, 4.0625f, 0.85f, 0.85f, 0.85f, 3},    // white item-frame map 0.0625m in front of sea lanterns
            };
            std::vector<uint16_t> col_26a;
            std::vector<float> dep_26a;
            std::vector<int> tag_26a;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cx26a, cy26a, cz26a, boxes_26a, col_26a, dep_26a, tag_26a);

            MetalityPackHandle packs26[2] = { pack_dusk, pack_zenith };
            const char* names26[2] = { "Dusk", "Zenith" };
            for (int pi = 0; pi < 2; ++pi) {
                metality_pack_set_translucent_layer(ctx, packs26[pi], 0, 0);
                for (int rep = 0; rep < 3; ++rep) {
                    MetalityWorldFrameUniforms fu = make_high_uniforms(cx26a, cy26a, cz26a, 0.35f, 0.72f, 0.60f);
                    fu.width = w20; fu.height = h20;
                    fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                    if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                    fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                    fu.user_params[0] = 1.05f;
                    fu.tonemap_params[1] = 1.14f;
                    fu.tonemap_params[3] = 1.24f;
                    fu.lighting_params[0] = 1.15f;
                    fu.lighting_params[1] = 1.02f;
                    fu.lighting_params[2] = 1.38f;
                    fu.lighting_params[3] = 0.78f;
                    const uint64_t fid = metality_begin_frame(ctx);
                    metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_26a.data(), w20 * 8u);
                    metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_26a.data(), w20 * 4u);
                    REQUIRE(metality_pack_execute(ctx, packs26[pi], scene_26a, ctex_20, dtex_20, &fu), "X26a execute failed");
                    if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                    metality_end_frame(ctx, false);
                    REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X26a timeout");
                }
                const uint16_t* p16 = static_cast<const uint16_t*>(rb20_ptr);
                double bin_sum[6] = {};
                uint32_t bin_n[6] = {};
                double fl_r = 0.0, fl_b = 0.0, fl_l = 0.0;
                uint32_t fl_n = 0u;
                double map_r = 0.0, map_b = 0.0, map_l = 0.0;
                uint32_t map_n = 0u;
                for (uint32_t py = 2u; py + 2u < h20; ++py) {
                    const float ndc_y = (static_cast<float>(py) + 0.5f) / static_cast<float>(h20) * 2.0f - 1.0f;
                    for (uint32_t px = 2u; px + 2u < w20; ++px) {
                        const size_t idx = static_cast<size_t>(py) * w20 + px;
                        const float r = decode_fp16(p16[idx * 4u + 0u]);
                        const float g = decode_fp16(p16[idx * 4u + 1u]);
                        const float b = decode_fp16(p16[idx * 4u + 2u]);
                        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        REQUIRE(std::isfinite(lum), "X26a NaN/Inf");
                        if (tag_26a[idx] == 1 && ndc_y < -1e-4f) {
                            const float tz = (65.0f - cy26a) * f20 / ndc_y;
                            const float wz = cz26a - tz;
                            const float wx = cx26a + (((static_cast<float>(px) + 0.5f) / static_cast<float>(w20) * 2.0f - 1.0f) * (aspect20 / f20)) * tz;
                            if (wx >= 6.5f && wx <= 9.5f && wz >= 4.8f && wz <= 10.2f) {
                                int bi = std::clamp(static_cast<int>((wz - 4.8f) / 0.9f), 0, 5);
                                bin_sum[bi] += lum;
                                bin_n[bi] += 1u;
                                fl_r += r; fl_b += b; fl_l += lum; fl_n += 1u;
                            }
                        } else if (tag_26a[idx] == 3) {
                            map_r += r; map_b += b; map_l += lum; map_n += 1u;
                        }
                    }
                }
                float max_rebound = 0.0f;
                float prev_bin = 1e9f;
                for (int bi = 0; bi < 6; ++bi) {
                    REQUIRE(bin_n[bi] >= 12u, "X26a floor bin too small");
                    const float cur_bin = static_cast<float>(bin_sum[bi] / bin_n[bi]);
                    if (bi > 0 && cur_bin > prev_bin) {
                        max_rebound = std::max(max_rebound, cur_bin - prev_bin);
                    }
                    prev_bin = cur_bin;
                }
                const float avg_fl_l = static_cast<float>(fl_l / fl_n);
                const float avg_fl_rb = static_cast<float>(fl_r / std::max(fl_b, 1e-4));
                const float avg_map_l = static_cast<float>(map_l / map_n);
                const float avg_map_rb = static_cast<float>(map_r / std::max(map_b, 1e-4));
                std::printf("[Test X26a LobbyTone %-6s] FloorL=%.3f RB=%.2f MaxRebound=%.4f | MapL=%.3f MapRB=%.2f (n=%u/%u)\n",
                            names26[pi], avg_fl_l, avg_fl_rb, max_rebound, avg_map_l, avg_map_rb, fl_n, map_n);
                REQUIRE(map_n >= 40u && fl_n >= 100u, "X26a ROIs too small");
                REQUIRE(avg_map_l < 0.88f && avg_map_rb >= 0.90f,
                        "Item-frame white map 0.0625m in front of sea lanterns must NOT blow out with cyan emission");
                if (pi == 0) {
                    REQUIRE(max_rebound < 0.040f,
                            "Dusk floor near sea-lantern wall must fall off monotonically without dark shadow band");
                    REQUIRE(avg_fl_l >= 0.16f && avg_fl_l <= 0.56f && avg_fl_rb > 1.08f,
                            "Dusk indoor lobby floor must stay cozy warm-amber and non-overexposed");
                }
            }
            metality_rt_scene_destroy(scene_26a);

            // X26b: Sunlit Outdoor Recessed Wall Under 5-Block Eave — Shadows Comfortable & Readable
            MetalityRtSceneHandle scene_26b = metality_rt_scene_create(ctx, 16u, false);
            REQUIRE(scene_26b != nullptr, "Failed to create X26b scene");
            std::vector<uint16_t> b_26b(METALITY_PADDED_VOLUME, 0u);
            for (int pz = 1; pz <= 16; ++pz) {
                for (int px = 1; px <= 16; ++px) {
                    b_26b[pad_idx(px, 1, pz)] = 1u; // outdoor ground wy=64..65
                    if (px >= 3 && px <= 14 && pz >= 3 && pz <= 8) {
                        b_26b[pad_idx(px, 8, pz)] = 1u; // 6-block protruding solid roof eave wy=71..72 over wz=[2..7]
                    }
                }
            }
            for (int py = 2; py <= 7; ++py) {
                for (int px = 3; px <= 14; ++px) {
                    b_26b[pad_idx(px, py, 3)] = 1u; // recessed back wall wz=[2..3], front face at wz=3.0
                }
            }
            MetalityChunkSectionInput in_26b{};
            in_26b.block_material_ids = b_26b.data();
            in_26b.packed_light = light.data();
            in_26b.biome_tint_rgb = tint.data();
            in_26b.palette_table = pal_20.data();
            in_26b.palette_size = static_cast<uint32_t>(pal_20.size());
            in_26b.enable_greedy_merge = 1;
            REQUIRE(metality_mesh_chunk_section_neon(&in_26b, &mout_20), "X26b meshing failed");
            REQUIRE(metality_rt_scene_update_section_v2(
                        ctx, scene_26b, 0, 4, 0,
                        q_s20.data(), mout_20.solid_quad_count,
                        q_c20.data(), mout_20.cutout_quad_count,
                        q_t20.data(), mout_20.translucent_quad_count),
                    "X26b scene update failed");
            std::array<uint16_t, 256> hmap_26b{};
            for (int hcz = -2; hcz <= 2; ++hcz) {
                for (int hcx = -2; hcx <= 2; ++hcx) {
                    if (hcx == 0 && hcz == 0) {
                        for (int lz = 0; lz < 16; ++lz) {
                            for (int lx = 0; lx < 16; ++lx) {
                                const bool has_eave = (lx >= 2 && lx <= 13 && lz >= 2 && lz <= 7);
                                hmap_26b[lz * 16 + lx] = static_cast<uint16_t>((has_eave ? 72 : 65) + 1024);
                            }
                        }
                    } else {
                        hmap_26b.fill(static_cast<uint16_t>(65 + 1024));
                    }
                    metality_rt_scene_set_chunk_heightmap(scene_26b, hcx, hcz, hmap_26b.data());
                }
            }
            const float cx26b = 8.0f, cy26b = 67.2f, cz26b = 14.0f;
            REQUIRE(metality_rt_scene_rebuild_tlas(ctx, scene_26b, cx26b, cy26b, cz26b), "X26b TLAS failed");

            const std::vector<TestAabbBox> boxes_26b = {
                {1.0f, 64.0f, 3.0f, 15.0f, 65.0f, 15.0f, 0.56f, 0.55f, 0.52f, 0}, // sunlit ground
                {3.0f, 65.0f, 2.0f,  8.0f, 69.0f,  3.0f, 0.88f, 0.72f, 0.18f, 1}, // shadowed yellow wool behind eave
                {8.0f, 65.0f, 2.0f, 13.0f, 69.0f,  3.0f, 0.14f, 0.14f, 0.15f, 2}, // shadowed dark charcoal wool behind eave
            };
            std::vector<uint16_t> col_26b;
            std::vector<float> dep_26b;
            std::vector<int> tag_26b;
            rasterize_aabb_scene(w20, h20, fov20, 0.05f, cx26b, cy26b, cz26b, boxes_26b, col_26b, dep_26b, tag_26b);

            metality_pack_set_translucent_layer(ctx, pack_dusk, 0, 0);
            for (int rep = 0; rep < 3; ++rep) {
                MetalityWorldFrameUniforms fu = make_high_uniforms(cx26b, cy26b, cz26b, 0.22f, 0.88f, 0.42f);
                fu.width = w20; fu.height = h20;
                fu.cam_world_pos[3] = static_cast<float>(rep + 1);
                if (rep == 0) fu.prev_view_proj[12] = 999.0f;
                fu.tonemap_mode = 0x1FF00u | (3u << 17) | 1u;
                fu.user_params[0] = 1.05f;
                fu.tonemap_params[1] = 1.14f;
                fu.tonemap_params[3] = 1.24f;
                fu.lighting_params[0] = 1.15f;
                fu.lighting_params[1] = 1.02f;
                fu.lighting_params[2] = 1.38f;
                fu.lighting_params[3] = 0.78f;
                const uint64_t fid = metality_begin_frame(ctx);
                metality_texture_upload_region(ctx, ctex_20, 0, 0, 0, w20, h20, col_26b.data(), w20 * 8u);
                metality_texture_upload_region(ctx, dtex_20, 0, 0, 0, w20, h20, dep_26b.data(), w20 * 4u);
                REQUIRE(metality_pack_execute(ctx, pack_dusk, scene_26b, ctex_20, dtex_20, &fu), "X26b execute failed");
                if (rep == 2) metality_cmd_copy_texture_to_buffer(ctx, ctex_20, rb20_buf, 0, w20 * 8u, w20, h20);
                metality_end_frame(ctx, false);
                REQUIRE(metality_wait_frame_complete(ctx, fid, 4000), "X26b timeout");
            }
            const uint16_t* p16b = static_cast<const uint16_t*>(rb20_ptr);
            double yel_sum = 0.0, blk_sum = 0.0;
            uint32_t yel_n = 0u, blk_n = 0u;
            for (size_t idx = 0; idx < static_cast<size_t>(w20) * h20; ++idx) {
                const float lum = 0.2126f * decode_fp16(p16b[idx * 4u + 0u])
                                + 0.7152f * decode_fp16(p16b[idx * 4u + 1u])
                                + 0.0722f * decode_fp16(p16b[idx * 4u + 2u]);
                REQUIRE(std::isfinite(lum), "X26b NaN/Inf");
                if (tag_26b[idx] == 1) { yel_sum += lum; yel_n += 1u; }
                else if (tag_26b[idx] == 2) { blk_sum += lum; blk_n += 1u; }
            }
            const float yel_l = static_cast<float>(yel_sum / std::max(yel_n, 1u));
            const float blk_l = static_cast<float>(blk_sum / std::max(blk_n, 1u));
            std::printf("[Test X26b EaveShadow Dusk  ] YellowBehindEave=%.3f(n=%u) DarkWoolBehindEave=%.3f(n=%u)\n",
                        yel_l, yel_n, blk_l, blk_n);
            REQUIRE(yel_n >= 40u && blk_n >= 40u, "X26b ROIs too small");
            REQUIRE(yel_l > 0.20f && blk_l > 0.060f,
                    "Dusk recessed outdoor facade under eave must keep readable shadowed yellow/dark wool instead of pitch-black crush");
            metality_rt_scene_destroy(scene_26b);
        }

        metality_buffer_retire(ctx, rb20_buf);
        metality_texture_destroy(ctx, tr20_col);
        metality_texture_destroy(ctx, tr20_dep);
        metality_texture_destroy(ctx, ctex_20);
        metality_texture_destroy(ctx, dtex_20);
    }

    metality_buffer_retire(ctx, rb_hdr_buf);
    metality_texture_destroy(ctx, ctex_hdr);
    metality_buffer_retire(ctx, rb_buf);
    metality_rt_scene_destroy(rt_scene);
    metality_pack_destroy(pack_zenith);
    metality_pack_destroy(pack_dusk);

    // =========================================================================
    // Test X21: Shader Pack ABI & Version Compatibility Guard + ABI v2 Intrinsics
    // =========================================================================
    {
        namespace fs = std::filesystem;
        const fs::path tmp_base = fs::temp_directory_path() / "metality_abi_guard_test_x21";
        std::error_code ec;
        fs::remove_all(tmp_base, ec);
        fs::create_directories(tmp_base / "shaders", ec);

        auto write_str = [](const fs::path& p, const std::string& content) {
            std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
            ofs << content;
        };

        const std::string valid_ts = R"TS(
export function configureRenderer(config: RendererConfig): void {
  config.shadow.enabled = true;
}
export function configurePipeline(pipeline: PipelineConfig): void {
  if (pipeline.shaderAbiVersion < 2 || !pipeline.hasCapability("clusteredLights")) {
    throw new Error("Missing ABI v2 capabilities");
  }
  const out = pipeline.createTexture("abi_out").format(Format.RGBA16F).scale(1.0).build();
  const cl = pipeline.createCommandList("FINAL");
  cl.fullscreenPass({
    name: "abi_v2_probe",
    shader: "shaders/probe.slang",
    entry: "fsMain",
    reads: [pipeline.builtinSceneColor],
    writes: [out]
  });
  cl.present(out);
}
)TS";
        const std::string valid_slang = R"SL(
import metality;
ConstantBuffer<MetalityFrame> uFrame;
StructuredBuffer<uint> voxelGrid;
StructuredBuffer<float4> emissiveLights;
StructuredBuffer<float4> shadowMatrices;
StructuredBuffer<uint> tileLightGrid;
Texture2D<float4> sceneColorTex;

[shader("fragment")]
float4 fsMain(float4 pos : SV_Position) : SV_Target0 {
    float2 uv = clamp(pos.xy / max(float2(float(uFrame.width), float(uFrame.height)), float2(1.0f)), float2(0.0f), float2(1.0f));
    uint abiVer = metality_shader_abi_version();
    bool hasCluster = metality_has_capability(uFrame, METALITY_CAP_CLUSTERED_LIGHTS);
    uint lightCnt = metality_light_total_count(emissiveLights);
    MetalityLightCluster cl = metality_light_cluster_query(tileLightGrid, lightCnt, uv, 4.0f, 8u);
    uint firstIdx = (cl.count > 0u) ? metality_light_cluster_index(tileLightGrid, cl, 0u) : 0u;
    bool hasEntShadow = metality_shadow_has_entity_map(shadowMatrices);
    uint vb = metality_voxel_read_byte(voxelGrid, 0u);
    float4 c = sceneColorTex.Sample(metality_linear_clamp, uv);
    float ok = (abiVer == 2u && hasCluster && firstIdx < 2048u && (hasEntShadow || !hasEntShadow) && vb < 256u) ? 1.0f : 0.0f;
    return float4(c.rgb * ok, 1.0f);
}
)SL";
        write_str(tmp_base / "pack.ts", valid_ts);
        write_str(tmp_base / "shaders" / "probe.slang", valid_slang);

        struct RejectCase {
            const char* name;
            const char* json;
        } reject_cases[] = {
            {"ImplicitBeta1", R"JSON({"name":"Beta1Pack","version":"0.1.0-beta.1","engineMinVersion":"0.1.0-beta.1"})JSON"},
            {"ExplicitAbi1",  R"JSON({"name":"OldAbiPack","version":"0.1.0-beta.1","shaderAbi":1,"engineMinVersion":"0.1.0-beta.1"})JSON"},
            {"FutureAbi99",   R"JSON({"name":"FutureAbiPack","version":"9.0.0","shaderAbi":99,"engineMinVersion":"0.1.0-beta.2"})JSON"},
            {"NewerEngine",   R"JSON({"name":"FutureEngPack","version":"1.0.0","shaderAbi":2,"engineMinVersion":"9.9.9"})JSON"},
            {"ExpiredMaxVer", R"JSON({"name":"CappedPack","version":"0.1.0","shaderAbi":2,"engineMaxVersion":"0.1.0-beta.1"})JSON"},
        };

        for (const auto& rc : reject_cases) {
            write_str(tmp_base / "pack.json", rc.json);
            MetalityPackManifestSummary s{};
            char eb[512]{};
            MetalityPackHandle bad = metality_pack_load_directory(ctx, tmp_base.c_str(), w, h, 1.0f, &s, eb, sizeof(eb));
            REQUIRE(bad == nullptr, "Incompatible pack.json must be rejected cleanly before compilation");
            REQUIRE(std::string(eb).find("INCOMPATIBLE_SHADER_PACK") != std::string::npos,
                    "Rejection error must include INCOMPATIBLE_SHADER_PACK prefix");
            std::printf("[Test X21 Reject %-14s] -> %s\n", rc.name, eb);
        }

        write_str(tmp_base / "pack.json", R"JSON({
            "id": "abi-v2-probe",
            "name": "ABI v2 Probe Pack",
            "version": "0.1.0-beta.2",
            "shaderAbi": 2,
            "engineMinVersion": "0.1.0-beta.2"
        })JSON");
        MetalityPackManifestSummary ok_sum{};
        char ok_err[512]{};
        MetalityPackHandle abi_pack = metality_pack_load_directory(ctx, tmp_base.c_str(), w, h, 1.0f, &ok_sum, ok_err, sizeof(ok_err));
        REQUIRE(abi_pack != nullptr, ok_err);
        std::printf("[Test X21 Valid ABI v2 Pack] Loaded & compiled cleanly (PSOs=%u)\n", ok_sum.compiled_pso_count);
        metality_pack_destroy(abi_pack);
        fs::remove_all(tmp_base, ec);
    }

    metality_context_destroy(ctx);
    std::printf("=== PHASE 5 METEOR ZENITH & METEOR DUSK TESTS PASSED ===\n");
    return 0;
}
