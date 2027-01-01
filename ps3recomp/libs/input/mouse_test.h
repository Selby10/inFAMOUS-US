/* mouse_test.h -- a mouse without a hand, for tests in a hidden window (cellPad.c, Windows only).
 *
 * MOUSE_FILE=<path>: the file holds one command, which is run and then emptied:
 *   v <x> <y> <ms>          move at x, y counts a second for that long
 *   s <x> <y> <hz> <ms>     swing: x, y counts to each side, hz times a second
 * The counts arrive once a millisecond like those of a real mouse, and the game treats them as such (the window needs no focus).
 * MOUSE_LOG=<path>: one line per game frame: time in ms, the game's clock, length of the frame, view yaw and pitch in degrees,
 * counts sent so far (x, y), Cole's position. */
#pragma once
static volatile LONG s_mt_sent[2];
static int mouse_test_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("MOUSE_FILE"); on = e && *e; }
    return on;
}
static double mouse_test_ms(void)
{
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
static DWORD WINAPI mouse_test_main(LPVOID arg)
{
    const char* path = getenv("MOUSE_FILE");
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HANDLE timer = CreateWaitableTimerExA(NULL, NULL, 2 /* high resolution */, TIMER_ALL_ACCESS);
    for (;;) {
        char b[128]; b[0] = 0;
        FILE* f = fopen(path, "rb");
        if (f) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); }
        double x = 0, y = 0, hz = 0, ms = 0;
        const int swing = b[0] == 's';
        const int ok = swing ? sscanf(b + 1, "%lf %lf %lf %lf", &x, &y, &hz, &ms) == 4 : b[0] == 'v' && sscanf(b + 1, "%lf %lf %lf", &x, &y, &ms) == 3;
        if (!ok) { Sleep(20); continue; }
        f = fopen(path, "wb"); if (f) fclose(f);
        const double t0 = mouse_test_ms();
        long sx = 0, sy = 0;
        for (;;) {
            LARGE_INTEGER due; due.QuadPart = -10000;   /* 1 ms */
            if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 5); else Sleep(1);
            double t = mouse_test_ms() - t0; if (t > ms) t = ms;
            const double k = swing ? sin(6.283185307179586 * hz * t * 0.001) : t * 0.001;
            const long wx = (long)floor(x * k + 0.5), wy = (long)floor(y * k + 0.5);
            if (wx != sx || wy != sy) {
                InterlockedExchangeAdd(&s_mt_sent[0], wx - sx); InterlockedExchangeAdd(&s_mt_sent[1], wy - sy);
                ps3_pad_raw_mouse(wx - sx, wy - sy, 0);
                sx = wx; sy = wy;
            }
            if (t >= ms) break;
        }
        printf("[mousetest] done: %s", b); fflush(stdout);
    }
}
static void mouse_test_start(void)
{
    static int started = 0;
    if (started || !mouse_test_on()) return;
    started = 1;
    HANDLE t = CreateThread(NULL, 0, mouse_test_main, NULL, 0, NULL);
    if (t) CloseHandle(t);
}
static float mouse_test_rd(u32 a) { union { u32 u; float f; } v; v.u = vm_read32(a); return v.f; }
/* camera: 1 or 2 where a camera turns; else once per pad update, for the time when neither camera runs */
static void mouse_test_log(int camera)
{
    static FILE* f = NULL; static int on = -1; static double t0, flushed;
    if (on < 0) { const char* e = getenv("MOUSE_LOG"); on = e && *e; if (on) { f = fopen(e, "wb"); t0 = mouse_test_ms(); } }
    if (!f) return;
    const u32 tick = vm_read32(0x007BC654u); static u32 last; static double turned;
    const double t = mouse_test_ms();
    if (camera) turned = t;
    static int by; static int both;
    if (camera && tick == last && by && by != camera && both < 20) { both++; fprintf(stderr, "[mouse] both cameras in frame %u\n", tick); }
    if (camera) by = camera;
    if (tick == last || (!camera && t - turned < 100)) return;
    last = tick;
    const u32 cam = 0x008F8ED0u, cole = vm_read32(0x007BA080u);   /* the camera's axes and place: forward, side, up, place */
    const float x = mouse_test_rd(cam), y = mouse_test_rd(cam + 4), z = mouse_test_rd(cam + 8);
    fprintf(f, "%.3f %u %.6f %.4f %.4f %ld %ld", t - t0, tick, mouse_test_rd(0x007BC658u),
            atan2f(y, x) * 57.2957795f, atan2f(z, sqrtf(x * x + y * y)) * 57.2957795f, s_mt_sent[0], s_mt_sent[1]);
    for (int i = 0; i < 3; i++) fprintf(f, " %.1f", mouse_test_rd(cam + 48 + 4 * i));
    for (int i = 0; i < 3; i++) fprintf(f, " %.1f", cole ? mouse_test_rd(cole + 0x90 + 4 * i) : 0.0f);
    fputc('\n', f);
    if (t - flushed > 250) { flushed = t; fflush(f); }
}
/* The aiming camera can follow a target by itself: what it is, and how hard it pulls. Said when it changes. */
static void mouse_test_track(u32 cam)
{
    static u32 last[4]; static int on = -1;
    if (on < 0) on = getenv("MOUSE_LOG") != NULL;
    if (!on) return;
    const u32 now[4] = { vm_read32(cam + 0x208), vm_read32(cam + 0x28C), vm_read32(cam + 0x290), vm_read32(cam + 0x294) };
    if (!memcmp(now, last, sizeof now)) return;
    memcpy(last, now, sizeof now);
    fprintf(stderr, "[mouse] %.3f aiming camera %08X kind %d follows %08X, pull %08X %08X\n", mouse_test_ms() * 0.001, cam, (int)now[0], now[3], now[1], now[2]);
}
