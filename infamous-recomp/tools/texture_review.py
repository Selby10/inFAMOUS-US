"""texture_review.py -- look at the game's pictures next to their HD versions, and say which ones need more work.

  texture_review.py <work folder of hd_textures.py> [<game folder>]

Opens a page in the browser. Nothing leaves this PC: it listens on this PC only. Marks are kept in work folder/review.json:
  good   PBRify's enlarged one is used
  second Real-ESRGAN's is used (also without a mark, for writing and soft shapes)
  keep   always the game's own picture
  neither no enlarged one is good enough: the game's own is used until a better one is in work folder/redone (same file name). When that comes, the old mark goes and the page asks again
  work   the same, from before there were two to choose from: Real-ESRGAN's is used once it is made, and the page asks again
Notes (what a sign says, what to change) are for whoever makes the better one: work folder/review-notes.json.
hd_textures.py follows the marks the next time it writes the packs. With <game folder>, photos taken while an HD pack is on can be picked:
the page then shows only what was on screen (the game lists it in photos/pictures, a folder this tool makes)."""
import functools, io, json, os, sys, threading, time, webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse
import numpy as np
from PIL import Image
sys.path.insert(0, str(Path(__file__).parent))
import make_hdpack as hp
import hd_textures as hd

MARKS = ('good', 'second', 'keep', 'neither', 'work'); PORT = 8127


