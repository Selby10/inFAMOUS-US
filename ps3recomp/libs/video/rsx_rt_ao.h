/* Phase 1 of the ray tracing work: screen-space ambient occlusion, applied to the scene just before FSR/DLSS takes it.
 * Needs only the depth and camera the upscaler already tracks; no geometry capture and no DXR. Everything else about
 * the frame is left alone (the HUD merge still compares against the untouched scene snapshot).
 *
 * Env (all read once): RT_AO=1 turns it on. RT_AO_RADIUS=<cm> reach of the effect (default 100; the game works in cm).
 * RT_AO_STRENGTH=<0..2> darkening (default 1.2). RT_AO_POWER=<0.5..4> contrast: higher darkens corners more (default 1.6). RT_AO_BIAS=<0..0.5> flat-surface tolerance (default 0.08).
 * RT_AO_DEBUG=1 shows the occlusion itself (white = open, black = occluded) instead of the picture.
 * RT_AO_MODE: 2 (default) ray traced (needs DXR + DXC; builds this frame's geometry, see rsx_rt_geo.h; falls back
 * to GTAO if unavailable), 1 GTAO, 0 the older Alchemy-style estimate. RT_AO_COMPARE=2 compares original | GTAO | ray traced | ray traced wider. RT_AO_COMPARE=1 shows four columns for a
 * same-frame comparison: original | Alchemy | GTAO | GTAO wider and stronger.
 * RT_AO_SPLIT=1 applies it to the left half of the screen only, for a same-frame comparison with the original.
 */
#ifndef RSX_RT_AO_H
#define RSX_RT_AO_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

void rsx_rt_ao_device(struct ID3D12Device* dev);   /* remembered at device creation; no cost when RT_AO is off */
int  rsx_rt_ao_enabled(void);

/* depth: R32_FLOAT, color: R8G8B8A8_UNORM, both at w x h and in NON_PIXEL_SHADER_RESOURCE state. inv_cam: row-major
 * inverse of the camera matrix (clip -> camera-relative world). (jx, jy): this frame's jitter in pixels.
 * Returns a w x h texture in NON_PIXEL_SHADER_RESOURCE state holding the colour with occlusion applied, or NULL (then
 * keep using the original colour). The pass binds its own heap, root signature and pipeline on the list. */
struct ID3D12Resource* rsx_rt_ao_run(struct ID3D12GraphicsCommandList* cl, struct ID3D12Resource* depth,
                                      struct ID3D12Resource* color, uint32_t w, uint32_t h, const float inv_cam[16],
                                      float jx, float jy, struct ID3D12Resource* mv, struct ID3D12Resource* pdepth,
                                      float pjx, float pjy, int hist_ok);
/* mv / pdepth / (pjx, pjy) / hist_ok: the upscaler's motion vectors (R16G16_FLOAT, previous = current + mv), last frame's depth
 * (R32_FLOAT), last frame's jitter, and whether they are usable (an unbroken run of gameplay frames). Both resources in
 * NON_PIXEL_SHADER_RESOURCE state. They let the occlusion be averaged over time, which ray traced AO needs. */
#ifdef __cplusplus
}
#endif
#endif
