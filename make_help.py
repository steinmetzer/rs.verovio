#!/usr/bin/env python3
"""Generates rs.verovio.maxhelp from the user's rs-max9 template."""
import copy, json, os

TEMPLATE = "/Users/fauvel/Documents/Max 9/Templates/rs-max9_template1.maxpat"
OUT = "/Users/fauvel/Documents/Max 9/Packages/rs.externals/help/rs.verovio.maxhelp"

d = json.load(open(TEMPLATE))
p = d["patcher"]
p["rect"] = [100.0, 100.0, 800.0, 1240.0]
boxes, lines = [], []

def box(id, maxclass, rect, **kw):
    b = {"id": id, "maxclass": maxclass, "patching_rect": rect}
    b.update(kw)
    boxes.append({"box": b})

def msg(id, text, x, y, w, h=22.0):
    box(id, "message", [x, y, w, h], text=text, numinlets=2, numoutlets=1, outlettype=[""])

def comment(id, text, x, y, w, h=20.0, **kw):
    box(id, "comment", [x, y, w, h], text=text, numinlets=1, numoutlets=0, **kw)

def line(src, dst, outlet=0, inlet=0):
    lines.append({"patchline": {"source": [src, outlet], "destination": [dst, inlet]}})

comment("title", "rs.verovio", 30, 15, 300, 30, fontsize=20.0)
comment("sub", "Music notation display, engraved by Verovio (MusicXML, MEI, ABC, Plaine & Easie) on a "
        "background thread. scale = engraving size (re-wraps), zoom = magnification (zoom box, or "
        "option + wheel). Click a note to get it out of the outlet.", 30, 45, 700, 34)

# Row 1: file messages
msg("m_read", "read", 30, 95, 40)
msg("m_demo", "read rs.verovio-demo.musicxml", 80, 95, 200)
msg("m_bach", "read rs.belle-bach-invention.xml", 80, 122, 200)
msg("m_pdf", "exportpdf", 290, 95, 65)
msg("m_clear", "clear", 365, 95, 40)
msg("m_dump", "dump", 415, 95, 40)
comment("c_row1", "read without argument opens a dialog; exportpdf writes A4 pages; "
        "dump outputs every note", 465, 95, 300, 34)

# Row 2: navigation and attributes
msg("m_p1", "page 1", 30, 165, 50)
msg("m_p2", "page 2", 90, 165, 50)
box("a_scale", "attrui", [150, 165, 150, 22.0], attr="scale", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_wrap", "attrui", [310, 165, 150, 22.0], attr="wrap", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_zoom", "attrui", [470, 165, 150, 22.0], attr="zoom", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)

