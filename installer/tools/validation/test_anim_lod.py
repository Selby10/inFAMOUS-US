"""Exercise the title's animation hooks with scripted actor pointers and no game dump."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3] / 'infamous-recomp'
REGION = {'EU': [], 'US': ['-DPORT_REGION_US']}


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


def unit(trainer, stubs):
    constants = ('kPlayerSlots[]', 'kClassCole ', 'kOffHpMax ', 'kOffAnim ')
    declarations = [line for line in trainer.splitlines()
                    if line.startswith('constexpr uint32_t ') and any(k in line for k in constants)]
    helpers = [next(line for line in trainer.splitlines() if line.startswith(prefix))
               for prefix in ('inline bool  heap_ptr(', 'inline float rdf(', 'bool standin_live()')]
    start = stubs.index('extern "C" volatile int g_abx;', stubs.index('v216 ANIMATION LOD'))
    return (PRELUDE + '\n'.join(declarations + helpers) + '\n'
            + function(trainer, 'uint32_t player_object(')
            + function(trainer, 'extern "C" uint32_t infamous_player_anim_object(')
            + function(trainer, 'extern "C" int infamous_trainer_anim_hook(')
            + stubs[start:stubs.index('/* v233: car pop-in', start)] + CHECKS)


PRELUDE = r'''
#include "ps3emu/region_addr.h"
#include "trainer.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
struct ppu_context { uint64_t gpr[32], lr; };
static std::unordered_map<uint32_t, uint32_t> mem;
static char guest;
static char* vm_base = &guest;
static uint32_t vm_read32(uint32_t a) { return mem[a]; }
static uint8_t vm_read8(uint32_t a) { return (uint8_t)mem[a]; }
static unsigned frame = 2, poses;
static uint32_t s_si, s_si_anim, s_cole;
static bool s_rt_ok;
static void standin_write_bones() { ++poses; }
extern "C" { volatile int g_abx; volatile int g_set_anim_lod = -1; }
extern "C" unsigned ppu_boot_frames_presented() { return frame; }
'''

CHECKS = r'''
static void note(uint32_t obj, unsigned size) {
    ppu_context ctx{};
    ctx.gpr[3] = obj + 0x684;
    ctx.lr = PGM(0x00028554u);
    mem[obj + 0x688] = size;
    infamous_anim_lod_note(&ctx);
}
static int skip(uint32_t obj) {
    ppu_context ctx{};
    ctx.gpr[3] = obj;
    return infamous_anim_lod_skip(&ctx);
}
int main(int argc, char** argv) {
    assert(argc == 2);
    constexpr uint32_t actor = 0x10100000, ped = 0x10200000;
    constexpr uint32_t cole_anim = 0x11100000, ped_anim = 0x11200000, other_anim = 0x11300000;
    mem[kPlayerSlots[0]] = mem[kPlayerSlots[1]] = actor;
    mem[kPlayerSlots[2]] = ped;
    mem[actor] = PGM(0x00727A28u);
    mem[actor + kOffHpMax] = mem[actor + kOffHp] = 0x42C80000; // 100
    mem[actor + kOffAnim] = cole_anim;
    mem[ped] = PGM(0x0072A9D8u);
    mem[ped + kOffAnim] = ped_anim;
    if (!std::strcmp(argv[1], "standin")) {
        s_si = ped; s_si_anim = ped_anim; s_cole = actor; s_rt_ok = true;
        assert(skip(ped_anim) && poses == 1); // Independent of ANIM_LOD.
        assert(!skip(cole_anim) && !skip(other_anim) && poses == 1);
        return 0;
    }
    if (!std::strcmp(argv[1], "report")) {
        skip(other_anim);
        frame += 600;
        skip(other_anim);
        return 0;
    }
    if (!std::strcmp(argv[1], "evidence")) {
        // The old searches must never change a skip decision, whichever way they point.
        constexpr uint32_t entity = 0x12000000;
        auto put = [](uint32_t a, float f) { uint32_t u; std::memcpy(&u, &f, 4); mem[a] = u; };
        auto next = [] { frame += 120; };
        mem[0x00915444] = entity;
        mem[entity + 0x40] = cole_anim + 0x10;
        assert(!skip(cole_anim) && skip(ped_anim)); // Agreement.
        mem[entity + 0x40] = ped_anim + 0x10;       // The pointer names a pedestrian.
        next();
        assert(!skip(cole_anim) && skip(ped_anim));
        mem[entity + 0x40] = 0;
        mem[ped_anim + 0x20] = entity + 0x100;      // The pedestrian points at the entity.
        next();
        assert(!skip(cole_anim) && skip(ped_anim));
        mem[ped_anim + 0x20] = 0;
        put(0x00915430, 100.0f); put(0x00915434, 200.0f); put(0x00915438, 300.0f);
        put(ped_anim + 0x30, 101.0f); put(ped_anim + 0x34, 199.0f); put(ped_anim + 0x38, 300.0f);
        next();
        assert(!skip(cole_anim) && skip(ped_anim)); // The pedestrian stands where Cole does.
        put(ped_anim + 0x34, 0.0f); put(ped_anim + 0x40, 200.0f); put(ped_anim + 0x50, 300.0f);
        next();
        assert(!skip(cole_anim) && skip(ped_anim));
        mem[actor + kOffAnim] = 0;                  // A match does not replace a missing player.
        next();
        assert(!skip(cole_anim) && !skip(ped_anim));
        mem[actor + kOffAnim] = ped_anim;           // The address is reused for Cole himself.
        next();
        assert(!skip(ped_anim) && skip(cole_anim));
        next(); next(); next();
        assert(!skip(ped_anim));                    // Enough frames for a report.
        return 0;
    }
    if (!std::strcmp(argv[1], "abx")) g_abx = 0x800000;
    const bool all = !std::strcmp(argv[1], "all") || !std::strcmp(argv[1], "dump");
    if (!all) note(cole_anim, 0x30);
    if (!std::strcmp(argv[1], "optout")) {
        assert(skip(cole_anim));
        return 0;
    }
    assert(!skip(cole_anim)); // Same frame and parity as the eligible pedestrian.
    note(ped_anim, 0x30);
    assert(skip(ped_anim));
    assert(skip(other_anim) == all);
    note(other_anim, 0x80);
    assert(skip(other_anim) == all);
    mem[ped_anim + 0x694] = 1;
    assert(!skip(ped_anim));
    mem[ped_anim + 0x694] = 0;
    ++frame;
    assert(!skip(ped_anim));
    ++frame;
    // Same-frame respawn and address reuse, including a formerly eligible NPC.
    mem[actor + kOffAnim] = ped_anim;
    assert(!skip(ped_anim) && skip(cole_anim));
    mem[actor + kOffAnim] = 0;
    assert(!skip(cole_anim));
    mem[actor + kOffAnim] = ped_anim;
    mem[kPlayerSlots[1]] = 0;
    assert(!skip(cole_anim)); // No corroboration.
    mem[kPlayerSlots[1]] = actor;
    mem[ped] = PGM(0x00727A28u);
    assert(!skip(cole_anim)); // Two different Cole actors during reload.
    mem[ped] = PGM(0x0072A9D8u);
    mem[actor] = PGM(0x0072A770u);
    assert(!skip(cole_anim)); // An NPC occupies the former actor address.
    mem[actor] = PGM(0x00727A28u);
    assert(skip(cole_anim));
}
'''


class AnimationLodTests(unittest.TestCase):
    def test_player_and_standin_across_reload(self):
        compiler = shutil.which('cl') or shutil.which('clang++') or shutil.which('g++')
        if not compiler:
            self.skipTest('Run in a VS Developer Command Prompt, or put clang++/g++ on PATH')
        code = unit((ROOT / 'trainer.cpp').read_text(encoding='utf-8'),
                    (ROOT / 'stubs.cpp').read_text(encoding='utf-8'))
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            source = work / 'anim.cpp'
            source.write_text(code, encoding='utf-8')
            for region in ('EU', 'US'):
                exe = work / (region + '.exe')
                if Path(compiler).stem.lower() == 'cl':
                    args = [compiler, '/nologo', '/std:c++17', '/EHsc', '/I' + str(ROOT), '/I' + str(ROOT.parent / 'ps3recomp/include'),
                            *('/' + d[1:] for d in REGION[region]), str(source), '/Fe:' + str(exe)]
                else:
                    args = [compiler, '-std=c++17', '-I' + str(ROOT), '-I' + str(ROOT.parent / 'ps3recomp/include'), *REGION[region],
                            str(source), '-o', str(exe)]
                built = subprocess.run(args, cwd=work, capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
                for scenario in ('size', 'all', 'dump', 'abx', 'optout', 'standin', 'report',
                                 'evidence'):
                    with self.subTest(region=region, scenario=scenario):
                        env = dict(os.environ, ANIM_LOD='0' if scenario in ('abx', 'standin') else '1',
                                   ANIM_LOD_ALL='1' if scenario in ('all', 'dump', 'evidence') else '0',
                                   ANIMLOD_DUMP='1' if scenario in ('dump', 'evidence') else '0',
                                   ANIM_LOD_MAX='0x70', ANIM_LOD_PLAYER_POS='0' if scenario == 'optout' else '1')
                        ran = subprocess.run([str(exe), scenario], cwd=work, env=env,
                                             capture_output=True, text=True, timeout=10)
                        self.assertEqual(ran.returncode, 0, ran.stderr)
                        if scenario == 'report':
                            self.assertIn('player obj 0x11100000 class 0x0 | guard on', ran.stderr)
                        if scenario == 'dump':
                            self.assertIn('unrecorded anim object 0x11100000 = COLE', ran.stderr)
                        if scenario == 'evidence':
                            for line in ('0x11100000: entity points into it from +0x40 (entity 0x12000000) '
                                         '| live player obj 0x11100000 -> AGREE',
                                         '0x11200000: entity points into it from +0x40 (entity 0x12000000) '
                                         '| live player obj 0x11100000 -> DISAGREE',
                                         '0x11200000: it points into the entity from +0x20',
                                         '0x11200000: position at +0x30',
                                         '0x11200000: position matrix column at +0x30',
                                         '[ANIMLOD] evidence: live player obj'):
                                self.assertIn(line, ran.stderr)


if __name__ == '__main__':
    unittest.main()
