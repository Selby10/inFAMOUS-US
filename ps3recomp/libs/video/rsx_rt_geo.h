/* Phase 2a of the ray tracing work: capture the frame's G-buffer geometry into a ray tracing acceleration structure,
 * then check it against the game's own depth buffer. Nothing in the game's image changes unless RT_GEO_DEBUG=1.
 *
 * Every G-buffer draw is already a GPU vertex buffer (+ index buffer) in the renderer's upload heaps, so no geometry is
 * copied: each draw becomes one bottom-level structure that reads those buffers in place. Rigid objects are placed with
 * the object matrix the vertex program reads (constants c256..c259, object -> camera-relative world); draws whose
 * vertices are already camera-relative (pre-skinned characters, merged world pieces) get an identity transform.
 *
 * The check traces one ray per pixel from the camera along the depth buffer's surface and compares the hit distance:
 *   green = same surface, red = ray tracing sees something nearer, blue = it sees something farther, black = it hits
 *   nothing where the game drew a surface. A summary prints to the log about every 3 seconds.
 *
 * Draws that write no depth (decal and similar volumes) are left out, and so are alpha-tested draws (fences, foliage cut-outs: ray
 * tracing would treat them as solid) unless RT_GEO_ALPHA=1. RT_GEO_CULL=1 makes rays ignore back faces like the game does
 * (RT_GEO_CULL=2: same with the front-face winding inverted, in case the first is the wrong way round).
 * Env: RT_GEO_KINDS=1 / 2 uses only rigid / only pre-transformed draws (to tell which kind is wrong).
 * RT_GEO=1 builds the structure and logs the match statistics. RT_GEO_DEBUG=1 also shows the colours above in the
 * picture. Needs DXR tier 1.1, shader model 6.5 and dxcompiler.dll/dxil.dll (see rsx_rt.h).
 */
#ifndef RSX_RT_GEO_H
#define RSX_RT_GEO_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

void rsx_rt_geo_device(struct ID3D12Device* dev);
int  rsx_rt_geo_enabled(void);

/* Record time: classify a draw from the vertex constants its program reads. cuse = the 16-word constant-use mask (NULL if
 * unknown), consts = 512 x float4. Fills m[12] (row-major 3x4 object -> camera-relative world, rigid draws) and c[16] (the
 * row-major camera matrix this draw uses, c263..c266) and returns the kind: 0 not usable, 1 rigid (object matrix c256..c259),
 * 2 pre-transformed: the game folded the object's placement into the camera matrix, so the placement is recovered as
 * inverse(main camera) * c at build time. */
int  rsx_rt_geo_classify(const uint32_t* cuse, const float* consts, float m[12], float c[16]);

/* Replay time, once per G-buffer draw. vb_va/stride/vcount: the vertex window (position = first 3 floats of each
 * vertex); ib_va/icount: R32_UINT indices or 0; topo: D3D primitive topology (4 = list, 5 = strip); max_index: highest
 * index used (indexed draws only). frame: batch number. */
void rsx_rt_geo_note_draw(uint32_t frame, uint64_t vb_va, uint32_t stride, uint32_t vcount, uint64_t ib_va,
                          uint32_t icount, uint32_t max_index, uint32_t topo, int kind, const float m[12],
                          const float c[16], uint32_t flags, const void* cpu_vb);   /* cpu_vb: the same vertices as the CPU sees them (diagnostics), or NULL */
void rsx_rt_geo_note_skipped(uint32_t frame, int why);   /* 0 other topology, 1 indexed strip, 2 bad buffer */
/* RT_GEO_DEBUG: follow each model part; stage 1 drawn only, 2 capture refused, 3 no capture pipeline, 4 buffer refused,
 * 5 handed to the builder. The builder reports parts that drop out and come back. */
void rsx_rt_caster_pass(uint32_t shadow_pass);   /* non-zero: the next captured draw is a shadow caster */
void rsx_rt_part_note(uint64_t key, int stage, uint32_t vs_hash, uint32_t fp_addr, uint32_t nverts, uint32_t flags);
void rsx_rt_geo_note_camera(uint32_t frame, const float c[16]);   /* a G-buffer draw's camera matrix */
/* RT_CITY_VIEW: which index list a G-buffer draw uses (guest address) and where it was drawn (rigid: m, else its camera
 * matrix). Matching this with the city's placements gives the game camera's position in the world. */
void rsx_rt_geo_note_guest(uint32_t frame, uint32_t idx_ea, int placed, int rigid, const float m[12], const float c[16], uint32_t flags);
/* RT_CITY=2: is this draw's geometry already in the ray traced scene as part of the city? Then it need not be captured. */
int rsx_rt_geo_city_has(uint32_t frame, uint32_t idx_ea);

/* Draws rsx_rt_geo_classify cannot place (characters among them), kind 3: taken from what the vertex program outputs. The renderer draws
 * each one a second time with stream output into the space handed out here (nothing is rasterized); the run below turns
 * those clip-space positions back into camera-relative world positions on the GPU. RT_SKIN=0 switches this off.
 * ps: the epilogue's posscale.xyz, posoffset.xyz. nverts: vertices the draw emits as a triangle list. Returns 0 if the
 * draw cannot be taken; otherwise the stream output buffer, its size and the address of its (zeroed) fill counter. */
int  rsx_rt_skin_enabled(void);
/* 1 if this vertex program slot was found to keep its camera somewhere else than the classification assumes (a rigid draw
 * of the G-buffer pass that did not match the main camera): its draws are captured from then on. */
int  rsx_rt_skin_wants(int vs_slot);
int  rsx_rt_skin_alloc(struct ID3D12GraphicsCommandList* cl, uint32_t frame, uint32_t nverts, const float ps[6], uint32_t flags,
                       uint64_t* so_va, uint64_t* so_bytes, uint64_t* counter_va);

/* Before the upscaler: builds the structures from the draws noted this frame, runs the check. depth: R32_FLOAT,
 * color: R8G8B8A8_UNORM, both NON_PIXEL_SHADER_RESOURCE. Returns the debug picture (same state) when RT_GEO_DEBUG=1,
 * otherwise NULL. inv_cam as for rsx_rt_ao_run. */
/* Another ray tracing module (RT AO) needs the structure each frame even without RT_GEO: switches capture on, without the
 * depth check. rsx_rt_geo_tlas() is the GPU address of the structure built this frame (0 if none); valid until the next frame. */
void     rsx_rt_geo_require(void);
void     rsx_rt_geo_release(void);   /* ...and not needed after all (ray traced AO fell back to screen space) */
uint64_t rsx_rt_geo_tlas(void);

struct ID3D12Resource* rsx_rt_geo_run(struct ID3D12GraphicsCommandList* cl, struct ID3D12Resource* depth,
                                       struct ID3D12Resource* color, uint32_t w, uint32_t h, const float cam[16],
                                       const float inv_cam[16], float jx, float jy);
#ifdef __cplusplus
}
#endif
#endif
