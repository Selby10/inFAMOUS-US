/* rsx_photo.h (part of rsx_d3d12_backend.c) -- photo mode: looks (filters), frames and saved pictures.
 *
 * infamous-recomp/trainer.cpp owns the free camera and sets the values below; rsx_ui_overlay.c (build_photo) draws the panel.
 * photo_pass() runs after the finished picture of the game and before anything the port draws, so neither the panel nor the frame rate
 * is ever in a saved picture. The HUD is left out of the replay while the camera is free (rsx_d3d12_backend.c, photo_hud). */
#include "../codec/stb_image_write.h"
extern volatile int g_freecam_on;                       /* cellPad.c */
volatile int g_photo_look = 0, g_photo_amount = 100;    /* which look, how much of it in per cent */
volatile int g_photo_item = 0;                          /* the marked one of the panel: trainer.cpp, PHI_* */
volatile int g_photo_frame = 0, g_photo_vignette = 0;   /* k_photo_frames; 0 off, 1 soft, 2 strong */
volatile long g_photo_shot = 0;                         /* 1 = save the next picture */
volatile unsigned long long g_photo_said_ms = 0; char g_photo_said[128];   /* what became of it, for the panel */
const char* const k_photo_looks[] = { "None", "Noir", "Silver", "Sepia", "Comic Book", "Conduit", "Hero", "Infamous", "Golden Hour", "Cold Night", "Faded Film", "Vivid", "Old Broadcast" };
const int k_photo_looks_n = (int)(sizeof k_photo_looks / sizeof *k_photo_looks);
const char* const k_photo_frames[] = { "None", "Cinema", "Square", "Portrait", "White Border", "Comic Panel" };
const int k_photo_frames_n = (int)(sizeof k_photo_frames / sizeof *k_photo_frames);

static const char k_photo_vs[] = "struct O { float4 p : SV_Position; float2 t : T; };\n"
    "O main(uint id : SV_VertexID) { O o; o.t = float2((id << 1) & 2, id & 2); o.p = float4(o.t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
