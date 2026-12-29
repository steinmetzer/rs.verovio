#!/usr/bin/env python3
"""Writes rs.verovio-demo.musicxml for the help patch: quarter tones, nested
tuplets, tied chords, grace notes, hairpins, changing meters and tempi."""
OUT = "/Users/fauvel/Documents/Max 9/Packages/rs.externals/help/rs.verovio-demo.musicxml"
D = 1260                                     # divisions per quarter (2*2*3*3*5*7)
ACC = {0.5: "quarter-sharp", -0.5: "quarter-flat", 1.5: "three-quarters-sharp",
       -1.5: "three-quarters-flat", 1: "sharp", -1: "flat", 0: "natural"}
MOD = "<time-modification><actual-notes>%d</actual-notes><normal-notes>%d</normal-notes></time-modification>"

def note(pitch, dur, typ, chord=False, mod="", beams=(), nots="", ties=(), grace=False, dot=False):
    if pitch is None:
        return f"<note><rest/><duration>{dur}</duration><voice>1</voice><type>{typ}</type></note>"
    step, alter, octave = pitch[0], pitch[1], pitch[2]
    s = "<note>" + ("<grace slash='yes'/>" if grace else "") + ("<chord/>" if chord else "")
    s += f"<pitch><step>{step}</step>" + (f"<alter>{alter}</alter>" if alter else "") + f"<octave>{octave}</octave></pitch>"
    s += "" if grace else f"<duration>{dur}</duration>"
    s += "".join(f"<tie type='{t}'/>" for t in ties) + f"<voice>1</voice><type>{typ}</type>" + ("<dot/>" if dot else "")
    if len(pitch) > 3 or (alter and "stop" not in ties):
        s += f"<accidental>{ACC[alter]}</accidental>"
    s += mod + "".join(f"<beam number='{i + 1}'>{b}</beam>" for i, b in enumerate(beams) if b)
    n = "".join(f"<tied type='{t}'/>" for t in ties) + nots
    return s + (f"<notations>{n}</notations>" if n else "") + "</note>"

def tuplet(kind, number, actual, normal, typ):
    if kind == "stop":
        return f"<tuplet type='stop' number='{number}'/>"
    side = lambda tag, n: f"<tuplet-{tag}><tuplet-number>{n}</tuplet-number><tuplet-type>{typ}</tuplet-type></tuplet-{tag}>"
    return f"<tuplet type='start' number='{number}' bracket='yes'>{side('actual', actual)}{side('normal', normal)}</tuplet>"

