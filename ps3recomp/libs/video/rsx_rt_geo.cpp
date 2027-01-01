/* Geometry capture and check: see rsx_rt_geo.h. */
#include <windows.h>
#include <d3d12.h>
#include <dxcapi.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <memory>
#include <unordered_map>
#include "rsx_rt_light.h"
#include "rsx_rt.h"
#include "rsx_rt_geo.h"
#include "rsx_rt_city.h"

#pragma comment(lib, "d3d12.lib")

namespace {

struct GeoDraw {
    uint64_t vb, ib; uint32_t stride, vcount, icount, topo; int kind; float m[12]; float c[16]; uint32_t flags; const void* cpu; uint32_t first; uint64_t key; uint32_t pass;
};

const char* const kHlsl =
    "RaytracingAccelerationStructure scene : register(t0);\n"
    "Texture2D<float> zt : register(t1);\n"
    "Texture2D<float4> sc : register(t2);\n"
    "RWTexture2D<unorm float4> o : register(u0);\n"
    "RWByteAddressBuffer stats : register(u1);\n"
    "cbuffer K : register(b0) { float4 ic0, ic1, ic2, ic3; float4 dims; float4 prm; float4 opt; };\n"
    "float3 unproj(float2 px, float z) {\n"
    "  float2 pc = px + 0.5 - dims.zw;\n"
    "  float4 p = float4(pc.x / dims.x * 2.0 - 1.0, 1.0 - pc.y / dims.y * 2.0, z, 1.0);\n"
    "  float4 w = float4(dot(ic0, p), dot(ic1, p), dot(ic2, p), dot(ic3, p));\n"
    "  return w.xyz / w.w;\n"
    "}\n"
    "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  const bool inb = id.x < (uint)dims.x && id.y < (uint)dims.y;\n"
    "  uint cls = 0;   // 0 sky, 1 match, 2..6 ray tracing nearer (t/dist < .02, .2, .5, .8, .98), 7..9 farther (<1.25, <2, more), 10 no hit\n"
    "  float4 col = float4(0, 0, 0, 1);\n"
    "  if (inb) {\n"
    "    col = sc.Load(int3(id.xy, 0));\n"
    "    float z = zt.Load(int3(id.xy, 0));\n"
    "    if (z < 1.0) {\n"
    "      float3 P = unproj(float2(id.xy), z);\n"
    "      float dist = length(P);\n"
    "      RayDesc r; r.Origin = float3(0, 0, 0); r.Direction = P / dist; r.TMin = 0.5; r.TMax = dist * 2.0 + 1000.0;\n"
    "      RayQuery<RAY_FLAG_NONE> q;\n"
    "      q.TraceRayInline(scene, opt.x > 0.5 ? RAY_FLAG_CULL_BACK_FACING_TRIANGLES : RAY_FLAG_NONE, opt.y > 0.5 ? 0x04 : 0x01, r);\n"
    "      while (q.Proceed()) { }\n"
    "      if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {\n"
    "        float t = q.CommittedRayT();\n"
    "        float tol = max(dist * prm.x, prm.y);\n"
    "        float ratio = t / dist;\n"
    "        if (abs(t - dist) <= tol) cls = 1;\n"
    "        else if (t < dist) cls = ratio < 0.02 ? 2u : ratio < 0.2 ? 3u : ratio < 0.5 ? 4u : ratio < 0.8 ? 5u : 6u;\n"
    "        else cls = ratio < 1.25 ? 7u : ratio < 2.0 ? 8u : 9u;\n"
    "        if (cls >= 1 && cls <= 6 && (id.x & 3) == 0 && (id.y & 3) == 0) {\n"
    "          const uint iid = q.CommittedInstanceID();\n"
    "          if (iid >= 0x400000u && iid < 0x800000u) stats.InterlockedAdd(256 + 32768 + (iid - 0x400000u) * 8 + (cls == 1 ? 4 : 0), 1);\n"
    "          else {\n"
    "          const uint slot = iid >= 0x800000u ? min(q.CommittedGeometryIndex(), 4000u) : 4001u + min(iid, 90u);\n"
    "          stats.InterlockedAdd(256 + (cls == 1 ? 4096u + slot : slot) * 4, 1); }\n"
    "        }\n"
    "      } else cls = 10;\n"
    "    }\n"
    "  }\n"
    "  [unroll] for (uint k = 1; k <= 10; k++) {\n"
    "    uint c = WaveActiveCountBits(cls == k);\n"
    "    if (WaveIsFirstLane() && c > 0) { uint old; stats.InterlockedAdd(k * 4, c, old); }\n"
    "  }\n"
    "  if (!inb) return;\n"
    "  float3 tint = cls == 1 ? float3(0.1, 0.9, 0.2) : cls <= 6 ? float3(1.0, 0.1, 0.1) : cls <= 9 ? float3(0.15, 0.3, 1.0) : float3(0, 0, 0);\n"
    "  o[id.xy] = cls == 0 ? col : float4(lerp(col.rgb, tint, 0.7), 1);\n"
    "}\n";

const uint32_t kSkinVerts = 1u << 22, kSkinDraws = 8192;   /* shadow casters may use up to half */
struct SkinSet {   /* one frame's animated-character buffers */
    ID3D12Resource *so = nullptr, *world = nullptr, *cnt = nullptr, *zero = nullptr;
    D3D12_RESOURCE_STATES so_st = D3D12_RESOURCE_STATE_COMMON, world_st = D3D12_RESOURCE_STATE_COMMON;
    uint32_t verts = 0, draws = 0;
};

struct Set {   /* one frame's buffers; three are rotated so the GPU can still be reading the last ones */
    ID3D12Resource *blas = nullptr, *scratch = nullptr, *inst = nullptr, *tlas = nullptr, *tscratch = nullptr, *idx = nullptr;
    uint64_t blas_cap = 0, scratch_cap = 0, inst_cap = 0, tlas_cap = 0, tscratch_cap = 0, idx_cap = 0;
    uint8_t* inst_map = nullptr; uint8_t* idx_map = nullptr;
};

struct Cfg { int on = 0, debug = 0, kinds = 0, alpha = 0, cull = 0, check = 0; };
Cfg g; bool g_cfg = false;

ID3D12Device* s_dev = nullptr; ID3D12Device5* s_dev5 = nullptr;
std::vector<GeoDraw> s_draws; uint32_t s_cur_frame = 0xFFFFFFFFu;
struct Part { uint32_t vs, fp, nv, flags; int stage, lost; uint64_t last_ok; };
std::map<uint64_t, Part> s_parts; uint64_t s_part_key = 0, s_builds = 0; uint32_t s_cast_pass = 0, s_cast_log = 0; uint32_t s_part_lines = 0;
std::vector<float> s_cams;   /* one 4x4 camera per G-buffer draw that reads c263..c266 */
struct GuestDraw { uint32_t ea; int placed, rigid; float m[12], c[16]; };
std::shared_ptr<const RtCitySnap> s_city;            /* RT_CITY: the city as of this frame */
std::unordered_map<uint32_t, uint32_t> s_mat_flags;  /* material -> 1 solid (any draw so far wrote depth without a cut-out), 2 not */
uint32_t s_city_skipped = 0, s_city_why[4] = {0, 0, 0, 0};   /* captured because: not a city list, moving, cut-out, not ready */
/* Things the game keeps in memory but does not show (a wreck to swap in, a shutter that is open) must not cast shadows
 * either. Per placed piece (uid): pixels where it stands in front of what is seen, and where it is what is seen. */
constexpr uint32_t kCityHit = 524288;
std::vector<uint8_t> s_ghost;     /* by uid: low 4 bits strikes, 0x10 left out, 0x20 was brought back once */
uint32_t s_ghosts = 0, s_uid_top = 0;
std::vector<GuestDraw> s_guest;   /* RT_CITY_VIEW: this frame's G-buffer draws by guest index list */
uint32_t s_skip[7] = {0, 0, 0, 0, 0, 0, 0}; int s_failed = 0;

ID3D12RootSignature* s_rs = nullptr; ID3D12PipelineState* s_pso = nullptr; ID3D12DescriptorHeap* s_heap = nullptr; UINT s_inc = 0;
const UINT kRing = 8;
Set s_set[3]; uint32_t s_frame = 0;
ID3D12Resource* s_out = nullptr; uint32_t s_ow = 0, s_oh = 0; D3D12_RESOURCE_STATES s_out_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
ID3D12Resource* s_stats = nullptr; ID3D12Resource* s_rb[3] = {}; uint32_t s_stats_prev[12] = {};
constexpr uint32_t kHit = 8192;   /* followed by 2 x kCityHit counters for the city */
                 /* per-geometry pixel counts, cleared every time: 0.. in front of what is seen, 4096.. matching it */
/* Geometry that is never seen: the game submits it, but the camera looks straight through it. Once caught it is left out
 * of the ray scene altogether, on screen or off. Seeded with two such pieces found by the RT-HIT log. RT_BAN=0: off. */
std::set<uint64_t> s_banned = { 0xeb0699694c1000f0ull, 0xeb0699694c1001a4ull };
std::map<uint64_t, int> s_strikes;
bool ban_on() { static int on = -1; if (on < 0) { const char* e = getenv("RT_BAN"); on = (e && *e == '0') ? 0 : 1; } return on != 0; }
ID3D12Resource* s_hit_rb[3] = {}; ID3D12Resource* s_hit_zero = nullptr;
constexpr uint32_t kHitBytes = kHit * 4 + kCityHit * 8;
struct HitName { uint64_t key; uint32_t vcount, flags; };
std::vector<HitName> s_hit_names[3];
SkinSet s_skin[3]; uint32_t s_skin_frame = 0, s_skin_batch = 0xFFFFFFFFu; SkinSet* s_skin_cur = nullptr; int s_skin_on = -1;
ID3D12RootSignature* s_skin_rs = nullptr; ID3D12PipelineState* s_skin_pso = nullptr;
uint8_t s_vs_capture[2048] = {0}; uint32_t s_skin_full = 0;
uint32_t s_log_tick = 0; uint64_t s_tlas_va = 0; bool s_by_ao = false;
D3D12_RESOURCE_STATES s_stats_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

void cfg_load()
{
    if (g_cfg) return;
    g_cfg = true;
    const char* e = getenv("RT_GEO");
    g.on = (e && *e && *e != '0') ? 1 : 0;
    const char* d = getenv("RT_GEO_DEBUG");
    g.debug = (d && *d && *d != '0') ? 1 : 0;
    if (rsx_rt_city_view()) g.debug = 1;    /* RT_CITY_VIEW: the check below, against the city from memory */
    g.check = g.on;                         /* RT_GEO / RT_GEO_DEBUG: run the depth check and log */
    if (g.debug) { g.on = 1; g.check = 1; }
    const char* kd = getenv("RT_GEO_KINDS");
    g.kinds = (kd && *kd) ? atoi(kd) : 0;
    const char* al = getenv("RT_GEO_ALPHA");
    g.alpha = (al && *al && *al != '0') ? 1 : 0;
    const char* cu = getenv("RT_GEO_CULL");
    g.cull = (cu && *cu) ? atoi(cu) : 0;
    if (g.on) fprintf(stderr, "[RT-GEO] on%s%s%c", g.debug ? " (debug colours in the picture)" : "", g.kinds == 1 ? ", rigid draws only" : g.kinds == 2 ? ", pre-transformed draws only" : "", 10);
    if (g.on && (g.alpha || g.cull)) fprintf(stderr, "[RT-GEO] %s%s%c", g.alpha ? "alpha-tested draws included; " : "", g.cull ? (g.cull == 2 ? "back-face culling (inverted winding)" : "back-face culling") : "", 10);
}

void fail(const char* what, long long code)
{
    fprintf(stderr, "[RT-GEO] %s failed (0x%llX) -- off for this run%c", what, (unsigned long long)code, 10);
    s_failed = 1;
}

UINT64 align_up(UINT64 v, UINT64 a) { return (v + a - 1) & ~(a - 1); }

ID3D12Resource* make_buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES st)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = heap;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = size; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = flags;
    ID3D12Resource* r = nullptr;
    if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

