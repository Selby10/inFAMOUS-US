/* Ambient occlusion before the upscaler (screen-space Alchemy / GTAO, or ray traced against the frame's captured
 * geometry): see rsx_rt_ao.h. Self-contained (own heap, root signature, pipelines and textures). Three passes: raw
 * occlusion, edge-aware blur + temporal blend, apply. */
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "rsx_rt_ao.h"
#include "rsx_rt.h"
#include "rsx_rt_geo.h"
#include "rsx_rt_light.h"
#include <dxcapi.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {

struct Cfg { int on = 0, debug = 0, split = 0, compare = 0, mode = 1, rt = 0; float radius = 100.0f, strength = 1.2f, bias = 0.08f, power = 1.6f; };
Cfg g; int g_cfg_done = 0;

float envf(const char* n, float d, float lo, float hi)
{
    const char* e = getenv(n);
    if (!e || !*e) return d;
    const float v = (float)atof(e);
    return v < lo ? lo : v > hi ? hi : v;
}

void cfg_load()
{
    if (g_cfg_done) return;
    g_cfg_done = 1;
    const char* e = getenv("RT_AO");
    g.on = (e && *e && *e != '0') ? 1 : 0;
    const int sh = rsx_rt_light_shadow_mode();      /* RT_SHADOW: the shadow test rides on this pass (and its geometry) */
    const int lamps = rsx_rt_light_lamps_mode();    /* RT_LAMPS: so does the street-light test */
    if (!g.on && !sh && !lamps) return;
    const int shadow_only = !g.on; g.on = 1;
    g.mode = (int)envf("RT_AO_MODE", 2.0f, 0.0f, 2.0f);   /* default: ray traced (falls back to GTAO if DXR / DXC are unavailable) */
    g.radius = envf("RT_AO_RADIUS", 100.0f, 5.0f, 500.0f);
    g.strength = envf("RT_AO_STRENGTH", 1.2f, 0.0f, 2.0f);
    g.power = envf("RT_AO_POWER", g.mode == 2 ? 1.3f : 1.6f, 0.5f, 4.0f);   /* ray traced runs darker than GTAO at the same power */
    g.bias = envf("RT_AO_BIAS", 0.08f, 0.0f, 0.5f);
    const char* d = getenv("RT_AO_DEBUG");
    g.debug = (d && *d && *d != '0') ? 1 : 0;
    const char* sp = getenv("RT_AO_SPLIT");
    g.split = (sp && *sp && *sp != '0') ? 1 : 0;
    const char* cp = getenv("RT_AO_COMPARE");
    g.compare = (cp && *cp && *cp != '0') ? ((*cp == '2') ? 2 : 1) : 0;
    g.rt = (g.mode == 2 || g.compare == 2) ? 1 : 0;   /* ray traced version wanted: needs this frame's geometry (rsx_rt_geo.cpp) and DXC */
    if (sh || lamps) g.rt = 1;
    if (shadow_only) g.strength = 0.0f;               /* no AO darkening, shadow test only */
    if (g.rt) rsx_rt_geo_require();
    fprintf(stderr, "[RT-AO] on: %s, radius %.0f cm, strength %.2f, power %.2f, bias %.2f%s%s%s%c", g.mode == 2 ? "ray traced" : g.mode ? "GTAO" : "Alchemy",
            g.radius, g.strength, g.power, g.bias, g.debug ? ", DEBUG view" : "",
            g.split ? ", SPLIT (left half AO, right half original)" : "",
            g.compare == 2 ? ", COMPARE (left to right: original | GTAO | ray traced | ray traced wider)" : g.compare ? ", COMPARE (left to right: original | Alchemy | GTAO | GTAO wider)" : "", 10);
}

