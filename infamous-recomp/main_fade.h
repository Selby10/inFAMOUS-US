/* main_fade.h -- slow volume fades and other things that go wrong at high frame rates. Part of main_native.cpp.
 * Once a frame the game works out a sound's new volume and hands it to the sound's "set volume" method (r3 = the sound, f1 = volume,
 * three classes, reached through the class table only). The method does nothing when the volume is less than 0.001 away from the one of
 * the frame before (+94), and the caller stores the new one in +94 either way. The crater music fades in at 0.1 a second: from about
 * 100 frames a second on every step is too small, only slow frames get through, and the music stays silent or far too quiet.
 * Here the method sees an old volume that is far away whenever the volume changed at all, so every step arrives, as at 30 fps.
 * SOUND_FADE_FIX=0 = as before. */

/* The game also has a shortest frame for the volume of a sound group (func_0028E6F8, func_0028F218): in frames of 1/120 s and less it stays as
 * it is. Above 120 frames a second a group's fade stands still and jumps at its end. The limit is a constant in the game's table. It is 0 here,
 * except in deep slow motion, where it stopped these on the PS3 as well. Its only other use is as the shortest fade that is not done at once.
 * Found by the other inFAMOUS port of SamiEnazi (MIT licence). HIGH_FPS_FIX=0 = as before.
 * The pitch of moving sounds (func_00289FB8) has such a limit too and keeps it: without it every sound costs more in every frame. */
extern "C" void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
static bool s_high_fps = true;
static void sound_short_frames(ppu_context* ctx)
{
    const uint32_t k120th = 0x3C088889u, group = rd32((uint32_t)ctx->gpr[2] - 0x7C00), at = group - 0x7FF8, v = rd32(at);
    static uint32_t ok;   /* the table, once the constant was seen in it */
    if (__builtin_expect(ok != group, 0)) {
        if (v != k120th) { s_high_fps = false; fprintf(stderr, "[SOUND] short frames: the constant is not where expected, left alone\n"); return; }
        ok = group; fprintf(stderr, "[SOUND] group fades also move in frames under 1/120 s (HIGH_FPS_FIX)\n");
    }
    const uint32_t want = rdf(rd32(group - 0x8000) + 0x10) > 0.25f ? 0u : k120th;   /* the game's clock: how fast the world goes */
    if (v != want && (v == k120th || v == 0)) vm_write32(at, want);
}
static void sound_vol(ppu_context* ctx, void (*fn)(ppu_context*))
{
    if (s_high_fps) sound_short_frames(ctx);
    const uint32_t old_at = (uint32_t)ctx->gpr[3] + 0x94, old = rd32(old_at); const float now = (float)ctx->fpr[1]; float was; memcpy(&was, &old, 4);
    const float d = now - was;
    if (!(d != 0.0f && d > -0.002f && d < 0.002f)) { fn(ctx); return; }   /* no change, or a step the game sends anyway */
    wf(old_at, now + 1.0f); fn(ctx); drain(ctx); vm_write32(old_at, old);
}
static void sound_vol_a(ppu_context* ctx) { sound_vol(ctx, func_002887E0); }
static void sound_vol_b(ppu_context* ctx) { sound_vol(ctx, func_002896C0); }
static void sound_vol_c(ppu_context* ctx) { sound_vol(ctx, func_00289FB8); }
/* The strongest value of a pad's input in the last f1 seconds (r3 = the pad): +240 the newest sample's number, +244 30 of { ticks, value }, one a
 * frame. The game walks back until a sample is old enough. With more than 30 frames in that time (0.1 s: above 300 a second) none is, and it goes
 * round for ever. Only then the answer is worked out here, from all 30. Also found by SamiEnazi's port. */
static void pad_strongest(ppu_context* ctx)
{
    const uint32_t pad = (uint32_t)ctx->gpr[3], newest = rd32(pad + 0x240), K = rd32((uint32_t)ctx->gpr[2] - 0x7DC0);
    if (newest < 30) {
        const int32_t back = (int32_t)(float)(ctx->fpr[1] * (double)rdf(K - 0x7FE4) + (double)rdf(K - 0x7FDC));
        int32_t from = (int32_t)(rd32(pad + 0x244 + 8 * newest) - (uint32_t)back); if (from < 0) from = 0;
        float best = rdf(K - 0x7FFC); uint32_t i = 0;
        for (; i < 30; i++) { const uint32_t e = pad + 0x244 + 8 * i; if ((int32_t)rd32(e) < from) break; const float v = rdf(e + 4); if (!(best - v >= 0.0f)) best = v; }
        if (i == 30) {
            static int told; if (!told) { told = 1; fprintf(stderr, "[PAD] 30 samples in %.2f s: the game's own loop would not end here (HIGH_FPS_FIX)\n", ctx->fpr[1]); }
            ctx->fpr[1] = best; return;
        }
    }
    func_00150FF0(ctx);
}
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
/* Two more that count frames instead of time. Both found by SamiEnazi's port. HIGH_FPS_LOG=1 prints what they see, also with HIGH_FPS_FIX=0.
 * func_00066F00 (r3 a broken piece): it passes through what it broke off from and through its siblings in the frame of its first turn only (+328 = that
 * tick). At 240 a second it still sticks in them a frame later and is thrown apart. Here it passes for as long as at 60 frames a second.
 * func_002AA138 (r3 Cole's aim): while he aims it notes what is near the line he aims along, 16 moments, one a frame. A shot looks from 0.1 s before
 * to 0.05 s after it. Above 107 frames a second 16 moments are less than that (0.05 s at 270). Here a moment replaces the one before while the two are
 * less than 16 ticks apart. (SamiEnazi's port calls it a blow; punches do not use it.) */