static const char k_photo_ps[] =
    "cbuffer C : register(b0) { float2 size; int look; float amount; int frame_; int vign; float time; float pad; };\n"
    "Texture2D t0 : register(t0); SamplerState s0 : register(s0);\n"
    "float lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }\n"
    "float3 at(float2 t) { return t0.SampleLevel(s0, t, 0).rgb; }\n"
    "float hash(float2 p) { float3 q = frac(float3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }\n"
    "float3 sat(float3 c, float k) { return lerp(lum(c).xxx, c, k); }\n"
    "float3 con(float3 c, float k) { return saturate((c - 0.5) * k + 0.5); }\n"
    "float3 grade(float3 c, float3 dark, float3 light) { float l = lum(c); return c * lerp(dark, light, smoothstep(0.05, 0.75, l)); }\n"
    "float3 comic(float2 uv, float3 c) {\n"
    "  float2 e = 1.5 * size.y / 1080.0 / size; float l[9]; int n = 0;\n"
    "  [unroll] for (int y = -1; y <= 1; y++) [unroll] for (int x = -1; x <= 1; x++) l[n++] = lum(at(uv + e * float2(x, y)));\n"
    "  float gx = l[2] + 2 * l[5] + l[8] - l[0] - 2 * l[3] - l[6], gy = l[6] + 2 * l[7] + l[8] - l[0] - 2 * l[1] - l[2];\n"
    "  float ink = 1 - smoothstep(0.22, 0.75, length(float2(gx, gy)) / (0.35 + l[4]));\n"
    "  float3 s = 0; [unroll] for (int i = 0; i < 8; i++) { float a = i * 0.785398; s += at(uv + e * 2.0 * float2(cos(a), sin(a))); } s = (s + c) / 9;\n"
    "  float v = max(lum(s), 0.004), q = pow(v, 0.6) * 5, f = floor(q), b = (f + smoothstep(0.42, 0.58, q - f)) / 5; b = pow(b, 1 / 0.6);\n"
    "  float3 o = sat(s * (b / v), 1.35);\n"
    "  float2 d = mul(float2x2(0.7071, -0.7071, 0.7071, 0.7071), uv * size * (1080.0 / size.y)) / 6.0; d = frac(d) - 0.5;\n"
    "  float dots = smoothstep(0.08, -0.08, length(d) - 0.46 * sqrt(saturate(1 - v * 3.2)));\n"
    "  return saturate(lerp(o, o * 0.45, dots * 0.6)) * ink; }\n"
    "float3 style(float2 uv, float3 c) {\n"
    "  if (look == 1) { float l = lum(c * float3(1.25, 1.0, 0.7)); return smoothstep(0.03, 0.78, l).xxx; }\n"
    "  if (look == 2) { float l = pow(lum(c), 0.9); return lerp(0.03, 0.97, l) * float3(0.98, 1.0, 1.02); }\n"
    "  if (look == 3) { float l = lum(c); return con(l.xxx, 1.05) * float3(1.12, 0.94, 0.72) + float3(0.03, 0.015, 0); }\n"
    "  if (look == 4) return comic(uv, c);\n"
    "  if (look == 5) { float b = saturate((c.b - max(c.r, c.g) * 0.85) * 3); float3 g = sat(c, 0.55) * float3(0.82, 0.95, 1.18); return con(g, 1.15) + b * float3(0.10, 0.35, 0.60); }\n"
    "  if (look == 6) return con(grade(sat(c, 1.05), float3(0.75, 0.95, 1.30), float3(1.02, 1.04, 1.06)), 1.06) + float3(0, 0.005, 0.02);\n"
    "  if (look == 7) return con(grade(sat(c, 0.75), float3(1.15, 0.68, 0.66), float3(1.16, 0.96, 0.88)), 1.18);\n"
    "  if (look == 8) return con(grade(sat(c, 1.12), float3(0.95, 0.88, 1.05), float3(1.22, 1.04, 0.78)), 1.03);\n"
    "  if (look == 9) return grade(sat(c, 0.7), float3(0.62, 0.80, 1.22), float3(0.88, 0.98, 1.14));\n"
    "  if (look == 10) { float3 g = lerp(0.07, 0.93, sat(c, 0.72)) * float3(1.04, 1.0, 0.94) + float3(0.0, 0.01, 0.025); return g + (hash(floor(uv * size) + time) - 0.5) * 0.045; }\n"
    "  if (look == 11) return con(sat(c, 1.38), 1.10);\n"
    "  if (look == 12) { float2 p = uv; float2 k = uv * 2 - 1; p += k * dot(k.yx, k.yx) * 0.012; float h = 2.2 * size.y / 1080.0 / size.x;\n"
    "    float3 g = float3(at(p + float2(h, 0)).r, at(p).g, at(p - float2(h, 0)).b); g = sat(g, 0.55) * float3(0.94, 1.05, 1.0);\n"
    "    g *= 0.88 + 0.12 * sin(p.y * 540.0 * 3.14159); g += (hash(floor(uv * size * 540.0 / size.y) + time) - 0.5) * 0.10; return any(abs(p * 2 - 1) > 1) ? 0 : g * 1.08; }\n"
    "  return c; }\n"
    "float4 main(float4 pos : SV_Position, float2 uv : T) : SV_Target {\n"
    "  float3 c = at(uv); c = lerp(c, saturate(style(uv, c)), amount);\n"
    "  if (vign) { float2 k = (uv - 0.5) * float2(1.0, 0.85); float r = dot(k, k) * 2.0; c *= lerp(1.0, smoothstep(1.15, vign > 1 ? 0.05 : 0.25, r), vign > 1 ? 0.9 : 0.6); }\n"
    "  float2 px = uv * size, ed = min(px, size - px); float u = size.y / 1080.0, want = 0;\n"
    "  if (frame_ == 1) want = size.x / 2.39; if (want > 0 && abs(px.y - size.y * 0.5) > want * 0.5) return float4(0, 0, 0, 1);\n"
    "  if (frame_ == 2 && abs(px.x - size.x * 0.5) > size.y * 0.5) return float4(0, 0, 0, 1);\n"
    "  if (frame_ == 3 && abs(px.x - size.x * 0.5) > size.y * 0.4) return float4(0, 0, 0, 1);\n"
    "  if (frame_ == 4 && min(ed.x, ed.y) < 36 * u) return float4(0.96, 0.96, 0.95, 1);\n"
    "  if (frame_ == 5) { float m = min(ed.x, ed.y); if (m < 26 * u) return float4(0.95, 0.94, 0.90, 1); if (m < 33 * u) return float4(0.02, 0.02, 0.02, 1); }\n"
    "  return float4(saturate(c), 1); }\n";