const char* const kHlsl =
    "cbuffer K : register(b0) { float4 ic0, ic1, ic2, ic3; float4 dims; float4 prm; float4 opt; float4 opt2; float4 sun; float4 shade; float4 fm0, fm1, fm2, fm3; };\n"
    "Texture2D<float> zt : register(t0);\n"
    "Texture2D<float4> sc : register(t1);\n"
    "#ifdef RT\n"
    "RaytracingAccelerationStructure tlas : register(t2);\n"
    "#endif\n"
    "Texture2D<float2> mvt : register(t3);\n"
    "Texture2D<float> pzt : register(t4);\n"
    "Texture2D<float4> rawt : register(t5);\n"
    "Texture2D<float4> histt : register(t6);\n"
    "Texture2D<float4> aoft : register(t7);\n"
    "RWTexture2D<unorm float4> o : register(u0);\n"
    "RWTexture2D<float4> rawo : register(u1);\n"
    "RWTexture2D<float4> aofo : register(u2);\n"
    "static const float PI = 3.14159265;\n"
    "\n"
    "float3 unproj(float2 px, float z) {\n"
    "  float2 pc = px + 0.5 - dims.zw;\n"
    "  float4 p = float4(pc.x / dims.x * 2.0 - 1.0, 1.0 - pc.y / dims.y * 2.0, z, 1.0);\n"
    "  float4 w = float4(dot(ic0, p), dot(ic1, p), dot(ic2, p), dot(ic3, p));\n"
    "  return w.xyz / w.w;\n"
    "}\n"
    "float zat(int2 i) {\n"
    "  i = clamp(i, int2(0, 0), int2(dims.xy) - 1);\n"
    "  return zt.Load(int3(i, 0));\n"
    "}\n"
    "float3 posat(int2 i) { return unproj(float2(i), zat(i)); }\n"
    "float ign(int2 ip) { return frac(52.9829189 * frac(dot(float2(ip), float2(0.06711056, 0.00583715)))); }\n"
    "\n"
    "// Alchemy-style: cheap hemisphere-free estimate (the first version).\n"
    "float ao_alchemy(int2 ip, float3 P, float3 N, float dist, float rad, float px_world, float strength, float bias, float fade) {\n"
    "  float rpx = rad / px_world;\n"
    "  if (rpx < 2.0 || fade <= 0.0) return 1.0;\n"
    "  rpx = min(rpx, 96.0);\n"
    "  const int TAPS = 14;\n"
    "  float rot = (ign(ip) + frac(prm.w * 0.61803398)) * 6.2831853;\n"
    "  float occ = 0.0;\n"
    "  [unroll] for (int i = 0; i < TAPS; i++) {\n"
    "    float a = rot + (float)i * 2.39996323;\n"
    "    float r = rpx * sqrt(((float)i + 0.5) / (float)TAPS);\n"
    "    int2 sp = ip + int2(round(float2(cos(a), sin(a)) * r));\n"
    "    if (zat(sp) >= 1.0) continue;\n"
    "    float3 v = posat(sp) - P;\n"
    "    float d2 = dot(v, v);\n"
    "    float vn = dot(N, v) * rsqrt(max(d2, 1e-6));\n"
    "    float w = saturate(1.0 - d2 / (rad * rad));\n"
    "    occ += max(vn - bias, 0.0) * w;\n"
    "  }\n"
    "  return saturate(1.0 - strength * fade * 2.0 * occ / (float)TAPS);\n"
    "}\n"
    "\n"
    "// GTAO (Jimenez et al. 2016, as in Intel's XeGTAO): horizon search in screen slices, integrated against the\n"
    "// surface normal.\n"
    "float ao_gtao(int2 ip, float3 P, float3 N, float dist, float rad, float px_world, float strength, float fade) {\n"
    "  float rpx = rad / px_world;\n"
    "  if (rpx < 2.0 || fade <= 0.0) return 1.0;\n"
    "  rpx = min(rpx, 200.0);\n"
    "  const int SLICES = 3, STEPS = 6;\n"
    "  const float3 V = -P / dist;\n"
    "  const float fr = rad * 0.6;\n"
    "  const float fMul = -1.0 / fr, fAdd = (rad * 0.4) / fr + 1.0;\n"
    "  float nz = ign(ip);\n"
    "  float nz2 = frac(nz * 7.31 + 0.37);\n"
    "  float z0 = zat(ip);\n"
    "  float vis = 0.0;\n"
    "  [unroll] for (int sl = 0; sl < SLICES; sl++) {\n"
    "    float phi = (frac(nz + prm.w * 0.61803398) + (float)sl) / (float)SLICES * PI;\n"
    "    float2 om = float2(cos(phi), sin(phi));\n"
    "    float3 dv = unproj(float2(ip) + om, z0) - P;\n"
    "    float3 ortho = normalize(dv - dot(dv, V) * V);\n"
    "    float3 axis = normalize(cross(ortho, V));\n"
    "    float3 pn = N - axis * dot(N, axis);\n"
    "    float pnl = max(length(pn), 1e-4);\n"
    "    float cosN = saturate(dot(pn, V) / pnl);\n"
    "    float n = sign(dot(ortho, pn)) * acos(cosN);\n"
    "    float low0 = cos(n + PI * 0.5), low1 = cos(n - PI * 0.5);\n"
    "    float hc0 = low0, hc1 = low1;\n"
    "    [unroll] for (int st = 0; st < STEPS; st++) {\n"
    "      float t = ((float)st + nz2) / (float)STEPS;\n"
    "      float off = max(t * t * rpx, 1.5);\n"
    "      int2 o2 = int2(round(om * off));\n"
    "      int2 s0 = ip + o2, s1 = ip - o2;\n"
    "      if (zat(s0) < 1.0) {\n"
    "        float3 d = posat(s0) - P; float l = length(d);\n"
    "        float shc = dot(d, V) / max(l, 1e-4);\n"
    "        shc = lerp(low0, shc, saturate(l * fMul + fAdd));\n"
    "        hc0 = max(hc0, shc);\n"
    "      }\n"
    "      if (zat(s1) < 1.0) {\n"
    "        float3 d = posat(s1) - P; float l = length(d);\n"
    "        float shc = dot(d, V) / max(l, 1e-4);\n"
    "        shc = lerp(low1, shc, saturate(l * fMul + fAdd));\n"
    "        hc1 = max(hc1, shc);\n"
    "      }\n"
    "    }\n"
    "    float h0 = -acos(clamp(hc1, -1.0, 1.0)), h1 = acos(clamp(hc0, -1.0, 1.0));\n"
    "    h0 = n + clamp(h0 - n, -PI * 0.5, PI * 0.5);\n"
    "    h1 = n + clamp(h1 - n, -PI * 0.5, PI * 0.5);\n"
    "    float sn = sin(n);\n"
    "    float ia0 = (cosN + 2.0 * h0 * sn - cos(2.0 * h0 - n)) * 0.25;\n"
    "    float ia1 = (cosN + 2.0 * h1 * sn - cos(2.0 * h1 - n)) * 0.25;\n"
    "    vis += pnl * (ia0 + ia1);\n"
    "  }\n"
    "  vis = saturate(vis / (float)SLICES);\n"
    "  return lerp(1.0, saturate(1.0 - strength * (1.0 - vis)), fade);\n"
    "}\n"
    "\n"
    "#ifdef RT\n"
    "// Ray traced AO: two cosine-weighted rays per pixel and frame against the frame's captured geometry (rsx_rt_geo.cpp).\n"
    "// Unlike the screen-space versions it sees surfaces that are off screen or hidden behind the one in front. One sample\n"
    "// per pixel is noisy: the temporal and spatial passes below clean it up.\n"
