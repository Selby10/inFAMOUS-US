"""hd_textures.py -- HD texture packs from your own disc files, made on your own graphics card.

  hd_textures.py <PS3_GAME/USRDIR> <work folder> <mods folder> [--only <text in a pack's name>[,<another>]] [--name <mod name>]

1. reads every different picture out of the game's archives (work folder/originals)
2. enlarges them 4x with PBRify_UpscalerV4 by Kim2091 (CC0, openmodeldb.info; made for game textures of that time) (work folder/upscaled),
   and the ones with writing, faces or soft shapes also with RealESRGAN_x4plus by Xintao Wang and others (BSD 3-Clause), which keeps
   letters, skin and glows cleaner (work folder/upscaled2). texture_review.py shows both; without a mark writing and soft shapes use the second
3. writes two mods, "<name> 4K" (4x) and "<name> 1080p" (2x); switch on one of them in Settings > Mods.

It can be stopped at any time and goes on where it was. Pictures that hold directions instead of colours (normal maps) keep the game's own:
an upscaler for colours would bend the light on them. Needs torch, spandrel, numpy, Pillow. The results are the game's pictures: keep them to yourself."""
import json, os, re, sys, time, urllib.request
from pathlib import Path
import numpy as np
from PIL import Image
sys.path.insert(0, str(Path(__file__).parent))
import make_hdpack as hp
from psarc import Psarc

MODEL = 'https://github.com/Kim2091/Kim2091-Models/releases/download/4x-PBRify_UpscalerV4/4x-PBRify_UpscalerV4.pth'
MODEL2 = 'https://github.com/xinntao/Real-ESRGAN/releases/download/v0.1.0/RealESRGAN_x4plus.pth'
T, P = 128, 16      # a tile, and what it sees beyond its edges


def redrawn():
    """Checksum and hash of the button prompts and map symbols: the port has its own, drawn large (assets/pad_icons.bin, map_icons.bin)."""
    import struct
    r = set(); root = Path(__file__).resolve().parents[1] / 'assets'
    for name, magic, which in (('pad_icons.bin', b'IFPADIC4', 1), ('map_icons.bin', b'IFMAPIC1', 0)):
        f = root / name
        if not f.exists(): continue
        b = f.read_bytes()
        if b[:8] != magic: continue
        for i in range(struct.unpack_from('<3I', b, 8)[which]): w, h, c, _, _, _, n = struct.unpack_from('<6IQ', b, 20 + 32 * i); r.add('%08x_%016x' % (c, n))
    return r


def extract(usr, out, only):
    out.mkdir(parents=True, exist_ok=True); done = out / 'done.txt'
    if done.exists(): return
    archives = sorted((usr / 'cache' / 'psarc').rglob('*.psarc_s'))
    if not archives: sys.exit('No .psarc_s archives under ' + str(usr / 'cache' / 'psarc'))
    seen = set(); n = 0
    for a in archives:
        ps = Psarc(str(a)); names = [(i, x) for i, x in enumerate(ps.names) if x.lower().endswith('.xpp') and (not only or any(o in x.lower() for o in only.lower().split(',')))]
        for k, (i, x) in enumerate(names):
            for w, h, f, d in hp.catalog(ps.read(i)):
                n += 1
                if min(w, h) < 32 or (w | h) & 3: continue
                key = (w, h, f, hash(d))
                if key in seen: continue
                seen.add(key); hp.decode(w, h, f, d).save(out / ('%08x_%016x_%dx%d_DXT%d.png' % (hp.csum(d), hp.fnv(d), w, h, hp.FMT[f][0])))
            if k % 50 == 49: print('%s: %d of %d packs, %d different pictures so far' % (a.name, k + 1, len(names), len(seen)), flush=True)
    if not seen: sys.exit('No pictures found' + (' with --only ' + only if only else ''))
    print('%d pictures, %d different ones' % (n, len(seen))); done.write_text(str(len(seen)))


def no_colour(a):
    """Directions stored as colours: every pixel is about as long as 1, mostly pointing out of the surface. Or the kind that uses green and alpha only."""
    c = a[..., :3] / 127.5 - 1.0; l = np.sqrt((c ** 2).sum(-1)); m = c.reshape(-1, 3).mean(0)
    if m[2] > 0.55 and abs(m[0]) < 0.3 and abs(m[1]) < 0.3 and abs(l - 1).mean() < 0.2: return True
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    return bool(r.std() < 2 and b.std() < 2 and g.std() > 4 and a[..., 3].std() > 4)


