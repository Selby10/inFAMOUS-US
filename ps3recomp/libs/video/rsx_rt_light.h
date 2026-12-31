/* Ray-traced shadows, step 1: recover the game's own sun (shadow-map) matrices. RT_LIGHT=1 logs; nothing is drawn.
 *
 * A shadow-pass draw reads S = (object -> shadow clip) in c256..c259. The same mesh drawn in the G-buffer pass reads
 * M = (object -> camera-relative world) in c256..c259. So for a mesh seen in both passes, L = S * inverse(M) takes
 * camera-relative world straight to shadow clip space, and the light direction is cross(L.row0, L.row1).
 * Meshes are matched by their index list (vertex cache draws) or by their first vertices. Wrong pairings scatter, the
 * true light shows up as the dominant cluster; the log reports how dominant it is.
 * RT_SHADOW (implies the solver): 1 = game left / ray traced right, 3 = ray traced full screen, 2 = mask, 4 = magenta test, see rsx_rt_ao.cpp (needs ray traced AO' geometry).
 * Env: RT_LIGHT=1, RT_LIGHT_SIZE=1024 (shadow map size), RT_LIGHT_LOG=6 (number of log lines). */
#ifndef RSX_RT_LIGHT_H
#define RSX_RT_LIGHT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int  rsx_rt_light_enabled(void);
uint32_t rsx_rt_light_size(void);
int  rsx_rt_light_active(uint32_t frame);        /* capture this frame's draws? (always until the sun is locked, then 1 frame in 600) */
int  rsx_rt_light_sun(float to_light[3]);        /* 1 + unit vector ground -> light (camera-relative world) once known */
int  rsx_rt_light_shadow_mode(void);             /* RT_SHADOW: 1 split, 2 mask, 3 full screen, 4 magenta */
/* consts16 = c256..c259 as stored (4 floats each). is_shadow: 1 shadow-pass draw, 0 rigid G-buffer draw. */
void rsx_rt_light_note(uint32_t frame, uint64_t key, int is_shadow, const float consts16[16], uint32_t shadow_pass);
int  rsx_rt_light_needs_keys(uint32_t frame);                  /* does this frame's note need a mesh key? */
int  rsx_rt_light_casters(void);                                 /* RT_CASTERS: shadow-pass draws join the ray scene */
int  rsx_rt_light_pass_inverse(uint32_t shadow_pass, float inv16[16]);   /* shadow clip -> camera-relative world */
/* RT_LAMPS: street-light contact shadows (1 split, 2 mask, 3 full screen). The game's lighting programs carry each
 * lamp's position, reach, colour and cone as inline constants; lamp_note reads them from a lighting draw. */
int  rsx_rt_light_lamps_mode(void);
void rsx_rt_light_lamp_note(const uint8_t* fp_ucode, uint32_t hash);
/* Lamps of the frame just drawn, 16 floats each: pos.xyz, reach | rgb, 1/falloff | axis.xyz, cos outer | cone scale,0,0,0.
 * Returns the count and starts collecting the next frame. */
int  rsx_rt_light_lamps_take(float* out, int max);
#ifdef __cplusplus
}
#endif
#endif