/* Some geometry the game submits is never seen (two such pieces can cover the whole view from high up). If the camera sees
 * straight through the point a ray hit, nothing is there: the ray carries on. */
    "bool see_through(float3 H) {\n"
    "  float4 h = float4(H, 1.0);\n"
    "  float w = dot(fm3, h);\n"
    "  if (w <= 1e-3) return false;\n"
    "  float2 ndc = float2(dot(fm0, h), dot(fm1, h)) / w;\n"
    "  float2 px = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * dims.xy + dims.zw;\n"
    "  if (any(px < 0.0) || any(px >= dims.xy)) return false;\n"
    "  int2 i = int2(px);\n"
    "  float z = zt.Load(int3(i, 0));\n"
    "  if (z >= 1.0) return true;\n"
    "  float3 eye = float3(ic0.z, ic1.z, ic2.z) / ic3.z;\n"
    "  float seen = length(unproj(float2(i), z) - eye), hit = length(H - eye);\n"
    "  return hit < seen - max(8.0, seen * 0.03);\n"
    "}\n"
/* The position rebuilt from the depth buffer and the ray traced copy of the same surface do not agree exactly, and the
 * gap grows with distance: rays then start under their own ground. Move the start onto the traced surface nearest to
 * it along the view ray. */
    "float snap_t(float3 o, float3 d, float tmax) {\n"
    "  RayDesc ray; ray.Origin = o; ray.Direction = d; ray.TMin = 0.0; ray.TMax = tmax;\n"
    "  RayQuery<RAY_FLAG_NONE> q; q.TraceRayInline(tlas, RAY_FLAG_FORCE_NON_OPAQUE, 0x01, ray); while (q.Proceed()) { if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && !see_through(ray.Origin + ray.Direction * q.CandidateTriangleRayT())) q.CommitNonOpaqueTriangleHit(); }\n"
    "  return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 1e30;\n"
    "}\n"
    "float3 snap_to_scene(float3 P) {\n"
    "  float3 eye = float3(ic0.z, ic1.z, ic2.z) / ic3.z;\n"
    "  float3 v = P - eye; float l = length(v);\n"
    "  if (!(l > 1.0)) return P;\n"
    "  v /= l;\n"
    "  float tol = max(10.0, l * 0.04);\n"
    "  float back = snap_t(P, -v, tol), fwd = snap_t(P, v, tol);\n"
    "  if (min(back, fwd) > tol) return P;\n"
    "  return back < fwd ? P - v * back : P + v * fwd;\n"
    "}\n"
    "float ao_rt(int2 ip, float3 P, float3 N, float dist, float rad, float strength, float fade) {\n"
    "  if (fade <= 0.0) return 1.0;\n"
    "  float n1 = frac(ign(ip) + prm.w * 0.61803398);\n"
    "  float n2 = frac(ign(ip.yx + int2(113, 57)) + prm.w * 0.75487767);\n"
    "  float3 T = normalize(abs(N.z) < 0.99 ? cross(N, float3(0, 0, 1)) : cross(N, float3(1, 0, 0)));\n"
    "  float3 B = cross(N, T);\n"
    "  float3 org = snap_to_scene(P) + N * max(2.0, dist * 0.006);\n"
    "  float tmin = max(0.5, dist * 0.003);\n"
    "  float occ = 0.0;\n"
    "  [unroll] for (int r = 0; r < 2; r++) {\n"
    "    float u1 = frac(n1 + (float)r * 0.5), u2 = frac(n2 + (float)r * 0.38196601);\n"
    "    float phi = 2.0 * PI * u1, st = sqrt(u2), ct = sqrt(1.0 - u2);\n"
    "    RayDesc ray;\n"
    "    ray.Origin = org; ray.Direction = T * (st * cos(phi)) + B * (st * sin(phi)) + N * ct; ray.TMin = tmin; ray.TMax = rad;\n"
    "    RayQuery<RAY_FLAG_NONE> q;\n"
    "    q.TraceRayInline(tlas, RAY_FLAG_FORCE_NON_OPAQUE, 0x01, ray);\n"
    "    while (q.Proceed()) { if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && !see_through(ray.Origin + ray.Direction * q.CandidateTriangleRayT())) q.CommitNonOpaqueTriangleHit(); }\n"
    "    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) occ += saturate(2.0 - 2.0 * q.CommittedRayT() / rad);\n"
    "  }\n"
    "  float vis = 1.0 - occ * 0.5;\n"
    "  return lerp(1.0, saturate(1.0 - min(strength, 1.0) * (1.0 - vis)), fade);\n"
    "}\n"
    "#endif\n"
    "\n"
    "// opt: x = debug view, y = 0 normal / 1 split (left AO, right original) / 2 compare (4 columns), z = power, w = mode (0 Alchemy, 1 GTAO, 2 ray traced)\n"
    "// opt2: x, y = last frame's jitter, z = history usable\n"
    "bool column_skipped(uint x, uint column) {\n"
    "  return (opt.y > 0.5 && opt.y < 1.5 && x >= (uint)(dims.x * 0.5)) || (opt.y > 1.5 && column == 0);\n"
    "}\n"
    "\n"
    "#ifdef RT\n"
    "// sun.xyz = unit vector towards the light, sun.w = 0 off / 1 right half / 2 full-screen mask / 3 full screen / 4 magenta test\n"
    "float3 jsun(int2 ip) {   // a different point of a small sun disc each frame: the history turns it into a soft edge\n"
    "  float a = 2.0 * PI * frac(ign(ip + int2(31, 17)) + prm.w * 0.61803398);\n"
    "  float r = 0.008 * sqrt(frac(ign(ip.yx + int2(7, 89)) + prm.w * 0.75487767));\n"
    "  float3 T = normalize(abs(sun.z) < 0.99 ? cross(sun.xyz, float3(0, 0, 1)) : cross(sun.xyz, float3(1, 0, 0)));\n"
    "  return normalize(sun.xyz + r * (cos(a) * T + sin(a) * cross(sun.xyz, T)));\n"
    "}\n"
    "float sun_vis(int2 ip, float z, out bool facing) {\n"
    "  float3 P = unproj(float2(ip), z);\n"
    "  float dist = length(P);\n"
    "  float3 Pl = posat(ip + int2(-1, 0)), Pr = posat(ip + int2(1, 0));\n"
    "  float3 Pu = posat(ip + int2(0, -1)), Pd = posat(ip + int2(0, 1));\n"
    "  float3 dx = abs(length(Pr) - dist) < abs(dist - length(Pl)) ? Pr - P : P - Pl;\n"
    "  float3 dy = abs(length(Pd) - dist) < abs(dist - length(Pu)) ? Pd - P : P - Pu;\n"
    "  float3 N = normalize(cross(dx, dy));\n"
    "  if (dot(N, P) > 0.0) N = -N;\n"
    "  facing = dot(N, sun.xyz) > 0.08;\n"
    "  if (!facing || dist > 15000.0) return 1.0;\n"
    "  RayDesc ray;\n"
    "  ray.Origin = snap_to_scene(P) + N * max(2.0, dist * 0.006); ray.Direction = jsun(ip); ray.TMin = max(0.5, dist * 0.003); ray.TMax = 20000.0;\n"
    "  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;\n"
    "  q.TraceRayInline(tlas, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_NON_OPAQUE, 0x01, ray);\n"
    "  while (q.Proceed()) { if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && !see_through(ray.Origin + ray.Direction * q.CandidateTriangleRayT())) q.CommitNonOpaqueTriangleHit(); }\n"
    "  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0.0;\n"
    "  // shadow-pass casters (mostly out of view): start further out, they are rougher copies of what is on screen\n"
    "  ray.TMin = max(40.0, dist * 0.02);\n"
    "  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q2;\n"
    "  q2.TraceRayInline(tlas, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_NON_OPAQUE, 0x02, ray);\n"
    "  while (q2.Proceed()) { if (q2.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && !see_through(ray.Origin + ray.Direction * q2.CandidateTriangleRayT())) q2.CommitNonOpaqueTriangleHit(); }\n"
    "  return q2.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;\n"
    "}\n"
    "// Street lamps: a short ray from the surface towards every lamp that lights it. The result is the share of the\n"
    "// lamp light (plus a little ambient) that still arrives. lopt: x count, y mode, z strength, w ray length (cm)\n"
    "cbuffer Lm : register(b1) { float4 lamp[128]; float4 lopt; float4 lopt2; };\n"
    "float lamp_vis(int2 ip, float z) {\n"
    "  float3 P = unproj(float2(ip), z);\n"
    "  float dist = length(P);\n"
    "  if (dist > 6000.0) return 1.0;\n"
    "  float3 Pl = posat(ip + int2(-1, 0)), Pr = posat(ip + int2(1, 0));\n"
    "  float3 Pu = posat(ip + int2(0, -1)), Pd = posat(ip + int2(0, 1));\n"
    "  float3 dx = abs(length(Pr) - dist) < abs(dist - length(Pl)) ? Pr - P : P - Pl;\n"
    "  float3 dy = abs(length(Pd) - dist) < abs(dist - length(Pu)) ? Pd - P : P - Pu;\n"
    "  float3 N = normalize(cross(dx, dy));\n"
    "  if (dot(N, P) > 0.0) N = -N;\n"
    "  float3 org = snap_to_scene(P) + N * max(2.0, dist * 0.006);\n"
    "  float total = lopt2.x, blocked = 0.0;\n"
    "  const int n = (int)lopt.x;\n"
    "  [loop] for (int i = 0; i < n; i++) {\n"
    "    float4 pr = lamp[i * 4], ci = lamp[i * 4 + 1], ax = lamp[i * 4 + 2], cs = lamp[i * 4 + 3];\n"
    "    float3 d = pr.xyz - org;\n"
    "    float l = length(d);\n"
    "    if (l >= pr.w || l < 1.0) continue;\n"
    "    float3 L = d / l;\n"
    "    float ndl = dot(N, L);\n"
    "    if (ndl <= 0.05) continue;\n"
    "    float w = saturate((pr.w - l) * ci.w) * ndl * dot(ci.rgb, float3(0.2126, 0.7153, 0.0722));\n"
    "    if (cs.x > 0.0) w *= saturate((dot(-L, ax.xyz) - ax.w) * cs.x);\n"
    "    if (w < 0.03) continue;\n"
    "    total += w;\n"
    "    RayDesc ray;\n"
    "    ray.Origin = org; ray.Direction = L; ray.TMin = max(0.5, dist * 0.003); ray.TMax = min(lopt.w, l - 40.0);   // stop short of the lamp head\n"
    "    if (ray.TMax <= ray.TMin) continue;\n"
    "    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;\n"
    "    q.TraceRayInline(tlas, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_NON_OPAQUE, 0x01, ray);\n"
    "    while (q.Proceed()) { if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && !see_through(ray.Origin + ray.Direction * q.CandidateTriangleRayT())) q.CommitNonOpaqueTriangleHit(); }\n"
    "    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) blocked += w;\n"
    "  }\n"
    "  return 1.0 - lopt.z * blocked / max(total, 1e-4);\n"
    "}\n"
    "#endif\n"
    "\n"
    "// Pass 1: raw occlusion (1 = open)\n"
    "[numthreads(8, 8, 1)] void raw(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)dims.x || id.y >= (uint)dims.y) return;\n"
    "  const int2 ip = int2(id.xy);\n"
    "  const uint column = (uint)(id.x * 4 / (uint)dims.x);\n"
    "  float ao = 1.0;\n"
    "  float z = zt.Load(int3(ip, 0));\n"
    "  if (!column_skipped(id.x, column) && z < 1.0) {\n"
    "    float3 P = unproj(float2(ip), z);\n"
    "    float dist = length(P);\n"
    "    float3 Pl = posat(ip + int2(-1, 0)), Pr = posat(ip + int2(1, 0));\n"
    "    float3 Pu = posat(ip + int2(0, -1)), Pd = posat(ip + int2(0, 1));\n"
    "    float3 dx = abs(length(Pr) - dist) < abs(dist - length(Pl)) ? Pr - P : P - Pl;\n"
    "    float3 dy = abs(length(Pd) - dist) < abs(dist - length(Pu)) ? Pd - P : P - Pu;\n"
    "    float3 N = normalize(cross(dx, dy));\n"
    "    if (dot(N, P) > 0.0) N = -N;\n"
    "    float px_world = max(length(unproj(float2(ip) + float2(1, 0), z) - P), 1e-4);\n"
    "    float fade = saturate(1.0 - dist / 9000.0);\n"
    "    float rad = prm.x, strength = prm.y;\n"
    "    int mode = (int)opt.w;\n"
    "    if (opt.y > 1.5) {\n"
    "#ifdef RT\n"
    "      mode = column == 1 ? 1 : 2;\n"
    "#else\n"
    "      mode = column == 1 ? 0 : 1;\n"
    "#endif\n"
    "      if (column == 3) rad *= 1.6;\n"
    "    }\n"
    "    if (mode == 0) ao = ao_alchemy(ip, P, N, dist, rad, px_world, strength, prm.z, fade);\n"
    "#ifdef RT\n"
    "    else if (mode == 2) ao = ao_rt(ip, P, N, dist, rad, strength, fade);\n"
    "#endif\n"
    "    else ao = ao_gtao(ip, P, N, dist, rad, px_world, strength, fade);\n"
    "  }\n"
    "  float vis = 1.0;\n"
    "#ifdef RT\n"
    "  if (sun.w > 0.5 && z < 1.0) { bool facing; vis = sun_vis(ip, z, facing); }\n"
    "#endif\n"
    "  float lv = 1.0;\n"
    "#ifdef RT\n"
    "  if (lopt.y > 0.5 && z < 1.0) lv = lamp_vis(ip, z);\n"
    "#endif\n"
    "  rawo[id.xy] = float4(ao, vis, lv, 1.0);\n"
    "}\n"
    "\n"
    "// Pass 2: edge-aware blur of the raw occlusion, then blend with last frame's result (motion-compensated)\n"
    "[numthreads(8, 8, 1)] void temporal(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)dims.x || id.y >= (uint)dims.y) return;\n"
    "  const int2 ip = int2(id.xy);\n"
    "  float z = zt.Load(int3(ip, 0));\n"
    "  if (z >= 1.0) { aofo[id.xy] = float4(1.0, 1.0, 1.0, 1.0); return; }\n"
    "  float3 P = unproj(float2(ip), z);\n"
    "  float dist = length(P);\n"
    "  float4 vsum = 0.0; float wsum = 0.0;\n"
    "  float2 smin = 1.0, smax = 0.0;  // range of this frame's shadows (sun, lamps) right around the pixel\n"
    "  [unroll] for (int dy = -2; dy <= 2; dy++) {\n"
    "    [unroll] for (int dx = -2; dx <= 2; dx++) {\n"
    "      int2 q = clamp(ip + int2(dx, dy), int2(0, 0), int2(dims.xy) - 1);\n"
    "      float zq = zt.Load(int3(q, 0));\n"
    "      if (zq >= 1.0) continue;\n"
    "      float dd = length(unproj(float2(q), zq) - P);\n"
    "      float w = exp(-(float)(dx * dx + dy * dy) * 0.3) * saturate(1.0 - dd / (0.03 * dist + 3.0));\n"
    "      vsum += w * rawt.Load(int3(q, 0));\n"
    "      wsum += w;\n"
    "      if (w > 0.0 && abs(dx) <= 1 && abs(dy) <= 1) { float2 sv = rawt.Load(int3(q, 0)).yz; smin = min(smin, sv); smax = max(smax, sv); }\n"
    "    }\n"
    "  }\n"
    "  float4 spatial = wsum > 0.0 ? vsum / wsum : rawt.Load(int3(ip, 0));\n"
    "  float4 result = spatial;\n"
    "  if (opt2.z > 0.5) {\n"
    "    float2 pc = float2(ip) + 0.5 - dims.zw;\n"
    "    float2 pp = pc + mvt.Load(int3(ip, 0)) + opt2.xy - 0.5;   // continuous coordinates in last frame's texels\n"
    "    int2 p0 = int2(floor(pp));\n"
    "    float2 f = pp - float2(p0);\n"
    "    float4 hs = 0.0; float hw = 0.0;\n"
    "    [unroll] for (int j = 0; j < 2; j++) {\n"
    "      [unroll] for (int i = 0; i < 2; i++) {\n"
    "        int2 t = p0 + int2(i, j);\n"
    "        if (t.x < 0 || t.y < 0 || t.x >= (int)dims.x || t.y >= (int)dims.y) continue;\n"
    "        float pz = pzt.Load(int3(t, 0));\n"
    "        if (pz >= 1.0) continue;\n"
    "        float ratio = (1.0 - z) / max(1.0 - pz, 1e-4);      // 1 - z is proportional to 1 / distance\n"
    "        float ok = abs(ratio - 1.0) < 0.06 ? 1.0 : 0.0;       // same surface as last frame?\n"
    "        float bw = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y);\n"
    "        hs += bw * ok * histt.Load(int3(t, 0));\n"
    "        hw += bw * ok;\n"
    "      }\n"
    "    }\n"
    "    if (hw > 0.05) {\n"
    "      float4 h = hs / hw;\n"
    "      if (smin.x <= smax.x) h.yz = clamp(h.yz, smin, smax);   // moved on: drop the old shadow at once\n"
    "      result = lerp(h, spatial, float4(0.12, 0.25, 0.25, 0.25));\n"
    "    }\n"
    "  }\n"
    "  aofo[id.xy] = result;\n"
    "}\n"
    "\n"
    "// Pass 3: apply to the picture\n"
    "[numthreads(8, 8, 1)] void apply(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)dims.x || id.y >= (uint)dims.y) return;\n"
    "  const int2 ip = int2(id.xy);\n"
    "  float4 col = sc.Load(int3(ip, 0));\n"
    "  const uint column = (uint)(id.x * 4 / (uint)dims.x);\n"
    "  if (column_skipped(id.x, column)) { o[id.xy] = col; return; }\n"
    "  float z = zt.Load(int3(ip, 0));\n"
    "  if (z >= 1.0) { o[id.xy] = opt.x > 0.5 ? float4(1, 1, 1, 1) : col; return; }\n"
    "  float power = opt.z;\n"
    "  if (opt.y > 1.5 && column == 3) power *= 1.5;\n"
    "  float ao = max(pow(saturate(aoft.Load(int3(ip, 0)).x), power), 0.2);   // never fully black\n"
    "  if (opt.x > 0.5) { o[id.xy] = float4(ao, ao, ao, 1); return; }\n"
    "  col.rgb *= pow(ao, 0.4545);   // the scene is sRGB-encoded: darken as if in linear light\n"
    "#ifdef RT\n"
    "  if (sun.w > 0.5) {\n"
    "    float vis = saturate(aoft.Load(int3(ip, 0)).y);\n"
    "    if (sun.w > 1.5 && sun.w < 2.5) { bool facing; sun_vis(ip, z, facing); o[id.xy] = float4(facing ? float3(vis, vis, vis) : float3(0.45, 0.45, 0.45), 1); return; }\n"
    "    const bool right = id.x >= (uint)(dims.x * 0.5);\n"
    "    if (sun.w > 3.5) { if (right && vis < 0.5) col.rgb = lerp(col.rgb, float3(1, 0, 1), 0.55); }\n"
    "    else {\n"
    "      if (sun.w > 2.5 || right) col.rgb *= lerp(shade.x, 1.0, vis);\n"
    "      if (sun.w < 2.5 && id.x == (uint)(dims.x * 0.5)) col.rgb = float3(1, 1, 1);   // divider\n"
    "    }\n"
    "  }\n"
    "  if (lopt.y > 0.5) {\n"
    "    float lv = saturate(aoft.Load(int3(ip, 0)).z);\n"
    "    if (lopt.y > 1.5 && lopt.y < 2.5) { o[id.xy] = float4(lv, lv, lv, 1); return; }\n"
    "    if (lopt.y > 2.5 || id.x >= (uint)(dims.x * 0.5)) col.rgb *= pow(max(lv, 0.05), 0.4545);\n"
    "    if (lopt.y < 1.5 && id.x == (uint)(dims.x * 0.5)) col.rgb = float3(1, 1, 1);   // divider\n"
    "  }\n"
    "#endif\n"
    "  o[id.xy] = col;\n"
    "}\n";

