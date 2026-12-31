/* main_fade.h -- slow volume fades and a swinging helicopter at high frame rates. Part of main_native.cpp.
 * Once a frame the game works out a sound's new volume and hands it to the sound's "set volume" method (r3 = the sound, f1 = volume,
 * three classes, reached through the class table only). The method does nothing when the volume is less than 0.001 away from the one of
 * the frame before (+94), and the caller stores the new one in +94 either way. The crater music fades in at 0.1 a second: from about
 * 100 frames a second on every step is too small, only slow frames get through, and the music stays silent or far too quiet.
 * Here the method sees an old volume that is far away whenever the volume changed at all, so every step arrives, as at 30 fps.
 * SOUND_FADE_FIX=0 = as before. */
extern "C" void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
static void sound_vol(ppu_context* ctx, void (*fn)(ppu_context*))
{
    const uint32_t old_at = (uint32_t)ctx->gpr[3] + 0x94, old = rd32(old_at); const float now = (float)ctx->fpr[1]; float was; memcpy(&was, &old, 4);
    const float d = now - was;
    if (!(d != 0.0f && d > -0.002f && d < 0.002f)) { fn(ctx); return; }   /* no change, or a step the game sends anyway */
    wf(old_at, now + 1.0f); fn(ctx); drain(ctx); vm_write32(old_at, old);
}
static void sound_vol_a(ppu_context* ctx) { sound_vol(ctx, func_002887E0); }
static void sound_vol_b(ppu_context* ctx) { sound_vol(ctx, func_002896C0); }
static void sound_vol_c(ppu_context* ctx) { sound_vol(ctx, func_00289FB8); }
/* The helicopter of "Hunt for the Ray Sphere" swings under its path. Its script works out the new turn speed w once a frame, whatever the
 * frame's length: w += -0.1 * tilt - 0.375 * w * |w|^2 + (what the change of the path's speed adds). Made for 30 frames a second. In shorter
 * frames the pull and the drag come too often and the push of the first frames is stronger; from about 120 a second on w can grow without end within
 * seven frames, becomes NaN, and the helicopter is never seen again. Here the pull and the drag get the share of 1/30 s that the frame lasted.
 * The rest is a difference between two frames and right at any rate. r3 = the body, v2 = the new w (func_002802F8, "set turn speed").
 * The script is known by the three numbers in its code before the place where it stands. HIGH_FPS_FIX=0 = as before. */
static bool swing_script(const ppu_context* ctx)
{
    const uint32_t L = rd32(rd32((uint32_t)ctx->gpr[2] - 0x7E60) - 0x7FA0), n = rd32(L + 0x14); if (n - 1 > 63) return false;   /* the running script threads */
    const uint32_t T = rd32(rd32(L + 0x10) + 4 * (n - 1)); if (T - 0x40000000u >= 0x10000000u) return false;
    const uint32_t pc = rd32(T + 0x10); if (pc - 0x40001000u >= 0x0FFFF000u) return false;
    return rd32(pc - 0x208) == 0x3DCCCCCDu && rd32(pc - 0x1B8) == 0x3EC00000u && rd32(pc - 0x100) == 0x3A03126Fu;   /* 0.1, 0.375, 0.0005 */
}
static float vr2(const ppu_context& c, int i) { const uint32_t u = _byteswap_ulong(c.vr[2].w[i]); float f; memcpy(&f, &u, 4); return f; }
static void turn_speed(ppu_context* ctx)
{
    if (swing_script(ctx)) {
        const float k = 30.0f * rdf(rd32(rd32((uint32_t)ctx->gpr[2] - 0x7AF4) - 0x7FF0) + 8);   /* the frame's length */
        if (k >= 0.0f && k < 1.0f) {
            alignas(16) ppu_context c = *ctx; float tilt[3], w[3];
            func_00355900(&c); drain(&c); for (int i = 0; i < 3; i++) tilt[i] = vr2(c, i);
            c = *ctx; func_00356378(&c); drain(&c); for (int i = 0; i < 3; i++) w[i] = vr2(c, i);
            const float d = 0.375f * (w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            for (int i = 0; i < 3; i++) { const float v = vr2(*ctx, i) + (1.0f - k) * (0.1f * tilt[i] + d * w[i]); uint32_t u; memcpy(&u, &v, 4); ctx->vr[2].w[i] = _byteswap_ulong(u); }
            static int told; if (!told) { told = 1; fprintf(stderr, "[SWING] the helicopter swings by the frame's length (HIGH_FPS_FIX)\n"); }
        }
    }
    func_002802F8(ctx);
}
extern "C" void sound_fade_init(void)
{
    const char* h = getenv("HIGH_FPS_FIX"); if (!h || *h != '0') ppu_register_function(PGM(0x2802F8), turn_speed);
    const char* e = getenv("SOUND_FADE_FIX"); if (e && *e == '0') return;
    ppu_register_function(PGM(0x2887E0), sound_vol_a); ppu_register_function(PGM(0x2896C0), sound_vol_b); ppu_register_function(PGM(0x289FB8), sound_vol_c);
}
