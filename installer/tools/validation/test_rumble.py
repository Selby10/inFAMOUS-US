"""Controller Vibration: off at the start, turned on and off in the settings menu. Needs clang (Windows headers); no controller."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

INPUT = Path(__file__).resolve().parents[3] / 'ps3recomp/libs/input'

CODE = r'''
#include <windows.h>
#include <xinput.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
typedef int32_t s32; typedef uint32_t u32; typedef uint8_t u8;
#define PAD_BACKEND_XINPUT 1
#define PAD_BACKEND_SDL2 0
#define PS3RECOMP_SDL3 1
#define PAD_MAX_HOST_PORTS 4
#define CELL_PAD_MAX_PORT_NUM 7
#define CELL_PAD_ERROR_NOT_OPENED -1
#define CELL_PAD_ERROR_INVALID_PARAMETER -2
#define CELL_OK 0
#define CELL_PAD_ACTUATOR_PARAM_SMALL 0
#define CELL_PAD_ACTUATOR_PARAM_LARGE 1
#define GUEST_PTR(p, t) (p)
typedef struct { u8 motor[2]; } CellPadActParam;
static struct { int connected; } s_host_state[4];
static int s_sdl_slot[4] = { 0, -1, -1, -1 }, s_pad_initialized = 1;
static int pad_host_slot(int port) { return port; }
static int sdl_small, sdl_large; static XINPUT_VIBRATION xi;
static void pad_sdl3_rumble(int i, u8 s, u8 l) { assert(i == 0); sdl_small = s; sdl_large = l; }
#define XInputSetState(slot, v) (assert((slot) == 1), xi = *(v))
'''
CHECKS = r'''
int main(void) {
    CellPadActParam p = { { 1, 200 } };
    s_host_state[1].connected = 1;                       /* port 0: SDL pad, port 1: XInput pad */
    _putenv("PAD_RUMBLE=0");
    cellPadSetActDirect(0, &p); cellPadSetActDirect(1, &p);
    assert(!sdl_small && !sdl_large && !xi.wLeftMotorSpeed);
    cellPad_set_rumble_enabled(1);                       /* works without a restart */
    cellPadSetActDirect(0, &p); cellPadSetActDirect(1, &p);
    assert(sdl_small == 1 && sdl_large == 200 && xi.wLeftMotorSpeed == 200 * 257);
    cellPad_set_rumble_enabled(0);                       /* stops what runs */
    assert(!sdl_small && !sdl_large && !xi.wLeftMotorSpeed && !xi.wRightMotorSpeed);
    cellPadSetActDirect(0, &p);
    assert(!sdl_large);
    return 0;
}
'''


class RumbleTests(unittest.TestCase):
    def test_setting_takes_effect_at_once(self):
        clang = shutil.which('clang')
        if not clang:
            self.skipTest('clang not on PATH')
        src = (INPUT / 'cellPad.c').read_text(encoding='utf-8')
        a = src.index('static volatile LONG s_rumble_on')
        b = src.index('\n}', src.index('s32 cellPadSetActDirect(')) + 3
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / 'rumble.c', Path(tmp) / 'rumble.exe'
            c.write_text(CODE + src[a:b] + CHECKS, encoding='utf-8')
            r = subprocess.run([clang, '-std=c11', '-w', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], env=dict(os.environ), capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_sdl_thread_does_not_keep_its_own_switch(self):
        src = (INPUT / 'pad_sdl3.c').read_text(encoding='utf-8')
        self.assertIn('const uint16_t r = (uint16_t)s_rumble_req[i];', src)


if __name__ == '__main__':
    unittest.main()
