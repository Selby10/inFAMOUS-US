/* Ray tracing groundwork, phase 0: see rsx_rt.h. Self-contained: own command queue, own resources, no renderer state. */
#include <windows.h>
#include <d3d12.h>
#include <dxcapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "rsx_rt.h"
#include "rsx_rt_ao.h"
#include "rsx_rt_geo.h"

#pragma comment(lib, "d3d12.lib")

namespace {

int g_ready = 0;

bool env_on(const char* name)
{
    const char* e = getenv(name);
    return e && *e && *e != '0';
}

template <class T> void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

/* A test shader: one thread per ray. Ray 0 starts in front of the triangle and must hit, ray 1 is off to the side and
 * must miss. Output per ray: 8 bytes (hit flag, hit distance as float bits). */
const char* const kHlsl =
    "RaytracingAccelerationStructure scene : register(t0);\n"
    "RWByteAddressBuffer result : register(u0);\n"
    "[numthreads(2, 1, 1)]\n"
    "void main(uint3 id : SV_DispatchThreadID)\n"
    "{\n"
    "    RayDesc ray;\n"
    "    ray.Origin    = float3(id.x == 0 ? 0.25 : 2.0, id.x == 0 ? 0.25 : 2.0, -1.0);\n"
    "    ray.Direction = float3(0.0, 0.0, 1.0);\n"
    "    ray.TMin = 0.0;\n"
    "    ray.TMax = 100.0;\n"
    "    RayQuery<RAY_FLAG_NONE> q;\n"
    "    q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);\n"
    "    while (q.Proceed()) { }\n"
    "    const bool hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;\n"
    "    result.Store(id.x * 8,     hit ? 1u : 0u);\n"
    "    result.Store(id.x * 8 + 4, hit ? asuint(q.CommittedRayT()) : 0u);\n"
    "}\n";

/* ---------------------------------------------------------------- DXC */
HMODULE load_dxc_dll(std::string* from)
{
    std::string tried;
    auto attempt = [&](const std::string& dir) -> HMODULE {
        const std::string path = dir.empty() ? "dxcompiler.dll" : dir + "\\dxcompiler.dll";
        /* ALTERED_SEARCH_PATH makes Windows look for dxil.dll (which DXC loads itself) in the same folder. */
        HMODULE m = dir.empty() ? LoadLibraryA(path.c_str()) : LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (m) *from = dir.empty() ? "the exe folder / PATH" : dir;
        else tried += "  " + path + "\n";
        return m;
    };
    if (const char* d = getenv("RT_DXC_DIR")) if (*d) if (HMODULE m = attempt(d)) return m;
    if (HMODULE m = attempt("")) return m;

    /* the newest Windows SDK that ships it: ...\Windows Kits\10\Redist\D3D\x64 */
    const char* roots[] = { "C:\\Program Files (x86)\\Windows Kits\\10\\Redist\\D3D\\x64",
                            "C:\\Program Files\\Windows Kits\\10\\Redist\\D3D\\x64" };
    for (const char* r : roots) if (HMODULE m = attempt(r)) return m;
    fprintf(stderr, "[RT] dxcompiler.dll not found. Tried:\n%s", tried.c_str());
    return nullptr;
}

IDxcBlob* compile_hlsl(const char* src, HMODULE dxc, const char* entry = "main", const char* target = "cs_6_5")
{
    auto create = (DxcCreateInstanceProc)GetProcAddress(dxc, "DxcCreateInstance");
    if (!create) { fprintf(stderr, "[RT] DxcCreateInstance missing from dxcompiler.dll\n"); return nullptr; }
    IDxcCompiler3* comp = nullptr;
    if (FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&comp))) || !comp) {
        fprintf(stderr, "[RT] could not create the DXC compiler\n"); return nullptr;
    }
    DxcBuffer buf = { src, strlen(src), DXC_CP_UTF8 };
    std::wstring wt, we;
    for (const char* c = target; *c; c++) wt += (wchar_t)*c;
    for (const char* c = entry; *c; c++) we += (wchar_t)*c;
    LPCWSTR args[] = { L"-T", wt.c_str(), L"-E", we.c_str() };
    IDxcResult* res = nullptr;
    HRESULT hr = comp->Compile(&buf, args, (UINT32)(sizeof args / sizeof args[0]), nullptr, IID_PPV_ARGS(&res));
    IDxcBlob* obj = nullptr;
    if (SUCCEEDED(hr) && res) {
        HRESULT st = E_FAIL; res->GetStatus(&st);
        IDxcBlobUtf8* errs = nullptr;
        res->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errs), nullptr);
        if (errs && errs->GetStringLength()) fprintf(stderr, "[RT] DXC: %s\n", errs->GetStringPointer());
        rel(errs);
        if (SUCCEEDED(st)) res->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr);
    } else {
        fprintf(stderr, "[RT] DXC compile call failed (0x%08lX)\n", (unsigned long)hr);
    }
    rel(res); rel(comp);
    return obj;
}

