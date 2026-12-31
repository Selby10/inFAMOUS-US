/* Ray tracing groundwork for the D3D12 backend (rsx_rt.cpp), phase 0: DXR plumbing only.
 *
 * Nothing here touches the game's rendering. With RT=1 or RT_SELFTEST=1 in the environment, device creation runs a
 * self-test on a private command queue: it checks the GPU's DXR tier and shader model, loads the DXC shader compiler,
 * compiles a Shader Model 6.5 RayQuery compute shader, builds a one-triangle BLAS + TLAS and traces two rays
 * (one that must hit, one that must miss). The result is printed as "[RT] self-test: PASS" or "FAIL".
 *
 * Env: RT=1 / RT_SELFTEST=1 run the self-test. RT_DXC_DIR=<dir> folder holding dxcompiler.dll and dxil.dll (default:
 *      next to the exe, then the newest Windows SDK's Redist\D3D\x64).
 */
#ifndef RSX_RT_H
#define RSX_RT_H

#ifdef __cplusplus
extern "C" {
#endif

struct ID3D12Device;

/* Right after device creation. No-op unless RT=1 or RT_SELFTEST=1. */
void rsx_rt_device_init(struct ID3D12Device* dev);
/* 1 once the self-test passed (DXR usable with inline ray queries), else 0. */
int  rsx_rt_ready(void);

#ifdef __cplusplus
}
struct IDxcBlob;
/* Compiles HLSL with DXC (loaded on first use, from the same places the self-test looks). Returns NULL and prints why
 * on failure. target e.g. "cs_6_5". Shared by the later ray tracing phases. */
IDxcBlob* rsx_rt_compile(const char* hlsl, const char* entry, const char* target);
#endif
#endif
