# rs.verovio (prototype)

Music notation display for Max, engraved by [Verovio](https://github.com/rism-digital/verovio)
6.5.0 (LGPL v3 or later; fonts Leipzig, Bravura, Tinos, SIL OFL). Sibling of rs.belle with the
same functions: display, note entry, recording. Needs macOS 13.3 or later.

## Messages

- `read [file]`: MusicXML (also `.mxl`), MEI, ABC, Plaine & Easie
- `exportpdf [file]` (A4), `clear`, `page <n>`, `scroll <y>` / `scroll <x> <y>`
- `write [file]`: saves the built score as MusicXML (the last bar completed with rests)
- Note entry: `newscore`, `clef`, `keysig`, `time`, `note`, `rest`, `text`, `undo`, `deletelast`
- Recording: `record <0/1>`, `midi <key> <velocity> [part]` (or a list)
- `cursor <quarters>` / `cursorms <ms>`, `select <index>`, `dump`

Outlet: as rs.belle. Quarter tones: key `60.5`, pitch `Cq4` (up) / `Bd3` (down), in
`note` messages too. `rs.verovio.noteentry` is a step-entry patch that formats the messages.

## Attributes

As rs.belle, plus `spacing` (0-1; 1 = widths proportional to durations), `font` (Leipzig,
Bravura) and `header` (title and composer).

## Layout

- `src/rs.verovio.c`: the Max object (jbox, jgraphics), derived from rs.belle.c
- `src/rs_verovio_engine.{h,cpp}`: the only Verovio translation unit, behind a plain C API. One
  worker thread for all objects. Verovio draws into a `DeviceContext` that records paths (no SVG)
  and notes which note or rest is being drawn.
- `src/rs_verovio_builder.{h,c}`: note messages to MusicXML (bars, ties, tuplets, beams, accidentals)
- `src/rs_verovio_recorder.{h,c}`: played notes, quantized into the builder
- `patches/`: applied on top of the 6.5.0 release. 1-6 are upstream commits made after the release
  (nested tuplets starting on the same note, their timing and brackets; notes on undeclared
  staves) and can go with the next release. 7 is ours: `<time-modification>` is cumulative for
  nested tuplets that have no `<tuplet-actual>`. 8-10 are ours too: quarter-sharp and
  three-quarter-sharp were swapped, time fractions overflowed 32 bits with mixed 3/5/7 tuplets,
  bar rests and timestamps were wrong in meters such as 4/12.
- `verovio-lib/`: builds Verovio as a universal static library
- `test/`: `engine_test.cpp` (timing, PNG, PDF), `engine_stress.cpp` (errors, stability, threads),
  `builder_test.cpp` (random scores built, engraved and compared note by note)
- `make_help.py`, `make_demo.py`, `make_noteentry.py`: write the help patch, its demo score and
  the note entry patch
- `make_compare.py`: writes `rs.notation.compare.maxpat`, a 32-bar score timed in rs.belle and rs.verovio
- `rs.verovio.maxref.xml`: copy of the reference file in `rs.externals/docs` (copy it by hand after changes)

## Building

```bash
./setup-verovio.sh
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 8
```

The second step copies the signed external into `rs.externals`. Verovio's fonts and license texts
go into `rs.verovio.mxo/Contents/Resources/verovio`.

## Known limits

- Parts with different meters at the same time (MusicXML `non-controlling` measures) are refused:
  Verovio calls `exit()` on them, which would quit Max, so the engine checks first.
- Only quarter tones are reported exactly; other microtonal accidentals are drawn, their key rounded.
- Ties between chords with two notes on the same line or space (`C4 Cq4`) may join the wrong notes.
- Scores that were read cannot be edited; note entry works on the object's own score.
- Repeats are not unfolded for the cursor.

If this is ever published: LGPL v3 applies to Verovio, which is linked statically here, so the
source of this external (or its object files) and the patches must be available with it.
