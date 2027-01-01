"""Regression runs: play fixed scenarios with the auto-typist and compare with a recorded baseline.

    python tools/regress.py record [options]     play the scenarios, store the baseline
    python tools/regress.py check  [options]     play them again, compare, exit 0 (pass) or 1 (fail)

Scenarios
    boot   fresh memory card, first 60 s (logos, title, menus, start of the first chapter), a shot every 2 s
    chN    chapter N picked in Original mode from a finished save (--card), --minutes long, a shot every 5 s

Everything lives under build/regress (git-ignored): baseline/<scenario>/ holds small greyscale
thumbnails (PGM), quarter-size previews (PNG) and metrics.json; run-<time>/<scenario>/ holds one run.
Full-size screenshots and logs are kept for the newest run only.

The game is not frame-exact (wall-clock timing, words and zombies vary). "record" therefore plays
every scenario twice: a shot counts as a "same-picture" shot only when the two recordings agree on it
and it lies before the first word. Only those are compared picture by picture; gameplay is judged by
counts (words typed, frame rate, blank frames, new error lines) and gets a similarity number that
never fails a run. Scripted keys are timed by the clock, so a busy machine (a build running, other
copies of the game) can make a run miss a menu; a failing scenario is therefore played once more
(--retries) and the table says so.

Plain Python 3, no extra packages.
"""
import argparse, concurrent.futures, glob, hashlib, json, os, re, shutil, struct, subprocess, sys, threading, time, zlib

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))

# ---------------------------------------------------------------------------------------------
# Rules. Tuned from repeated runs of one build (see README "Regression runs"); the measured
# run-to-run noise is noted next to each.
# ---------------------------------------------------------------------------------------------
FPS_MIN = 55.0            # final "[FRAME] ... fps" figure; a healthy build ends at 59-62
SLOW_FRAC = 0.85          # slowest 10 s stretch must reach this share of the baseline's slowest
SLOW_WINDOW = 10          # ... measured over this many "[FRAME]" lines (one per 60 frames)
WORDS_FRAC = 0.80         # fail when words typed < 80 % of the lower recording - WORDS_ABS
WORDS_ABS = 3
FIRST_WORD_TOL_MS = 2500  # first word of the scenario must appear within this of the baseline
BLANK_MARGIN = 0.10       # fail when the share of blank frames exceeds baseline + this
DET_MAD = 6.0             # a same-picture shot differs when the mean grey difference (0-255) ...
DET_BIG = 0.06            # ... or the share of thumbnail cells that moved by more than BIG_STEP is above this
BIG_STEP = 40
DET_ALLOWED = 2           # differing same-picture shots tolerated per scenario (a cut or fade can land on a shot)
DET_GUARD_MS = 500        # shots this close to the first word already count as gameplay
LOOK_WARN = 0.04          # note (never fail) when the grey histogram of all gameplay shots moves this far
                          # beyond what the two recordings differ by (clean runs: 0.02-0.08; fog off: up to 0.10)

TW, TH = 64, 48           # thumbnail size
PREVIEW_W = 320           # preview width (colour, for contact sheets)
ERR_RE = re.compile(r'error|exception|unimpl|fatal|assert|abort|invalid|fail|crash|overflow', re.I)
CHAPTER_RIGHTS = {1: 0, 5: 2, 4: 3, 3: 4, 2: 5}   # presses of Right on the chapter carousel (1, 6, 5, 4, 3, 2)
ENTER, DOWN, RIGHT = '28', '51', '4F'


# ---------------------------------------------------------------------------------------------
# Pictures
# ---------------------------------------------------------------------------------------------
CUT_MIN_MS, CUT_MAX_MS, CUT_ALLOWED = 1000, 5000, 1


def read_ppm(path):
    d = open(path, 'rb').read()
    p = d.split(b'\n', 3)
    if len(p) < 4 or p[0] != b'P6':
        raise ValueError('not a binary PPM: ' + path)
    w, h = map(int, p[1].split())
    if len(p[3]) < w * h * 3:
        raise ValueError('short PPM: ' + path)
    return w, h, p[3]


