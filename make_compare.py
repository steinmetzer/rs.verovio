#!/usr/bin/env python3
"""Generates rs.notation.compare.maxpat: one 32-bar score message sent to rs.belle and rs.verovio,
with the time each needs. make_compare.py [text file]: also writes the message as plain text."""
import json, random, sys

TEMPLATE = "/Users/fauvel/Documents/Max 9/Templates/rs-max9_template1.maxpat"
OUT = "/Users/fauvel/Documents/Max 9/Packages/rs.externals/patchers/rs.notation.compare.maxpat"
R = random.Random(32)
SHARP = "C C# D D# E F F# G G# A A# B".split()
FLAT = "C Db D Eb E F Gb G Ab A Bb B".split()
RANGE = [(65, 93), (58, 84), (50, 76), (36, 60)]
BARS = 32
out = ["newscore 4", "clef 3 alto", "clef 4 bass", "time 4 4"]

def name(k, up=True):
    return (SHARP if up else FLAT)[k % 12] + str(k // 12 - 1)

class Part:
    def __init__(s, n):
        s.n, s.k, s.d = n, sum(RANGE[n]) // 2, 1
    def step(s, sizes):
        lo, hi = RANGE[s.n]
        i = R.choice(sizes)
        if R.random() < 0.15: s.d = -s.d
        if not lo <= s.k + s.d * i <= hi: s.d = -s.d
        s.k += s.d * i
        return name(s.k, s.d > 0)
    def chord(s):
        s.step([3, 5, 7])
        ks = [s.k]
        for i in R.choice([(6, 5), (8, 3), (11,), (4, 7), (10, 4), (5, 6)]): ks.append(ks[-1] + i)
        names = [name(k) for k in ks]
        if len({(a[0], a[-1]) for a in names}) < len(names): names = names[:2]
        return " ".join(names)
    def note(s, dur, pitch, marks=""):
        out.append(f"note {s.n + 1} {dur} {pitch} {marks}".strip())
    def rest(s, dur):
        out.append(f"rest {s.n + 1} {dur}")
    def run(s, dur, count, mark=""):
        for i in range(count):
            m = "(" if i == 0 else ")" if i == count - 1 else ""
            s.note(dur, s.step([1, 1, 2, 3]), f"{m} {mark if i == 0 else ''}".strip())

# Each cell fills a number of quarters.
def held(p, dyn):    p.note("1/2", p.step([6, 11, 5]), dyn)
def tied(p, dyn):
    k = p.step([5, 6, 8]); p.note("1/4", k, f"tie {dyn}".strip()); p.note("1/8", k); p.note("1/8", p.step([1, 2]), "staccato")
def quarter(p, dyn): p.note("1/4", p.step([5, 6, 11]), f"tenuto {dyn}".strip())
def rest(p, dyn):    p.rest("1/4")
def trip(p, dyn):    p.rest("1/12"); p.note("1/12", p.step([6, 8]), f"staccato {dyn}".strip()); p.note("1/12", p.step([1, 2, 11]), "accent")
def quint(p, dyn):   p.run("1/20", 5, dyn)
def sext(p, dyn):    p.run("1/24", 6, dyn)
def sept(p, dyn):    p.run("1/28", 7, dyn)
def fast(p, dyn):    p.run("1/32", 8, dyn)
def dotted(p, dyn):  p.note("1/8.", p.step([6, 11]), f"accent {dyn}".strip()); p.note("1/16", p.step([1, 2]), "staccato")
def chord(p, dyn):   p.note("1/4", p.chord(), f"marcato {dyn}".strip())
def synco(p, dyn):
    c = p.chord(); p.note("1/8.", p.step([5, 6]), dyn); p.note("1/16", c, "accent tie"); p.note("1/8", c); p.rest("1/16"); p.note("1/16", p.chord(), "staccato")
LEN = {held: 2, tied: 2, synco: 2}

# bars, cells and dynamics of the four sections
SECTIONS = [
    (8,  [held, held, tied, quarter, rest, rest, quint, trip], ["pp", "p", "ppp"], "lontano"),
    (16, [quint, sept, trip, dotted, tied, held, rest, rest],  ["p", "mp", "mf"], "inquieto"),
    (24, [chord, synco, synco, dotted, held, rest, rest, trip],     ["f", "sfz", "ff"], "marcato e secco"),
    (30, [fast, sext, sept, chord, synco, held, tied, rest],      ["ff", "fff", "sfz"], "feroce"),
]
parts = [Part(n) for n in range(4)]
start = 0
for end, cells, dyns, word in SECTIONS:
    for bar in range(start, end):
        for p in parts:
            if bar < p.n:                       # staggered entries: one more part per bar
                p.rest("1/1"); continue
            q, first = 0, len(out)
            while q < 4:
                c = R.choice([c for c in cells if q + LEN.get(c, 1) <= 4])
                c(p, R.choice(dyns) if q == 0 and bar % 2 == p.n % 2 else "")
                q += LEN.get(c, 1)
            if bar == start and p.n == 0:
                out.insert(first + 1, f"text 1 above {word}")
    start = end
# two bars dying away on one held sonority
for p, c in zip(parts, ["F#5 C6", "D5 G#5", "Eb4 A4", "E2 B2 Bb3"]):
    p.note("1/1", c, "fff tie"); p.note("1/1", c, "ppp")
out.append("text 1 above morendo")
MESSAGE = ", ".join(out)
if len(sys.argv) > 1:
    open(sys.argv[1], "w").write(MESSAGE)

d = json.load(open(TEMPLATE))
p = d["patcher"]
p["rect"] = [60.0, 80.0, 1400.0, 1090.0]
boxes, lines = [], []
def box(id, maxclass, rect, ins=1, outs=1, types=None, **kw):
    b = {"id": id, "maxclass": maxclass, "patching_rect": rect, "numinlets": ins, "numoutlets": outs}
    if outs: b["outlettype"] = types or [""] * outs
    b.update(kw)
    boxes.append({"box": b})
def line(src, dst, outlet=0, inlet=0):
    lines.append({"patchline": {"source": [src, outlet], "destination": [dst, inlet]}})

box("title", "comment", [30, 15, 500, 30], 1, 0, text="rs.belle / rs.verovio: same 32 bars", fontsize=20.0)
box("sub", "comment", [30, 50, 900, 34], 1, 0, text="Click a button to send the score below and time it. "
    "The time runs from the click to the \"pages\" message: building, engraving and the 30 ms wait after the "
    "last message, not the drawing on screen.")
# scale 1 and 1000 pixels: narrower, rs.belle cannot fit the densest bars and puts everything on one line
for id, y, text in [("b", 95, "rs.belle"), ("v", 595, "rs.verovio")]:
    box(id + "c", "comment", [30, y, 120, 20], 1, 0, text=text)
    box(id + "btn", "button", [30, y + 30, 30, 30], 1, 1, ["bang"], parameter_enable=0)
    box(id + "t", "newobj", [30, y + 80, 60, 22], 1, 2, ["bang", "bang"], text="t b b")
    box(id + "msg", "message", [30, y + 125, 300, 60], 2, 1, text=MESSAGE)
    box(id + "obj", text, [360, y, 1000, 470], 1, 1, scale=1.0)
    box(id + "r", "newobj", [30, y + 260, 90, 22], 2, 2, text="route pages")
    box(id + "tb", "newobj", [30, y + 300, 40, 22], 1, 1, ["bang"], text="t b")
    box(id + "tm", "newobj", [30, y + 340, 50, 22], 2, 2, ["float", ""], text="timer")
    box(id + "f", "flonum", [30, y + 385, 80, 22], 1, 2, ["", "bang"], format=6, parameter_enable=0)
    box(id + "ms", "comment", [120, y + 385, 60, 20], 1, 0, text="ms")
    line(id + "btn", id + "t")
    line(id + "t", id + "msg")
    line(id + "t", id + "tm", 1, 0)
    line(id + "msg", id + "obj")
    line(id + "obj", id + "r")
    line(id + "r", id + "tb")
    line(id + "tb", id + "tm", 0, 1)
    line(id + "tm", id + "f")
p["boxes"], p["lines"] = boxes, lines
json.dump(d, open(OUT, "w"), indent=1)
print(len(out), "messages", len(MESSAGE), "characters", sum(o.startswith("note") for o in out), "note messages")
