/* rsx_ultrawide.h (part of rsx_d3d12_backend.c) -- a picture of another shape than 16:9 (ULTRAWIDE=1).
 * Written for wide pictures; on a high one (16:10) "left / right" below are the top and the bottom.
 *
 * The placing of the HUD (uw_guest_index, uw_cl_anchor, uw_classify, uw_hud_viewport) and the position evaluator it uses
 * (rsx_vp_pos_slice_*, rsx_vp_decompiler.c) are boingusoalgo's work: inFAMOUSreborn-oalgo, pull request 24, from its
 * ps3recomp folder (MIT, see ps3recomp/LICENSE). Changed here: several threads record draws, the size comes from
 * RES_SCALE and the shape of the screen, and the scale from the target drawn to (upscalers).
 *
 * The game draws its scene off-screen and puts it on the display buffer with one opaque full-screen pass. Every later draw
 * there is HUD, menu, subtitle or movie, laid out for a 16:9 screen: it keeps its shape in the middle (UW_HUD=1), its
 * corners go to the screen's edges (2), or it is stretched (0). The camera itself: infamous-recomp/ultrawide_cam.h. */
volatile int g_ui_uw_hud = -1;   /* the settings menu; -1 = UW_HUD */
static SRWLOCK s_uw_lk = SRWLOCK_INIT;
static int uw_hud_mode(void)
{
    static int m = -1;
    if (m < 0) { const char* e = getenv("UW_HUD"); m = (e && *e == '0') ? 0 : (e && *e == '2') ? 2 : 1;
        fprintf(stderr, "[UWHUD] HUD %s, picture %.4f : 1%c", m == 2 ? "at the screen's edges" : m ? "16:9 in the middle" : "stretched", 16.0 / 9.0 * s_uw_k, 10); }
    return g_ui_uw_hud >= 0 ? g_ui_uw_hud : m;
}
/* Where does a display-buffer draw land? The HUD's vertices are mostly local (the low-health vignette is a +-4 quad,
 * the minimap a +-66 disc, text starts at 0) and the vertex program's constants place them; most HUD meshes are also
 * VCACHE records whose converted vertices exist only on the GPU. So this runs at RECORD time (FIFO thread), from the
 * guest's own data: up to 8 of the draw's vertices are fetched from guest memory and pushed through the position path
 * of its vertex program (rsx_vp_pos_slice_*) with the live constants. Result, kept in the record for the replay:
 *   2 = covers the screen (vignette, fades, flashes)      -> drawn over the whole width
 *   3 = perspective (w != 1): an effect/marker in the world, already projected by the hor+ camera -> whole width
 *   1 = a HUD element, with the centre x of where it lands (for the Screen Edges layout)
 * Programs the evaluator does not model fall back to the same tests on the raw position attribute.
 * UW_HUD_FS=0 ignores classes 2/3. UW_HUD_SIG=1 logs each distinct draw (fp, vs, count, texture, class) once ([UWSIG]). */
static u32 uw_guest_index(const rsx_state* st, u32 pos)
{
    extern uint8_t* vm_base;
    extern u32 cellGcmResolveLocated(int local, u32 offset);
    const int local = ((st->index_array_dma & 0xF) == 0);
    const u8* p = vm_base + cellGcmResolveLocated(local, st->index_array_offset);
    if (((st->index_array_dma >> 4) & 0xF) == 1) { const u8* q = p + (u64)pos * 2; return ((u32)q[0] << 8) | q[1]; }
    u32 w; memcpy(&w, p + (u64)pos * 4, 4); return __builtin_bswap32(w);
}
/* Screen Edges anchor of one HUD piece, from the margins of its screen box (fractions of the 16:9 guest screen) to
 * the two screen edges: a piece clearly nearer one edge goes with that edge, so an energy bar that grows from a corner
 * stays attached to it however long it gets (placed by its centre it would let go once the centre passes 40 % of the
 * width). Returns 1 left, 2 centre, 3 right. Grouping everything that touches was tried (hud10) and does NOT work: the
 * generic sprite program draws ring, minimap, reticle and screen-wide quads, which chain into one screen-wide group. */
