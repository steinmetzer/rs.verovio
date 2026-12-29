#!/usr/bin/env python3
"""Generates rs.verovio.noteentry.maxpat: a step-entry abstraction that formats
rs.verovio note / rest messages. Based on the user's rs-max9 template."""
import json

TEMPLATE = "/Users/fauvel/Documents/Max 9/Templates/rs-max9_template1.maxpat"
OUT = "/Users/fauvel/Documents/Max 9/Packages/rs.externals/patchers/rs.verovio.noteentry.maxpat"

d = json.load(open(TEMPLATE))
p = d["patcher"]
p["rect"] = [100.0, 100.0, 920.0, 720.0]
boxes, lines = [], []


def box(id, maxclass, rect, **kw):
    b = {"id": id, "maxclass": maxclass, "patching_rect": rect}
    b.update(kw)
    boxes.append({"box": b})


def obj(id, text, x, y, w, ins, outs, h=22.0):
    box(id, "newobj", [x, y, w, h], text=text, numinlets=ins, numoutlets=len(outs), outlettype=outs)


def msg(id, text, x, y, w, h=22.0):
    box(id, "message", [x, y, w, h], text=text, numinlets=2, numoutlets=1, outlettype=[""])


def comment(id, text, x, y, w, h=20.0, **kw):
    box(id, "comment", [x, y, w, h], text=text, numinlets=1, numoutlets=0, **kw)


def umenu(id, items, x, y, w):
    its = []
    for i, t in enumerate(items):
        if i:
            its.append(",")
        its.append(t)
    box(id, "umenu", [x, y, w, 22.0], items=its, numinlets=1, numoutlets=3,
        outlettype=["int", "", ""], parameter_enable=0)


def line(src, dst, outlet=0, inlet=0, mid=None):
    pl = {"source": [src, outlet], "destination": [dst, inlet]}
    if mid:
        pl["midpoints"] = mid
    lines.append({"patchline": pl})


comment("title", "rs.verovio.noteentry", 30, 10, 300, 28, fontsize=18.0)
comment("sub", "Step entry for rs.verovio: choose part, duration and marks, then click a key (or play "
        "on a MIDI keyboard; notes within 40 ms make a chord). Connect the outlet to rs.verovio.",
        30, 40, 860, 20)

# Pitch input
box("ksl", "kslider", [30, 70, 336, 53], numinlets=2, numoutlets=2, outlettype=["int", "int"],
    parameter_enable=0)
obj("notein", "notein", 420, 70, 60, 1, ["int", "int", "int"])
obj("strip", "stripnote", 420, 105, 60, 2, ["", ""])
obj("thresh", "thresh 40", 141, 150, 60, 2, [""])
box("tchord", "toggle", [30, 150, 22, 22], numinlets=1, numoutlets=1, outlettype=["int"],
    parameter_enable=0)
comment("c_chord", "chord", 55, 150, 50)
obj("plus", "+ 1", 30, 180, 40, 2, ["int"])
obj("lm_gate", "loadmess 1", 80, 180, 70, 1, [""])
obj("gate", "gate 2", 30, 215, 130, 2, ["", ""])
box("benter", "button", [240, 215, 22, 22], numinlets=1, numoutlets=1, outlettype=["bang"],
    parameter_enable=0)
comment("c_enter", "add chord", 265, 215, 80)
obj("group", "zl group 16", 141, 255, 80, 2, ["", ""])
comment("c_group", "chord on: click keys, then add chord", 230, 255, 220)
line("notein", "strip")
line("notein", "strip", 1, 1)
line("ksl", "thresh")
line("strip", "thresh", 0, 0, [429.5, 140.0, 150.5, 140.0])
line("tchord", "plus")
line("plus", "gate")
line("lm_gate", "gate")
line("thresh", "gate", 0, 1)
line("gate", "group", 1, 0)
line("benter", "group")

# Marks: articulation, dynamic, tie, slur (placeholder "none", filtered out at the end)
obj("r_reset", "r #0_reset", 600, 75, 90, 0, [""])
msg("m_zero", "0", 600, 105, 30)
comment("c_marks", "articulation (stays)", 480, 145, 120)
comment("c_once", "dynamic, tie, slur: for the next note only", 600, 145, 290)
umenu("artic", ["none", "staccato", "tenuto", "accent", "marcato", "staccatissimo"], 480, 170, 110)
umenu("dyn", ["none", "pp", "p", "mp", "mf", "f", "ff", "fff", "sfz", "fp"], 600, 170, 80)
umenu("tie", ["none", "tie"], 710, 170, 70)
umenu("slur", ["none", "slur", "endslur"], 810, 170, 80)
for id, x in [("ts_artic", 525.5), ("ts_dyn", 630.5), ("ts_tie", 735.5), ("ts_slur", 840.5)]:
    obj(id, "tosymbol", x, 205, 60, 1, [""])