ID3D12Device* s_dev = nullptr;
ID3D12RootSignature* s_rs = nullptr;
ID3D12PipelineState *s_pso_raw = nullptr, *s_pso_tmp = nullptr, *s_pso_app = nullptr;
ID3D12DescriptorHeap* s_heap = nullptr;
UINT s_inc = 0;
ID3D12Resource* s_out = nullptr; uint32_t s_ow = 0, s_oh = 0;
D3D12_RESOURCE_STATES s_out_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
ID3D12Resource* s_raw = nullptr; D3D12_RESOURCE_STATES s_raw_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
ID3D12Resource* s_aof[2] = {nullptr, nullptr}; D3D12_RESOURCE_STATES s_aof_st[2] = {D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
int s_flip = 0; bool s_have_hist = false;
uint32_t s_frame = 0;
ID3D12Resource* s_lcb = nullptr; uint8_t* s_lmap = nullptr;   /* lamp constants, one slot per descriptor set */
const UINT kLampBytes = 2304;   /* 128 + 2 float4, rounded up to 256 */
int s_failed = 0;
const UINT kRing = 8;       /* descriptor sets: the GPU may still be reading the last frames' */
const UINT kSet = 10;       /* depth, colour, motion, last depth, raw, history, filtered | out, raw, filtered (UAV) */

void release_pipeline()
{
    if (s_pso_raw) { s_pso_raw->Release(); s_pso_raw = nullptr; }
    if (s_pso_tmp) { s_pso_tmp->Release(); s_pso_tmp = nullptr; }
    if (s_pso_app) { s_pso_app->Release(); s_pso_app = nullptr; }
    if (s_rs) { s_rs->Release(); s_rs = nullptr; }
    if (s_heap) { s_heap->Release(); s_heap = nullptr; }
}

void fail(const char* what, long long code)
{
    fprintf(stderr, "[RT-AO] %s failed (0x%llX) -- off for this run%c", what, (unsigned long long)code, 10);
    s_failed = 1;
}

ID3D12PipelineState* make_pso(const char* entry)
{
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = s_rs;
    ID3DBlob* cs = nullptr; IDxcBlob* dcs = nullptr; ID3DBlob* err = nullptr;
    if (g.rt) {   /* DXR inline ray queries need shader model 6.5, compiled with DXC */
        const std::string src = std::string("#define RT 1\n") + kHlsl;
        dcs = rsx_rt_compile(src.c_str(), entry, "cs_6_5");
        if (!dcs) return nullptr;
        pd.CS.pShaderBytecode = dcs->GetBufferPointer(); pd.CS.BytecodeLength = dcs->GetBufferSize();
    } else {
        if (FAILED(D3DCompile(kHlsl, strlen(kHlsl), "rt_ao", nullptr, nullptr, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
            if (err) { fprintf(stderr, "[RT-AO] shader (%s): %s%c", entry, (const char*)err->GetBufferPointer(), 10); err->Release(); }
            return nullptr;
        }
        pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
    }
    ID3D12PipelineState* pso = nullptr;
    const HRESULT hr = s_dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso));
    if (cs) cs->Release();
    if (dcs) dcs->Release();
    return FAILED(hr) ? nullptr : pso;
}

int build()
{
    if (s_pso_app) return 1;
    D3D12_DESCRIPTOR_RANGE sr[2] = {};
    sr[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; sr[0].NumDescriptors = 2; sr[0].BaseShaderRegister = 0;                  /* t0 depth, t1 colour */
    sr[0].OffsetInDescriptorsFromTableStart = 0;
    sr[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; sr[1].NumDescriptors = 5; sr[1].BaseShaderRegister = 3;                  /* t3..t7 */
    sr[1].OffsetInDescriptorsFromTableStart = 2;
    D3D12_DESCRIPTOR_RANGE ur = {}; ur.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; ur.NumDescriptors = 3;                      /* u0..u2 */
    D3D12_ROOT_PARAMETER p[5] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 56;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 2; p[1].DescriptorTable.pDescriptorRanges = sr;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &ur;
    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[3].Descriptor.ShaderRegister = 2;                                      /* t2: this frame's TLAS (ray traced mode) */
    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[4].Descriptor.ShaderRegister = 1;                                      /* b1: street lamps */
    for (auto& q : p) q.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 5; rsd.pParameters = p;
    ID3DBlob *sig = nullptr, *err = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) {
        if (err) { fprintf(stderr, "[RT-AO] root signature: %s%c", (const char*)err->GetBufferPointer(), 10); err->Release(); }
        return 0;
    }
    HRESULT hr = s_dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&s_rs));
    sig->Release();
    if (FAILED(hr)) return 0;
    s_pso_raw = make_pso("raw"); s_pso_tmp = make_pso("temporal"); s_pso_app = make_pso("apply");
    if (!s_pso_raw || !s_pso_tmp || !s_pso_app) return 0;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = kSet * kRing;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(s_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_heap)))) return 0;
    s_inc = s_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return 1;
}