/* grows a buffer (only when it is too small; contents are rebuilt every frame) */
bool grow(ID3D12Resource*& r, uint64_t& cap, uint64_t need, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS fl,
          D3D12_RESOURCE_STATES st, uint8_t** map)
{
    if (r && cap >= need) return true;
    if (r) { r->Release(); r = nullptr; if (map) *map = nullptr; }
    uint64_t c = align_up(need + need / 2 + 4096, 65536);
    r = make_buffer(c, heap, fl, st);
    if (!r) return false;
    cap = c;
    if (map) { D3D12_RANGE none = {0, 0}; void* p = nullptr; if (FAILED(r->Map(0, &none, &p))) return false; *map = (uint8_t*)p; }
    return true;
}

bool build_pipeline()
{
    if (s_pso) return true;
    D3D12_DESCRIPTOR_RANGE r2 = {}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 2; r2.BaseShaderRegister = 1;
    D3D12_DESCRIPTOR_RANGE r3 = {}; r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r3.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER p[5] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 28;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;                                   /* t0: the TLAS */
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &r2;
    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[3].DescriptorTable.NumDescriptorRanges = 1; p[3].DescriptorTable.pDescriptorRanges = &r3;
    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[4].Descriptor.ShaderRegister = 1;   /* u1: statistics */
    for (auto& q : p) q.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 5; rsd.pParameters = p;
    ID3DBlob *sig = nullptr, *err = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) {
        if (err) { fprintf(stderr, "[RT-GEO] root signature: %s%c", (const char*)err->GetBufferPointer(), 10); err->Release(); }
        return false;
    }
    HRESULT hr = s_dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&s_rs));
    sig->Release();
    if (FAILED(hr)) return false;
    IDxcBlob* cs = rsx_rt_compile(kHlsl, "main", "cs_6_5");
    if (!cs) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = s_rs; pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
    hr = s_dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s_pso));
    cs->Release();
    if (FAILED(hr)) return false;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 3 * kRing;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(s_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_heap)))) return false;
    s_inc = s_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    s_stats = make_buffer(256 + kHitBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!s_stats) return false;
    s_hit_zero = make_buffer(kHitBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    for (int i = 0; i < 3; i++) s_hit_rb[i] = make_buffer(kHitBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!s_hit_zero || !s_hit_rb[0] || !s_hit_rb[1] || !s_hit_rb[2]) return false;
    { void* z = nullptr; if (SUCCEEDED(s_hit_zero->Map(0, nullptr, &z))) { memset(z, 0, kHitBytes); s_hit_zero->Unmap(0, nullptr); } }
    for (int i = 0; i < 3; i++) { s_rb[i] = make_buffer(256, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST); if (!s_rb[i]) return false; }
    return true;
}

bool ensure_out(uint32_t w, uint32_t h)
{
    if (s_out && s_ow == w && s_oh == h) return true;
    if (s_out) { s_out->Release(); s_out = nullptr; }
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.SampleDesc.Count = 1; rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&s_out)))) return false;
    s_out_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; s_ow = w; s_oh = h;
    return true;
}

void transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES to)
{
    if (cur == to) return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; b.Transition.StateBefore = cur; b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b); cur = to;
}

void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = r; cl->ResourceBarrier(1, &b);
}

/* general 4x4 inverse (row-major), Gauss-Jordan with partial pivoting; false if singular */
bool invert44(const float* m, float* out)
{
    double a[4][8];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { a[r][c] = m[r * 4 + c]; a[r][c + 4] = (r == c) ? 1.0 : 0.0; }
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-12) return false;
        if (p != c) for (int k = 0; k < 8; k++) { const double t = a[c][k]; a[c][k] = a[p][k]; a[p][k] = t; }
        const double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { const double f = a[r][c]; for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = (float)a[r][c + 4];
    return true;
}

struct Blas { D3D12_RAYTRACING_GEOMETRY_DESC geo; uint64_t res_off, scr_off, res_size, scr_size; uint32_t tris; const D3D12_RAYTRACING_GEOMETRY_DESC* many; UINT nmany; };

/* clip position (as the vertex program emitted it) -> camera-relative world, through the main camera. The object's
 * matrix may carry a uniform w scale, so divide by it; a degenerate vertex becomes NaN, which the ray tracer skips. */
const char* const kSkinHlsl =
    "ByteAddressBuffer so : register(t0);\n"
    "RWByteAddressBuffer wp : register(u0);\n"
    "cbuffer K : register(b0) { float4 r0, r1, r2, r3; float4 sc; float4 of; uint4 rng; };\n"
    "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= rng.y) return;\n"
    "  const uint v = rng.x + id.x;\n"
    "  float4 p = asfloat(so.Load4(v * 16));\n"
    "  const float zc = of.w > 0.5 ? (p.z - p.w * of.z) / sc.z : p.z;\n"
    "  float4 raw = float4((p.xy - p.w * of.xy) / sc.xy, zc, p.w);\n"
    "  float4 h = float4(dot(r0, raw), dot(r1, raw), dot(r2, raw), dot(r3, raw));\n"
    "  float3 o = h.xyz / h.w;\n"
    "  if (!(abs(h.w) > 1e-6)) o = asfloat(0x7FC00000u).xxx;\n"
    "  wp.Store3(v * 12, asuint(o));\n"
    "}\n";

bool build_skin_pipeline()
{
    if (s_skin_pso) return true;
    D3D12_ROOT_PARAMETER p[3] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 28;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 3; rsd.pParameters = p;
    ID3DBlob *sig = nullptr, *err = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) { if (err) err->Release(); return false; }
    HRESULT hr = s_dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&s_skin_rs));
    sig->Release();
    if (FAILED(hr)) return false;
    IDxcBlob* cs = rsx_rt_compile(kSkinHlsl, "main", "cs_6_0");
    if (!cs) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = s_skin_rs; pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
    hr = s_dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s_skin_pso));
    cs->Release();
    return SUCCEEDED(hr);
}

void new_frame(uint32_t frame)
{
    if (frame == s_cur_frame) return;
    s_draws.clear(); s_cams.clear(); s_guest.clear(); s_city = rsx_rt_city_snapshot(); s_city_skipped = 0; for (auto& x : s_city_why) x = 0; s_cur_frame = frame; for (auto& x : s_skip) x = 0;
}