# Row 3: engraving attributes
box("a_spacing", "attrui", [150, 195, 150, 22.0], attr="spacing", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_font", "attrui", [310, 195, 150, 22.0], attr="font", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_header", "attrui", [470, 195, 150, 22.0], attr="header", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
comment("c_eng", "spacing 1 = widths proportional to durations (best with wrap 0); header = title "
        "and composer", 150, 223, 480, 20)

# Row 3: building a score from messages
msg("m_build", "newscore 2, time 4 4, note 1 1/4 F4 A4 mf (, note 1 1/8 Bb4, note 1 1/8 Bd4 ), note 1 1/12 Cq5 ., "
    "note 1 1/12 D5 ., note 1 1/12 F#q5 ., note 1 1/4 E5 accent sfz, note 1 1/20 C5, note 1 1/20 D5, note 1 1/20 Eb5, "
    "note 1 1/20 F5, note 1 1/20 G5, note 1 3/4 C5 F5 >, text 1 above rit., rest 2 1/4, note 2 3/4 F3 - p, note 2 1/1 41 48.5",
    30, 255, 740, 50.0)
comment("c_build", "newscore <parts>, clef <part> <treble|bass|alto|tenor>, keysig <-7..7>, "
        "time <beats> <unit>, note <part> <duration> <pitches or MIDI keys...> [marks], rest <part> <duration>, "
        "text <part> [above] <words>. Durations: 1/4, 3/8, 1/4. (dotted), 1/12 (triplet), 1/20 (quintuplet), or quarters. Quarter tones: Cq4 up, Bd3 down, or 60.5. "
        "Marks: staccato . tenuto - accent > marcato ^ staccatissimo tie ~ ( ) pp...ff sfz", 30, 308, 740, 62)

# Row 3b: editing and saving
msg("m_undo", "undo", 30, 348, 40)
msg("m_del", "deletelast 1", 80, 348, 80)
msg("m_write", "write", 170, 348, 40)
msg("m_readtxt", "read score.musicxml", 220, 348, 130)
comment("c_edit", "undo takes back the last note-entry message (newscore too); write saves the "
        "built score as MusicXML, for read or for Dorico", 360, 348, 420, 34)

# Row 4: playback cursor
box("tog", "toggle", [30, 385, 22, 22.0], numinlets=1, numoutlets=1, outlettype=["int"],
    parameter_enable=0)
box("metro", "newobj", [30, 420, 65, 22.0], text="metro 20", numinlets=2, numoutlets=1,
    outlettype=["bang"])
box("f", "newobj", [30, 455, 40, 22.0], text="f", numinlets=2, numoutlets=1, outlettype=["float"])
box("plus", "newobj", [80, 455, 45, 22.0], text="+ 20", numinlets=2, numoutlets=1, outlettype=["int"])
msg("m_rewind", "0", 135, 420, 30)
box("prep", "newobj", [30, 490, 110, 22.0], text="prepend cursorms", numinlets=1, numoutlets=1,
    outlettype=[""])
msg("m_hide", "cursor -1", 175, 490, 65)
box("a_tempo", "attrui", [250, 490, 150, 22.0], attr="tempo", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_score", "attrui", [570, 490, 150, 22.0], attr="scoretempo", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_follow", "attrui", [410, 490, 150, 22.0], attr="follow", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
comment("c_play", "play: the cursor moves through the score at the tempo, highlights the "
        "sounding notes and scrolls to follow. 0 rewinds. cursor <quarters> sets it directly. "
        "With scoretempo, a MusicXML file's tempo markings drive cursorms (tempo applies before them).",
        180, 385, 580, 48)
line("tog", "metro")
line("metro", "f")
line("f", "plus")
line("plus", "f", 0, 1)
line("m_rewind", "f", 0, 1)
line("f", "prep")


# Row 5: recording played notes
box("rtog", "toggle", [30, 535, 22, 22.0], numinlets=1, numoutlets=1, outlettype=["int"],
    parameter_enable=0)
box("rprep", "newobj", [30, 570, 95, 22.0], text="prepend record", numinlets=1, numoutlets=1,
    outlettype=[""])
msg("m_rnew", "newscore 2, time 4 4", 60, 535, 130)
box("notein", "newobj", [210, 535, 50, 22.0], text="notein", numinlets=1, numoutlets=3,
    outlettype=["int", "int", "int"])
box("ksl", "kslider", [280, 535, 196, 34.0], numinlets=2, numoutlets=2, outlettype=["int", "int"],
    mode=1, parameter_enable=0)
box("pack", "newobj", [210, 580, 60, 22.0], text="pack 0 0", numinlets=2, numoutlets=1,
    outlettype=[""])
box("mprep", "newobj", [210, 610, 85, 22.0], text="prepend midi", numinlets=1, numoutlets=1,
    outlettype=[""])
comment("c_rec", "record: play on a MIDI keyboard (notein) or click kslider keys on and off. "
        "Notes are quantized at tempo and written live; record 0 adds the take to the score "
        "(one undo).", 490, 535, 290, 62)
box("a_quant", "attrui", [30, 645, 150, 22.0], attr="quantize", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_split", "attrui", [190, 645, 150, 22.0], attr="split", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_window", "attrui", [350, 645, 150, 22.0], attr="recordwindow", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
box("a_wait", "attrui", [510, 645, 150, 22.0], attr="recordwait", numinlets=1, numoutlets=1,
    outlettype=[""], parameter_enable=0)
comment("c_rec2", "Play to a click at the tempo attribute. Keys below split go to part 2. "
        "recordwindow shows only the last bars while recording, so updates stay fast. "
        "With recordwait the take starts at the first note.", 30, 670, 700, 34)
line("rtog", "rprep")
line("notein", "pack")
line("notein", "pack", 1, 1)
line("ksl", "pack")
line("ksl", "pack", 1, 1)
line("pack", "mprep")

box("score", "rs.verovio", [30, 715, 740, 400], numinlets=1, numoutlets=1, outlettype=[""])
for src in ["m_read", "m_demo", "m_bach", "m_pdf", "m_clear", "m_dump", "m_p1", "m_p2", "a_scale", "a_wrap",
            "a_zoom", "a_spacing", "a_font", "a_header", "m_build", "m_undo", "m_del", "m_write", "m_readtxt", "prep", "m_hide", "a_tempo", "a_follow", "a_score",
            "rprep", "m_rnew", "mprep", "a_quant", "a_split", "a_window", "a_wait"]:
    line(src, "score")

box("route", "newobj", [30, 1135, 80, 22.0], text="route click", numinlets=2, numoutlets=2,
    outlettype=["", ""])
box("pclick", "newobj", [30, 1170, 80, 22.0], text="print click", numinlets=1, numoutlets=0)
box("print", "newobj", [120, 1170, 100, 22.0], text="print rs.verovio", numinlets=1, numoutlets=0)
line("score", "route")
line("route", "pclick")
line("route", "print", 1, 0)
comment("c_out", "click note <key, 60.5 = quarter tone> <pitch> <onset> <duration> <part> <index> (onset and duration "
        "in quarters, ties included), click rest ..., click none. Also: pages, systems, length, "
        "tempi <quarters> <qpm> ..., read <file> <ok>, write <file> <ok>, exportpdf <file> <ok>, record 1, record 0 <notes>, note ... (dump), error", 230, 1135, 460, 48)

# room for the four lines of c_build
for b in boxes:
    if b["box"]["patching_rect"][1] >= 340:
        b["box"]["patching_rect"][1] += 30

p["boxes"], p["lines"] = boxes, lines
json.dump(d, open(OUT, "w"), indent=1)
print("wrote", OUT)
