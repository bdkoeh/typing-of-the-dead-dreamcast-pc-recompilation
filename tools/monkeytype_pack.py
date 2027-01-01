#!/usr/bin/env python3
"""Make a word pack for the game from a Monkeytype word list, or from any
word list of your own.

    python tools/monkeytype_pack.py english_1k        download that list
    python tools/monkeytype_pack.py --list [filter]   show the lists there are
    python tools/monkeytype_pack.py my_words.txt      a file of your own
                                                      (one word a line, or a
                                                      Monkeytype-style .json)

It writes lang/mt_<name>/words.txt; choose it with F1 in the game or with
"language = mt_<name>" in save/settings.ini.

The game keeps 20 dictionaries, one per range of difficulty, from two-letter
words up to whole sentences. A word list only reaches the first few, so the
harder ones are filled the way a Monkeytype test is: with runs of words from
the list ("point school move general").

Monkeytype's lists are part of Monkeytype (github.com/monkeytypegame/monkeytype,
GPL-3.0). They are downloaded to your own machine and are not part of this
repository; packs made from them (lang/mt_*) are ignored by git.
"""
import argparse
import json
import os
import random
import re
import sys
import unicodedata
import urllib.request

RAW = "https://raw.githubusercontent.com/monkeytypegame/monkeytype/master/frontend/static/languages/%s.json"
API = "https://api.github.com/repos/monkeytypegame/monkeytype/contents/frontend/static/languages"
AGENT = {"User-Agent": "totd-word-pack-tool"}

# What src/wordpack.c can show and type. Keep the three tables in step with it.
PUNCT = "?!% '$#@.,-\"&/():*"
ACCENTS = {  # characters the port takes: shown with their accent, typed as the plain letter
    0xE0, 0xE2, 0xE4, 0xE7, 0xE8, 0xE9, 0xEA, 0xEB, 0xEE, 0xEF, 0xF4, 0xF6, 0xF9, 0xFB, 0xFC, 0xFF,
    0xC0, 0xC2, 0xC7, 0xC8, 0xC9, 0xCA, 0xCB, 0xCE, 0xCF, 0xD4, 0xD9, 0xDB, 0x153, 0x152, 0xE6, 0xC6,
    0x2019, 0xAB, 0xBB, 0xA0, 0x202F, 0x2026, 0x2013, 0x2014,
    0xE1, 0xE3, 0xED, 0xEC, 0xF3, 0xF2, 0xF5, 0xFA, 0xF1, 0xFD, 0xDF,
    0xC1, 0xC3, 0xC4, 0xCD, 0xCC, 0xD3, 0xD2, 0xD5, 0xD6, 0xDA, 0xDC, 0xD1, 0xBF, 0xA1,
    0x2018, 0x201C, 0x201D, 0x201E,
}
LETTER = [3, 4, 5, 4, 4, 4, 4, 3, 4, 4, 4, 4, 5, 5, 4, 6, 6, 4, 3, 3, 4, 5, 4, 5, 4, 5]
DIGIT = [10, 9, 10, 10, 11, 12, 12, 11, 11, 10]
OTHER = {" ": 2, "'": 8, ".": 10, ",": 10, "/": 10, "-": 11, "?": 12, "!": 12, "(": 12, ")": 12,
         ":": 12, '"': 12, "&": 13, "@": 13}
# The difficulty ranges of the disc's dictionaries, cut into bands to fill evenly.
BANDS = [(0, 19)] + [(lo, lo + 9) for lo in range(20, 190, 10)] + [(190, 200)]
MAX_KEYS = 90                      # the game takes 95
FOLD = {"ø": "o", "Ø": "O", "ł": "l", "Ł": "L", "đ": "d", "Đ": "D", "ı": "i", "þ": "th", "Þ": "Th", "ð": "d"}


def plain(word, extra):
    """The word as the game can take it, or None. Letters the game does not know
    are written as their plain letter here, since it would refuse the line."""
    for a, b in extra:
        if len(a) == 1 and ord(a) in ACCENTS:
            continue                    # the game shows these with their accent
        word = word.replace(a, b)
    out = []
    for ch in unicodedata.normalize("NFC", word.strip()):
        cp = ord(ch)
        if cp < 0x80:
            if not (ch.isalnum() or ch in PUNCT):
                return None
            out.append(ch)
        elif cp in ACCENTS:
            out.append(ch)
        elif ch in FOLD:
            out.append(FOLD[ch])
        else:
            base = "".join(c for c in unicodedata.normalize("NFD", ch) if not unicodedata.combining(c))
            if not base or any(ord(c) >= 0x80 or not c.isalpha() for c in base):
                return None
            out.append(base)
    s = re.sub(" +", " ", "".join(out)).strip()
    if not s or s[0] in "#@=":      # these start a comment, a section or a difficulty in words.txt
        return None
    return s


def keys_of(s):
    """Roughly the keys the game will want: accents as their plain letters."""
    out = []
    for ch in s:
        if ord(ch) < 0x80:
            out.append(ch)
        elif ch in "\u00bf\u00a1":
            pass
        elif ch in "\u0153\u0152\u00e6\u00c6\u00df":
            out.append("xx")
        elif ch == "\u2026":
            out.append("...")
        else:
            base = "".join(c for c in unicodedata.normalize("NFD", ch) if ord(c) < 0x80)
            out.append(base or "'")
    return "".join(out)


def cost(s):
    n = 0
    for c in keys_of(s):
        if c.isalpha():
            n += LETTER[ord(c.lower()) - 97]
        elif c.isdigit():
            n += DIGIT[int(c)]
        else:
            n += OTHER.get(c, 14)
    return n