class Upscaler:
    def __init__(self, path):
        import torch, spandrel
        self.t = torch; self.dev = 'cpu'
        if torch.cuda.is_available():
            best = max(range(torch.cuda.device_count()), key=lambda i: torch.cuda.get_device_properties(i).total_memory); self.dev = 'cuda:%d' % best
            print('Graphics card: %s' % torch.cuda.get_device_name(best))
        else: print('No graphics card that PyTorch can use: this runs on the processor and takes days. Press Ctrl+C to stop.')
        self.net = spandrel.ModelLoader(device=self.dev).load_from_file(str(path)).eval(); self.half = self.dev != 'cpu'; self.batch = 8 if self.half else 1

    def run(self, x):
        t = self.t
        while True:
            try:
                with t.inference_mode(), t.autocast('cuda', dtype=t.float16, enabled=self.half): y = self.net(x.to(self.dev)).float().cpu()
                if t.isfinite(y).all(): return y
                if not self.half: return t.nan_to_num(y)
                print('half precision does not work with this picture, full precision from here on', flush=True); self.half = False
            except t.cuda.OutOfMemoryError:
                t.cuda.empty_cache()
                if len(x) == 1: raise
                self.batch = max(1, self.batch // 2); k = len(x) // 2; return t.cat([self.run(x[:k]), self.run(x[k:])])

    def up(self, a):   # h x w x 3, 0..1; the edges wrap, like the game's tiles
        t = self.t; h, w, _ = a.shape; b = np.pad(a, ((P, P + T), (P, P + T), (0, 0)), 'wrap'); o = np.zeros((h * 4, w * 4, 3), np.float32)
        at = [(y, x) for y in range(0, h, T) for x in range(0, w, T)]
        i = 0
        while i < len(at):
            part = at[i:i + self.batch]; i += len(part)
            r = self.run(t.from_numpy(np.stack([b[y:y + T + 2 * P, x:x + T + 2 * P] for y, x in part]).transpose(0, 3, 1, 2).copy())).numpy().transpose(0, 2, 3, 1)
            for (y, x), q in zip(part, r): hh, ww = min(T, h - y) * 4, min(T, w - x) * 4; o[y * 4:y * 4 + hh, x * 4:x * 4 + ww] = q[P * 4:P * 4 + hh, P * 4:P * 4 + ww]
        return np.clip(o, 0, 1)


def softness(path):   # how little fine detail there is for its contrast
    from PIL import ImageFilter
    im = Image.open(path).convert('RGB'); a = np.asarray(im, np.float32).mean(-1); b = np.asarray(im.filter(ImageFilter.GaussianBlur(2)), np.float32).mean(-1)
    return Path(path).name, float(np.abs(a - b).mean() / a.std()) if a.std() > 3 else 1.0


def groups(src, work):   # {name: 'writing', 'faces' or 'soft'}
    from concurrent.futures import ProcessPoolExecutor
    known = json.loads(Path(__file__).with_name('texture_groups.json').read_text()); words, faces = set(known['writing']), set(known['faces']); f = work / 'softness.json'
    soft = json.loads(f.read_text()) if f.exists() else {}; todo = [str(p) for p in src.glob('*.png') if p.name not in soft]
    if todo:
        with ProcessPoolExecutor(min(os.cpu_count() or 4, 8)) as ex: soft.update(ex.map(softness, todo, chunksize=32))
        f.write_text(json.dumps(soft))
    r = {}
    for p in src.glob('*.png'):
        g = 'writing' if p.name[:8] in words else 'faces' if p.name[:8] in faces else 'soft' if soft[p.name] < 0.12 else ''
        if g: r[p.name] = g
    return r


def marked(work): return json.loads((work / 'review.json').read_text()) if (work / 'review.json').exists() else {}   # texture_review.py


def write_marks(work, marks):
    tmp = work / 'review.json.part'; tmp.write_text(json.dumps(marks, indent=0, sort_keys=True)); os.replace(tmp, work / 'review.json')


def new_redone(work):   # a picture that was made again is looked at again: its mark was about the one before
    f = work / 'review-redone.json'; seen = json.loads(f.read_text()) if f.exists() else {}; now = {p.name: p.stat().st_size for p in (work / 'redone').glob('*.png')}
    new = {n for n in now if seen.get(n) != now[n]}
    if new: write_marks(work, {n: m for n, m in marked(work).items() if n not in new}); f.write_text(json.dumps(now))


def second_pass(src, work, group, left):
    """Only what the first way was not good for, or nobody looked at. What was turned down before this one existed is asked about again."""
    marks = marked(work); f = work / 'review-notes.json'; notes = json.loads(f.read_text()) if f.exists() else {}; out = work / 'upscaled2'
    want = {n for n in group if marks.get(n) != 'good'} | {n for n, m in marks.items() if m != 'good'}
    again = {n for n, m in marks.items() if (m == 'neither' or (m == 'keep' and n in notes)) and not (out / n).exists()}
    print('   %d pictures the other way too: what you turned down, and writing and soft shapes without a mark' % len(want)); upscale(src, out, work / 'RealESRGAN_x4plus.pth', MODEL2, want, left, True)
    again = {n for n in again if (out / n).exists()}
    if again: write_marks(work, {n: 'work' if n in again else m for n, m in marked(work).items()}); print('   %d of them are marked Look again in the texture review' % len(again))


def chosen(names, work, group):
    """Which file each picture is made from, as marked in the texture review: {name: file}, and the ones that stay the game's own."""
    marks = marked(work); pick, own = {}, set()
    for n in names:
        m = marks.get(n, ''); redone, second = work / 'redone' / n, work / 'upscaled2' / n
        if m in ('keep', 'neither'): own.add(n)
        elif redone.exists() and m != 'second': pick[n] = str(redone)
        elif (m in ('second', 'work') or (not m and group.get(n) in ('writing', 'soft'))) and second.exists(): pick[n] = str(second)
        elif m == 'work': own.add(n)
    return pick, own


def upscale(src, out, model, url=MODEL, only=None, skip=None, shapes=False):   # shapes: the extra layer (graffiti, glows) is enlarged by the model too
    out.mkdir(parents=True, exist_ok=True); files = sorted(src.glob('*.png')); skip = skip or out / 'left alone.txt'
    left = set(skip.read_text().split()) if skip.exists() else set()
    own = redrawn(); todo = [f for f in files if (only is None or f.name in only) and f.name not in left and f.name[:25] not in own and not (out / f.name).exists()]
    if not todo: return
    if not model.exists():
        print('Downloading the model ' + model.name); model.parent.mkdir(parents=True, exist_ok=True); tmp = model.with_suffix('.part'); urllib.request.urlretrieve(url, tmp); os.replace(tmp, model)
    net = Upscaler(model); px = sum(int(m[3]) * int(m[4]) for f in todo if (m := hp.NAME.match(f.name))); did = 0; t0 = told = time.time()
    with open(skip, 'a') as log:
        for n, f in enumerate(todo, 1):
            im = Image.open(f).convert('RGBA'); a = np.asarray(im, np.float32); w, h = im.size
            if no_colour(a): log.write(f.name + '\n'); log.flush()
            else:
                r = Image.fromarray((net.up(a[..., :3] / 255) * 255 + 0.5).astype(np.uint8)); al = im.getchannel('A').resize((w * 4, h * 4), Image.Resampling.BICUBIC)
                if shapes and a[..., 3].std() > 4: al = Image.fromarray(np.clip(net.up(np.repeat(a[..., 3:], 3, 2) / 255).mean(-1) * 255 + 0.5, a[..., 3].min(), a[..., 3].max()).astype(np.uint8))
                r.putalpha(al)
                tmp = out / (f.name + '.part'); r.save(tmp, 'PNG', compress_level=1); os.replace(tmp, out / f.name)
            did += w * h
            if time.time() - told > 15 or n == len(todo):
                told = time.time(); s = (told - t0) / did * (px - did); print('%d of %d enlarged, about %d:%02d h left' % (n, len(todo), s // 3600, s % 3600 // 60), flush=True)


def main():
    a = sys.argv[1:]; opt = {'--only': '', '--name': 'HD Textures'}
    for k in opt:
        if k in a: i = a.index(k); opt[k] = a[i + 1]; del a[i:i + 2]
    if len(a) != 3: sys.exit(__doc__)
    usr, work, mods = map(Path, a); sub = re.sub(r'[^A-Za-z0-9]+', '', opt['--only']) or 'all'; src, big = work / 'originals' / sub, work / 'upscaled'
    print('1. Reading the pictures'); extract(usr, src, opt['--only'])
    print('2. Enlarging them'); upscale(src, big, work / '4x-PBRify_UpscalerV4.pth')
    new_redone(work); group = groups(src, work); second_pass(src, work, group, big / 'left alone.txt')
    print('3. Writing the packs')
    names = {f.name for f in src.glob('*.png')}
    pick, own = chosen(names, work, group)
    if own: print("%d pictures stay the game's own, as marked in the texture review" % len(own)); names -= own
    for label, times in (('4K', 4), ('1080p', 2)): hp.pack(str(big), str(mods / ('%s %s' % (opt['--name'], label)) / 'textures.hdp'), 4096, str(src), times, names, pick)
    print('Done. Switch on ONE of them in Settings > Mods.')


if __name__ == '__main__': main()