static ID3D12RootSignature* s_ph_rs; static ID3D12PipelineState* s_ph_pso; static ID3D12DescriptorHeap* s_ph_heap;
static ID3D12Resource* s_ph_tex; static u32 s_ph_w, s_ph_h; static int s_ph_bad;
static ID3D12Resource* s_ph_rb; static u32 s_ph_rw, s_ph_rh, s_ph_pitch; static u64 s_ph_at;   /* the picture on its way to the disk, and the frame it was taken in */

static void photo_say(const char* t) { snprintf(g_photo_said, sizeof g_photo_said, "%s", t); g_photo_said_ms = GetTickCount64(); fprintf(stderr, "[PHOTO] %s%c", t, 10); }
static int photo_make(void)
{
    ID3D12Device* const dv = s_d3d.device; if (s_ph_bad) return 0;
    if (!s_ph_pso) {
        s_ph_bad = 1;
        D3D12_DESCRIPTOR_RANGE r = {0}; r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER p[2]; memset(p, 0, sizeof p);
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 8; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &r; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sm = {0}; sm.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; sm.AddressU = sm.AddressV = sm.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; sm.MaxLOD = D3D12_FLOAT32_MAX; sm.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC rd = {0}; rd.NumParameters = 2; rd.pParameters = p; rd.NumStaticSamplers = 1; rd.pStaticSamplers = &sm;
        ID3DBlob *b = NULL, *vb = NULL, *pb = NULL, *e = NULL;
        HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &b, &e);
        if (SUCCEEDED(hr)) hr = dv->lpVtbl->CreateRootSignature(dv, 0, b->lpVtbl->GetBufferPointer(b), b->lpVtbl->GetBufferSize(b), &IID_ID3D12RootSignature, (void**)&s_ph_rs);
        if (e) { e->lpVtbl->Release(e); e = NULL; }
        if (SUCCEEDED(hr)) hr = D3DCompile(k_photo_vs, sizeof k_photo_vs - 1, "photo_vs", NULL, NULL, "main", "vs_5_0", 0, 0, &vb, &e);
        if (e) { e->lpVtbl->Release(e); e = NULL; }
        if (SUCCEEDED(hr)) hr = D3DCompile(k_photo_ps, sizeof k_photo_ps - 1, "photo_ps", NULL, NULL, "main", "ps_5_0", 0, 0, &pb, &e);
        if (e) { fprintf(stderr, "[PHOTO] shader: %s%c", (const char*)e->lpVtbl->GetBufferPointer(e), 10); e->lpVtbl->Release(e); }
        if (SUCCEEDED(hr)) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d; memset(&d, 0, sizeof d); d.pRootSignature = s_ph_rs;
            d.VS.pShaderBytecode = vb->lpVtbl->GetBufferPointer(vb); d.VS.BytecodeLength = vb->lpVtbl->GetBufferSize(vb);
            d.PS.pShaderBytecode = pb->lpVtbl->GetBufferPointer(pb); d.PS.BytecodeLength = pb->lpVtbl->GetBufferSize(pb);
            d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL; d.SampleMask = UINT_MAX;
            d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; d.NumRenderTargets = 1; d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
            hr = dv->lpVtbl->CreateGraphicsPipelineState(dv, &d, &IID_ID3D12PipelineState, (void**)&s_ph_pso);
        }
        D3D12_DESCRIPTOR_HEAP_DESC hd = {0}; hd.NumDescriptors = 8; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (SUCCEEDED(hr)) hr = dv->lpVtbl->CreateDescriptorHeap(dv, &hd, &IID_ID3D12DescriptorHeap, (void**)&s_ph_heap);
        if (b) b->lpVtbl->Release(b); if (vb) vb->lpVtbl->Release(vb); if (pb) pb->lpVtbl->Release(pb);
        if (FAILED(hr)) { fprintf(stderr, "[PHOTO] looks are not available (0x%08lX)%c", (unsigned long)hr, 10); return 0; }
        s_ph_bad = 0;
    }
    return 1;
}
static int s_ph_rframe;   /* and its frame */
static u32 s_ph_slot;   /* descriptor in use: another one for each new size, a frame under way may still read the old one */
static int photo_tex(void)
{
    if (s_ph_tex && s_ph_w == BBW && s_ph_h == BBH) return 1;
    ID3D12Device* const dv = s_d3d.device;
    if (s_ph_tex) { defer_release(s_ph_tex); s_ph_tex = NULL; }
    D3D12_HEAP_PROPERTIES hp = {0}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {0}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = BBW; rd.Height = BBH; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rd.SampleDesc.Count = 1;
    if (FAILED(dv->lpVtbl->CreateCommittedResource(dv, &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL, &IID_ID3D12Resource, (void**)&s_ph_tex))) { s_ph_tex = NULL; return 0; }
    s_ph_w = BBW; s_ph_h = BBH; s_ph_slot = (s_ph_slot + 1u) & 7u;
    D3D12_CPU_DESCRIPTOR_HANDLE c; RSX_D3D12_CPU_HEAP_START(s_ph_heap)(s_ph_heap, &c); c.ptr += (size_t)s_ph_slot * s_d3d.srv_inc;
    dv->lpVtbl->CreateShaderResourceView(dv, s_ph_tex, NULL, c);
    return 1;
}
static void photo_barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER x = {0}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; x.Transition.StateBefore = a; x.Transition.StateAfter = b;
    s_d3d.cmd_list->lpVtbl->ResourceBarrier(s_d3d.cmd_list, 1, &x);
}
int rsx_photo_styled(void) { return g_freecam_on && ((g_photo_look && g_photo_amount > 0) || g_photo_frame || g_photo_vignette); }