def group(pitches, actual, normal, typ, levels):           # one beamed tuplet filling a quarter
    out, n = "", len(pitches)
    for i, p in enumerate(pitches):
        b = "begin" if i == 0 else "end" if i == n - 1 else "continue"
        t = tuplet("start", 1, actual, normal, typ) if i == 0 else tuplet("stop", 1, 0, 0, "") if i == n - 1 else ""
        out += note(p, D // actual, typ, mod=MOD % (actual, normal), beams=[b] * levels, nots=t)
    return out

def nested(p):                                             # 3:2 eighths, the middle one again 3:2
    t3, t9 = MOD % (3, 2), MOD % (9, 4)
    out = note(p[0], D // 3, "eighth", mod=t3, beams=["begin"], nots=tuplet("start", 1, 3, 2, "eighth"))
    for i in range(3):
        out += note(p[1 + i], D // 9, "16th", mod=t9, beams=["continue", ("begin", "continue", "end")[i]],
                    nots=tuplet("start", 2, 3, 2, "16th") if i == 0 else tuplet("stop", 2, 0, 0, "") if i == 2 else "")
    return out + note(p[4], D // 3, "eighth", mod=t3, beams=["end"], nots=tuplet("stop", 1, 0, 0, ""))

def chord(ps, dur, typ, ties=(), dot=False):
    return "".join(note(p, dur, typ, chord=i > 0, ties=ties, dot=dot) for i, p in enumerate(ps))

def dyn(m): return f"<direction placement='below'><direction-type><dynamics><{m}/></dynamics></direction-type></direction>"
def wedge(t): return f"<direction placement='below'><direction-type><wedge type='{t}'/></direction-type></direction>"
def tempo(q): return (f"<direction placement='above'><direction-type><metronome><beat-unit>quarter</beat-unit>"
                      f"<per-minute>{q}</per-minute></metronome></direction-type><sound tempo='{q}'/></direction>")

A = [("C", 0.5, 5), ("G", -0.5, 4)]                         # tied dyads
B = [("E", -0.5, 3), ("B", -1, 3), ("F", 0.5, 4)]
upper = [
    (4, tempo(54) + dyn("p") + note(("G", 0, 4), D, "quarter") + nested([("A", 0.5, 4), ("B", 0, 4), ("C", 0.5, 5), ("D", 0, 5), ("E", -0.5, 5)])
        + wedge("crescendo") + group([("F", 1, 5), ("E", 0, 5), ("D", 0.5, 5), ("B", -1, 4), ("A", -0.5, 4)], 5, 4, "16th", 2)
        + chord(A, D, "quarter", ties=["start"]) + wedge("stop")),
    (3, dyn("f") + chord(A, D, "quarter", ties=["stop"]) + note(("F", 1, 5), 0, "eighth", grace=True)
        + group([("G", 0, 5), ("F", 0.5, 5), ("E", 0, 5), ("D", 0.5, 5), ("C", 0, 5), ("B", -0.5, 4), ("A", 0, 4)], 7, 4, "16th", 2)
        + note(None, D, "quarter")),
    (5, tempo(72) + nested([("B", -0.5, 4), ("C", 1, 5), ("D", 0.5, 5), ("E", 0, 5), ("G", 0.5, 5)]) + wedge("diminuendo")
        + note(("A", 0, 5), 2 * D, "half") + wedge("stop") + dyn("pp") + note(("G", 0.5, 4), 2 * D, "half")),
    (4, note(None, 4 * D, "whole").replace("<rest/>", "<rest measure='yes'/>")),
]
lower = [
    (4, chord(B, 4 * D, "whole", ties=["start"])),
    (3, chord(B, 3 * D, "half", ties=["stop"], dot=True)),
    (5, group([("C", 0.5, 3), ("E", 0, 3), ("G", -0.5, 3), ("B", 0, 3), ("D", 0.5, 4)], 5, 4, "16th", 2) + note(("C", 0, 3), 2 * D, "half")
        + nested([("D", 0, 3), ("E", -0.5, 3), ("F", 0.5, 3), ("G", 0, 3), ("A", 0.5, 3)]) + note(None, D, "quarter")),
    (4, chord([("C", 0, 3), ("G", 0.5, 3), ("E", 0, 4)], 4 * D, "whole")),
]
x = ("<?xml version='1.0' encoding='UTF-8'?><score-partwise version='4.0'><work><work-title>rs.verovio demo</work-title></work>"
     "<part-list><score-part id='P1'><part-name>I</part-name></score-part><score-part id='P2'><part-name>II</part-name></score-part></part-list>")
for pid, bars, clef in (("P1", upper, ("G", 2)), ("P2", lower, ("F", 4))):
    x += f"<part id='{pid}'>"
    for i, (beats, body) in enumerate(bars):
        x += f"<measure number='{i + 1}'><attributes>" + (f"<divisions>{D}</divisions><key><fifths>0</fifths></key>" if i == 0 else "")
        x += f"<time><beats>{beats}</beats><beat-type>4</beat-type></time>"
        x += (f"<clef><sign>{clef[0]}</sign><line>{clef[1]}</line></clef>" if i == 0 else "") + "</attributes>" + body
        x += ("<barline location='right'><bar-style>light-heavy</bar-style></barline>" if i == len(bars) - 1 else "") + "</measure>"
    x += "</part>"
open(OUT, "w").write(x + "</score-partwise>\n")
print("wrote", OUT)