def preview_of(w, h, rgb):
    """Colour downscale by a whole factor (four taps per pixel). Returns (pw, ph, bytes)."""
    f = max(1, w // PREVIEW_W)
    pw, ph = w // f, h // f
    a, b = (f - 1) // 2, f // 2
    out = bytearray(pw * ph * 3)
    for y in range(ph):
        r0 = rgb[(y * f + a) * w * 3:(y * f + a + 1) * w * 3]
        r1 = rgb[(y * f + b) * w * 3:(y * f + b + 1) * w * 3]
        for c in range(3):
            s = zip(r0[a * 3 + c::f * 3], r0[b * 3 + c::f * 3], r1[a * 3 + c::f * 3], r1[b * 3 + c::f * 3])
            out[y * pw * 3 + c:(y + 1) * pw * 3:3] = bytes([(p + q + r + t) >> 2 for p, q, r, t in s][:pw])
    return pw, ph, bytes(out)


def thumb_of(pw, ph, prev):
    """TW x TH greyscale box average of a preview."""
    xs = [i * pw // TW for i in range(TW + 1)]
    ys = [i * ph // TH for i in range(TH + 1)]
    cols = [0] * TW
    out = bytearray(TW * TH)
    for ty in range(TH):
        cols = [0] * TW
        for y in range(ys[ty], ys[ty + 1]):
            row = prev[y * pw * 3:(y + 1) * pw * 3]
            g = [(r * 77 + gg * 150 + b * 29) >> 8 for r, gg, b in zip(row[0::3], row[1::3], row[2::3])]
            for tx in range(TW):
                cols[tx] += sum(g[xs[tx]:xs[tx + 1]])
        n = max(1, ys[ty + 1] - ys[ty])
        for tx in range(TW):
            out[ty * TW + tx] = cols[tx] // (n * max(1, xs[tx + 1] - xs[tx]))
    return bytes(out)


def write_pgm(path, w, h, grey):
    with open(path, 'wb') as f:
        f.write(b'P5\n%d %d\n255\n' % (w, h) + grey)


def read_pgm(path):
    p = open(path, 'rb').read().split(b'\n', 3)
    return p[3]


def write_png(path, w, h, rgb):
    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def read_png(path):
    """Reads the PNGs written by write_png (8-bit RGB, filter 0 on every row)."""
    d = open(path, 'rb').read()
    pos, idat, w, h = 8, b'', 0, 0
    while pos < len(d):
        n, t = struct.unpack('>I4s', d[pos:pos + 8])
        if t == b'IHDR':
            w, h = struct.unpack('>II', d[pos + 8:pos + 16])
        elif t == b'IDAT':
            idat += d[pos + 8:pos + 8 + n]
        pos += 12 + n
    raw = zlib.decompress(idat)
    return w, h, b''.join(raw[y * (w * 3 + 1) + 1:(y + 1) * (w * 3 + 1)] for y in range(h))


def thumb_stats(t):
    n = len(t)
    mean = sum(t) / n
    lo, hi = min(t), max(t)
    dark = sum(1 for v in t if v < 12) / n
    black = dark >= 0.98
    flat = hi - lo <= 8
    return {'mean': round(mean, 2), 'range': hi - lo, 'black': black, 'flat': flat, 'blank': black or flat}


def thumb_diff(a, b):
    """(mean absolute grey difference, share of cells that moved by more than BIG_STEP)."""
    d = [abs(x - y) for x, y in zip(a, b)]
    return sum(d) / len(d), sum(1 for v in d if v > BIG_STEP) / len(d)


def histogram(thumbs):
    h = [0] * 16
    for t in thumbs:
        for v in t:
            h[v >> 4] += 1
    s = float(sum(h)) or 1.0
    return [v / s for v in h]


FONT = {'0': '111101101101111', '1': '010110010010111', '2': '111001111100111', '3': '111001111001111',
        '4': '101101111001001', '5': '111100111001111', '6': '111100111101111', '7': '111001001001001',
        '8': '111101111101111', '9': '111101111001111', '.': '000000000000010', ' ': '000000000000000'}


def stamp(img, w, x0, y0, text, scale=3):
    """Draws digits into an RGB bytearray (yellow on a black box)."""
    bw = (len(text) * 4 + 1) * scale
    for y in range(y0, y0 + 7 * scale):
        img[(y * w + x0) * 3:(y * w + x0 + bw) * 3] = bytes(bw * 3)
    for i, ch in enumerate(text):
        g = FONT.get(ch, FONT[' '])
        for gy in range(5):
            for gx in range(3):
                if g[gy * 3 + gx] == '1':
                    for sy in range(scale):
                        o = ((y0 + (1 + gy) * scale + sy) * w + x0 + (1 + i * 4 + gx) * scale) * 3
                        img[o:o + scale * 3] = b'\xff\xe0\x20' * scale


def contact_sheet(path, rows):
    """rows: list of (label digits, baseline preview png or None, run ppm/png or None)."""
    cw, chh = PREVIEW_W, PREVIEW_W * 3 // 4
    sheet = bytearray()
    for label, bpath, rpath in rows:
        cells = []
        for p in (bpath, rpath):
            img = None
            try:
                if p and p.endswith('.ppm'):
                    img = preview_of(*read_ppm(p))
                elif p:
                    img = read_png(p)
            except (OSError, ValueError, zlib.error):
                img = None
            if img is None or img[0] != cw or img[1] < chh:
                cells.append(bytes(cw * chh * 3) if img is None or img[0] != cw else
                             img[2] + bytes((chh - img[1]) * cw * 3))
            else:
                cells.append(img[2][:cw * chh * 3])
        row = bytearray()
        for y in range(chh):
            row += cells[0][y * cw * 3:(y + 1) * cw * 3] + b'\xff\xff\xff' * 4 + cells[1][y * cw * 3:(y + 1) * cw * 3]
        stamp(row, cw * 2 + 4, 2, 2, label)
        sheet += row + b'\xff\xff\xff' * ((cw * 2 + 4) * 4)
    w = cw * 2 + 4
    write_png(path, w, len(sheet) // (w * 3), bytes(sheet))


# ---------------------------------------------------------------------------------------------
# Scenarios
# ---------------------------------------------------------------------------------------------
def scenarios(args):
    out, skipped = [], []
    common = {'TOTD_HIDDEN': '1', 'TOTD_MUTE': '1', 'TOTD_NO_TYPING_LOG': '1', 'TOTD_AUTOPLAY': '1',
              'TOTD_LANG': 'en', 'TOTD_MEMCARD': 'card.bin'}
    if not args.no_boot:
        out.append({'name': 'boot', 'card': None, 'quit_ms': 60000, 'shots': list(range(2000, 58001, 2000)),
                    'env': dict(common)})
    for ch in args.chapters:
        if ch not in CHAPTER_RIGHTS:
            skipped.append('ch%d: cannot be picked on the chapter screen (only 1-5)' % ch)
            continue
        if not args.card and ch > 1:
            skipped.append('ch%d: needs --card, a memory card with chapters finished (bring your own save)' % ch)
            continue
        if args.card and not os.path.isfile(args.card):
            skipped.append('ch%d: card %s not found' % (ch, args.card))
            continue
        quit_ms = int(args.minutes * 60000)
        env = dict(common)
        if args.card:
            # Enter through the notices and the opening film (the title shows at about 26 s); then Enter opens
            # the mode menu, Down + Enter picks Original mode (chapter screen from about 31 s, its countdown
            # runs until about 41 s), Right walks the chapters, Enter starts. Measured: this still lands on the
            # same chapter with all keys from 28 s on moved 1.8 s earlier or 2 s later.
            keys = ['%d:%s' % (t, ENTER) for t in range(2000, 24501, 1500)]
            keys += ['28000:' + ENTER, '28800:' + DOWN, '29600:' + ENTER]
            keys += ['%d:%s' % (33000 + 600 * i, RIGHT) for i in range(CHAPTER_RIGHTS[ch])] + ['37500:' + ENTER]
            env.update({'TOTD_AUTOPLAY_PRE': '0', 'TOTD_KEYS': ','.join(keys)})
        out.append({'name': 'ch%d' % ch, 'card': args.card or None, 'quit_ms': quit_ms,
                    'shots': sorted(set(list(range(5000, quit_ms - 1999, 5000)) +
                                        ([32000, 36500, 37000] if args.card and quit_ms > 40000 else []))), 'env': env,
                    'variant': 'menu path from a finished card' if args.card else 'fresh card, auto-typist only'})
    return out, skipped


_children = []
_children_lock = threading.Lock()


def run_scenario(sc, folder, run_root, exe, disc, extra_env):
    d = os.path.join(run_root, folder)
    shots_dir = os.path.join(d, 'build', 'shots')
    os.makedirs(shots_dir)
    if sc['card']:
        shutil.copyfile(sc['card'], os.path.join(d, 'card.bin'))     # the game writes to its card: always a copy
    env = dict(os.environ)
    for k in [k for k in env if k.startswith('TOTD_')]:
        del env[k]
    env.update(sc['env'])
    env['TOTD_SHOT_MS'] = ','.join(map(str, sc['shots']))
    env['TOTD_QUIT_MS'] = str(sc['quit_ms'])
    env.update(extra_env)
    log_path = os.path.join(d, 'log.txt')
    limit = sc['quit_ms'] / 1000.0 + 45
    t0 = time.time()
    timed_out = False
    with open(log_path, 'wb') as log:
        proc = subprocess.Popen([exe, disc], cwd=d, env=env, stdout=log, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL)
        with _children_lock:
            _children.append(proc)
        try:
            code = proc.wait(timeout=limit)
        except subprocess.TimeoutExpired:
            timed_out = True
            proc.kill()                                                # only ever our own child
            code = proc.wait()
    wall = time.time() - t0

    m = {'scenario': sc['name'], 'folder': folder, 'variant': sc.get('variant', ''), 'quit_ms': sc['quit_ms'],
         'shot_ms': sc['shots'], 'exit_code': code, 'timed_out': timed_out, 'wall_s': round(wall, 1),
         'extra_env': extra_env}
    words, first, fps, frames, kinds, vmu, ftimes = 0, None, None, 0, {}, [], []
    cut, last = 0, None              # boss sentences taken away before they could be typed
    with open(log_path, 'r', encoding='latin-1') as f:
        for line in f:
            if line.startswith('[AUTO]'):
                mm = re.match(r'\[AUTO\] (\d+) ms: word "(.*)" \(task (\w+)\)', line)
                if mm:
                    words += 1
                    if first is None:
                        first = int(mm.group(1))
                    now = (int(mm.group(1)), mm.group(2), mm.group(3))
                    # A boss keeps one task and shows a sentence at a time. A different
                    # sentence on it a moment later means the first was taken away.
                    if (last and ' ' in now[1] and ' ' in last[1] and now[2] == last[2] and now[1] != last[1]
                            and CUT_MIN_MS < now[0] - last[0] < CUT_MAX_MS):
                        cut += 1
                    last = now
                continue
            if line.startswith('[FRAME]'):
                mm = re.match(r'\[FRAME\] (\d+) rendered, ([\d.]+) fps', line)
                if mm:
                    frames, fps = int(mm.group(1)), float(mm.group(2))
                    if fps > 0:
                        ftimes.append((frames, frames / fps))      # the figure is frames / seconds since start
                continue
            if line.startswith('[VMU]'):
                vmu.append(line.strip()[:120])
            if ERR_RE.search(line):
                k = re.sub(r'0x[0-9A-Fa-f]+|\b[0-9A-Fa-f]{6,}\b|\d+', 'N', line.strip())[:100]
                kinds[k] = kinds.get(k, 0) + 1
    slow, slow_at = None, None
    for i in range(len(ftimes) - SLOW_WINDOW):
        (f0, s0), (f1, s1) = ftimes[i], ftimes[i + SLOW_WINDOW]
        if s1 > s0 and s0 >= 5 and (slow is None or (f1 - f0) / (s1 - s0) < slow):
            slow, slow_at = (f1 - f0) / (s1 - s0), s0
    m.update({'cut_short': cut, 'words': words, 'first_word_ms': first, 'fps': fps, 'frames': frames, 'error_kinds': kinds,
              'vmu': vmu[:20], 'slowest_fps': round(slow, 1) if slow else None,
              'slowest_at_s': round(slow_at) if slow else None})

    os.makedirs(os.path.join(d, 'thumbs'))
    os.makedirs(os.path.join(d, 'preview'))
    shots = []
    for t in sc['shots']:
        p = os.path.join(shots_dir, 's%06d.ppm' % t)
        if not os.path.isfile(p):
            continue
        try:
            w, h, rgb = read_ppm(p)
        except (OSError, ValueError):
            continue
        pw, ph, prev = preview_of(w, h, rgb)
        th = thumb_of(pw, ph, prev)
        write_pgm(os.path.join(d, 'thumbs', 's%07d.pgm' % t), TW, TH, th)
        write_png(os.path.join(d, 'preview', 's%07d.png' % t), pw, ph, prev)
        s = thumb_stats(th)
        s['t'] = t
        shots.append(s)
    m['shots'] = shots
    m['blank_frac'] = round(sum(1 for s in shots if s['blank']) / max(1, len(shots)), 4)
    with open(os.path.join(d, 'metrics.json'), 'w') as f:
        json.dump(m, f, indent=1)
    return m


def run_all(jobs_list, run_root, test_exe, disc, extra_env, jobs):
    """jobs_list: (scenario, folder name) pairs. Returns {folder: metrics}."""
    print('playing %d at a time: %s' % (jobs, ', '.join(f for _, f in jobs_list)))
    sys.stdout.flush()
    res = {}
    order = sorted(jobs_list, key=lambda j: -j[0]['quit_ms'])          # long ones first
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as ex:
        futs = [ex.submit(run_scenario, s, f, run_root, test_exe, disc, extra_env) for s, f in order]
        try:
            for fu in concurrent.futures.as_completed(futs):
                m = fu.result()
                res[m['folder']] = m
                print('  %-10s %4.0f s: %d words, %s fps (slowest stretch %s), exit %s' %
                      (m['folder'], m['wall_s'], m['words'], m['fps'], m['slowest_fps'], m['exit_code']))
                sys.stdout.flush()
        except KeyboardInterrupt:
            with _children_lock:
                for p in _children:
                    if p.poll() is None:
                        p.kill()
            raise
    return res


def prune(out_root, keep):
    """Full-size shots, previews, logs and exe copies are kept for the newest run only (older: thumbnails and counts)."""
    for d in sorted(glob.glob(os.path.join(out_root, 'run-*'))):
        if os.path.abspath(d) == os.path.abspath(keep) or not os.path.isdir(d):
            continue
        for sd in glob.glob(os.path.join(d, '*', 'build')) + glob.glob(os.path.join(d, '*', 'preview')):
            shutil.rmtree(sd, ignore_errors=True)
        for f in glob.glob(os.path.join(d, '*', 'log.txt')) + glob.glob(os.path.join(d, '*', 'card.bin')) + \
                glob.glob(os.path.join(d, 'totd-under-test.exe')):
            try:
                os.remove(f)
            except OSError:
                pass


# ---------------------------------------------------------------------------------------------
# Comparison
# ---------------------------------------------------------------------------------------------
def load_thumbs(d, metrics):
    out = {}
    for s in metrics['shots']:
        p = os.path.join(d, 'thumbs', 's%07d.pgm' % s['t'])
        if os.path.isfile(p):
            out[s['t']] = read_pgm(p)
    return out


def usable(m):
    """Problems that make a single run worthless whatever it is compared with."""
    out = []
    if m['timed_out']:
        out.append('did not quit by itself (stopped after %.0f s)' % m['wall_s'])
    elif m['exit_code'] != 0:
        out.append('exit code %s' % m['exit_code'])
    have = {s['t'] for s in m['shots']}
    missing = [t for t in m['shot_ms'] if t not in have]
    if missing:
        out.append('stopped early: %d of %d screenshots missing, first at %d ms' % (len(missing), len(m['shot_ms']), missing[0]))
    if m['fps'] is None or m['fps'] < FPS_MIN:
        out.append('frame rate %s fps, below %g' % (m['fps'], FPS_MIN))
    return out


def picture_diffs(bt, rt, det_end):
    """Per shot: (time, before first word?, mean difference, share moved); +-1 shot of slip allowed before the first word."""
    times, out = sorted(bt), []
    for i, t in enumerate(times):
        if t not in rt:
            continue
        if t < det_end:
            mad, big = min(thumb_diff(rt[t], bt[times[j]]) for j in (i - 1, i, i + 1) if 0 <= j < len(times))
            out.append((t, True, mad, big))
        else:
            out.append((t, False) + thumb_diff(rt[t], bt[t]))
    return out


def look_shift(bt, rt, times):
    times = [t for t in times if t in bt and t in rt]
    if not times:
        return None
    hb, hr = histogram([bt[t] for t in times]), histogram([rt[t] for t in times])
    return sum(abs(x - y) for x, y in zip(hb, hr)) / 2


def det_end_of(a, b):
    return min(x for x in (a['first_word_ms'], b['first_word_ms'], a['quit_ms']) if x is not None) - DET_GUARD_MS


def make_baseline(a, b, a_dir, b_dir):
    """Joins two recordings: a is kept, b tells which shots repeat. Returns (metrics, problems)."""
    bad = ['first recording: ' + x for x in usable(a)] + ['second recording: ' + x for x in usable(b)]
    for m in (a, b):
        if m['words'] == 0:
            bad.append('no word was typed')
    fa, fb = a['first_word_ms'], b['first_word_ms']
    if fa is not None and fb is not None and abs(fa - fb) > FIRST_WORD_TOL_MS:
        bad.append('the two recordings disagree (first word at %d and %d ms); busy machine?' % (fa, fb))
    if bad:
        return None, bad
    at, bt = load_thumbs(a_dir, a), load_thumbs(b_dir, b)
    diffs = {t: (det, mad, big) for t, det, mad, big in picture_diffs(at, bt, det_end_of(a, b))}
    for s in a['shots']:
        det, mad, big = diffs.get(s['t'], (False, 255.0, 1.0))
        s['noise'] = round(mad, 2)
        s['stable'] = bool(det and mad <= DET_MAD / 2 and big <= DET_BIG / 2)
    game = [t for t, (det, _, _) in diffs.items() if not det]
    kinds = dict(b['error_kinds'])
    kinds.update(a['error_kinds'])
    a['error_kinds'] = kinds
    a['pair'] = {'words': [a['words'], b['words']], 'first_word_ms': [fa, fb], 'fps': [a['fps'], b['fps']],
                 'slowest_fps': [a['slowest_fps'], b['slowest_fps']], 'blank_frac': [a['blank_frac'], b['blank_frac']],
                 'look': look_shift(at, bt, game),
                 'similarity': 100.0 * (1 - sum(diffs[t][1] for t in game) / len(game) / 255.0) if game else None,
                 'stable_shots': sum(1 for s in a['shots'] if s['stable']),
                 'unstable_before_first_word': [s['t'] for s in a['shots'] if diffs.get(s['t'], (False,))[0] and not s['stable']]}
    return a, []


def compare(base, run, base_dir, run_dir, verbose=False):
    fails, warns, notes = list(usable(run)), [], []
    pair = base['pair']
    if base.get('variant') != run.get('variant'):
        fails.append('baseline was recorded differently (%s); record again or pass the same --card' % base.get('variant'))
    if base['shot_ms'] != run['shot_ms']:
        warns.append('shot times differ from the baseline (other --minutes?); comparing the common ones')

    slow_ref = min([x for x in pair['slowest_fps'] if x] or [0])
    if run['slowest_fps'] and run['slowest_fps'] < slow_ref * SLOW_FRAC:
        fails.append('ran slow: %.0f fps for 10 s around %s s (baseline never below %.0f); busy machine or a speed problem' %
                     (run['slowest_fps'], run['slowest_at_s'], slow_ref))
    words_ref = min(pair['words'])
    need = words_ref * WORDS_FRAC - WORDS_ABS
    if run['words'] < need:
        fails.append('%d words typed, baseline %s (needs %d)' %
                     (run['words'], ' and '.join(map(str, pair['words'])), max(0, int(need + 0.999))))
    if base.get('cut_short') is not None and run['cut_short'] > base['cut_short'] + CUT_ALLOWED:
        fails.append('%d boss sentences were taken away within %d s of appearing, baseline %d (a boss that hits although the sentence was typed?)' %
                     (run['cut_short'], CUT_MAX_MS // 1000, base['cut_short']))
    bf, rf = base['first_word_ms'], run['first_word_ms']
    if bf is not None and rf is None:
        fails.append('no word ever appeared (baseline: first word at %d ms)' % bf)
    elif bf is not None and abs(rf - bf) > FIRST_WORD_TOL_MS:
        fails.append('first word at %d ms, baseline %d ms (other chapter, a missed menu key or a slow start)' % (rf, bf))
    new = sorted(k for k in run['error_kinds'] if k not in base['error_kinds'])
    for k in new[:5]:
        fails.append('new kind of log line (%dx): %s' % (run['error_kinds'][k], k))
    if len(new) > 5:
        fails.append('... and %d more new kinds of log line' % (len(new) - 5))
    blank_ref = max(pair['blank_frac'])
    if run['blank_frac'] > blank_ref + BLANK_MARGIN:
        fails.append('%.0f %% blank frames, baseline %.0f %%' % (run['blank_frac'] * 100, blank_ref * 100))

    bt, rt = load_thumbs(base_dir, base), load_thumbs(run_dir, run)
    stable = {s['t'] for s in base['shots'] if s.get('stable')}
    differing, det_n, det_max, game = [], 0, 0.0, []
    for t, det, mad, big in picture_diffs(bt, rt, det_end_of(base, run)):
        if det and t in stable:
            det_n += 1
            det_max = max(det_max, mad)
            bad = mad > DET_MAD or big > DET_BIG
            if bad:
                differing.append((t, mad, big))
            if verbose:
                notes.append('%7d ms  same-picture  diff %5.2f  moved %4.1f %%%s' % (t, mad, big * 100, '  DIFFERS' if bad else ''))
        else:
            if not det:
                game.append((t, mad))
            if verbose:
                notes.append('%7d ms  %s diff %5.2f' % (t, 'gameplay     ' if not det else 'not repeatable', mad))
    if len(differing) > DET_ALLOWED:
        fails.append('%d of %d same-picture shots differ: %s' %
                     (len(differing), det_n, ', '.join('%d ms (%.1f)' % (t, m) for t, m, _ in differing[:12])))
    elif differing:
        warns.append('same-picture shots that differ, within the %d tolerated: %s' %
                     (DET_ALLOWED, ', '.join('%d ms (%.1f)' % (t, m) for t, m, _ in differing)))
    sim = 100.0 * (1 - sum(m for _, m in game) / len(game) / 255.0) if game else None
    look = look_shift(bt, rt, [t for t, _ in game])
    if look is not None and look > (pair.get('look') or 0) + LOOK_WARN:
        warns.append('gameplay looks different overall: brightness spread moved by %.0f %% (the two recordings: %.0f %%); a hint only' %
                     (look * 100, (pair.get('look') or 0) * 100))
    return {'fails': fails, 'warns': warns, 'notes': notes, 'differing': differing, 'det_n': det_n,
            'det_max': det_max, 'similarity': sim, 'look': look,
            'worst_game': sorted(game, key=lambda x: -x[1])[:4]}


def sha1(path):
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for blk in iter(lambda: f.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()[:12]


def load_base(base_root, name):
    try:
        b = json.load(open(os.path.join(base_root, name, 'metrics.json')))
        return b if 'pair' in b else None
    except (OSError, ValueError):
        return None


def print_table(rows):
    def pair(a, b, fmt='%s'):
        return (fmt % a if a is not None else '-') + ' / ' + (fmt % b if b is not None else '-')
    head = '%-6s %-6s %-11s %-13s %-9s %-17s %-8s %-14s %-9s %s'
    print()
    print(head % ('scen.', 'result', 'words', 'fps', 'slowest', 'first word ms', 'blank %', 'same-picture', 'gameplay', 'exit'))
    print(head % ('', '', 'run / base', 'run / base', '10 s', 'run / base', 'run/base', 'differ (max)', 'similar', ''))
    for name, status, run, base, c, first in rows:
        if base is None:
            print('%-6s %s: no baseline for this scenario; run "record" with the same --chapters / --card' % (name, status))
            continue
        print(head % (
            name, status, pair(run['words'], base['words']), pair(run['fps'], base['fps']), run['slowest_fps'],
            pair(run['first_word_ms'], base['first_word_ms']),
            '%.0f/%.0f' % (run['blank_frac'] * 100, base['blank_frac'] * 100),
            '%d of %d (%.1f)' % (len(c['differing']), c['det_n'], c['det_max']),
            '%.1f %%' % c['similarity'] if c['similarity'] is not None else '-',
            'hung' if run['timed_out'] else run['exit_code']))
    for name, status, run, base, c, first in rows:
        if not c:
            continue
        if first:
            print('  %s first try failed and was played again: %s' % (name, '; '.join(first['fails'])))
        for f in c['fails']:
            print('  %s FAIL: %s' % (name, f))
        for w in c['warns']:
            print('  %s note: %s' % (name, w))
        for n in c['notes']:
            print('  %s %s' % (name, n))


def check(args, scs, run_root, base_root, play):
    """play(list of (scenario, folder)) -> {folder: metrics}, or None when an old run is looked at again."""
    bases = {sc['name']: load_base(base_root, sc['name']) for sc in scs}
    res = play([(sc, sc['name']) for sc in scs])
    comp = {}
    for sc in scs:
        n = sc['name']
        if bases[n]:
            comp[n] = compare(bases[n], res[n], os.path.join(base_root, n), os.path.join(run_root, n), args.verbose)
    first, folder = {}, {sc['name']: sc['name'] for sc in scs}
    again = [sc for sc in scs if sc['name'] in comp and comp[sc['name']]['fails']]
    if again and args.retries > 0 and not args.reuse:
        print('failed on the first try: %s; playing once more' % ', '.join(s['name'] for s in again))
        res2 = play([(sc, sc['name'] + '.retry') for sc in again])
        for sc in again:
            n = sc['name']
            first[n] = comp[n]
            folder[n] = n + '.retry'
            res[n] = res2[n + '.retry']
            comp[n] = compare(bases[n], res[n], os.path.join(base_root, n), os.path.join(run_root, folder[n]), args.verbose)
    rows, sheet, any_fail = [], [], False
    for sc in scs:
        n = sc['name']
        if not bases[n]:
            rows.append((n, 'NO BASELINE', res[n], None, None, None))
            any_fail = True
            continue
        c = comp[n]
        any_fail |= bool(c['fails'])
        rows.append((n, 'FAIL' if c['fails'] else ('pass*' if n in first else 'pass'), res[n], bases[n], c, first.get(n)))
        if c['fails']:
            for t in [t for t, _, _ in c['differing']][:8] or [t for t, _ in c['worst_game']]:
                full = os.path.join(run_root, folder[n], 'build', 'shots', 's%06d.ppm' % t)
                sheet.append((n, t, os.path.join(base_root, n, 'preview', 's%07d.png' % t),
                              full if os.path.isfile(full) else os.path.join(run_root, folder[n], 'preview', 's%07d.png' % t)))
    print_table(rows)
    if first and not any_fail:
        print('\n* passed on the second try. Scripted keys go by the clock, so this usually means the machine was busy.')
    if sheet:
        p = os.path.join(run_root, 'differences.png')
        contact_sheet(p, [('%d' % (t // 1000), b, r) for _, t, b, r in sheet])
        print('\ncontact sheet (left baseline, right this run; the number is the time in seconds):\n  ' + p)
        print('  rows: ' + ', '.join('%s %d s' % (n, t // 1000) for n, t, _, _ in sheet))
    print('\n' + ('FAIL' if any_fail else 'PASS') + '  (run folder: %s)' % run_root)
    return 1 if any_fail else 0


def record(args, scs, run_root, base_root, play):
    todo, bad = list(scs), {}
    for attempt in range(1 + max(0, args.retries)):
        tag = '' if attempt == 0 else '.try%d' % (attempt + 1)
        res = play([(sc, sc['name'] + tag + s) for sc in todo for s in ('.a', '.b')])
        left = []
        for sc in todo:
            n = sc['name']
            da, db = os.path.join(run_root, n + tag + '.a'), os.path.join(run_root, n + tag + '.b')
            m, problems = make_baseline(res[n + tag + '.a'], res[n + tag + '.b'], da, db)
            if problems:
                print('  %s: not usable as a baseline: %s' % (n, '; '.join(problems)))
                bad[n] = problems
                left.append(sc)
                continue
            bad.pop(n, None)
            dst = os.path.join(base_root, n)
            shutil.rmtree(dst, ignore_errors=True)
            os.makedirs(dst)
            shutil.copytree(os.path.join(da, 'thumbs'), os.path.join(dst, 'thumbs'))
            shutil.copytree(os.path.join(da, 'preview'), os.path.join(dst, 'preview'))
            m['exe_sha1'] = sha1(args.exe)
            m['recorded'] = time.strftime('%Y-%m-%d %H:%M:%S')
            with open(os.path.join(dst, 'metrics.json'), 'w') as f:
                json.dump(m, f, indent=1)
            p = m['pair']
            print('  %s: baseline stored. words %s, first word %s ms, fps %s, slowest 10 s %s, blank %s, '
                  '%d same-picture shots (not repeatable before the first word: %s), gameplay similarity of the two %s' %
                  (n, p['words'], p['first_word_ms'], p['fps'], p['slowest_fps'],
                   ['%.0f %%' % (x * 100) for x in p['blank_frac']], p['stable_shots'],
                   p['unstable_before_first_word'] or 'none',
                   '%.1f %%' % p['similarity'] if p['similarity'] is not None else '-'))
        todo = left
        if not todo:
            break
        if attempt < args.retries:
            print('recording again: ' + ', '.join(s['name'] for s in todo))
    rows = []
    for d in sorted(glob.glob(os.path.join(base_root, 'ch[0-9]'))):
        m = load_base(base_root, os.path.basename(d))
        if m and 37000 in m['shot_ms'] and m['first_word_ms']:
            later = [t for t in m['shot_ms'] if t >= m['first_word_ms'] + 5000]
            rows.append((os.path.basename(d)[2:], os.path.join(d, 'preview', 's0037000.png'),
                         os.path.join(d, 'preview', 's%07d.png' % later[0]) if later else None))
    if rows:
        sheet = os.path.join(base_root, 'chapters.png')
        contact_sheet(sheet, rows)
        print('look once at %s: each row must show the chapter its number says (chapter screen, then play)' % sheet)
    print('baseline in %s' % base_root)
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description='Record and check regression runs of the game (see the top of this file).')
    ap.add_argument('mode', choices=['record', 'check'])
    ap.add_argument('--exe', default=os.path.join(ROOT, 'bin', 'totd.exe'), help='game to test (copied before it is run)')
    ap.add_argument('--disc', default=os.path.join(ROOT, 'disc'), help='disc folder')
    ap.add_argument('--card', default=os.environ.get('TOTD_REGRESS_CARD'),
                    help='memory card image with chapters finished; needed for chapters above 1 (never modified)')
    ap.add_argument('--chapters', default='1,3,5', help='chapters to play, 1-5 (default 1,3,5; "" for none)')
    ap.add_argument('--minutes', type=float, default=5.0, help='length of each chapter run (default 5)')
    ap.add_argument('--jobs', type=int, default=3, help='copies of the game played at the same time (default 3)')
    ap.add_argument('--env', action='append', default=[], metavar='NAME=VALUE',
                    help='extra environment for the game, e.g. --env TOTD_NOFOG=1 (repeatable)')
    ap.add_argument('--retries', type=int, default=1, help='play a failing scenario again this many times (default 1)')
    ap.add_argument('--no-boot', action='store_true', help='leave out the boot and menus scenario')
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'regress'), help='work folder (default build/regress)')
    ap.add_argument('--reuse', metavar='RUN_FOLDER', help='check: compare an earlier run again instead of playing')
    ap.add_argument('--verbose', action='store_true', help='list every shot with its difference')
    args = ap.parse_args()
    try:
        args.chapters = [int(x) for x in args.chapters.replace(' ', '').split(',') if x]
    except ValueError:
        ap.error('--chapters wants numbers, e.g. 1,3,5')
    extra = {}
    for e in args.env:
        if '=' not in e:
            ap.error('--env wants NAME=VALUE')
        k, v = e.split('=', 1)
        extra[k] = v
    if not args.reuse:
        for p, what in ((args.exe, '--exe'), (os.path.join(args.disc, '1ST_READ.BIN'), '--disc')):
            if not os.path.exists(p):
                sys.exit('%s: %s not found' % (what, p))
    if args.card:
        args.card = os.path.abspath(args.card)

    scs, skipped = scenarios(args)
    for s in skipped:
        print('skipped ' + s)
    if not scs:
        sys.exit('nothing to run')
    base_root = os.path.join(args.out, 'baseline')
    t0 = time.time()
    if args.reuse:
        if args.mode != 'check':
            ap.error('--reuse goes with check')
        run_root = os.path.abspath(args.reuse)

        def play(jobs_list):
            return {f: json.load(open(os.path.join(run_root, f, 'metrics.json'))) for _, f in jobs_list}
    else:
        run_root = os.path.join(args.out, 'run-' + time.strftime('%Y%m%d-%H%M%S') + ('-record' if args.mode == 'record' else ''))
        os.makedirs(run_root)
        test_exe = os.path.join(run_root, 'totd-under-test.exe')   # a copy: a rebuild during the run cannot interfere
        shutil.copyfile(args.exe, test_exe)
        prune(args.out, run_root)
        if extra:
            print('extra environment: ' + ' '.join('%s=%s' % kv for kv in sorted(extra.items())))

        def play(jobs_list):
            return run_all(jobs_list, run_root, test_exe, os.path.abspath(args.disc), extra, args.jobs)
    code = (record if args.mode == 'record' else check)(args, scs, run_root, base_root, play)
    print('%.0f s' % (time.time() - t0))
    return code


if __name__ == '__main__':
    sys.exit(main())