ID3D12Resource* make_tex(uint32_t w, uint32_t h, DXGI_FORMAT fmt)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1;
    rd.MipLevels = 1; rd.Format = fmt; rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* r = nullptr;
    if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

int ensure_textures(uint32_t w, uint32_t h)
{
    if (s_out && s_ow == w && s_oh == h) return 1;
    if (s_out) { s_out->Release(); s_out = nullptr; }
    if (s_raw) { s_raw->Release(); s_raw = nullptr; }
    for (auto& a : s_aof) if (a) { a->Release(); a = nullptr; }
    s_out = make_tex(w, h, DXGI_FORMAT_R8G8B8A8_UNORM);
    s_raw = make_tex(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    s_aof[0] = make_tex(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    s_aof[1] = make_tex(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT);
    if (!s_out || !s_raw || !s_aof[0] || !s_aof[1]) return 0;
    s_out_st = s_raw_st = s_aof_st[0] = s_aof_st[1] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    s_ow = w; s_oh = h; s_have_hist = false;
    return 1;
}

void transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES to)
{
    if (cur == to) return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r; b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur; b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b);
    cur = to;
}

void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = r; cl->ResourceBarrier(1, &b);
}

} // namespace

extern "C" void rsx_rt_ao_device(ID3D12Device* dev) { s_dev = dev; cfg_load(); }   /* read the settings now: ray traced AO switches geometry capture on before the first draw */