obj("lb_marks", "loadbang", 440, 215, 60, 1, ["bang"])
obj("pak_marks", "pak none none none none", 525.5, 250, 334, 4, [""])
line("r_reset", "m_zero")
for u in ["dyn", "tie", "slur"]:
    line("m_zero", u)
for u, t, i in [("artic", "ts_artic", 0), ("dyn", "ts_dyn", 1), ("tie", "ts_tie", 2), ("slur", "ts_slur", 3)]:
    line(u, t, 1, 0)
    line(t, "pak_marks", 0, i)
line("lb_marks", "pak_marks")

# pitches + marks
obj("mj", "zl join", 30, 300, 130, 2, ["", ""])
line("gate", "mj")
line("group", "mj")
line("pak_marks", "mj", 0, 1, [535.0, 286.0, 150.5, 286.0])

# Part and duration
comment("c_part", "part", 212, 320, 36)
obj("lm_part", "loadmess 1", 250, 285, 55, 1, [""])
box("part", "number", [250, 320, 50, 22], numinlets=1, numoutlets=2, outlettype=["", "bang"],
    minimum=1, maximum=16, parameter_enable=0)
obj("lm_dur", "loadmess 4", 310, 285, 70, 1, [""])
umenu("dur", ["1/1", "1/2.", "1/2", "1/4.", "1/4", "1/8.", "1/8", "1/16.", "1/16", "1/32",
              "1/6", "1/12", "1/24", "1/10", "1/20", "1/28"], 310, 320, 80)
obj("ts_dur", "tosymbol", 340.5, 350, 60, 1, [""])
obj("pak_pd", "pak 1 1/4", 250, 385, 110, 2, [""])
line("lm_part", "part")
line("lm_dur", "dur")
line("part", "pak_pd")
line("dur", "ts_dur", 1, 0)
line("ts_dur", "pak_pd", 0, 1)

box("brest", "button", [440, 320, 22, 22], numinlets=1, numoutlets=1, outlettype=["bang"],
    parameter_enable=0)
comment("c_rest", "rest", 465, 320, 40)
msg("m_undo", "undo", 520, 320, 40)
comment("c_undo", "takes back the last note", 565, 320, 160)

# note <part> <duration> <pitches> <marks>
obj("t1", "t b l", 30, 340, 130, 1, ["bang", ""])
obj("reg1", "zl reg", 30, 430, 80, 2, ["", ""])
obj("j2", "zl join", 30, 470, 130, 2, ["", ""])
obj("pnote", "prepend note", 30, 505, 130, 1, [""])
line("mj", "t1")
line("t1", "reg1")
line("t1", "j2", 1, 1)
line("pak_pd", "reg1", 0, 1)
line("reg1", "j2")
line("j2", "pnote")

# rest <part> <duration>
obj("reg2", "zl reg", 440, 430, 80, 2, ["", ""])
obj("prest", "prepend rest", 440, 505, 90, 1, [""])
line("brest", "reg2")
line("pak_pd", "reg2", 0, 1)
line("reg2", "prest")

# drop the placeholders, send, then reset the one-shot marks
obj("filter", "zl filter none", 30, 545, 130, 2, ["", ""])
obj("t2", "t b l", 30, 580, 130, 1, ["bang", ""])
obj("s_reset", "s #0_reset", 30, 620, 90, 1, [])
box("out", "outlet", [141, 620, 30, 30], numinlets=1, numoutlets=0, comment="to rs.verovio")
obj("pset", "prepend set", 200, 620, 80, 1, [""])
msg("m_show", "", 200, 655, 400)
line("pnote", "filter")
line("prest", "filter", 0, 0, [449.5, 536.0, 39.5, 536.0])
line("m_undo", "filter", 0, 0, [529.5, 536.0, 39.5, 536.0])
line("filter", "t2")
line("t2", "s_reset")
line("t2", "out", 1, 0)
line("t2", "pset", 1, 0)
line("pset", "m_show")

p["boxes"], p["lines"] = boxes, lines
json.dump(d, open(OUT, "w"), indent=1)
print("wrote", OUT)