/* ---------------------------------------------------------------- D3D12 helpers */
UINT64 align_up(UINT64 v, UINT64 a) { return (v + a - 1) & ~(a - 1); }

ID3D12Resource* make_buffer(ID3D12Device* dev, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags,
                            D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = heap; hp.CreationNodeMask = 1; hp.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN; rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = flags;
    ID3D12Resource* r = nullptr;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

void uav_barrier(ID3D12GraphicsCommandList4* cl, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    cl->ResourceBarrier(1, &b);
}

bool run_selftest(ID3D12Device* dev, HMODULE dxc)
{
    bool ok = false;
    ID3D12Device5* dev5 = nullptr;
    ID3D12CommandQueue* q = nullptr; ID3D12CommandAllocator* ca = nullptr; ID3D12GraphicsCommandList4* cl = nullptr;
    ID3D12Fence* fence = nullptr; HANDLE ev = nullptr;
    ID3D12Resource *vb = nullptr, *inst = nullptr, *blas = nullptr, *tlas = nullptr, *scratch = nullptr,
                   *out = nullptr, *rb = nullptr;
    ID3D12RootSignature* rs = nullptr; ID3D12PipelineState* pso = nullptr;
    ID3DBlob *rsb = nullptr, *rse = nullptr; IDxcBlob* cs = nullptr;
    LARGE_INTEGER f0, t0, t1; QueryPerformanceFrequency(&f0); QueryPerformanceCounter(&t0);

    do {
        if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev5))) || !dev5) { fprintf(stderr, "[RT] no ID3D12Device5 (old Windows or driver)\n"); break; }

        cs = compile_hlsl(kHlsl, dxc);
        if (!cs) break;

        D3D12_ROOT_PARAMETER rp[2] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;    /* t0: the TLAS, bound by GPU address */
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;    /* u0: results */
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 2; rsd.pParameters = rp;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &rse))) {
            fprintf(stderr, "[RT] root signature: %s\n", rse ? (const char*)rse->GetBufferPointer() : "?"); break; }
        if (FAILED(dev->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), IID_PPV_ARGS(&rs)))) break;

        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = rs; pd.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        HRESULT hr = dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso));
        if (FAILED(hr)) {
            fprintf(stderr, "[RT] compute pipeline failed (0x%08lX) - if dxil.dll is missing next to dxcompiler.dll the shader is unsigned\n", (unsigned long)hr);
            break; }

        /* geometry: one triangle in the z = 0 plane */
        const float tri[9] = { 0, 0, 0,  1, 0, 0,  0, 1, 0 };
        vb = make_buffer(dev, 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!vb) break;
        { void* p = nullptr; D3D12_RANGE none = {0, 0}; if (FAILED(vb->Map(0, &none, &p))) break; memcpy(p, tri, sizeof tri); vb->Unmap(0, nullptr); }

        D3D12_RAYTRACING_GEOMETRY_DESC geo = {};
        geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geo.Triangles.VertexBuffer.StartAddress = vb->GetGPUVirtualAddress();
        geo.Triangles.VertexBuffer.StrideInBytes = 12;
        geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geo.Triangles.VertexCount = 3;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bin = {};
        bin.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bin.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        bin.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; bin.NumDescs = 1; bin.pGeometryDescs = &geo;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bpi = {};
        dev5->GetRaytracingAccelerationStructurePrebuildInfo(&bin, &bpi);

        /* instance buffer for the TLAS (identity transform) */
        inst = make_buffer(dev, 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        blas = make_buffer(dev, align_up(bpi.ResultDataMaxSizeInBytes, 256), D3D12_HEAP_TYPE_DEFAULT,
                           D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        if (!inst || !blas) break;
        {
            D3D12_RAYTRACING_INSTANCE_DESC id = {};
            id.Transform[0][0] = id.Transform[1][1] = id.Transform[2][2] = 1.0f;
            id.InstanceMask = 0xFF;
            id.AccelerationStructure = blas->GetGPUVirtualAddress();
            void* p = nullptr; D3D12_RANGE none = {0, 0};
            if (FAILED(inst->Map(0, &none, &p))) break; memcpy(p, &id, sizeof id); inst->Unmap(0, nullptr);
        }

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tin = {};
        tin.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tin.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tin.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; tin.NumDescs = 1; tin.InstanceDescs = inst->GetGPUVirtualAddress();
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tpi = {};
        dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tin, &tpi);

        const UINT64 scratch_size = align_up(bpi.ScratchDataSizeInBytes > tpi.ScratchDataSizeInBytes ? bpi.ScratchDataSizeInBytes : tpi.ScratchDataSizeInBytes, 256);
        tlas = make_buffer(dev, align_up(tpi.ResultDataMaxSizeInBytes, 256), D3D12_HEAP_TYPE_DEFAULT,
                           D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        scratch = make_buffer(dev, scratch_size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        out = make_buffer(dev, 256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        rb = make_buffer(dev, 256, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!tlas || !scratch || !out || !rb) break;

        D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)))) break;
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&ca)))) break;
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, nullptr, IID_PPV_ARGS(&cl)))) break;
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) break;
        ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
        bd.Inputs = bin; bd.DestAccelerationStructureData = blas->GetGPUVirtualAddress();
        bd.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
        uav_barrier(cl, blas);
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td = {};
        td.Inputs = tin; td.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
        td.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        cl->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
        uav_barrier(cl, tlas);

        cl->SetComputeRootSignature(rs);
        cl->SetPipelineState(pso);
        cl->SetComputeRootShaderResourceView(0, tlas->GetGPUVirtualAddress());
        cl->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
        cl->Dispatch(1, 1, 1);

        D3D12_RESOURCE_BARRIER tb = {};
        tb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        tb.Transition.pResource = out; tb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        tb.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; tb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        cl->ResourceBarrier(1, &tb);
        cl->CopyBufferRegion(rb, 0, out, 0, 16);
        if (FAILED(cl->Close())) break;

        ID3D12CommandList* lists[] = { cl };
        q->ExecuteCommandLists(1, lists);
        q->Signal(fence, 1);
        fence->SetEventOnCompletion(1, ev);
        if (WaitForSingleObject(ev, 10000) != WAIT_OBJECT_0) { fprintf(stderr, "[RT] self-test timed out (GPU hang?)\n"); break; }

        UINT32 r[4] = {};
        D3D12_RANGE rr = { 0, 16 };
        void* p = nullptr;
        if (FAILED(rb->Map(0, &rr, &p))) break;
        memcpy(r, p, sizeof r); D3D12_RANGE nw = {0, 0}; rb->Unmap(0, &nw);
        float t_hit; memcpy(&t_hit, &r[1], 4);
        QueryPerformanceCounter(&t1);
        ok = (r[0] == 1 && r[2] == 0 && t_hit > 0.99f && t_hit < 1.01f);
        fprintf(stderr, "[RT] self-test: %s (ray 0 hit=%u t=%.3f, ray 1 hit=%u) in %.0f ms\n", ok ? "PASS" : "FAIL",
                r[0], t_hit, r[2], 1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)f0.QuadPart);
    } while (0);

    if (ev) CloseHandle(ev);
    rel(fence); rel(cl); rel(ca); rel(q); rel(pso); rel(rs); rel(rsb); rel(rse); rel(cs);
    rel(rb); rel(out); rel(scratch); rel(tlas); rel(blas); rel(inst); rel(vb); rel(dev5);
    return ok;
}

} // namespace