extern "C" int rsx_rt_ao_enabled(void) { cfg_load(); return g.on && !s_failed; }

/* inverse of the inverse camera: camera-relative world -> clip (all zero if it cannot be inverted, which keeps every hit) */
static void forward_of(const float* m, float* out)
{
    double a[4][8] = {};
    for (int r = 0; r < 4; r++) { for (int c = 0; c < 4; c++) a[r][c] = m[r * 4 + c]; a[r][4 + r] = 1.0; }
    for (int c = 0; c < 4; c++) {
        int best = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[best][c])) best = r;
        if (!(fabs(a[best][c]) > 1e-20)) return;
        for (int q = 0; q < 8; q++) { const double t = a[c][q]; a[c][q] = a[best][q]; a[best][q] = t; }
        const double d = a[c][c];
        for (int q = 0; q < 8; q++) a[c][q] /= d;
        for (int r = 0; r < 4; r++) if (r != c) { const double f = a[r][c]; for (int q = 0; q < 8; q++) a[r][q] -= f * a[c][q]; }
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[r * 4 + c] = (float)a[r][4 + c];
}

extern "C" ID3D12Resource* rsx_rt_ao_run(ID3D12GraphicsCommandList* cl, ID3D12Resource* depth, ID3D12Resource* color,
                                          uint32_t w, uint32_t h, const float inv_cam[16], float jx, float jy,
                                          ID3D12Resource* mv, ID3D12Resource* pdepth, float pjx, float pjy, int hist_ok)
{
    if (!rsx_rt_ao_enabled() || !s_dev || !cl || !depth || !color || !w || !h) return nullptr;
    if (!build() && g.rt) {   /* no DXR / DXC here: use the screen-space version instead */
        fprintf(stderr, "[RT-AO] ray traced setup failed (see [RT] lines) -- using GTAO instead%c", 10);
        release_pipeline();
        g.rt = 0; if (g.mode == 2) g.mode = 1; if (g.compare == 2) g.compare = 1;
        if (g.power == 1.3f) g.power = 1.6f;
        rsx_rt_geo_release();
        s_have_hist = false;
    }
    if (!s_pso_app && !build()) { fail("setup", 0); return nullptr; }
    if (!ensure_textures(w, h)) { fail("textures", 0); return nullptr; }
    uint64_t tlas = 0;
    if (g.rt) {
        tlas = rsx_rt_geo_tlas();
        if (!tlas) { static int n = 0; if (n++ == 0) fprintf(stderr, "[RT-AO] no acceleration structure this frame -- skipping ray traced AO%c", 10); s_have_hist = false; return nullptr; }
    }
    const int cur = s_flip, prev = s_flip ^ 1;
    const bool use_hist = hist_ok && s_have_hist && mv && pdepth;

    /* this frame's descriptor set */
    const UINT set = (s_frame % kRing) * kSet;
    D3D12_CPU_DESCRIPTOR_HANDLE c = s_heap->GetCPUDescriptorHandleForHeapStart();
    c.ptr += (SIZE_T)set * s_inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    auto srv = [&](ID3D12Resource* r, DXGI_FORMAT f) { sv.Format = f; s_dev->CreateShaderResourceView(r, &sv, c); c.ptr += s_inc; };
    srv(depth, DXGI_FORMAT_R32_FLOAT);
    srv(color, DXGI_FORMAT_R8G8B8A8_UNORM);
    srv(use_hist ? mv : nullptr, DXGI_FORMAT_R16G16_FLOAT);                 /* a null view reads as zero */
    srv(use_hist ? pdepth : nullptr, DXGI_FORMAT_R32_FLOAT);
    srv(s_raw, DXGI_FORMAT_R16G16B16A16_FLOAT);
    srv(s_aof[prev], DXGI_FORMAT_R16G16B16A16_FLOAT);
    srv(s_aof[cur], DXGI_FORMAT_R16G16B16A16_FLOAT);
    D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    uv.Format = DXGI_FORMAT_R8G8B8A8_UNORM; s_dev->CreateUnorderedAccessView(s_out, nullptr, &uv, c); c.ptr += s_inc;
    uv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; s_dev->CreateUnorderedAccessView(s_raw, nullptr, &uv, c); c.ptr += s_inc;
    s_dev->CreateUnorderedAccessView(s_aof[cur], nullptr, &uv, c);

    float k[56] = {0};
    forward_of(inv_cam, k + 40);
    memcpy(k, inv_cam, 64);
    k[16] = (float)w; k[17] = (float)h; k[18] = jx; k[19] = jy;
    k[20] = g.radius; k[21] = g.strength; k[22] = g.bias; k[23] = (float)(s_frame & 0xFFFF);
    k[24] = (float)g.debug; k[25] = g.compare ? 2.0f : (float)g.split; k[26] = g.power; k[27] = (float)g.mode;
    k[28] = pjx; k[29] = pjy; k[30] = use_hist ? 1.0f : 0.0f;
    { float L[3]; const int shm = rsx_rt_light_shadow_mode();
      if (shm && tlas && rsx_rt_light_sun(L)) { k[32] = L[0]; k[33] = L[1]; k[34] = L[2]; k[35] = (float)shm;
        const char* e = getenv("RT_SHADOW_STRENGTH"); float st = e ? (float)atof(e) : 0.4f; if (!(st >= 0.0f && st <= 1.0f)) st = 0.4f; k[36] = 1.0f - st; }
      else if (shm) { static int n = 0; if (n++ == 0) fprintf(stderr, "[RT-SHADOW] waiting for the sun direction (see [RT-LIGHT] lines)%c", 10); } }
    D3D12_GPU_VIRTUAL_ADDRESS lamp_va = 0;
    {
        if (!s_lcb) {
            D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = (UINT64)kLampBytes * kRing; rd.Height = 1;
            rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&s_lcb))) ||
                FAILED(s_lcb->Map(0, nullptr, (void**)&s_lmap))) { fail("lamp buffer", 0); return nullptr; }
        }
        const UINT slot = s_frame % kRing;
        float* f = (float*)(s_lmap + (size_t)slot * kLampBytes);
        const int mode = tlas ? rsx_rt_light_lamps_mode() : 0;
        const int n = mode ? rsx_rt_light_lamps_take(f, 32) : 0;
        f[512] = (float)n; f[513] = (float)mode;
        f[514] = envf("RT_LAMP_STRENGTH", 0.7f, 0.0f, 1.0f);
        f[515] = envf("RT_LAMP_LENGTH", 40.0f, 20.0f, 1000.0f);
        f[516] = envf("RT_LAMP_AMBIENT", 0.25f, 0.01f, 5.0f); f[517] = f[518] = f[519] = 0.0f;
        lamp_va = s_lcb->GetGPUVirtualAddress() + (UINT64)slot * kLampBytes;
    }
    s_frame++;

    transition(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(cl, s_raw, s_raw_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(cl, s_aof[cur], s_aof_st[cur], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition(cl, s_aof[prev], s_aof_st[prev], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12DescriptorHeap* heaps[] = { s_heap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(s_rs);
    cl->SetComputeRoot32BitConstants(0, 56, k, 0);
    if (tlas) cl->SetComputeRootShaderResourceView(3, tlas);
    cl->SetComputeRootConstantBufferView(4, lamp_va);
    D3D12_GPU_DESCRIPTOR_HANDLE g0 = s_heap->GetGPUDescriptorHandleForHeapStart();
    g0.ptr += (UINT64)set * s_inc;
    D3D12_GPU_DESCRIPTOR_HANDLE g1 = g0; g1.ptr += 7 * (UINT64)s_inc;
    cl->SetComputeRootDescriptorTable(1, g0);
    cl->SetComputeRootDescriptorTable(2, g1);
    const UINT gx = (w + 7) / 8, gy = (h + 7) / 8;

    cl->SetPipelineState(s_pso_raw);                       /* 1. raw occlusion */
    cl->Dispatch(gx, gy, 1);
    uav_barrier(cl, s_raw);
    transition(cl, s_raw, s_raw_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    cl->SetPipelineState(s_pso_tmp);                       /* 2. blur + history */
    cl->Dispatch(gx, gy, 1);
    uav_barrier(cl, s_aof[cur]);
    transition(cl, s_aof[cur], s_aof_st[cur], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    cl->SetPipelineState(s_pso_app);                       /* 3. apply */
    cl->Dispatch(gx, gy, 1);
    uav_barrier(cl, s_out);
    transition(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    s_flip ^= 1; s_have_hist = true;
    { static int n = 0; if (n++ == 0) fprintf(stderr, "[RT-AO] first frame (%ux%u)%c", w, h, 10); }
    return s_out;
}