/* stream output (clip space) -> world positions, for every animated draw of this frame */
bool convert_skin(ID3D12GraphicsCommandList* cl, const float iGc[16])
{
    SkinSet* S = s_skin_cur;
    if (!S || s_skin_batch != s_cur_frame || !S->draws) return false;
    if (!build_skin_pipeline()) { fprintf(stderr, "[RT-SKIN] converter setup failed -- characters are left out%c", 10); s_skin_on = 0; return false; }
    transition(cl, S->so, S->so_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(cl, S->world, S->world_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cl->SetComputeRootSignature(s_skin_rs);
    cl->SetPipelineState(s_skin_pso);
    cl->SetComputeRootShaderResourceView(1, S->so->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(2, S->world->GetGPUVirtualAddress());
    for (const GeoDraw& d : s_draws) {
        if (d.kind != 3 && d.kind != 4) continue;
        uint32_t k[28] = {0};
        float li[16];
        if (d.kind == 4) {   /* a shadow-pass draw: back through its own light matrix (NaN positions if it is unknown) */
            if (!rsx_rt_light_pass_inverse(d.pass, li)) continue;
            memcpy(k, li, 64); const float one = 1.0f; memcpy(&k[23], &one, 4);
        } else memcpy(k, iGc, 64);
        memcpy(&k[16], &d.c[0], 12);   /* posscale */
        memcpy(&k[20], &d.c[3], 12);   /* posoffset */
        k[24] = d.first; k[25] = d.vcount;
        cl->SetComputeRoot32BitConstants(0, 28, k, 0);
        cl->Dispatch((d.vcount + 63) / 64, 1, 1);
    }
    uav_barrier(cl, S->world);
    transition(cl, S->world, S->world_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    static uint32_t tick = 0;
    if ((tick++ % 600) == 0)
        fprintf(stderr, "[RT-SKIN] frame %u: %u captured draws, %u vertices%c", s_cur_frame, S->draws, S->verts, 10);
    return true;
}

/* ---------------------------------------------------------------- the city from guest memory (RT_CITY_VIEW) */
struct Arena { ID3D12Resource* r = nullptr; uint64_t used = 0, cap = 0; uint8_t* map = nullptr; };
Arena s_cg, s_cb;                              /* city geometry (upload) and bottom-level structures; never freed */
ID3D12Resource* s_cscratch = nullptr; const uint64_t kCityScratch = 32u << 20;
std::vector<uint64_t> s_cblas;                 /* per piece: GPU address of its structure, 0 = not built */
float s_campos[3]; bool s_have_campos = false;

bool arena_take(Arena& a, uint64_t n, uint64_t align, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS fl, D3D12_RESOURCE_STATES st,
                uint64_t* off)
{
    uint64_t o = align_up(a.used, align);
    if (!a.r || o + n > a.cap) {   /* a new block; the old one stays alive for the structures in it */
        const uint64_t cap = align_up(n > (32u << 20) ? n : (32u << 20), 65536);
        ID3D12Resource* r = make_buffer(cap, heap, fl, st);
        if (!r) return false;
        uint8_t* map = nullptr;
        if (heap == D3D12_HEAP_TYPE_UPLOAD) { D3D12_RANGE none = {0, 0}; void* p = nullptr; if (FAILED(r->Map(0, &none, &p))) return false; map = (uint8_t*)p; }
        a.r = r; a.cap = cap; a.map = map; o = 0;
    }
    *off = o; a.used = o + n;
    return true;
}

/* build the pieces the snapshot places that are not built yet, a limited number per frame */
void city_build(ID3D12GraphicsCommandList4* cl, const RtCitySnap& s)
{
    if (!s_cscratch) s_cscratch = make_buffer(kCityScratch, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!s_cscratch) return;
    uint64_t scratch = 0; uint32_t built = 0;
    for (const auto& kv : s.first) {
        const uint32_t id = kv.first;
        if (id >= s_cblas.size()) s_cblas.resize(id + 1024, 0);
        if (s_cblas[id]) continue;
        if (built >= 500 || scratch + (4u << 20) > kCityScratch) break;
        const RtCityPiece p = rsx_rt_city_piece(id);
        const uint64_t vbytes = (uint64_t)p.nv * 12, ibytes = (uint64_t)p.ni * 2;
        uint64_t go = 0;
        if (!arena_take(s_cg, align_up(vbytes, 16) + ibytes, 16, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &go)) return;
        memcpy(s_cg.map + go, p.verts, vbytes);
        memcpy(s_cg.map + go + align_up(vbytes, 16), p.idx, ibytes);
        D3D12_RAYTRACING_GEOMETRY_DESC gd = {};
        gd.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; gd.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        gd.Triangles.VertexBuffer.StartAddress = s_cg.r->GetGPUVirtualAddress() + go;
        gd.Triangles.VertexBuffer.StrideInBytes = 12; gd.Triangles.VertexCount = p.nv; gd.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        gd.Triangles.IndexBuffer = gd.Triangles.VertexBuffer.StartAddress + align_up(vbytes, 16);
        gd.Triangles.IndexCount = p.ni; gd.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
        bd.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bd.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        bd.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; bd.Inputs.NumDescs = 1; bd.Inputs.pGeometryDescs = &gd;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pi = {};
        s_dev5->GetRaytracingAccelerationStructurePrebuildInfo(&bd.Inputs, &pi);
        if (!pi.ResultDataMaxSizeInBytes || pi.ScratchDataSizeInBytes > (4u << 20)) continue;
        uint64_t bo = 0;
        if (!arena_take(s_cb, pi.ResultDataMaxSizeInBytes, 256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &bo)) return;
        bd.DestAccelerationStructureData = s_cb.r->GetGPUVirtualAddress() + bo;
        bd.ScratchAccelerationStructureData = s_cscratch->GetGPUVirtualAddress() + scratch;
        scratch = align_up(scratch + pi.ScratchDataSizeInBytes, 256);
        cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
        s_cblas[id] = bd.DestAccelerationStructureData;
        built++;
    }
    if (built) { D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; cl->ResourceBarrier(1, &b); }
}

/* The game draws relative to its camera. A draw whose index list belongs to a city piece must sit at one of that
 * piece's placements minus the camera position: every such pair proposes a position, and the draws vote. */
struct CityFit { uint32_t drawn, known, agree, exact, second; float second_off[3]; };
void city_camera(const RtCitySnap& s, const float* iGc, CityFit& fit)
{
    struct Cand { int n; float p[3]; uint32_t last; };
    std::map<std::array<long, 3>, Cand> votes;
    std::vector<std::array<float, 3>> said;   /* every position proposed */
    memset(&fit, 0, sizeof fit);
    fit.drawn = (uint32_t)s_guest.size();
    std::vector<RtCityDraw> where; where.reserve(s_guest.size());
    std::vector<uint32_t> of; of.reserve(s_guest.size());
    for (const GuestDraw& d : s_guest) {
        if (!d.placed) continue;
        RtCityDraw rd; rd.ea = d.ea; float* t = rd.m;
        if (d.rigid) memcpy(t, d.m, sizeof rd.m);
        else {
            if (!iGc) continue;
            float M[16];
            for (int r = 0; r < 4; r++) for (int cc = 0; cc < 4; cc++) {
                float a = 0.0f; for (int q = 0; q < 4; q++) a += iGc[r * 4 + q] * d.c[q * 4 + cc];
                M[r * 4 + cc] = a;
            }
            const float k = M[15];
            if (!(fabsf(k) > 1e-3f)) continue;
            for (int q = 0; q < 12; q++) t[q] = M[q] / k;
        }
        where.push_back(rd);
        auto f = s.by_idx.find(d.ea);
        of.push_back(f == s.by_idx.end() ? 0xFFFFFFFFu : f->second.piece);
        fit.known += f != s.by_idx.end();
    }
    /* first only positions near the last one (cheap); all of them if that finds too little */
    for (int pass = s_have_campos ? 0 : 1; pass < 2; pass++) {
        votes.clear(); said.clear();
        uint32_t looked = 0; int most = 0;
        for (uint32_t n = 0; n < where.size(); n++) {
            if (of[n] == 0xFFFFFFFFu) continue;
            auto first = s.first.find(of[n]);
            if (first == s.first.end()) continue;
            if (first->second + 128 < s.inst.size() && s.inst[first->second + 128].piece == of[n]) continue;   /* everywhere: says little */
            const float* t = where[n].m;
            for (size_t i = first->second; i < s.inst.size() && s.inst[i].piece == of[n] && looked < 400000; i++) {
                const float* w = s.inst[i].m;
                looked++;
                const float p[3] = { w[3] - t[3], w[7] - t[7], w[11] - t[11] };
                if (!pass && (fabsf(p[0] - s_campos[0]) > 500.0f || fabsf(p[1] - s_campos[1]) > 500.0f || fabsf(p[2] - s_campos[2]) > 500.0f)) continue;
                float diff = 0.0f;
                for (int q = 0; q < 12; q++) if ((q & 3) != 3) diff = fmaxf(diff, fabsf(w[q] - t[q]));
                if (diff > 0.02f) continue;
                const std::array<long, 3> key = { lroundf(p[0] / 25.0f), lroundf(p[1] / 25.0f), lroundf(p[2] / 25.0f) };
                Cand& c = votes[key];
                said.push_back({ p[0], p[1], p[2] });
                if (c.last == n + 1) continue;   /* one vote per draw and place */
                if (!c.n) memcpy(c.p, p, sizeof p);
                c.n++; c.last = n + 1;
                if (c.n > most) most = c.n;
            }
        }
        if (most >= 12) break;
    }
    const Cand* world = nullptr;
    for (auto& kv : votes) if (!world || kv.second.n > world->n) world = &kv.second;
    static int lost = 0;
    if (world && world->n >= 3) {
        /* That is good to 25 cm; the city must not shake by even a few. Some draws carry last frame's matrix, so take the
         * position most of them agree on to half a centimetre, then the average around it. */
        std::map<std::array<long, 3>, int> fine; std::array<long, 3> top = {0, 0, 0}; int tn = 0;
        for (const auto& p : said) {
            if (fabsf(p[0] - world->p[0]) > 40.0f || fabsf(p[1] - world->p[1]) > 40.0f || fabsf(p[2] - world->p[2]) > 40.0f) continue;
            const std::array<long, 3> key = { lroundf(p[0] * 2.0f), lroundf(p[1] * 2.0f), lroundf(p[2] * 2.0f) };
            const int c = ++fine[key];
            if (c > tn) { tn = c; top = key; }
        }
        double sum[3] = {0, 0, 0}; int cnt = 0, near_n = 0;
        for (const auto& p : said) {
            const float dx = fabsf(p[0] - top[0] * 0.5f), dy = fabsf(p[1] - top[1] * 0.5f), dz = fabsf(p[2] - top[2] * 0.5f);
            if (dx < 40.0f && dy < 40.0f && dz < 40.0f) near_n++;
            if (dx < 1.0f && dy < 1.0f && dz < 1.0f) { for (int k = 0; k < 3; k++) sum[k] += p[k]; cnt++; }
        }
        for (int k = 0; k < 3; k++) s_campos[k] = cnt ? (float)(sum[k] / cnt) : world->p[k];
        fit.exact = near_n ? 100u * (uint32_t)cnt / (uint32_t)near_n : 0;
        s_have_campos = true; lost = 0; fit.agree = (uint32_t)world->n;
        for (auto& kv : votes) {   /* a strong second opinion means something is still placed wrongly: report where */
            const float dx = kv.second.p[0] - world->p[0], dy = kv.second.p[1] - world->p[1], dz = kv.second.p[2] - world->p[2];
            if (dx * dx + dy * dy + dz * dz < 60.0f * 60.0f || kv.second.n <= (int)fit.second) continue;
            fit.second = (uint32_t)kv.second.n; fit.second_off[0] = dx; fit.second_off[1] = dy; fit.second_off[2] = dz;
        }
    } else if (++lost > 3) s_have_campos = false;   /* rather nothing than the city in the wrong place */
    if (fit.agree >= 10 && s_ghosts && s_cur_frame % 16 == 0) {   /* the game does draw it now: bring it back, once */
        for (uint32_t n = 0; n < where.size(); n++) {
            auto first = of[n] == 0xFFFFFFFFu ? s.first.end() : s.first.find(of[n]);
            if (first == s.first.end()) continue;
            const float* t = where[n].m;
            for (size_t i = first->second; i < s.inst.size() && s.inst[i].piece == of[n] && i < first->second + 512; i++) {
                const uint32_t u = s.inst[i].uid; const float* w = s.inst[i].m;
                if (u >= s_ghost.size() || (s_ghost[u] & 0x30) != 0x10) continue;
                if (fabsf(w[3] - t[3] - s_campos[0]) > 2.0f || fabsf(w[7] - t[7] - s_campos[1]) > 2.0f || fabsf(w[11] - t[11] - s_campos[2]) > 2.0f) continue;
                s_ghost[u] = 0x20; s_ghosts--;
            }
        }
    }
    static uint32_t steady = 0;
    steady = fit.agree >= 40 ? steady + 1 : 0;
    if (steady > 900 && rsx_rt_city_snap_wanted()) {   /* well into play */
        for (RtCityDraw& d : where) for (int k = 0; k < 3; k++) d.m[k * 4 + 3] += s_campos[k];
        rsx_rt_city_snap(s_campos, where);
    }
}

/* materials the effects must not see as solid: cut-out textures (fences, leaves), decals */
bool city_leaves_out(uint32_t mat)
{
    auto m = s_mat_flags.find(mat);
    return m != s_mat_flags.end() && m->second == 2u;
}

/* the whole loaded city, moved into the camera's space, as instances for the top-level structure */
void city_instances(ID3D12GraphicsCommandList4* cl, const float* iGc, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out)
{
    const std::shared_ptr<const RtCitySnap> s = s_city;
    if (!s) return;
    const bool view = rsx_rt_city_view() != 0;
    LARGE_INTEGER t0, t1, tf; QueryPerformanceCounter(&t0); QueryPerformanceFrequency(&tf);
    city_build(cl, *s);
    CityFit fit;
    city_camera(*s, iGc, fit);
    size_t added = 0, waiting = 0;
    if (s_have_campos) {
        out.reserve(out.size() + s->inst.size());
        for (const RtCityInst& in : s->inst) {
            if (in.far_only) continue;
            if (!view) {
                const float dx = in.c[0] - s_campos[0], dy = in.c[1] - s_campos[1], dz = in.c[2] - s_campos[2];
                const float d = sqrtf(dx * dx + dy * dy + dz * dz);
                if (d - in.r > 35000.0f || in.r < d * 0.003f) continue;   /* out of reach of any effect, or a speck */
                if (city_leaves_out(in.mat)) continue;
            }
            if (in.piece >= s_cblas.size() || !s_cblas[in.piece]) { waiting++; continue; }
            if (in.uid < kCityHit && in.uid >= s_uid_top) s_uid_top = in.uid + 1;
            if (in.uid < s_ghost.size() && (s_ghost[in.uid] & 0x10)) continue;
            D3D12_RAYTRACING_INSTANCE_DESC id = {};
            memcpy(id.Transform, in.m, sizeof id.Transform);
            for (int r = 0; r < 3; r++) id.Transform[r][3] = in.m[r * 4 + 3] - s_campos[r];
            id.InstanceID = in.uid < kCityHit ? 0x400000u + in.uid : 89; id.InstanceMask = view ? 0x04 : 0x01; id.AccelerationStructure = s_cblas[in.piece];
            out.push_back(id); added++;
        }
    }
    QueryPerformanceCounter(&t1);
    static uint32_t tick = 0; static double ms = 0; ms += 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)tf.QuadPart;
    if ((tick++ % 180) == 0) {
        fprintf(stderr, "[RT-CITY] frame %u: %zu placements in the ray traced scene (%zu waiting to be built) | "
                        "camera %s(%.0f %.0f %.0f): %u of %u G-buffer draws are placed city pieces, %u agree (%u%% of them to a centimetre); next best %u, off by (%.0f %.0f %.0f)%c",
                s_cur_frame, added, waiting, s_have_campos ? "" : "NOT FOUND ", s_campos[0], s_campos[1], s_campos[2],
                fit.known, fit.drawn, fit.agree, fit.exact, fit.second, fit.second_off[0], fit.second_off[1], fit.second_off[2], 10);
        fprintf(stderr, "[RT-CITY]   %u draws not captured (in the city), %zu still captured (%u not city lists, %u moving or vehicles, %u cut-outs, %u not ready); %u hidden pieces left out; %.2f ms per frame here%c",
                s_city_skipped, s_draws.size(), s_city_why[0], s_city_why[1], s_city_why[2], s_city_why[3], s_ghosts, tick > 1 ? ms / 180.0 : ms, 10);
        ms = 0;
    }
}

constexpr int kPts = 6;   /* vertices sampled per part: first, last and four in between */
/* RT_WORLD=1: remember static geometry after it leaves the screen.
 *  - The first and last vertex of every captured part are read back two frames later. The shift most parts share between
 *    two frames is how far the world moved relative to the camera; summed up (s_org) it places things in a fixed space.
 *  - A part seen often enough at the same place gets its own copy of the vertices and its own BLAS. While the game does
 *    not draw it, that copy stays in the ray traced scene.
 *  - A remembered copy is only used while it is outside the view. In view the game's own drawing is the truth; a copy
 *    that should be visible there and is not drawn is stale (moved, swapped for another detail level) and is dropped.
 *  - Recognised remembered parts also correct the slow drift of the summed shift.
 *  - Kinds of part that are ever seen moving (characters, traffic) are never remembered. */
typedef std::array<float, 3> V3;
struct Seen { uint64_t key; uint32_t first, vcount, flags; };
struct Hist { std::vector<Seen> parts; ID3D12Resource* rb = nullptr; };
struct Known {
    V3 p, q, cap;      /* world position of the first and last vertex; camera-relative first vertex in the copy */
    uint32_t count = 0, last = 0, vcount = 0, flags = 0, missed = 0;
    V3 off[kPts - 1] = {};   /* other sampled vertices relative to the first */
    ID3D12Resource *vb = nullptr, *blas = nullptr;
};
struct World {
    int on = -1;
    Hist hist[3];
    std::multimap<uint64_t, Known> known;
    std::multimap<uint64_t, std::array<V3, 2>> prev;     /* last sample: camera-relative */
    std::map<uint64_t, int> moved;
    std::vector<std::pair<ID3D12Resource*, uint32_t>> retired;
    ID3D12Resource* scratch[3] = {}; uint64_t scratch_cap[3] = {};
    V3 org = {0, 0, 0}, vel = {0, 0, 0};
    float cam[16] = {}; bool cam_ok = false;
    uint32_t lost = 0;   /* samples spent trying to find our place again */
    uint32_t sample = 0, unsure = 0, batch = 0xFFFFFFFFu, verts = 0, built = 0, shown = 0;
} s_w;

V3 sub3(const V3& a, const V3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
float len3(const V3& a) { return sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

/* is any sampled vertex of a remembered part inside the view (as of now)? */
bool world_in_view(const Known& k, const float cam[16], float margin)
{
    for (int j = 0; j < kPts; j++) {
        float r[3];
        for (int c = 0; c < 3; c++) r[c] = k.p[c] + (j ? k.off[j - 1][c] : 0.0f) + s_w.org[c] + 2.0f * s_w.vel[c];
        float x = cam[0] * r[0] + cam[1] * r[1] + cam[2] * r[2] + cam[3];
        float y = cam[4] * r[0] + cam[5] * r[1] + cam[6] * r[2] + cam[7];
        float w = cam[12] * r[0] + cam[13] * r[1] + cam[14] * r[2] + cam[15];
        if (w > 1.0f && fabsf(x) < w * margin && fabsf(y) < w * margin) return true;
    }
    return false;
}

/* could any of the part be on screen? Tests the box around the sampled vertices, so a large piece that fills the view
 * with all its sampled points outside it still counts. Outside only if the whole box is beyond one side of the view. */
bool world_maybe_in_view(const Known& k, const float cam[16])
{
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    for (int j = 0; j < kPts - 1; j++)
        for (int c = 0; c < 3; c++) { lo[c] = fminf(lo[c], k.off[j][c]); hi[c] = fmaxf(hi[c], k.off[j][c]); }
    int out[5] = {0, 0, 0, 0, 0};
    for (int q = 0; q < 8; q++) {
        float r[3];
        for (int c = 0; c < 3; c++) {
            const float pad = 0.1f * (hi[c] - lo[c]) + 10.0f;
            r[c] = k.p[c] + (((q >> c) & 1) ? hi[c] + pad : lo[c] - pad) + s_w.org[c] + 2.0f * s_w.vel[c];
        }
        const float x = cam[0] * r[0] + cam[1] * r[1] + cam[2] * r[2] + cam[3];
        const float y = cam[4] * r[0] + cam[5] * r[1] + cam[6] * r[2] + cam[7];
        const float w = cam[12] * r[0] + cam[13] * r[1] + cam[14] * r[2] + cam[15];
        out[0] += x > w; out[1] += x < -w; out[2] += y > w; out[3] += y < -w; out[4] += w < 1.0f;
    }
    for (int i = 0; i < 5; i++) if (out[i] == 8) return false;
    return true;
}

void world_retire(Known& k)
{
    if (k.vb) { s_w.retired.push_back({ k.vb, s_frame }); s_w.built--; s_w.verts -= k.vcount; }
    if (k.blas) s_w.retired.push_back({ k.blas, s_frame });
    k.vb = k.blas = nullptr;
}

void world_forget()
{
    for (auto& kv : s_w.known) world_retire(kv.second);
    s_w.known.clear(); s_w.prev.clear(); s_w.lost = 0;
}

int world_on()
{
    if (s_w.on < 0) { const char* e = getenv("RT_WORLD"); s_w.on = (e && *e && *e != '0') ? 1 : 0;
                      if (s_w.on) fprintf(stderr, "[RT-WORLD] remembering static geometry%c", 10); }
    return s_w.on;
}

/* once per batch of captured draws, after they were turned into world positions */
void world_update(ID3D12GraphicsCommandList* cl0, ID3D12GraphicsCommandList4* cl)
{
    SkinSet* S = s_skin_cur;
    if (!world_on() || !S || s_skin_batch != s_cur_frame || !S->draws || s_w.batch == s_cur_frame) return;
    s_w.batch = s_cur_frame;
    for (size_t i = 0; i < s_w.retired.size(); ) {
        if (s_frame - s_w.retired[i].second >= 4) { s_w.retired[i].first->Release(); s_w.retired[i] = s_w.retired.back(); s_w.retired.pop_back(); }
        else i++;
    }
    const int now = (int)(S - s_skin), old = (now + 1) % 3;    /* "old" was written two batches ago and is still intact */
    Hist& H = s_w.hist[old];

    if (H.rb && !H.parts.empty()) {
        const size_t n = H.parts.size();
        D3D12_RANGE rr = { 0, n * kPts * 12 }; void* mp = nullptr;
        if (SUCCEEDED(H.rb->Map(0, &rr, &mp))) {
            const float* f = (const float*)mp;
            struct Item { size_t i; V3 a, b; float d; V3 off[kPts - 1]; };
            std::vector<Item> items; std::vector<V3> moves; std::vector<float> dist;
            for (size_t i = 0; i < n; i++) {
                const float* v = f + i * kPts * 3;
                Item it = { i, { v[0], v[1], v[2] }, { v[3], v[4], v[5] }, 0.0f, {} };
                for (int j = 0; j < kPts - 1; j++) it.off[j] = sub3({ v[j * 3 + 3], v[j * 3 + 4], v[j * 3 + 5] }, it.a);
                it.d = len3(it.a);
                if (!(it.d < 6000.0f) || !(len3(it.b) < 8000.0f)) continue;    /* far points are imprecise (NaN drops out too) */
                items.push_back(it);
                auto range = s_w.prev.equal_range(H.parts[i].key);
                float best = 1e30f; V3 mv = {0, 0, 0};
                for (auto p = range.first; p != range.second; ++p) { const V3 m = sub3(it.a, p->second[0]); const float l = len3(m); if (l < best) { best = l; mv = m; } }
                if (best < 1e30f) { moves.push_back(mv); dist.push_back(it.d); }
            }
            D3D12_RANGE none = {0, 0}; H.rb->Unmap(0, &none);

            size_t top = 0; V3 win = {0, 0, 0};
            const size_t step = moves.size() > 200 ? moves.size() / 200 : 1;
            for (size_t i = 0; i < moves.size(); i += step) {      /* which shift do the most parts share? */
                size_t c = 0;
                for (size_t j = 0; j < moves.size(); j++) c += len3(sub3(moves[j], moves[i])) < fmaxf(2.5f, dist[j] * 0.004f);
                if (c > top) { top = c; win = moves[i]; }
            }
            const bool sure = !s_w.prev.empty() && top >= 8 && top * 10 >= moves.size() * 3;
            if (sure) { s_w.vel = win; s_w.unsure = 0; }
            else if (!s_w.prev.empty() && ++s_w.unsure >= 3 && !s_w.lost) {   /* fast pan, cut or teleport: keep the memory, hide it */
                s_w.lost = 1; s_w.vel = {0, 0, 0};
                fprintf(stderr, "[RT-WORLD] lost track of the camera; looking for remembered parts%c", 10);
            }
            for (int k = 0; k < 3; k++) s_w.org[k] += s_w.vel[k];
            s_w.sample++;
            if (s_w.lost && sure) {   /* which shift puts the most parts on top of remembered ones? */
                std::vector<V3> cand; size_t seen = 0;
                for (const Item& it : items) {
                    auto range = s_w.known.equal_range(H.parts[it.i].key);
                    const V3 wp = sub3(it.a, s_w.org); int c = 0;
                    for (auto p = range.first; p != range.second && c < 8; ++p) if (p->second.vb) { cand.push_back(sub3(wp, p->second.p)); c++; }
                    seen += c > 0;
                }
                size_t best_n = 0; V3 fix = {0, 0, 0};
                const size_t st = cand.size() > 300 ? cand.size() / 300 : 1;
                for (size_t i = 0; i < cand.size(); i += st) {
                    size_t c = 0;
                    for (const V3& o : cand) c += len3(sub3(o, cand[i])) < 15.0f;
                    if (c > best_n) { best_n = c; fix = cand[i]; }
                }
                if (best_n >= 8 && best_n * 4 >= seen) {
                    for (int c = 0; c < 3; c++) s_w.org[c] += fix[c];
                    s_w.lost = 0;
                    fprintf(stderr, "[RT-WORLD] found our place again (%zu parts agree)%c", best_n, 10);
                } else if (++s_w.lost > 60) {
                    world_forget();
                    fprintf(stderr, "[RT-WORLD] new surroundings: memory cleared%c", 10);
                }
            }
            if (sure && !s_w.lost) {   /* remembered parts seen again say where we really are */
                std::vector<float> res[3];
                for (const Item& it : items) {
                    const V3 wp = sub3(it.a, s_w.org);
                    auto range = s_w.known.equal_range(H.parts[it.i].key);
                    const Known* k = nullptr; float best = fmaxf(30.0f, it.d * 0.01f);
                    for (auto p = range.first; p != range.second; ++p) { const float l = len3(sub3(p->second.p, wp)); if (p->second.vb && l < best) { best = l; k = &p->second; } }
                    if (k) for (int c = 0; c < 3; c++) res[c].push_back(wp[c] - k->p[c]);
                }
                if (res[0].size() >= 8) for (int c = 0; c < 3; c++) { std::sort(res[c].begin(), res[c].end()); s_w.org[c] += res[c][res[c].size() / 2]; }
            }

            if (sure) {   /* parts that moved by themselves: an earlier sighting vanished and a new one appeared close by */
                std::multimap<uint64_t, std::array<V3, 2>> was;
                for (auto& kv : s_w.prev) was.insert({ kv.first, { V3{ kv.second[0][0] + win[0], kv.second[0][1] + win[1], kv.second[0][2] + win[2] }, kv.second[1] } });
                std::vector<const Item*> fresh;
                for (const Item& it : items) {
                    auto range = was.equal_range(H.parts[it.i].key);
                    const float tol = fmaxf(2.5f, it.d * 0.004f);
                    auto hit = range.second;
                    for (auto p = range.first; p != range.second; ++p) if (len3(sub3(it.a, p->second[0])) < tol) { hit = p; break; }
                    if (hit != range.second) {
                        const V3 moved_b = { it.b[0] - hit->second[1][0] - win[0], it.b[1] - hit->second[1][1] - win[1], it.b[2] - hit->second[1][2] - win[2] };
                        if (len3(moved_b) > fmaxf(4.0f, len3(it.b) * 0.006f)) s_w.moved[H.parts[it.i].key]++;   /* turned or bent */
                        was.erase(hit);
                    } else fresh.push_back(&it);
                }
                for (const Item* it : fresh) {
                    auto range = was.equal_range(H.parts[it->i].key);
                    for (auto p = range.first; p != range.second; ++p) if (len3(sub3(it->a, p->second[0])) < 150.0f) { s_w.moved[H.parts[it->i].key]++; break; }
                }
            }

            s_w.prev.clear();
            uint32_t made = 0; uint64_t scr_used = 0;
            struct Build { D3D12_RAYTRACING_GEOMETRY_DESC geo; ID3D12Resource* blas; uint64_t scr; };
            std::vector<Build> builds;
            for (const Item& it : items) {
                const Seen& sn = H.parts[it.i];
                s_w.prev.insert({ sn.key, { it.a, it.b } });
                auto mv = s_w.moved.find(sn.key);
                if (s_w.lost || (mv != s_w.moved.end() && mv->second >= 3)) continue;
                const V3 wp = sub3(it.a, s_w.org), wq = sub3(it.b, s_w.org);
                auto range = s_w.known.equal_range(sn.key);
                Known* k = nullptr; float best = fmaxf(30.0f, it.d * 0.01f);
                for (auto p = range.first; p != range.second; ++p) { const float l = len3(sub3(p->second.p, wp)); if (l < best) { best = l; k = &p->second; } }
                if (!k) { Known nk; nk.p = wp; nk.q = wq; nk.vcount = sn.vcount; nk.flags = sn.flags; k = &s_w.known.insert({ sn.key, nk })->second; }
                if (k->last == s_w.sample) continue;
                if (!k->vb) { k->p = wp; k->q = wq; for (int j = 0; j < kPts - 1; j++) k->off[j] = it.off[j]; }   /* copied parts stay anchored */
                k->last = s_w.sample; k->count++; k->missed = 0;
                if (k->vb || !sure || k->count < 30 || made >= 16 || s_w.built >= 2000 || s_w.verts + sn.vcount > (1u << 21) || sn.vcount > 120000) continue;
                if ((sn.flags & 2u) && !g.alpha) continue;
                D3D12_RAYTRACING_GEOMETRY_DESC geo = {};
                geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
                geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; geo.Triangles.VertexCount = sn.vcount; geo.Triangles.VertexBuffer.StrideInBytes = 12;
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {};
                in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE; in.NumDescs = 1; in.pGeometryDescs = &geo;
                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pi = {};
                s_dev5->GetRaytracingAccelerationStructurePrebuildInfo(&in, &pi);
                if (!pi.ResultDataMaxSizeInBytes) continue;
                k->vb = make_buffer((UINT64)sn.vcount * 12, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
                k->blas = make_buffer(pi.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
                if (!k->vb || !k->blas) { if (k->vb) k->vb->Release(); if (k->blas) k->blas->Release(); k->vb = k->blas = nullptr; continue; }
                k->cap = it.a; k->vcount = sn.vcount;
                cl0->CopyBufferRegion(k->vb, 0, s_skin[old].world, (uint64_t)sn.first * 12, (uint64_t)sn.vcount * 12);
                geo.Triangles.VertexBuffer.StartAddress = k->vb->GetGPUVirtualAddress();
                D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_COPY_DEST;
                transition(cl0, k->vb, st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                const uint64_t at = align_up(scr_used, 256); scr_used = at + pi.ScratchDataSizeInBytes;
                builds.push_back({ geo, k->blas, at });
                made++; s_w.built++; s_w.verts += sn.vcount;
            }
            if (!builds.empty()) {
                const int r = s_frame % 3;
                if (grow(s_w.scratch[r], s_w.scratch_cap[r], scr_used, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr)) {
                    for (const Build& b : builds) {
                        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
                        bd.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; bd.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                        bd.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE; bd.Inputs.NumDescs = 1; bd.Inputs.pGeometryDescs = &b.geo;
                        bd.DestAccelerationStructureData = b.blas->GetGPUVirtualAddress();
                        bd.ScratchAccelerationStructureData = s_w.scratch[r]->GetGPUVirtualAddress() + b.scr;
                        cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
                        uav_barrier(cl, b.blas);
                    }
                } else world_forget();
            }

            /* forget: kinds that move, things far away or not seen for a long time, passing sightings */
            for (auto p = s_w.known.begin(); p != s_w.known.end(); ) {
                Known& k = p->second;
                const V3 rel = { k.p[0] + s_w.org[0], k.p[1] + s_w.org[1], k.p[2] + s_w.org[2] };
                auto mv = s_w.moved.find(p->first);
                /* clearly on screen but not drawn: the copy is wrong */
                if (sure && !s_w.lost && k.vb && k.last != s_w.sample && s_w.cam_ok && world_in_view(k, s_w.cam, 0.85f)) k.missed++;
                const uint32_t age = s_w.sample - k.last;
                if ((mv != s_w.moved.end() && mv->second >= 3) || (!s_w.lost && len3(rel) > 8000.0f) || k.missed >= 20 || age > (k.vb ? 3600u : 60u)) { world_retire(k); p = s_w.known.erase(p); }
                else ++p;
            }
            if (s_w.sample % 300 == 1)
                fprintf(stderr, "[RT-WORLD] %u parts remembered (%u triangles), %u of them in use off screen, %zu kinds seen moving%c",
                        s_w.built, s_w.verts / 3, s_w.shown, s_w.moved.size(), 10);
        }
    }

    /* note this batch's parts; their positions are read two batches from now */
    Hist& N = s_w.hist[now];
    N.parts.clear();
    if (!N.rb) N.rb = make_buffer((UINT64)kSkinDraws * kPts * 12, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!N.rb) return;
    transition(cl0, S->world, S->world_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (const GeoDraw& d : s_draws) {
        if (d.kind != 3 || d.vcount < 3 || N.parts.size() >= kSkinDraws) continue;
        const uint64_t at = N.parts.size() * kPts * 12;
        for (int j = 0; j < kPts; j++) {   /* slot 0 = first vertex, slot 1 = last, then four spread between */
            const uint32_t v = j == 0 ? 0 : j == 1 ? d.vcount - 1 : (uint32_t)((uint64_t)(d.vcount - 1) * (j - 1) / (kPts - 1));
            cl0->CopyBufferRegion(N.rb, at + j * 12, S->world, (uint64_t)(d.first + v) * 12, 12);
        }
        N.parts.push_back({ d.key ^ ((uint64_t)d.vcount << 40), d.first, d.vcount, d.flags });
    }
    transition(cl0, S->world, S->world_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

/* remembered parts the game is not drawing right now, as instances (row-major 3x4 transforms) */
void world_instances(std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out, const float cam[16])
{
    s_w.shown = 0;
    if (!world_on() || s_w.lost) return;
    memcpy(s_w.cam, cam, sizeof s_w.cam); s_w.cam_ok = true;
    for (const auto& kv : s_w.known) {
        const Known& k = kv.second;
        if (!k.blas || s_w.sample - k.last < 2) continue;   /* drawn this frame: the live copy is already there */
        if (world_maybe_in_view(k, cam)) continue;   /* any of it may be on screen: the game's own drawing decides */
        D3D12_RAYTRACING_INSTANCE_DESC id = {};
        for (int r = 0; r < 3; r++) {
            id.Transform[r][r] = 1.0f;
            id.Transform[r][3] = k.p[r] + s_w.org[r] + 2.0f * s_w.vel[r] - k.cap[r];   /* the sample is two batches old */
        }
        id.InstanceID = 0xFFFFFF; id.InstanceMask = 0x01;
        id.AccelerationStructure = k.blas->GetGPUVirtualAddress();
        out.push_back(id); s_w.shown++;
    }
}

} // namespace

/* ------------------------------------------------------------------------------------------------ public API */
extern "C" void rsx_rt_geo_device(ID3D12Device* dev) { s_dev = dev; }

extern "C" int rsx_rt_geo_enabled(void) { cfg_load(); return g.on && !s_failed; }

extern "C" void rsx_rt_geo_require(void)
{
    cfg_load();
    if (!g.on) { g.on = 1; s_by_ao = true; fprintf(stderr, "[RT-GEO] on (needed by ray traced AO)%c", 10); }
}

extern "C" void rsx_rt_geo_release(void)
{
    if (s_by_ao && !g.check) { g.on = 0; s_draws.clear(); s_tlas_va = 0; fprintf(stderr, "[RT-GEO] off again%c", 10); }
}

extern "C" uint64_t rsx_rt_geo_tlas(void) { return s_tlas_va; }

extern "C" int rsx_rt_skin_enabled(void)
{
    if (!rsx_rt_geo_enabled()) return 0;
    if (s_skin_on < 0) { const char* e = getenv("RT_SKIN"); s_skin_on = (e && *e == '0') ? 0 : 1;
                         fprintf(stderr, "[RT-SKIN] animated characters %s%c", s_skin_on ? "on" : "off (RT_SKIN=0)", 10); }
    return s_skin_on && !(g.kinds && g.kinds != 3);
}

extern "C" int rsx_rt_skin_wants(int vs_slot) { return vs_slot >= 0 && vs_slot < 2048 && s_vs_capture[vs_slot]; }

extern "C" int rsx_rt_skin_alloc(ID3D12GraphicsCommandList* cl, uint32_t frame, uint32_t nverts, const float ps[6], uint32_t flags,
                                 uint64_t* so_va, uint64_t* so_bytes, uint64_t* counter_va)
{
    if (!rsx_rt_skin_enabled() || !s_dev || !cl || nverts < 3 || nverts % 3) return 0;
    if (!(fabsf(ps[0]) > 1e-6f) || !(fabsf(ps[1]) > 1e-6f) || !(fabsf(ps[2]) > 1e-6f)) return 0;
    new_frame(frame);
    if (frame != s_skin_batch) {
        SkinSet& N = s_skin[s_skin_frame++ % 3];
        if (!N.so) {
            N.so = make_buffer((UINT64)kSkinVerts * 16, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
            N.world = make_buffer((UINT64)kSkinVerts * 12, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            N.cnt = make_buffer(kSkinDraws * 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
            N.zero = make_buffer(kSkinDraws * 8, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
            void* p = nullptr; D3D12_RANGE none = {0, 0};
            if (!N.so || !N.world || !N.cnt || !N.zero || FAILED(N.zero->Map(0, &none, &p))) {
                fprintf(stderr, "[RT-SKIN] out of memory -- characters are left out%c", 10); s_skin_on = 0; return 0;
            }
            memset(p, 0, kSkinDraws * 8); N.zero->Unmap(0, nullptr);
        }
        /* buffers fall back to COMMON between command lists */
        N.so_st = N.world_st = D3D12_RESOURCE_STATE_COMMON; N.verts = N.draws = 0;
        D3D12_RESOURCE_STATES cst = D3D12_RESOURCE_STATE_COMMON;
        transition(cl, N.cnt, cst, D3D12_RESOURCE_STATE_COPY_DEST);
        cl->CopyBufferRegion(N.cnt, 0, N.zero, 0, kSkinDraws * 8);
        transition(cl, N.cnt, cst, D3D12_RESOURCE_STATE_STREAM_OUT);
        transition(cl, N.so, N.so_st, D3D12_RESOURCE_STATE_STREAM_OUT);
        s_skin_cur = &N; s_skin_batch = frame;
    }
    SkinSet& S = *s_skin_cur;
    if (S.so_st != D3D12_RESOURCE_STATE_STREAM_OUT) return 0;   /* already converted this frame */
    if (S.draws >= kSkinDraws || (uint64_t)S.verts + nverts > kSkinVerts || s_draws.size() >= 16384 ||
        (s_cast_pass && (S.draws >= kSkinDraws / 2 || (uint64_t)S.verts + nverts > kSkinVerts / 2))) {
        if ((s_skin_full++ % 4096) == 0) fprintf(stderr, "[RT-SKIN] capture space full -- some draws are left out%c", 10);
        return 0;
    }
    GeoDraw d = {};
    d.key = s_part_key; d.kind = 3; d.topo = 4; d.stride = 12; d.vcount = nverts; d.flags = flags; d.first = S.verts;
    d.vb = S.world->GetGPUVirtualAddress() + (uint64_t)S.verts * 12;
    memcpy(d.c, ps, 6 * sizeof(float));
    if (s_cast_pass) { d.kind = 4; d.pass = s_cast_pass; d.key = 0; }
    s_draws.push_back(d);
    *so_va = S.so->GetGPUVirtualAddress() + (uint64_t)S.verts * 16;
    *so_bytes = (uint64_t)nverts * 16;
    *counter_va = S.cnt->GetGPUVirtualAddress() + (uint64_t)S.draws * 8;
    S.verts += nverts; S.draws++;
    return 1;
}

extern "C" void rsx_rt_caster_pass(uint32_t pass) { s_cast_pass = pass; }

extern "C" int rsx_rt_geo_classify(const uint32_t* cuse, const float* consts, float m[12], float c[16])
{
    cfg_load();
    if (!g.on || !cuse || !consts) return 0;
    const uint32_t w8 = cuse[8];                /* constants 256..287 */
    if ((w8 & 0x780u) != 0x780u) return 0;      /* c263..c266: the camera matrix (columns); every usable draw reads it */
    for (int r = 0; r < 4; r++)                 /* row-major: clip_r = c[r][0..2] . (x, y, z) + c[r][3] */
        for (int k = 0; k < 4; k++) c[r * 4 + k] = consts[(263 + k) * 4 + r];
    if ((w8 & 0xFu) == 0xFu && consts[259 * 4 + 3] == 1.0f) {   /* c256..c259: object -> camera-relative world, columns */
        const float* c0 = consts + 256 * 4; const float* c1 = consts + 257 * 4;
        const float* c2 = consts + 258 * 4; const float* c3 = consts + 259 * 4;
        for (int r = 0; r < 3; r++) { m[r * 4 + 0] = c0[r]; m[r * 4 + 1] = c1[r]; m[r * 4 + 2] = c2[r]; m[r * 4 + 3] = c3[r]; }
        return 1;
    }
    memset(m, 0, 12 * sizeof(float)); m[0] = m[5] = m[10] = 1.0f;   /* placement comes from c at build time */
    return 2;
}

extern "C" void rsx_rt_part_note(uint64_t key, int stage, uint32_t vs_hash, uint32_t fp_addr, uint32_t nverts, uint32_t flags)
{
    s_part_key = key;
    if (!rsx_rt_geo_enabled() || !g.debug) return;
    Part& p = s_parts[key];
    p.vs = vs_hash; p.fp = fp_addr; p.nv = nverts; p.flags = flags;
    if (stage > p.stage) p.stage = stage;
}

extern "C" void rsx_rt_geo_note_camera(uint32_t frame, const float c[16])
{
    if (!rsx_rt_geo_enabled()) return;
    new_frame(frame);
    if (s_cams.size() < 16u * 8192u) s_cams.insert(s_cams.end(), c, c + 16);
}

extern "C" void rsx_rt_geo_note_guest(uint32_t frame, uint32_t idx_ea, int placed, int rigid, const float m[12], const float c[16], uint32_t flags)
{
    if (!rsx_rt_geo_enabled() || !idx_ea || !rsx_rt_city_active()) return;
    new_frame(frame);
    if (s_city) {
        auto f = s_city->by_idx.find(idx_ea);
        if (f != s_city->by_idx.end()) {   /* solid once is solid for good: some materials are drawn again without depth */
            if (s_mat_flags.size() > 20000) s_mat_flags.clear();
            const bool solid = (flags & 1u) && !(flags & 32u) && (!(flags & 2u) || g.alpha);
            uint32_t& st = s_mat_flags[f->second.mat];
            if (solid) st = 1u; else if (!st) st = 2u;
        }
    }
    if (s_guest.size() >= 16384) return;
    GuestDraw d; d.ea = idx_ea; d.placed = placed; d.rigid = rigid; memcpy(d.m, m, sizeof d.m);
    if (placed) memcpy(d.c, c, sizeof d.c); else memset(d.c, 0, sizeof d.c);
    s_guest.push_back(d);
}

extern "C" int rsx_rt_geo_city_has(uint32_t frame, uint32_t idx_ea)
{
    if (!idx_ea || !rsx_rt_city_active() || rsx_rt_city_view()) return 0;
    new_frame(frame);
    if (!s_city || !s_have_campos) return 0;
    auto f = s_city->by_idx.find(idx_ea);
    if (s_city->moving.count(idx_ea)) { s_city_why[1]++; return 0; }
    if (f == s_city->by_idx.end()) { s_city_why[0]++; return 0; }
    if (city_leaves_out(f->second.mat)) { s_city_why[2]++; return 0; }
    if (!s_city->first.count(f->second.piece) || f->second.piece >= s_cblas.size() || !s_cblas[f->second.piece]) { s_city_why[3]++; return 0; }
    s_city_skipped++;
    return 1;
}

extern "C" void rsx_rt_geo_note_skipped(uint32_t frame, int why)
{
    if (!rsx_rt_geo_enabled()) return;
    new_frame(frame);
    if (why >= 0 && why < 3) s_skip[why]++;
}

extern "C" void rsx_rt_geo_note_draw(uint32_t frame, uint64_t vb_va, uint32_t stride, uint32_t vcount, uint64_t ib_va,
                                      uint32_t icount, uint32_t max_index, uint32_t topo, int kind, const float m[12],
                                      const float c[16], uint32_t flags, const void* cpu_vb)
{
    if (!rsx_rt_geo_enabled()) return;
    if (g.kinds && kind != g.kinds) return;
    new_frame(frame);
    if (s_draws.size() >= 16384) return;
    GeoDraw d = {};
    d.key = s_part_key; d.cpu = cpu_vb; d.vb = vb_va; d.ib = ib_va; d.stride = stride; d.icount = icount; d.topo = topo; d.kind = kind;
    d.vcount = ib_va ? max_index + 1 : vcount;
    memcpy(d.m, m, sizeof d.m); memcpy(d.c, c, sizeof d.c); d.flags = flags;
    s_draws.push_back(d);
}

extern "C" ID3D12Resource* rsx_rt_geo_run(ID3D12GraphicsCommandList* cl0, ID3D12Resource* depth, ID3D12Resource* color,
                                           uint32_t w, uint32_t h, const float cam[16], const float inv_cam[16], float jx, float jy)
{
    s_tlas_va = 0;
    if (!rsx_rt_geo_enabled() || !s_dev || !cl0 || !depth || !color || (s_draws.empty() && !(s_city && !s_guest.empty()))) return nullptr;
    if (!s_dev5 && FAILED(s_dev->QueryInterface(IID_PPV_ARGS(&s_dev5)))) { fail("DXR device", 0); return nullptr; }
    ID3D12GraphicsCommandList4* cl = nullptr;
    if (FAILED(cl0->QueryInterface(IID_PPV_ARGS(&cl))) || !cl) { fail("DXR command list", 0); return nullptr; }
    struct Rel { ID3D12GraphicsCommandList4* p; ~Rel() { if (p) p->Release(); } } rel_cl = { cl };
    const bool probe = g.check || (ban_on() && s_frame % 8 == 0);   /* look for geometry that is never seen */
    if (probe) {
        if (!build_pipeline()) { fail("setup (needs DXC: see [RT] lines)", 0); return nullptr; }
        if (!ensure_out(w, h)) { fail("output buffer", 0); return nullptr; }
    }

    Set& S = s_set[s_frame % 3];

    /* 1. one bottom-level structure per draw; strips get a generated index list */
    std::vector<Blas> blas; blas.reserve(s_draws.size());
    std::vector<uint32_t> inst_draw; inst_draw.reserve(s_draws.size());
    std::vector<float> xf; xf.reserve(s_draws.size() * 12);      /* per structure: row-major 3x4 object -> camera-relative world */
    uint64_t res_total = 0, scr_total = 0, idx_total = 0, tris_total = 0;

    /* The upscaler's own camera (cam) has its depth row converted to Direct3D's convention, so it cannot be compared
     * with the draws' raw constants. The main camera in raw terms is the matrix most rigid draws read; placements of
     * pre-transformed draws are recovered against that one. */
    float Gc[16], iGc[16]; bool have_gc = false, gc_clear = false;
    {
        std::vector<std::pair<std::vector<long>, int>> votes;
        for (size_t n = 0; n + 16 <= s_cams.size(); n += 16) {
            std::vector<long> key(16);
            for (int q = 0; q < 16; q++) key[q] = lroundf(s_cams[n + q] * 1000.0f);
            bool found = false;
            for (auto& v : votes) if (v.first == key) { v.second++; found = true; break; }
            if (!found) votes.push_back({ key, 1 });
        }
        int best = -1, bn = 0;
        for (size_t i = 0; i < votes.size(); i++) if (votes[i].second > bn) { bn = votes[i].second; best = (int)i; }
        if (best >= 0) {
            int all = 0; for (auto& v : votes) all += v.second;
            gc_clear = bn * 2 > all && bn >= 20;   /* sure enough to judge other draws by it */
            for (size_t n = 0; n + 16 <= s_cams.size(); n += 16) {   /* use a real draw's exact floats, not the rounded key */
                bool same = true;
                for (int q = 0; q < 16; q++) if (lroundf(s_cams[n + q] * 1000.0f) != votes[best].first[q]) { same = false; break; }
                if (same) { memcpy(Gc, &s_cams[n], sizeof Gc); have_gc = invert44(Gc, iGc); break; }
            }
        }
    }
    /* captured draws only need the upscaler's camera; the raw draw-voted one (Gc) is for constant-placed draws */
    const bool skin_ok = convert_skin(cl, inv_cam);
    if (skin_ok) world_update(cl0, cl);
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> remembered;
    world_instances(remembered, cam);
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> grp[2];   /* captured draws: [0] scene, [1] shadow casters */
    std::vector<uint32_t> members[2];
    for (size_t i = 0; i < s_draws.size(); i++) {
        const GeoDraw& d = s_draws[i];
        if ((d.kind < 3 && d.stride < 16) || d.vcount < 3) continue;   /* captured draws (kind 3) are packed float3 */
        if (!(d.flags & 1u) && d.kind < 3) { s_skip[5]++; continue; }     /* writes no depth: not a surface (captured G-buffer draws are kept) */
        if ((d.flags & 2u) && !g.alpha) { s_skip[6]++; continue; }         /* alpha tested: would be solid here */
        if (d.kind == 3 && ban_on() && s_banned.count(d.key)) continue;    /* never seen */
        if (d.kind < 3 && !have_gc) continue;
        float li[16];
        if (d.kind == 4 && (!skin_ok || !rsx_rt_light_pass_inverse(d.pass, li))) continue;
        float t[12];
        if (d.kind >= 3) {   /* animated: already converted to camera-relative world */
            if (!skin_ok) continue;
            memset(t, 0, sizeof t); t[0] = t[5] = t[10] = 1.0f;
        } else if (d.kind == 1) {   /* rigid: only draws seen through the main camera (others are reflection / secondary views) */
            float dm = 0.0f;
            for (int q = 0; q < 16; q++) { const float a = fabsf(d.c[q] - Gc[q]), sc = fmaxf(1.0f, fabsf(Gc[q])); if (a / sc > dm) dm = a / sc; }
            if (dm > 2e-3f) {
                const uint32_t slot = (d.flags >> 8) & 0x7FFu;
                if (gc_clear && s_skin_on == 1 && !s_vs_capture[slot]) {   /* a G-buffer draw: its camera is elsewhere */
                    s_vs_capture[slot] = 1;
                    fprintf(stderr, "[RT-SKIN] vertex program slot %u does not match the camera -- captured from now on%c", slot, 10);
                }
                s_skip[3]++; continue;
            }
            memcpy(t, d.m, sizeof t);
        } else {             /* pre-transformed: placement = inverse(main camera) * this draw's matrix, divided by its w scale */
            float M[16];
            for (int r = 0; r < 4; r++) for (int cc = 0; cc < 4; cc++) {
                float a = 0.0f; for (int q = 0; q < 4; q++) a += iGc[r * 4 + q] * d.c[q * 4 + cc];
                M[r * 4 + cc] = a;
            }
            const float k = M[15];
            if (!(fabsf(k) > 1e-3f) || fabsf(M[12]) > 2e-3f * fabsf(k) || fabsf(M[13]) > 2e-3f * fabsf(k) || fabsf(M[14]) > 2e-3f * fabsf(k)) { s_skip[4]++; continue; }
            for (int q = 0; q < 12; q++) t[q] = M[q] / k;
        }
        const bool strip = d.topo == 5;
        uint32_t icount = d.icount;
        if (strip) { if (d.ib) continue; icount = (d.vcount - 2) * 3; idx_total += (uint64_t)icount * 4; }
        else { if (d.topo != 4) continue; if (!d.ib && d.vcount % 3) continue; }
        Blas b = {};
        b.geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; b.geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        b.geo.Triangles.VertexBuffer.StartAddress = d.vb; b.geo.Triangles.VertexBuffer.StrideInBytes = d.stride;
        b.geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; b.geo.Triangles.VertexCount = d.vcount;
        if (d.ib || strip) { b.geo.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT; b.geo.Triangles.IndexCount = icount; }
        b.tris = (d.ib || strip) ? icount / 3 : d.vcount / 3;
        if (d.kind >= 3 && !d.ib && !strip) {   /* already in world space: joins its group's one structure */
            grp[d.kind == 4].push_back(b.geo); members[d.kind == 4].push_back((uint32_t)i); tris_total += b.tris;
            continue;
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {};
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; in.NumDescs = 1; in.pGeometryDescs = &b.geo;   /* re-pointed below */
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pi = {};
        s_dev5->GetRaytracingAccelerationStructurePrebuildInfo(&in, &pi);
        if (!pi.ResultDataMaxSizeInBytes) continue;
        b.res_off = align_up(res_total, 256); b.res_size = pi.ResultDataMaxSizeInBytes; res_total = b.res_off + b.res_size;
        b.scr_off = align_up(scr_total, 256); b.scr_size = pi.ScratchDataSizeInBytes;   scr_total = b.scr_off + b.scr_size;
        tris_total += b.tris;
        blas.push_back(b); inst_draw.push_back((uint32_t)i); xf.insert(xf.end(), t, t + 12);
    }
    for (int gr = 0; gr < 2; gr++) {
        if (grp[gr].empty()) continue;
        Blas b = {}; b.many = grp[gr].data(); b.nmany = (UINT)grp[gr].size();
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {};
        in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
        in.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; in.NumDescs = b.nmany; in.pGeometryDescs = b.many;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pi = {};
        s_dev5->GetRaytracingAccelerationStructurePrebuildInfo(&in, &pi);
        if (!pi.ResultDataMaxSizeInBytes) continue;
        b.res_off = align_up(res_total, 256); b.res_size = pi.ResultDataMaxSizeInBytes; res_total = b.res_off + b.res_size;
        b.scr_off = align_up(scr_total, 256); b.scr_size = pi.ScratchDataSizeInBytes;   scr_total = b.scr_off + b.scr_size;
        const float one[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
        blas.push_back(b); inst_draw.push_back(members[gr][0]); xf.insert(xf.end(), one, one + 12);
    }
    if (rsx_rt_city_active()) city_instances(cl, have_gc ? iGc : nullptr, remembered);
    if (blas.empty() && remembered.empty()) return nullptr;
    if (!res_total) res_total = scr_total = 256;   /* nothing but the city: the buffers must still exist */
    if (rsx_rt_light_casters() && (s_cast_log++ % 120) == 0) {
        uint32_t got = 0, all = 0;
        for (const GeoDraw& d : s_draws) all += d.kind == 4;
        got = (uint32_t)members[1].size();
        fprintf(stderr, "[RT-CAST] frame %u: %u shadow-pass draws captured, %u placed in the ray traced scene%c", s_cur_frame, all, got, 10);
    }
    if (g.debug) {   /* which parts were missing for a moment, and at which step they were lost */
        static const char* const why[] = { "not drawn by the scene pass", "drawn, not picked up", "capture refused (topology)",
                                           "no capture pipeline", "capture buffer refused", "captured but left out by the builder" };
        for (size_t j = 0; j < inst_draw.size(); j++) { auto it = s_parts.find(s_draws[inst_draw[j]].key); if (it != s_parts.end()) it->second.stage = 6; }
        for (int gr = 0; gr < 2; gr++) for (uint32_t m : members[gr]) { auto it = s_parts.find(s_draws[m].key); if (it != s_parts.end()) it->second.stage = 6; }
        s_builds++;
        for (auto& kv : s_parts) {
            Part& p = kv.second;
            if (p.stage == 6) {
                const uint64_t gap = p.last_ok ? s_builds - p.last_ok - 1 : 0;
                if (gap && gap <= 90 && p.nv >= 300 && s_part_lines < 600) {
                    s_part_lines++;
                    fprintf(stderr, "[RT-PART] part vs %08X fp %08X (%u verts, flags %X) missing %u frames: %s%c",
                            p.vs, p.fp, p.nv, p.flags & 0xFFu, (unsigned)gap, why[p.lost], 10);
                }
                p.last_ok = s_builds; p.lost = 0;
            } else if (p.stage > p.lost) p.lost = p.stage;
            p.stage = 0;
        }
    }
    /* the geometry descs live inside the vector: build from stable copies */
    const UINT64 inst_bytes = (UINT64)(blas.size() + remembered.size()) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tin = {};
    tin.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tin.Flags = rsx_rt_city_active() ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD   /* tens of thousands of instances */
                                   : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    tin.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; tin.NumDescs = (UINT)(blas.size() + remembered.size());
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tpi = {};
    {   /* the TLAS size only depends on the instance count: ask with a dummy address */
        tin.InstanceDescs = 0x10000;
        s_dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tin, &tpi);
    }
    if (!grow(S.blas, S.blas_cap, res_total, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr) ||
        !grow(S.scratch, S.scratch_cap, scr_total, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr) ||
        !grow(S.inst, S.inst_cap, inst_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &S.inst_map) ||
        !grow(S.tlas, S.tlas_cap, tpi.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr) ||
        !grow(S.tscratch, S.tscratch_cap, tpi.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr) ||
        (idx_total && !grow(S.idx, S.idx_cap, idx_total, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &S.idx_map))) {
        fail("acceleration structure memory", 0); return nullptr;
    }

    /* 2. fill the generated strip indices and the instance list, then record the builds */
    uint64_t idx_off = 0;
    D3D12_RAYTRACING_INSTANCE_DESC* insts = (D3D12_RAYTRACING_INSTANCE_DESC*)S.inst_map;
    const D3D12_GPU_VIRTUAL_ADDRESS blas_base = S.blas->GetGPUVirtualAddress();
    const D3D12_GPU_VIRTUAL_ADDRESS scr_base = S.scratch->GetGPUVirtualAddress();
    for (size_t k = 0; k < blas.size(); k++) {
        Blas& b = blas[k]; const GeoDraw& d = s_draws[inst_draw[k]];
        if (d.topo == 5 && !d.ib) {
            uint32_t* ix = (uint32_t*)(S.idx_map + idx_off);
            const uint32_t n = d.vcount - 2;
            for (uint32_t t = 0; t < n; t++) { ix[t * 3] = t; ix[t * 3 + 1] = t + 1 + (t & 1); ix[t * 3 + 2] = t + 2 - (t & 1); }
            b.geo.Triangles.IndexBuffer = S.idx->GetGPUVirtualAddress() + idx_off;
            idx_off += (uint64_t)n * 12;
        } else if (d.ib) {
            b.geo.Triangles.IndexBuffer = d.ib;
        }
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
        bd.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bd.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        bd.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; bd.Inputs.NumDescs = 1; bd.Inputs.pGeometryDescs = &b.geo;
        if (b.nmany) { bd.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD; bd.Inputs.NumDescs = b.nmany; bd.Inputs.pGeometryDescs = b.many; }
        bd.DestAccelerationStructureData = blas_base + b.res_off;
        bd.ScratchAccelerationStructureData = scr_base + b.scr_off;
        cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);

        D3D12_RAYTRACING_INSTANCE_DESC id = {};
        memcpy(id.Transform, &xf[k * 12], sizeof id.Transform);
        id.InstanceID = b.nmany ? 0x800000u : inst_draw[k] & 0x7FFFFFu; id.InstanceMask = s_draws[inst_draw[k]].kind == 4 ? 0x02 : 0x01;   /* 2: shadow casters, sun rays only */
        if (g.cull) {   /* the game culls back faces on most solid geometry; draws that do not cull (or cull FRONT) stay two-sided */
            const bool culls = (d.flags & 4u) && !(d.flags & 8u);
            const bool ccw = ((d.flags & 16u) != 0) != (g.cull == 2);
            id.Flags = (culls ? 0 : D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE) | (ccw ? D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE : 0);
        }
        id.AccelerationStructure = blas_base + b.res_off;
        insts[k] = id;
    }
    for (size_t k = 0; k < remembered.size(); k++) insts[blas.size() + k] = remembered[k];
    uav_barrier(cl, S.blas);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td = {};
    td.Inputs = tin; td.Inputs.InstanceDescs = S.inst->GetGPUVirtualAddress();
    td.DestAccelerationStructureData = S.tlas->GetGPUVirtualAddress();
    td.ScratchAccelerationStructureData = S.tscratch->GetGPUVirtualAddress();
    cl->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
    uav_barrier(cl, S.tlas);
    s_tlas_va = S.tlas->GetGPUVirtualAddress();
    if (!probe) { s_frame++; return nullptr; }

    /* 3. the check: one ray per pixel along the depth buffer's surface */
    const UINT set = (s_frame % kRing) * 3;
    D3D12_CPU_DESCRIPTOR_HANDLE c = s_heap->GetCPUDescriptorHandleForHeapStart(); c.ptr += (SIZE_T)set * s_inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Format = DXGI_FORMAT_R32_FLOAT;      s_dev->CreateShaderResourceView(depth, &sv, c); c.ptr += s_inc;
    sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; s_dev->CreateShaderResourceView(color, &sv, c); c.ptr += s_inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; uv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    s_dev->CreateUnorderedAccessView(s_out, nullptr, &uv, c);

    float k[28] = {0};
    memcpy(k, inv_cam, 64);
    k[16] = (float)w; k[17] = (float)h; k[18] = jx; k[19] = jy;
    k[20] = 0.02f; k[21] = 4.0f;           /* match tolerance: 2% of the distance, at least 4 cm */
    k[24] = g.cull ? 1.0f : 0.0f;
    k[25] = rsx_rt_city_view() ? 1.0f : 0.0f;   /* rays see the city from memory only */

    transition(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[] = { s_heap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(s_rs);
    cl->SetPipelineState(s_pso);
    cl->SetComputeRoot32BitConstants(0, 28, k, 0);
    cl->SetComputeRootShaderResourceView(1, S.tlas->GetGPUVirtualAddress());
    D3D12_GPU_DESCRIPTOR_HANDLE g0 = s_heap->GetGPUDescriptorHandleForHeapStart(); g0.ptr += (UINT64)set * s_inc;
    D3D12_GPU_DESCRIPTOR_HANDLE g2 = g0; g2.ptr += 2 * (UINT64)s_inc;
    cl->SetComputeRootDescriptorTable(2, g0);
    cl->SetComputeRootDescriptorTable(3, g2);
    cl->SetComputeRootUnorderedAccessView(4, s_stats->GetGPUVirtualAddress());
    transition(cl, s_stats, s_stats_st, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyBufferRegion(s_stats, 256, s_hit_zero, 0, kHitBytes);
    transition(cl, s_stats, s_stats_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cl->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
    uav_barrier(cl, s_stats);
    transition(cl, s_stats, s_stats_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cl->CopyBufferRegion(s_rb[s_frame % 3], 0, s_stats, 0, 48);
    /* RT-HIT: name the draws whose triangles sit in front of what is visible (counts are from two frames ago) */
    {
        const int old = (s_frame + 1) % 3;
        static uint32_t last = 0;
        void* hp = nullptr; D3D12_RANGE hr = { 0, kHitBytes };
        if (g.debug && s_frame > 4 && s_frame - last >= 20 && SUCCEEDED(s_hit_rb[old]->Map(0, &hr, &hp))) {
            const uint32_t* c = (const uint32_t*)hp;
            const uint32_t pix = (w / 4) * (h / 4);
            uint64_t all = 0; for (uint32_t i = 0; i < 4096; i++) all += c[i];
            if (all * 20 > pix) {
                last = s_frame;
                fprintf(stderr, "[RT-HIT] frame %u: %.0f%% of the picture has something in front of it%c", s_cur_frame, 100.0 * (double)all / pix, 10);
                std::vector<uint8_t> done(kHit, 0);
                for (int n = 0; n < 4; n++) {
                    uint32_t bi = 0, bv = 0;
                    for (uint32_t i = 0; i < 4096; i++) if (!done[i] && c[i] > bv) { bv = c[i]; bi = i; }
                    if (bv * 100 < pix) break;
                    done[bi] = 1;
                    if (bi < s_hit_names[old].size()) {
                        const HitName& h2 = s_hit_names[old][bi];
                        fprintf(stderr, "[RT-HIT]   %.0f%%: captured draw %u of %zu, vs slot %u, flags 0x%02x, %u vertices, key %016llx%c",
                                100.0 * bv / pix, bi, s_hit_names[old].size(), (h2.flags >> 8) & 0x7FFu, h2.flags & 0xFFu, h2.vcount, (unsigned long long)h2.key, 10);
                    } else fprintf(stderr, "[RT-HIT]   %.0f%%: other geometry (slot %u)%c", 100.0 * bv / pix, bi, 10);
                }
            }
            D3D12_RANGE nw = {0, 0}; s_hit_rb[old]->Unmap(0, &nw);
        }
        /* ban what is repeatedly in front of the picture and (almost) never part of it */
        if (ban_on() && s_frame > 16 && SUCCEEDED(s_hit_rb[old]->Map(0, &hr, &hp))) {
            const uint32_t* c = (const uint32_t*)hp;
            const uint32_t pix = (w / 4) * (h / 4);
            std::vector<uint32_t> bad;
            for (uint32_t i = 0; i < s_hit_names[old].size() && i < 4000; i++) {
                if (c[i] * 100 > pix && c[i] > 4 * c[4096 + i]) bad.push_back(i);
                else if (c[4096 + i] * 200 > pix) s_strikes.erase(s_hit_names[old][i].key);
            }
            if (bad.size() <= 4)   /* many at once means the whole scene is out of step, not these pieces */
                for (uint32_t i : bad) {
                    const uint64_t key = s_hit_names[old][i].key;
                    if (++s_strikes[key] >= 3 && s_banned.insert(key).second) {
                        fprintf(stderr, "[RT-BAN] leaving out never-seen geometry: %u vertices, key %016llx (%zu so far)%c",
                                s_hit_names[old][i].vcount, (unsigned long long)key, s_banned.size(), 10);
                        world_forget();
                    }
                }
            if (s_city && s_have_campos) {   /* the same for the city, piece by piece */
                if (s_ghost.size() < kCityHit) s_ghost.resize(kCityHit, 0);
                const uint32_t* cc = c + kHit;
                std::vector<uint32_t> out_u; uint64_t front = 0;
                for (uint32_t u = 0; u < s_uid_top; u++) {
                    const uint32_t f = cc[u * 2], m = cc[u * 2 + 1];
                    if (!(f | m)) continue;
                    front += f;
                    if (f >= 24 && f > 8 * m) out_u.push_back(u);
                    else if (m > 8 && m > f) s_ghost[u] &= 0xF0;
                }
                if (front * 3 < pix)   /* more than that: the camera is out of step, not these pieces */
                    for (uint32_t u : out_u) {
                        if (s_ghost[u] & 0x10) continue;
                        const uint8_t n = (uint8_t)((s_ghost[u] & 0x0F) + 1);
                        s_ghost[u] = (uint8_t)((s_ghost[u] & 0x20) | (n >= 3 ? 0x10 : n));
                        s_ghosts += n >= 3;
                    }
            }
            D3D12_RANGE nw = {0, 0}; s_hit_rb[old]->Unmap(0, &nw);
        }
        cl->CopyBufferRegion(s_hit_rb[s_frame % 3], 0, s_stats, 256, kHitBytes);
        s_hit_names[s_frame % 3].clear();
        for (uint32_t i : members[0]) s_hit_names[s_frame % 3].push_back({ s_draws[i].key, s_draws[i].vcount, s_draws[i].flags });
    }
    transition(cl, s_stats, s_stats_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (!g.check) { s_frame++; return nullptr; }

    /* 4. every ~3 seconds: what was captured, and what the check found (counts are cumulative on the GPU; the log shows
     *    the change since the last line, read from a copy made two frames ago) */
    if ((s_log_tick++ % 180) == 0) {
        uint32_t rigid = 0, pre = 0, skin = 0, casters = 0;
        for (size_t i = 0; i < blas.size(); i++) { if (blas[i].nmany) continue; const int kd = s_draws[inst_draw[i]].kind; (kd == 1 ? rigid : kd == 2 ? pre : skin)++; }
        skin += (uint32_t)(members[0].size() + members[1].size()); casters = (uint32_t)members[1].size();
        fprintf(stderr, "[RT-SKIN] frame %u: %u captured draws in the ray traced scene%c", s_cur_frame, skin, 10);
        fprintf(stderr, "[RT-CAST] frame %u: %u of those are shadow casters%c", s_cur_frame, casters, 10);
        fprintf(stderr, "[RT-GEO] frame %u: %zu structures (%u rigid, %u pre-transformed), %llu triangles; skipped: %u other topology, %u indexed strips, %u bad buffers, %u seen through another camera, %u unusable placements, %u write no depth, %u alpha-tested%c",
                s_cur_frame, blas.size(), rigid, pre, (unsigned long long)tris_total, s_skip[0], s_skip[1], s_skip[2], s_skip[3], s_skip[4], s_skip[5], s_skip[6], 10);
        /* does the captured geometry land where the game drew it? transform the first vertices of a few draws by their
         * object matrix and the camera, like the vertex program does, and count how many fall inside the view */
        int shown[3] = {0, 0, 0};
        const size_t step = blas.size() > 24 ? blas.size() / 24 : 1;
        for (size_t j = 0; j < blas.size(); j += step) {
            const GeoDraw& d = s_draws[inst_draw[j]];
            if (!d.cpu || d.kind < 1 || d.kind > 2 || shown[d.kind] >= 4) continue;
            shown[d.kind]++;
            const uint32_t nv = d.vcount < 256 ? d.vcount : 256;
            uint32_t inside = 0, behind = 0; float dmin = 1e30f, dmax = 0.0f; float w0[3] = {0, 0, 0}, v0[3] = {0, 0, 0};
            for (uint32_t v = 0; v < nv; v++) {
                const float* pv = (const float*)((const uint8_t*)d.cpu + (size_t)v * d.stride);
                float r[3];
                const float* mm = &xf[j * 12];
                for (int i = 0; i < 3; i++) r[i] = mm[i * 4 + 0] * pv[0] + mm[i * 4 + 1] * pv[1] + mm[i * 4 + 2] * pv[2] + mm[i * 4 + 3];
                float c[4];
                for (int i = 0; i < 4; i++) c[i] = cam[i * 4 + 0] * r[0] + cam[i * 4 + 1] * r[1] + cam[i * 4 + 2] * r[2] + cam[i * 4 + 3];
                const float dd = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                if (dd < dmin) dmin = dd; if (dd > dmax) dmax = dd;
                if (c[3] <= 1e-3f) behind++;
                else { const float nx = c[0] / c[3], ny = c[1] / c[3], nz = c[2] / c[3];
                       if (nx >= -1 && nx <= 1 && ny >= -1 && ny <= 1 && nz >= 0 && nz <= 1) inside++; }
                if (v == 0) { for (int i = 0; i < 3; i++) { w0[i] = r[i]; v0[i] = pv[i]; } }
            }
            fprintf(stderr, "[RT-GEO]   %s draw %u: stride %u, %u vertices, vertex 0 = (%.3g %.3g %.3g) -> camera-relative (%.0f %.0f %.0f) cm; of the first %u vertices %u inside the view, %u behind the camera; distance %.0f..%.0f cm%c",
                    d.kind == 1 ? "rigid" : "pre-transformed", inst_draw[j], d.stride, d.vcount, v0[0], v0[1], v0[2], w0[0], w0[1], w0[2],
                    nv, inside, behind, dmin, dmax, 10);
        }
        uint32_t v[12] = {}; D3D12_RANGE rr = { 0, 48 }; void* p = nullptr;
        ID3D12Resource* rb = s_rb[(s_frame + 1) % 3];
        if (s_frame > 4 && SUCCEEDED(rb->Map(0, &rr, &p))) { memcpy(v, p, 48); D3D12_RANGE nw = {0, 0}; rb->Unmap(0, &nw); }
        uint32_t dl[12] = {}; uint64_t tot = 0;
        for (int i = 1; i <= 10; i++) { dl[i] = v[i] - s_stats_prev[i]; tot += dl[i]; s_stats_prev[i] = v[i]; }
        if (tot && s_log_tick > 1) {
            auto pc = [&](int a, int b) { uint64_t s2 = 0; for (int i = a; i <= b; i++) s2 += dl[i]; return 100.0 * (double)s2 / (double)tot; };
            fprintf(stderr, "[RT-GEO] check vs depth buffer: %.1f%% match | ray tracing nearer: %.1f%% (hit at <2%% of the distance), %.1f%% (<20%%), %.1f%% (<50%%), %.1f%% (<80%%), %.1f%% (<98%%) | farther: %.1f%% (<125%%), %.1f%% (<200%%), %.1f%% (more) | %.1f%% no hit (%llu pixels)%c",
                    pc(1, 1), pc(2, 2), pc(3, 3), pc(4, 4), pc(5, 5), pc(6, 6), pc(7, 7), pc(8, 8), pc(9, 9), pc(10, 10), (unsigned long long)tot, 10);
        }
    }
    s_frame++;
    return g.debug ? s_out : nullptr;
}