static u8 uw_cl_anchor(float x0, float x1)
{
    const float ml = x0 < 0.0f ? 0.0f : x0, mr = x1 > 1.0f ? 0.0f : 1.0f - x1;   /* margins to the left / right edge */
    const float lo = ml < mr ? ml : mr, hi = ml < mr ? mr : ml;
    /* about as far from both edges -> centred (for a small piece: centre within 40..60 % of the width);
     * unless it starts right at one edge and ends visibly further from the other (a long bar from a corner) */
    if (hi - lo < 0.2f && !(lo < 0.12f && hi >= lo + 0.06f)) return 2;
    return ml < mr ? 1 : 3;
}
static void uw_classify(D3D12DrawRecord* dr, const rsx_state* st, int indexed, u32 first, u32 count)   /* s_uw_lk held */
{
    static int sig = -1;
    if (sig < 0) { const char* e = getenv("UW_HUD_SIG"); sig = (e && *e == '1') ? 1 : 0; }
    if (!uw_hud_mode() && !sig) return;   /* stretched layout: nothing to place */
    /* cost guard + report: a scene drawn straight to the display buffer would be thousands of draws */
    static u32 s_fr = 0, s_nfr = 0, s_rep = 0; static u64 s_n = 0, s_skip = 0; static double s_t = 0.0;
    if (s_fr != s_frame_no) { s_fr = s_frame_no; s_nfr = 0; }
    if (++s_nfr > 1500u) { s_skip++; return; }
    const double t0 = perf_now();
    VPVSEntry* ve = (dr->vs_idx >= 0 && dr->vs_idx < s_d3d.vp_vs_n) ? &s_d3d.vp_vs[dr->vs_idx] : NULL;
    if (ve && !ve->sl_state) {
        ve->sl_state = -1;
        if (ve->ucode && ve->ucode_n) {
            if (!ve->sl) ve->sl = (struct rsx_vp_pos_slice*)malloc(sizeof(struct rsx_vp_pos_slice));
            if (ve->sl && rsx_vp_pos_slice_build(ve->ucode, ve->ucode_n, ve->sl)) ve->sl_state = 1;
        }
        if (sig) {
            if (ve->sl_state == 1 && ve->sl->ok == 1)
                fprintf(stderr, "[UWSIG] vs=%d hash=0x%08X: position path %u of %u instructions, inputs 0x%X%s%c", dr->vs_idx, ve->hash,
                        ve->sl->n, ve->ucode_n / 16u, ve->sl->in_mask, ve->sl->crel ? ", relative constants" : "", 10);
            else if (ve->sl_state == 1)
                fprintf(stderr, "[UWSIG] vs=%d hash=0x%08X: interpreter (%s), %u instructions, inputs 0x%X%s%c", dr->vs_idx, ve->hash,
                        ve->sl->why == 1 ? "flow control" : ve->sl->why == 2 ? "condition-code test" : ve->sl->why == 3 ? "unmodelled op" : "long path",
                        ve->ucode_n / 16u, ve->sl->in_mask, ve->sl->crel ? ", relative constants" : "", 10);
            else fprintf(stderr, "[UWSIG] vs=%d hash=0x%08X: position not modelled (why %d, %u instructions) -> raw position rules%c", dr->vs_idx, ve->hash,
                         ve->sl ? ve->sl->why : -1, ve->ucode_n / 16u, 10);
        }
    }
    const struct rsx_vp_pos_slice* sl = (ve && ve->sl_state == 1) ? ve->sl : NULL;
    /* A program that has only ever placed its display-buffer draws in the world (effects, sparks) is not re-run for
     * every draw: 15 frames of 16 take that answer, the 16th checks again (a HUD use would show up there). */
    if (ve && ve->uw_w3 >= 16u && !ve->uw_mix && (s_frame_no & 15u)) {
        dr->uw_stamp = s_frame_no; dr->uw_cls = 3; dr->uw_cx = 0;
        s_n++; s_t += perf_now() - t0;
        return;
    }
    const u32 nsmax = (sl && sl->ok == 2) ? 4u : 8u;   /* the interpreter runs the whole program: fewer vertices */
    const u32 ns = count < nsmax ? count : nsmax;
    const u32 amask = (sl ? sl->in_mask : 0u) | 1u;
    float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, za = 0.0f;                     /* raw attribute 0 */
    float nx0 = 1e30f, nx1 = -1e30f, ny0 = 1e30f, ny1 = -1e30f, w0 = 1e30f, w1 = -1e30f;   /* through the program */
    int ok = sl != NULL, rawok = 1;
    for (u32 q = 0; q < ns; q++) {
        const u32 pos = ns > 1u ? (u32)(((u64)(count - 1u) * q) / (ns - 1u)) : 0u;
        const u32 vi = indexed ? uw_guest_index(st, first + pos) : first + pos;
        float in[16][4];
        for (u32 a = 0; a < 16u; a++) if ((amask >> a) & 1u) rsx_fetch_attrib(st, (int)a, vi, in[a]);
        const float* v = in[0];
        if (!(v[0] == v[0]) || !(v[1] == v[1])) rawok = 0;
        else {
            if (v[0] < x0) x0 = v[0]; if (v[0] > x1) x1 = v[0]; if (v[1] < y0) y0 = v[1]; if (v[1] > y1) y1 = v[1];
            if (fabsf(v[2]) > za) za = fabsf(v[2]);
        }
        if (ok) {
            float h[4];
            if (rsx_vp_pos_slice_eval(ve->ucode, sl, (const float (*)[4])st->vertex_constants, (const float (*)[4])in, h) < 0 ||
                !(h[0] == h[0]) || !(h[1] == h[1]) || !(h[3] == h[3]) || fabsf(h[3]) < 1e-6f) ok = 0;
            else {
                const float nx = h[0] / h[3], ny = h[1] / h[3];
                if (nx < nx0) nx0 = nx; if (nx > nx1) nx1 = nx; if (ny < ny0) ny0 = ny; if (ny > ny1) ny1 = ny;
                if (h[3] < w0) w0 = h[3]; if (h[3] > w1) w1 = h[3];
            }
        }
    }
    const float gw = (float)s_d3d.width, gh = (float)s_d3d.height;
    int cls = 1; float u = -1.0f;   /* u: centre x as a fraction of the viewport, < 0 unknown */
    u8 an = 0; int row = 0;         /* Screen Edges anchor (1 left, 2 centre, 3 right); row: taken from its program's row */
    if (ok) {
        if (fabsf(w0 - 1.0f) > 0.01f || fabsf(w1 - 1.0f) > 0.01f) cls = 3;
        else if (nx0 <= -0.9f && nx1 >= 0.9f && ny0 <= -0.9f && ny1 >= 0.9f) cls = 2;
        else if (s_uw_k < 1.0f) {   /* a high picture: the same rules from top to bottom (y goes up in ndc) */
            if (ny1 - ny0 >= 1.5f && ny0 <= -0.7f && ny1 >= 0.7f) cls = 2;
            else if (ny1 > 1.01f) cls = 4;
            else if (ny0 < -1.01f) cls = 5;
            else {
                float c = (1.0f - (ny0 + ny1) * 0.5f) * 0.5f;
                if (dr->vp_h) c = ((float)dr->vp_y + c * (float)dr->vp_h) / gh;
                dr->uw_an = an = c < 0.4f ? 1 : c > 0.6f ? 3 : 2;
            }
        }
        /* Screen-edge overlays (directional hit / low-health blood): the game draws them as strips that hug one
         * edge of the 16:9 screen and bleed past it. A strip spanning most of the width (top / bottom) is drawn over
         * the whole output width; one that bleeds off the left or right edge is attached to that screen edge. */
        /* >= 75 % of the width and reaching well into both halves (the bands are not symmetric: -1.05..0.79 seen).
         * A corner splat (-1.57..0.05) is long too but belongs to one edge: it falls through to the edge rules. */
        else if (nx1 - nx0 >= 1.5f && nx0 <= -0.7f && nx1 >= 0.7f) cls = 2;
        else if (nx0 < -1.01f) cls = 4;
        else if (nx1 > 1.01f) cls = 5;
        else {
            const float a0 = nx0 < -1.0f ? -1.0f : nx0 > 1.0f ? 1.0f : nx0, a1 = nx1 > 1.0f ? 1.0f : nx1 < -1.0f ? -1.0f : nx1;
            u = ((a0 + a1) * 0.5f + 1.0f) * 0.5f;
            static int grp = -1;   /* UW_HUD_GROUP=0: by the centre only, as before */
            if (grp < 0) { const char* e = getenv("UW_HUD_GROUP"); grp = (e && *e == '0') ? 0 : 1; }
            if (grp) {
                float fx0 = (a0 + 1.0f) * 0.5f, fx1 = (a1 + 1.0f) * 0.5f;
                if (dr->vp_w) { fx0 = ((float)dr->vp_x + fx0 * (float)dr->vp_w) / gw; fx1 = ((float)dr->vp_x + fx1 * (float)dr->vp_w) / gw; }
                an = uw_cl_anchor(fx0, fx1);
                /* The energy bar is a ROW of small node quads drawn by a program of its own (three textures per node,
                 * seen at 12 / 34 / 41 / 61 % of the width): alone, the nodes past 40 % would leave the ring. When all
                 * the HUD pieces a program drew last frame are small (<= 10 % wide), lie in one thin band (<= 15 % of
                 * the height), there are at least 3 and the row starts within 12 % of a screen edge, the row goes with that edge. */
                if (ve) {
                    const float b0 = ny0 < -1.0f ? -1.0f : ny0 > 1.0f ? 1.0f : ny0, b1 = ny1 > 1.0f ? 1.0f : ny1 < -1.0f ? -1.0f : ny1;
                    if (ve->uw_row_fr != s_frame_no) {
                        const float ml = ve->uw_row_x0, mr = 1.0f - ve->uw_row_x1;
                        const u8 ra = ve->uw_row_n ? uw_cl_anchor(ve->uw_row_x0, ve->uw_row_x1) : 2;
                        ve->uw_row_an = (ve->uw_row_n >= 3u && ve->uw_row_maxw <= 0.1f && ve->uw_row_y1 - ve->uw_row_y0 <= 0.3f &&
                                         ra != 2 && (ml < mr ? ml : mr) < 0.12f) ? ra : 0;
                        ve->uw_row_ay0 = ve->uw_row_y0; ve->uw_row_ay1 = ve->uw_row_y1;
                        ve->uw_row_fr = s_frame_no; ve->uw_row_n = 0; ve->uw_row_maxw = 0.0f;
                        ve->uw_row_x0 = ve->uw_row_y0 = 1e30f; ve->uw_row_x1 = ve->uw_row_y1 = -1e30f;
                    }
                    if (fx0 < ve->uw_row_x0) ve->uw_row_x0 = fx0; if (fx1 > ve->uw_row_x1) ve->uw_row_x1 = fx1;
                    if (b0 < ve->uw_row_y0) ve->uw_row_y0 = b0; if (b1 > ve->uw_row_y1) ve->uw_row_y1 = b1;   /* ndc: 0.3 = 15 % */
                    if (fx1 - fx0 > ve->uw_row_maxw) ve->uw_row_maxw = fx1 - fx0;
                    if (ve->uw_row_n < 0xFFFFu) ve->uw_row_n++;
                    /* only a small piece inside the row's band joins it (a centre prompt of the text program must not
                     * follow a label that sits near the edge: hud12 pulled new centre text left for a frame) */
                    if (ve->uw_row_an && fx1 - fx0 <= 0.1f && b0 >= ve->uw_row_ay0 - 0.04f && b1 <= ve->uw_row_ay1 + 0.04f) {
                        if (an != ve->uw_row_an) row = 1;
                        an = ve->uw_row_an;
                    }
                }
                dr->uw_an = an;
            }
        }
    } else if (rawok) {
        /* covers the whole screen (overshoot allowed): NDC, 0..1 or guest pixels */
        if (x0 <= -0.98f && x1 >= 0.98f && y0 <= -0.98f && y1 >= 0.98f && x1 <= 3.0f && y1 <= 3.0f && x0 >= -3.0f && y0 >= -3.0f) cls = 2;
        else if (x0 <= 0.01f && x1 >= 0.99f && y0 <= 0.01f && y1 >= 0.99f && x1 <= 2.0f && y1 <= 2.0f && x0 >= -1.0f && y0 >= -1.0f) cls = 2;
        else if (x0 <= 0.01f * gw && x1 >= 0.99f * gw && y0 <= 0.01f * gh && y1 >= 0.99f * gh && x1 <= 1.6f * gw && y1 <= 1.6f * gh && x0 >= -0.6f * gw && y0 >= -0.6f * gh) cls = 2;
        /* world-space positions: coordinates far outside any screen range, or a real depth */
        else if (x0 < -0.6f * gw || x1 > 1.6f * gw || y0 < -0.6f * gh || y1 > 1.6f * gh || za > 2.0f) cls = 3;
        /* no centre from raw positions: HUD vertices are local, so it would be a guess (stays centred) */
    } else cls = 0;
    dr->uw_stamp = s_frame_no; dr->uw_cls = (u8)cls;
    dr->uw_cx = (u >= 0.0f) ? (u16)(1u + (u32)((u > 1.0f ? 1.0f : u) * 65534.0f + 0.5f)) : 0;
    if (ve && ok) { if (cls == 3) { if (ve->uw_w3 < 0xFFFFu) ve->uw_w3++; } else ve->uw_mix = 1; }
    s_n++; s_t += perf_now() - t0;
    if (s_frame_no / 600u != s_rep) { s_rep = s_frame_no / 600u;
        fprintf(stderr, "[UWHUD] placement: %.0f display-buffer draws/frame, %.1f us/frame on the FIFO thread, %llu over the cap%c",
                (double)s_n / 600.0, s_t * 1e6 / 600.0, (unsigned long long)s_skip, 10);
        s_n = 0; s_skip = 0; s_t = 0.0; }
    if (sig) {
        static u32 seen[4096]; static int nseen = 0;
        const u32 zone = u < 0.0f ? 3u : u < 0.4f ? 0u : u > 0.6f ? 2u : 1u;
        const u32 key = (count * 40503u) ^ (dr->tex[0].raw << 7) ^ ((u32)dr->vs_idx << 20) ^
                        ((u32)(cls + 4 * ok + 8 * indexed) << 27) ^ (zone << 13) ^ ((u32)(an + 4 * row) << 15);
        int found = 0; for (int i = 0; i < nseen; i++) if (seen[i] == key) { found = 1; break; }
        if (!found && nseen < 4096) { seen[nseen++] = key;
            fprintf(stderr, "[UWSIG] f%u %s fp=0x%X vs=%d n=%u first=%u blend=%d tex0=0x%X %ux%u vp=(%u,%u %ux%u) raw x %.4g..%.4g y %.4g..%.4g |z| %.4g "
                    "%s x %.3f..%.3f y %.3f..%.3f w %.4g..%.4g -> %s cx=%.3f%s%c",
                    s_frame_no, indexed ? "idx" : "arr", dr->fp_addr, dr->vs_idx, count, first, dr->blend, dr->tex[0].raw, dr->tex[0].w, dr->tex[0].h,
                    dr->vp_x, dr->vp_y, dr->vp_w, dr->vp_h, x0, x1, y0, y1, za, !ok ? "ndc(none)" : sl->ok == 2 ? "ndc(interp)" : "ndc(slice)", nx0, nx1, ny0, ny1, w0, w1,
                    cls == 2 ? "WIDE (covers screen / full-width strip)" : cls == 3 ? "WIDE (world)" : cls == 4 ? "LEFT EDGE" : cls == 5 ? "RIGHT EDGE" : cls == 1 ? "HUD" : "unknown", u,
                    row ? (an == 1 ? " LEFT (row)" : " RIGHT (row)") : an == 1 ? " LEFT" : an == 2 ? " CENTRE" : an == 3 ? " RIGHT" : "", 10); }
    }
}
static void uw_record_classify(D3D12DrawRecord* dr, const rsx_state* st, int indexed, u32 first, u32 count)
{
    dr->uw_stamp = 0; dr->uw_cls = 0; dr->uw_cx = 0; dr->uw_an = 0;
    if (s_uw_k == 1.0f || dr->rt_off != 0 || !st || !count) return;
    AcquireSRWLockExclusive(&s_uw_lk);
    uw_classify(dr, st, indexed, first, count);
    ReleaseSRWLockExclusive(&s_uw_lk);
}
/* Replay side: the viewport of a display-buffer draw on an output wider than 16:9. */
static void uw_hud_viewport(const D3D12DrawRecord* dr, int used_guest_vp, float tw, float th, D3D12_VIEWPORT* dvp, D3D12_CPU_DESCRIPTOR_HANDLE rtv)
{
    int mode = uw_hud_mode();
    /* a movie: an opaque quad over the whole screen with a 16:9 picture that was not drawn by the game. It keeps its shape in
     * every mode, with black at its sides (whatever was there before must not show). */
    if (!dr->blend && dr->vertex_count <= 6 && dr->tex_rt[0] < 0 && dr->tex[0].w >= 640 && dr->tex[0].w * 9u == dr->tex[0].h * 16u &&
        (dr->uw_stamp != s_rf_frame_no || dr->uw_cls == 2) && dvp->Width >= tw - 1.0f && dvp->Height >= th - 1.0f) {
        const float s = tw / (float)s_d3d.width < th / (float)s_d3d.height ? tw / (float)s_d3d.width : th / (float)s_d3d.height;
        const float w = (float)s_d3d.width * s, h = (float)s_d3d.height * s, x = (tw - w) * 0.5f, y = (th - h) * 0.5f;
        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        const D3D12_RECT side[2] = { { 0, 0, s_uw_k > 1.0f ? (LONG)x + 1 : (LONG)tw, s_uw_k > 1.0f ? (LONG)th : (LONG)y + 1 },
                                     { s_uw_k > 1.0f ? (LONG)(x + w) : 0, s_uw_k > 1.0f ? 0 : (LONG)(y + h), (LONG)tw, (LONG)th } };
        s_d3d.cmd_list->lpVtbl->ClearRenderTargetView(s_d3d.cmd_list, rtv, black, 2, side);
        dvp->TopLeftX = x; dvp->TopLeftY = y; dvp->Width = w; dvp->Height = h;
        static int said = 0; if (!said) { said = 1; fprintf(stderr, "[UWHUD] movie %ux%u: 16:9 in the middle%c", dr->tex[0].w, dr->tex[0].h, 10); }
        return;
    }
    if (!mode) return;
    /* the paused game's pages (powers, map) are one picture: their pieces stay together. The pause is only noticed after 0.3 s,
     * the pause menu itself when it is built. */
    static u32 pf = ~0u; static int paused = 0;
    if (pf != s_rf_frame_no) {
        extern int (*volatile g_uiov_paused_fn)(void); extern volatile unsigned long long g_pause_menu_built_ms;
        const unsigned long long t = g_pause_menu_built_ms;
        pf = s_rf_frame_no; paused = (g_uiov_paused_fn && g_uiov_paused_fn()) || (t && GetTickCount64() - t < 400u);
    }
    if (paused) mode = 1;
    static int fs = -1;
    if (fs < 0) { const char* e = getenv("UW_HUD_FS"); fs = (e && *e == '0') ? 0 : 1; }
    const int known = dr->uw_stamp == s_rf_frame_no;
    int wide = 0;
    if (dr->vertex_count <= 6)   /* the composite / scene-wide post passes: a quad sampling a full-size scene target */
        for (int u = 0; u < RSX_D3D_TEX_UNITS; u++) {
            const int rt = dr->tex_rt[u];
            if (rt >= 0 && s_d3d.off_rt[rt].w == RBW && s_d3d.off_rt[rt].h == RBH) { wide = 1; break; }
        }
    if (!wide && fs && known && (dr->uw_cls == 2 || dr->uw_cls == 3)) wide = dr->uw_cls;
    { static long long lf = -2; static int nlog = 0;
      if (lf == -2) { const char* e = getenv("UW_HUD_LOG"); lf = e ? atoll(e) : -1; }
      if (lf >= 0 && (long long)s_frame_no >= lf && nlog < 600) { nlog++;
          fprintf(stderr, "[UWHUD] f%u fp=0x%X n=%u/%u blend=%d vp=%s(%u,%u %ux%u) tex0=0x%X rt0=%d cls=%d cx=%.3f %s%c", s_frame_no, dr->fp_addr,
                  dr->vertex_count, dr->index_count, dr->blend, used_guest_vp ? "guest" : "full", dr->vp_x, dr->vp_y, dr->vp_w, dr->vp_h,
                  dr->tex[0].raw, dr->tex_rt[0], known ? dr->uw_cls : -1, (known && dr->uw_cx) ? (dr->uw_cx - 1) / 65534.0f : -1.0f,
                  wide == 1 ? "WIDE (scene)" : wide == 2 ? "WIDE (covers screen)" : wide == 3 ? "WIDE (world)" : "pillarbox", 10); } }
    const int page = paused && s_uw_k < 1.0f;   /* on a high picture a page's paper would grow away from its text: 16:9, black above and below */
    if (wide && !(page && wide == 2)) return;
    const int high = s_uw_k < 1.0f;   /* the room is above and below */
    const float k = high ? tw / (float)s_d3d.width : th / (float)s_d3d.height, room = high ? th - (float)s_d3d.height * k : tw - (float)s_d3d.width * k;
    float off = room * 0.5f;
    float gx = 0.0f, gy = 0.0f, gw = (float)s_d3d.width, gh = (float)s_d3d.height;
    if (used_guest_vp) { gx = (float)dr->vp_x; gy = (float)dr->vp_y; gw = (float)dr->vp_w; gh = (float)dr->vp_h; }
    if (page) {
        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        const D3D12_RECT side[2] = { { 0, 0, (LONG)tw, (LONG)off }, { 0, (LONG)(th - off), (LONG)tw, (LONG)th } };
        s_d3d.cmd_list->lpVtbl->ClearRenderTargetView(s_d3d.cmd_list, rtv, black, 2, side);
    }
    else if (fs && known && dr->uw_cls == 4) off = 0.0f;              /* bleeds off the left edge */
    else if (fs && known && dr->uw_cls == 5) off = room;      /* ... the right edge */
    else if (mode == 2 && known && dr->uw_an) {   /* Screen Edges: by the margins of its box to the two edges */
        if (dr->uw_an == 1) off = 0.0f; else if (dr->uw_an == 3) off = room;
    }
    else if (mode == 2 && known && dr->uw_cx) {   /* ... or alone, by which part of the 16:9 screen it sits in */
        const float cx = gx + ((float)(dr->uw_cx - 1) / 65534.0f) * gw;
        if (cx < 0.4f * (float)s_d3d.width) off = 0.0f;
        else if (cx > 0.6f * (float)s_d3d.width) off = room;
    }
    dvp->TopLeftX = (high ? 0.0f : off) + gx * k; dvp->TopLeftY = (high ? off : 0.0f) + gy * k;
    dvp->Width = gw * k;          dvp->Height = gh * k;
}
