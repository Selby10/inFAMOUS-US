/* ultrawide_cam.h -- the game's camera for a picture of another shape than 16:9 (ASPECT_RATIO, rsx_ultrawide.h).
 *
 * func_00332740 sets a camera's lens: half the vertical angle's tangent goes to +0x2A4, that times the shape (+0x29C) to +0x2A0,
 * then it calls the camera's own method (vtable +0x58, func_00335388), which builds the projection from the two tangents. That
 * method is only ever reached through the table, so it can be replaced here: a camera with the shape of the whole 16:9 screen gets
 * the shape of the picture first. On a wide picture the height of the view stays and the sides show more; on a high one (16:10)
 * the width stays and there is more above and below. And what the game leaves out because it is
 * not in view follows, as that reads the same fields. Cameras of another shape (pictures inside the game) are left alone.
 *
 * That the camera can be widened in this place was found by boingusoalgo (inFAMOUSreborn-oalgo, pull request 24). */
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "ps3emu/region_addr.h"

extern "C" float g_rsx_uw_k;   /* the picture's shape / 16:9 (cellVideoOut.c, set by the renderer) */

namespace ultrawide_cam {
constexpr uint32_t kBuild = PGM(0x00335388u);
constexpr uint32_t kShape = 0x29Cu, kTanX = 0x2A0u, kTanY = 0x2A4u;
constexpr float kScreen = 16.0f / 9.0f;

inline float get(uint32_t ea) { const uint32_t bits = vm_read32(ea); float f; std::memcpy(&f, &bits, 4); return f; }
inline void put(uint32_t ea, float f) { uint32_t bits; std::memcpy(&bits, &f, 4); vm_write32(ea, bits); }

inline void build(ppu_context* ctx)
{
    const uint32_t cam = (uint32_t)ctx->gpr[3];
    if (g_rsx_uw_k < 1.0f && std::fabs(get(cam + kShape) - kScreen) < 0.002f) {
        /* The camera keeps 16:9 between these calls: the lens function makes the width out of the height with it, and the width
         * is what stays. Doing this twice gives the same. */
        const float tan_x = get(cam + kTanX), shape = kScreen * g_rsx_uw_k, was = get(cam + kShape);
        if (tan_x > 0.0f && tan_x < 100.0f) {
            put(cam + kShape, shape);
            put(cam + kTanY, tan_x / shape);
            static int said = 0;
            if (said < 16) { said++; std::fprintf(stderr, "[UWCAM] camera 0x%08X: %.4f : 1, view %.1f degrees high\n", cam, shape, 114.59156 * std::atan((double)(tan_x / shape))); }
            func_00335388(ctx);
            put(cam + kShape, was);
            return;
        }
    }
    if (g_rsx_uw_k > 1.0f && std::fabs(get(cam + kShape) - kScreen) < 0.002f) {
        const float tan_y = get(cam + kTanY), shape = kScreen * g_rsx_uw_k;
        if (tan_y > 0.0f && tan_y < 100.0f) {
            put(cam + kShape, shape);
            put(cam + kTanX, tan_y * shape);
            static int said = 0;
            if (said < 16) { said++; std::fprintf(stderr, "[UWCAM] camera 0x%08X: %.4f : 1, view %.1f degrees high\n", cam, shape, 114.59156 * std::atan((double)tan_y)); }
        }
    }
    func_00335388(ctx);
}

inline void install()
{
    const char* e = std::getenv("ASPECT_RATIO");
    if (!e || !*e || !std::strcmp(e, "16:9")) return;
    if (vm_read32(kBuild) != 0x3800FF80u || vm_read32(kBuild + 4u) != 0x119F038Cu) {   /* li r0,-0x80; vspltisw v12,-1 */
        std::fprintf(stderr, "[UWCAM] not installed: EBOOT words differ (0x%08X 0x%08X)\n", vm_read32(kBuild), vm_read32(kBuild + 4u));
        return;
    }
    ppu_register_function(kBuild, build);
    std::fprintf(stderr, "[UWCAM] ready\n");
}
} // namespace ultrawide_cam