def fetch(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=AGENT), timeout=60) as r:
        return r.read()


def load(source):
    """-> (name, words, extra accent rules, where it came from)"""
    if os.path.exists(source):
        raw = open(source, "rb").read().decode("utf-8-sig")
        name = os.path.splitext(os.path.basename(source))[0]
        where = os.path.basename(source)
    else:
        if not re.fullmatch(r"[A-Za-z0-9_]+", source):
            sys.exit("%s: no such file, and not the name of a Monkeytype list" % source)
        try:
            raw = fetch(RAW % source).decode("utf-8")
        except Exception as e:
            sys.exit("Could not download the Monkeytype list '%s' (%s).\n"
                     "See the names with: python tools/monkeytype_pack.py --list" % (source, e))
        name, where = source, RAW % source
    if raw.lstrip().startswith("{"):
        d = json.loads(raw)
        words = d.get("words") or []
        extra = [(a, b) for a, b in d.get("additionalAccents", []) if isinstance(a, str) and isinstance(b, str)]
        extra += [(a.upper(), b.capitalize()) for a, b in extra if a.upper() != a]
    else:
        words = [l for l in raw.splitlines() if l.strip() and not l.lstrip().startswith("#")]
        extra = []
    return name, [w for w in words if isinstance(w, str)], extra, where


def build(words, per_band, seed, capital):
    rng = random.Random(seed)
    by_band = [[] for _ in BANDS]
    seen = set()
    pool = []
    for w in words:
        if capital:
            w = w[:1].upper() + w[1:]
        if w in seen or len(keys_of(w)) > MAX_KEYS:
            continue
        seen.add(w)
        pool.append(w)
        c = cost(w)
        for i, (lo, hi) in enumerate(BANDS):
            if lo <= c <= hi:
                by_band[i].append(w)
    for i, (lo, hi) in enumerate(BANDS):
        have = by_band[i]
        if len(have) > per_band:               # the list's own order first: many are by frequency
            by_band[i] = have = have[:per_band]
        tries = 0
        while len(have) < per_band and len(pool) >= 4 and tries < per_band * 200:
            tries += 1
            run, c = [], 0
            while c < lo and len(run) < 24:
                w = rng.choice(pool)
                if run and w == run[-1]:
                    continue
                run.append(w.lower() if capital and run else w)
                c = cost(" ".join(run))
            s = " ".join(run)
            if len(run) > 1 and lo <= c <= hi and len(keys_of(s)) <= MAX_KEYS and s not in seen:
                seen.add(s)
                have.append(s)
    return by_band


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", nargs="?", help="name of a Monkeytype list (english_1k) or a file of your own")
    ap.add_argument("--list", action="store_true", help="show the Monkeytype lists; the other word narrows it")
    ap.add_argument("--name", help="name of the pack folder under lang (default mt_<list>)")
    ap.add_argument("--per-band", type=int, default=150, help="entries per step of difficulty (default 150)")
    ap.add_argument("--seed", type=int, default=1, help="a different number gives different word runs")
    ap.add_argument("--capital", action="store_true", help="start each entry with a capital letter")
    ap.add_argument("--out", default="lang", help="folder the pack folder goes in (default lang)")
    a = ap.parse_args()

    if a.list:
        try:
            names = sorted(e["name"][:-5] for e in json.loads(fetch(API)) if e["name"].endswith(".json"))
        except Exception as e:
            sys.exit("Could not read the list of Monkeytype lists (%s)." % e)
        names = [n for n in names if not a.source or a.source.lower() in n.lower()]
        print("\n".join(names) if names else "no list matches '%s'" % a.source)
        return
    if not a.source:
        ap.error("give the name of a list, or --list")

    name, words, extra, where = load(a.source)
    good, bad = [], 0
    for w in words:
        p = plain(w, extra)
        if p is None:
            bad += 1
        else:
            good.append(p)
    if len(set(good)) < 20:
        sys.exit("%s: only %d of %d entries can be shown with the game's font (it has the Latin\n"
                 "alphabet, digits and ? ! %% ' $ # @ . , - \" & / ( ) : *), too few to make a pack."
                 % (name, len(set(good)), len(words)))

    pack = a.name or "mt_" + re.sub(r"[^A-Za-z0-9_-]", "_", name)
    pack = pack[:31]                                  # the F1 menu shows 31 letters
    bands = build(good, max(8, a.per_band), a.seed, a.capital)
    folder = os.path.join(a.out, pack)
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, "words.txt")
    total = sum(len(b) for b in bands)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Typing of the Dead word pack '%s', made by tools/monkeytype_pack.py\n" % pack)
        f.write("# from: %s\n" % where)
        if where.startswith("http"):
            f.write("# The words are Monkeytype's (github.com/monkeytypegame/monkeytype, GPL-3.0).\n")
        f.write("# Longer entries are runs of words from the list, as in a Monkeytype test.\n")
        f.write("@words\n")
        for b in bands:
            f.write("\n".join(b) + ("\n" if b else ""))

    print("%s: %d words read, %d left out (letters the game's font does not have)" % (name, len(words), bad))
    thin = [("%d-%d" % BANDS[i]) for i, b in enumerate(bands) if len(b) < 8]
    print("wrote %s: %d entries over %d steps of difficulty" % (path, total, len(BANDS)))
    if thin:
        print("too few entries for difficulty %s: the game keeps the disc's English there" % ", ".join(thin))
    print('To play it: press F1 in the game and pick "%s", or set "language = %s" in save\\settings.ini.' % (pack, pack))
    print("The new words load the next time the game starts.")


if __name__ == "__main__":
    main()