class Work:
    def __init__(self, root, game):
        self.root = Path(root); self.big = self.root / 'upscaled'; self.big2 = self.root / 'upscaled2'; self.redone = self.root / 'redone'; self.game = Path(game) if game else None
        found = sorted((self.root / 'originals').glob('*')); self.src = {}
        for d in found:
            for f in d.glob('*.png'):
                if hp.NAME.match(f.name): self.src.setdefault(f.name, f)
        if not self.src: sys.exit('No pictures in %s - run make-hd-textures.ps1 first' % (self.root / 'originals'))
        whole = self.root / 'originals' / 'all'; self.group = {}
        for d in [whole] if (whole / 'done.txt').exists() else found: self.group.update(hd.groups(d, self.root))
        hd.new_redone(self.root); self.lock = threading.Lock(); self.marks = self.read('review.json'); self.notes = self.read('review-notes.json'); self.score = self.read('review-scores.json')
        self.own = hd.redrawn()
        if self.game and (self.game / 'photos').is_dir(): (self.game / 'photos' / 'pictures').mkdir(exist_ok=True)

    def read(self, name):
        try: return json.loads((self.root / name).read_text())
        except (OSError, ValueError): return {}

    def write(self, name, what):
        tmp = self.root / (name + '.part'); tmp.write_text(json.dumps(what, indent=0, sort_keys=True)); os.replace(tmp, self.root / name)

    def mark(self, name, how):
        with self.lock:
            if how: self.marks[name] = how
            else: self.marks.pop(name, None)
            self.write('review.json', self.marks)

    def note(self, name, text):
        with self.lock:
            if text: self.notes[name] = text
            else: self.notes.pop(name, None)
            self.write('review-notes.json', self.notes)

    def photos(self):
        d = self.game / 'photos' / 'pictures' if self.game else None
        if not d or not d.is_dir(): return {}
        r = {}
        for f in sorted(d.glob('*.txt'), reverse=True)[:60]: r[f.stem] = [x for x in f.read_text().split() if x in self.src]
        return r

    def list(self):
        have = {f.name for f in self.big.glob('*.png')}; second = {f.name for f in self.big2.glob('*.png')}; f = self.big / 'left alone.txt'; alone = (set(f.read_text().split()) if f.exists() else set()) | {n for n in self.src if n[:25] in self.own}; redone = {f.name for f in self.redone.glob('*.png')} if self.redone.is_dir() else set()
        return {'pics': [[n, n in have, self.marks.get(n, ''), self.score.get(n, -1), n in redone, n in second, n in alone, self.group.get(n, ''), self.notes.get(n, '')] for n in sorted(self.src)], 'photos': self.photos()}

    def file(self, name, which):   # which: 1 PBRify, 2 Real-ESRGAN, 3 made again
        return {'2': self.big2, '3': self.redone}.get(which, self.big) / name

    @functools.lru_cache(maxsize=8)
    def packed(self, name, which, times, stamp):   # as it goes into the pack: colours matched to the game's, then made smaller
        o = Image.open(self.src[name]).convert('RGBA'); im = Image.open(self.file(name, which)).convert('RGBA')
        if which != '3': im, _ = hp.match(im, o)   # a redone one is used as it is
        while im.width > times * o.width: im = hp.premul_half(im)
        return im

    def score_all(self):
        """How much was made up where the game's picture is smooth. High = worth a look."""
        last = time.time(); new = 0
        while True:
            todo = [n for n in self.src if n not in self.score and (self.big / n).exists()]
            for n in todo:
                try:
                    w, h = Image.open(self.src[n]).size
                    if min(w, h) < 32: s = 0.0
                    else:
                        b = Image.open(self.big / n).convert('L').resize((w * 2, h * 2), Image.Resampling.BOX); o = Image.open(self.src[n]).convert('L').resize(b.size, Image.Resampling.BICUBIC)
                        k = 16; B = lambda a: np.asarray(a, np.float32)[:b.height // k * k, :b.width // k * k].reshape(b.height // k, k, b.width // k, k)
                        o, b2 = B(o), B(b); so = o.std((1, 3)); sd = (b2 - o).std((1, 3)); s = float(np.percentile(sd * (so < 12), 90))
                    self.score[n] = round(s, 2); new += 1
                except OSError: continue   # still being written
                if time.time() - last > 20: last = time.time(); self.write('review-scores.json', dict(self.score))
            if new: self.write('review-scores.json', dict(self.score)); new = 0
            time.sleep(15)


def png(im):
    b = io.BytesIO(); im.save(b, 'PNG', compress_level=1); return b.getvalue()


class Server(ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self, request, address):   # the browser no longer wanted it
        if not isinstance(sys.exc_info()[1], ConnectionError): super().handle_error(request, address)


class Page(BaseHTTPRequestHandler):
    work = None; protocol_version = 'HTTP/1.1'
    def log_message(self, *a): pass

    def give(self, data, kind, code=200, keep=False):
        self.send_response(code); self.send_header('Content-Type', kind); self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'max-age=3600' if keep else 'no-store'); self.end_headers(); self.wfile.write(data)

    def ours(self):   # only this page on this PC
        return self.headers.get('Host', '') in ('127.0.0.1:%d' % self.server.server_port, 'localhost:%d' % self.server.server_port)

    def do_GET(self):
        w = self.work; u = urlparse(self.path); q = {k: v[0] for k, v in parse_qs(u.query).items()}; n = q.get('n', '')
        if not self.ours(): return self.give(b'', 'text/plain', 403)
        try:
            if u.path == '/': return self.give(Path(__file__).with_suffix('.html').read_bytes(), 'text/html; charset=utf-8')
            if u.path == '/list': return self.give(json.dumps(w.list()).encode(), 'application/json')
            if n not in w.src: return self.give(b'', 'text/plain', 404)
            if u.path == '/thumb':
                im = Image.open(w.src[n]).convert('RGB'); im.thumbnail((160, 160), Image.Resampling.BOX); return self.give(png(im), 'image/png', keep=True)
            show = {'t': lambda im: im.convert('RGBA'), 'a': lambda im: im.convert('RGBA').getchannel('A')}.get(q.get('m'), lambda im: im.convert('RGBA').convert('RGB'))
            if u.path == '/old': return self.give(png(show(Image.open(w.src[n]))), 'image/png')
            if u.path == '/new':
                f = w.file(n, q.get('v'))
                if not f.exists(): return self.give(b'', 'text/plain', 404)
                return self.give(png(show(w.packed(n, q.get('v'), 2 if q.get('x') == '2' else 4, f.stat().st_mtime_ns))), 'image/png')
        except ConnectionError: raise
        except (OSError, ValueError) as e: return self.give(str(e).encode(), 'text/plain', 500)
        self.give(b'', 'text/plain', 404)

    def do_POST(self):
        w = self.work; body = self.rfile.read(min(int(self.headers.get('Content-Length') or 0), 10000))
        if not self.ours() or self.headers.get('Content-Type') != 'application/json' or self.path not in ('/mark', '/note'): return self.give(b'', 'text/plain', 403)
        try: d = json.loads(body); n = d['n']; how = d['mark' if self.path == '/mark' else 'text']
        except (ValueError, KeyError, TypeError): return self.give(b'', 'text/plain', 400)
        if n not in w.src or not isinstance(how, str) or (self.path == '/mark' and how not in MARKS + ('',)): return self.give(b'', 'text/plain', 400)
        w.mark(n, how) if self.path == '/mark' else w.note(n, how.strip()[:2000]); self.give(b'{}', 'application/json')


def main():
    if len(sys.argv) not in (2, 3): sys.exit(__doc__)
    Page.work = w = Work(*(sys.argv[1:] + [None])[:2]); url = 'http://127.0.0.1:%d/' % PORT
    try: s = Server(('127.0.0.1', PORT), Page)
    except OSError: sys.exit('Already open? Look at ' + url)
    threading.Thread(target=w.score_all, daemon=True).start()
    print('%d pictures. The page is at %s\nKeep this window open while you use it; Ctrl+C closes it.' % (len(w.src), url), flush=True)
    if not os.environ.get('NO_BROWSER'): webbrowser.open(url)
    try: s.serve_forever()
    except KeyboardInterrupt: pass


if __name__ == '__main__': main()