HMODULE g_dxc = nullptr;
bool g_dxc_tried = false;

HMODULE ensure_dxc()
{
    if (!g_dxc_tried) {
        g_dxc_tried = true;
        std::string from;
        g_dxc = load_dxc_dll(&from);
        if (g_dxc) fprintf(stderr, "[RT] DXC loaded from %s\n", from.c_str());
    }
    return g_dxc;
}

extern "C++" IDxcBlob* rsx_rt_compile(const char* hlsl, const char* entry, const char* target)
{
    HMODULE m = ensure_dxc();
    return m ? compile_hlsl(hlsl, m, entry, target) : nullptr;
}

extern "C" void rsx_rt_device_init(ID3D12Device* dev)
{
    rsx_rt_ao_device(dev);    /* phase 1 (rsx_rt_ao.cpp) draws on this device when RT_AO=1 */
    rsx_rt_geo_device(dev);   /* phase 2 (rsx_rt_geo.cpp) when RT_GEO=1 */
    if (!dev || !(env_on("RT") || env_on("RT_SELFTEST"))) return;

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {};
    if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5))) {
        fprintf(stderr, "[RT] this driver does not report DXR support\n"); return; }
    const char* tier = o5.RaytracingTier == D3D12_RAYTRACING_TIER_1_1 ? "1.1"
                     : o5.RaytracingTier == D3D12_RAYTRACING_TIER_1_0 ? "1.0" : "none";
    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_5 };
    const bool have_sm = SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof sm));
    fprintf(stderr, "[RT] DXR tier %s, highest shader model 0x%X\n", tier, have_sm ? (unsigned)sm.HighestShaderModel : 0u);
    if (o5.RaytracingTier != D3D12_RAYTRACING_TIER_1_1) { fprintf(stderr, "[RT] needs DXR tier 1.1 (inline ray queries)\n"); return; }
    if (!have_sm || sm.HighestShaderModel < D3D_SHADER_MODEL_6_5) { fprintf(stderr, "[RT] needs shader model 6.5\n"); return; }

    HMODULE dxc = ensure_dxc();
    if (!dxc) return;
    g_ready = run_selftest(dev, dxc) ? 1 : 0;
}

extern "C" int rsx_rt_ready(void) { return g_ready; }
