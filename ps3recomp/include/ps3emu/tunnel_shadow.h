/* tunnel_shadow.h -- local: no shadows of the street above inside the freeway tunnel (issue 42).
 *
 * The game's shadow maps hold people, cars, trees and buildings, but never the ground: streets cast no shadow. Under the park in the
 * Neon District a freeway runs right below the streets ("Mind Games" leads through it), so the cars above threw their shadows through
 * its roof onto the road. While the camera is in that tunnel, whatever stands wholly above its roof is left out of the sun's views.
 * The player's own view is never touched. TUNNEL_SHADOW_FIX=0 = as in the game; LIVE_AB sw:65536 = off. */
#pragma once
#include <math.h>
#include <stdlib.h>
#define TUN_HALF 900.0f                 /* cm from the middle of the road to where the tunnel certainly ends */
#define TUN_ROOF 450.0f                 /* between its ceiling and the street */
#define TUN_X0 (-48900.0f)              /* its two mouths: beyond them the open street begins, its shadows stay */
#define TUN_X1 (-26900.0f)
#define TUN_Y0 (-46500.0f)              /* as far to the sides as a low sun carries a shadow in */
#define TUN_Y1 (-33000.0f)
static inline int tun_fix_on(void)
{
    static volatile int s = -1;
    if (s < 0) { const char* e = getenv("TUNNEL_SHADOW_FIX"); s = !(e && *e == '0'); }
    return s;
}
/* is the camera in the tunnel? */
static inline int tun_inside(float x, float y, float z)
{
    static const float P[][2] = { { -49000, -40000 }, { -47700, -39700 }, { -46000, -38900 }, { -44500, -38400 }, { -42500, -38200 }, { -40000, -38400 },
                                  { -38000, -38700 }, { -36000, -39400 }, { -34000, -40400 }, { -32000, -40800 }, { -29500, -40800 }, { -27500, -40000 }, { -26600, -39500 } };
    if (!(z < TUN_ROOF && z > -600.0f && x > TUN_X0 && x < TUN_X1 && y > -42000.0f && y < -37000.0f)) return 0;
    for (unsigned i = 0; i + 1 < sizeof P / sizeof P[0]; i++) {
        const float ax = P[i][0], ay = P[i][1], dx = P[i + 1][0] - ax, dy = P[i + 1][1] - ay;
        float t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy); t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        const float ex = x - ax - t * dx, ey = y - ay - t * dy;
        if (ex * ex + ey * ey < TUN_HALF * TUN_HALF) return 1;
    }
    return 0;
}