void func_00066F00(ppu_context*); void func_002AA138(ppu_context*);
static bool s_fps_log;
static uint32_t game_clock(const ppu_context* ctx) { return rd32(rd32((uint32_t)ctx->gpr[2] - 0x7AF4) - 0x7FF0); }   /* +0 the frame's seconds, +4 ticks, +8 the world's seconds, +10 its pace */
static bool short_frame(uint32_t K) { const float s = rdf(K); return s > 0.0f && s < 1.0f / 66.0f; }
static void piece_touches(ppu_context* ctx)
{
    if (s_fps_log) { static unsigned n; if (++n == 1 || n % 1000 == 0) fprintf(stderr, "[PIECES] %u contacts\n", n); }
    const uint32_t K = game_clock(ctx), at = (uint32_t)ctx->gpr[3] + 0x328, first = rd32(at), now = rd32(K + 4), passed = now - first; bool free = false;
    if (first != (uint32_t)-14400 && passed && short_frame(K)) {
        const float pace = rdf(K + 0x10), len = rdf(K + 8); const uint32_t most = pace > 0.0f && pace < 1.0f ? (uint32_t)(44.0f * pace) : 44u;
        free = len > 0.0f && len < 1.0f && passed < most && passed + (uint32_t)(len * 1440.0f + 0.5f) < most;
    }
    if (free && s_fps_log) { static unsigned n; if (++n <= 40) fprintf(stderr, "[PIECES] piece %08X touched %u ticks after its first turn (48 = two frames at 60)\n", at - 0x328, passed); }
    if (free && s_high_fps) { vm_write32(at, now); func_00066F00(ctx); drain(ctx); vm_write32(at, first); } else func_00066F00(ctx);
}
static void aim_moment(ppu_context* ctx)
{
    if (s_fps_log) { static unsigned n; if (++n == 1 || n % 1000 == 0) fprintf(stderr, "[AIM] %u moments\n", n); }
    const uint32_t R = (uint32_t)ctx->gpr[3] + 0x40, newest = rd32(R + 0x2A10), count = rd32(R + 0x2A14); const auto tick = [R](uint32_t i) { return rd32(R + 0x450 + 608 * (i & 15)); };
    if (newest < 16 && count <= 16 && count >= 2) {
        if (s_fps_log && count == 16) { static uint32_t last; const uint32_t now = tick(newest); if (now - last > 1440) { last = now; fprintf(stderr, "[AIM] %08X: 16 moments hold %u ticks (a shot looks at 216)\n", R - 0x40, now - tick(newest + 1)); } }
        if (s_high_fps && short_frame(game_clock(ctx)) && tick(newest) - tick(newest + 15) < 16) { vm_write32(R + 0x2A10, (newest + 15) & 15); vm_write32(R + 0x2A14, count - 1); }
    }
    func_002AA138(ctx);
}
static void aim_moment_20(ppu_context* ctx) { ctx->gpr[3] = ctx->gpr[3] - 20; aim_moment(ctx); }   /* func_004BE8F0: the same, asked through the part at +20 */
extern "C" void sound_fade_init(void)
{
    if (const char* h = getenv("HIGH_FPS_FIX")) if (*h == '0') s_high_fps = false;
    if (s_high_fps) ppu_register_function(PGM(0x150FF0), pad_strongest);
    if (s_high_fps) ppu_register_function(PGM(0x2802F8), turn_speed);
    if (const char* l = getenv("HIGH_FPS_LOG")) s_fps_log = *l == '1';
    if (s_high_fps || s_fps_log) { ppu_register_function(PGM(0x66F00), piece_touches); ppu_register_function(PGM(0x2AA138), aim_moment); ppu_register_function(PGM(0x4BE8F0), aim_moment_20); }
    const char* e = getenv("SOUND_FADE_FIX"); if (e && *e == '0') return;
    ppu_register_function(PGM(0x2887E0), sound_vol_a); ppu_register_function(PGM(0x2896C0), sound_vol_b); ppu_register_function(PGM(0x289FB8), sound_vol_c);
}