/* ---- saving: a PNG in the photos folder next to mods, written by a thread of its own */
typedef struct { u8* px; u32 w, h; char* names; } PhotoJob;
static void photo_out(void* f, void* d, int n) { fwrite(d, 1, (size_t)n, (FILE*)f); }
static DWORD WINAPI photo_write(LPVOID p)
{
    PhotoJob* const j = (PhotoJob*)p; SYSTEMTIME t; GetLocalTime(&t); char n[96], f[128], m[128];
    CreateDirectoryA("..\\photos", NULL);
    snprintf(n, sizeof n, "inFamous %04d-%02d-%02d %02d-%02d-%02d-%03d.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    snprintf(f, sizeof f, "..\\photos\\%s", n);
    FILE* const o = fopen(f, "wb"); int ok = o != NULL;
    if (o) { ok = stbi_write_png_to_func(photo_out, o, (int)j->w, (int)j->h, 3, j->px, (int)j->w * 3); ok = fclose(o) == 0 && ok; }
    if (ok) snprintf(m, sizeof m, "Saved: photos/%s", n); else snprintf(m, sizeof m, "The picture could not be saved");
    if (ok && j->names) {   /* what was on screen, for tools/texture_review.py: only when that has made the folder */
        snprintf(f, sizeof f, "..\\photos\\pictures\\%s.txt", n); FILE* const q = fopen(f, "wb"); if (q) { fputs(j->names, q); fclose(q); }
    }
    photo_say(m); free(j->names); free(j->px); free(j); return 0;
}
static char* s_ph_names = NULL;
static void photo_fetch(void)   /* some frames later: the card has finished that one */
{
    if (!s_ph_rb || !s_ph_at || s_d3d.frame_count < s_ph_at + FRAME_COUNT + 2u) return;
    u32 cx = 0, cy = 0, cw = s_ph_rw, ch = s_ph_rh;   /* Cinema, Square, Portrait: only what is inside them, as in the shader above */
    if (s_ph_rframe == 1) { const u32 h = ((u32)((float)cw / 2.39f)) & ~1u; if (h && h < ch) { cy = (ch - h) / 2u; ch = h; } }
    if (s_ph_rframe == 2 || s_ph_rframe == 3) { const u32 w = (s_ph_rframe == 2 ? ch : (u32)((float)ch * 0.8f)) & ~1u; if (w && w < cw) { cx = (cw - w) / 2u; cw = w; } }
    s_ph_at = 0; void* m = NULL; D3D12_RANGE rr = { 0, (SIZE_T)s_ph_pitch * s_ph_rh }, no = { 0, 0 };
    PhotoJob* const j = (PhotoJob*)calloc(1, sizeof *j);
    if (j) j->px = (u8*)malloc((size_t)cw * ch * 3u);
    if (j && j->px && SUCCEEDED(s_ph_rb->lpVtbl->Map(s_ph_rb, 0, &rr, &m)) && m) {
        for (u32 y = 0; y < ch; y++) { const u8* s = (const u8*)m + (size_t)(y + cy) * s_ph_pitch + (size_t)cx * 4u; u8* d = j->px + (size_t)y * cw * 3u; for (u32 x = 0; x < cw; x++, s += 4, d += 3) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; } }
        s_ph_rb->lpVtbl->Unmap(s_ph_rb, 0, &no); j->w = cw; j->h = ch; j->names = s_ph_names; s_ph_names = NULL;
        const HANDLE h = CreateThread(NULL, 0, photo_write, j, 0, NULL); if (h) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(h); } else photo_write(j);
    } else { if (j) free(j->px); free(j); photo_say("The picture could not be saved"); }
    s_ph_rb->lpVtbl->Release(s_ph_rb); s_ph_rb = NULL;
}
static void photo_take(ID3D12Resource* bb)
{
    ID3D12Device* const dv = s_d3d.device; if (s_ph_rb) return;   /* the one before is still on its way */
    InterlockedExchange(&g_photo_shot, 0);
    s_ph_rframe = g_photo_frame; s_ph_rw = BBW; s_ph_rh = BBH; s_ph_pitch = (BBW * 4u + 255u) & ~255u;
    D3D12_HEAP_PROPERTIES hp = {0}; hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd = {0}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = (UINT64)s_ph_pitch * s_ph_rh; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dv->lpVtbl->CreateCommittedResource(dv, &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&s_ph_rb))) { s_ph_rb = NULL; photo_say("The picture could not be saved"); return; }
    D3D12_TEXTURE_COPY_LOCATION d = {0}, s = {0};
    d.pResource = s_ph_rb; d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; d.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.PlacedFootprint.Footprint.Width = BBW; d.PlacedFootprint.Footprint.Height = BBH; d.PlacedFootprint.Footprint.Depth = 1; d.PlacedFootprint.Footprint.RowPitch = s_ph_pitch;
    s.pResource = bb; s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    photo_barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    s_d3d.cmd_list->lpVtbl->CopyTextureRegion(s_d3d.cmd_list, &d, 0, 0, 0, &s, NULL);
    photo_barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    free(s_ph_names); s_ph_names = hd_names();
    s_ph_at = s_d3d.frame_count ? s_d3d.frame_count : 1u;
}
/* once per presented picture; the back buffer is a render target before and after */
static __declspec(noinline) void photo_pass(u32 fi)
{
    photo_fetch();
    if (!g_freecam_on) { g_photo_shot = 0; return; }
    ID3D12Resource* const bb = s_d3d.render_targets[fi]; ID3D12GraphicsCommandList* const cl = s_d3d.cmd_list;
    if (rsx_photo_styled() && photo_make() && photo_tex()) {
        photo_barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE); photo_barrier(s_ph_tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        cl->lpVtbl->CopyResource(cl, s_ph_tex, bb);
        photo_barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET); photo_barrier(s_ph_tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_CPU_DESCRIPTOR_HANDLE h; RSX_D3D12_CPU_HEAP_START(s_d3d.rtv_heap)(s_d3d.rtv_heap, &h); h.ptr += fi * s_d3d.rtv_descriptor_size;
        D3D12_GPU_DESCRIPTOR_HANDLE g; RSX_D3D12_GPU_HEAP_START(s_ph_heap)(s_ph_heap, &g); g.ptr += (u64)s_ph_slot * s_d3d.srv_inc;
        const D3D12_VIEWPORT vp = { 0, 0, (float)BBW, (float)BBH, 0.0f, 1.0f }; const D3D12_RECT sc = { 0, 0, (LONG)BBW, (LONG)BBH };
        struct { float w, h; int look; float amount; int frame, vign; float time, pad; } c = { (float)BBW, (float)BBH, g_photo_look, (float)g_photo_amount * 0.01f, g_photo_frame, g_photo_vignette, (float)(s_d3d.frame_count % 997u), 0.0f };
        cl->lpVtbl->OMSetRenderTargets(cl, 1, &h, FALSE, NULL); cl->lpVtbl->RSSetViewports(cl, 1, &vp); cl->lpVtbl->RSSetScissorRects(cl, 1, &sc);
        cl->lpVtbl->SetGraphicsRootSignature(cl, s_ph_rs); cl->lpVtbl->SetDescriptorHeaps(cl, 1, &s_ph_heap); cl->lpVtbl->SetPipelineState(cl, s_ph_pso);
        cl->lpVtbl->IASetPrimitiveTopology(cl, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cl->lpVtbl->SetGraphicsRoot32BitConstants(cl, 0, 8, &c, 0); cl->lpVtbl->SetGraphicsRootDescriptorTable(cl, 1, g); cl->lpVtbl->DrawInstanced(cl, 3, 1, 0, 0);
    }
    if (g_photo_shot) photo_take(bb);
}
