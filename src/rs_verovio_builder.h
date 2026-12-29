/*
  rs_verovio_builder.h — builds MusicXML from simple note-entry calls.

  Parts are numbered from 0 (top staff). Durations are in ticks of
  RSVB_TICKS_PER_WHOLE per whole note, which covers binary values, dots and
  tuplets of 3, 5 and 7. Barlines follow the time signature; without one the
  music is cut into measures with invisible barlines, where all parts allow it.

  Every change is kept in a log, so it can be undone; the score is the log
  replayed. A new score keeps the previous one in the log, so newscore can be
  undone too (one level).
*/

#ifndef RS_VEROVIO_BUILDER_H
#define RS_VEROVIO_BUILDER_H

#ifdef __cplusplus
extern "C" {
#endif

#define RSVB_TICKS_PER_WHOLE 26880L   /* 2^8 * 3 * 5 * 7 */
#define RSVB_MAX_PARTS       16
#define RSVB_MAX_CHORD       16

/* Articulations (bit flags) */
enum {
    RSVB_STACCATO      = 1 << 0,
    RSVB_STACCATISSIMO = 1 << 1,
    RSVB_TENUTO        = 1 << 2,
    RSVB_ACCENT        = 1 << 3,
    RSVB_MARCATO       = 1 << 4
};

/* Marks attached to one note or rest. */
typedef struct rsvb_marks {
    unsigned articulations;   /* RSVB_* flags (notes only) */
    int      tie;             /* tie each pitch to the same pitch in the part's next note */
    unsigned tie_mask;        /* if not 0: tie only chord members with these bits (bit k = pitch k) */
    int      slur_start;      /* a slur starts here ... */
    int      slur_end;        /* ... and ends at the next note marked slur_end */
    char     dynamic[16];     /* "pp", "mf", "sfz" ... or "" */
} rsvb_marks;

typedef struct rsv_builder rsv_builder;

rsv_builder *rsvb_new(void);
void rsvb_free(rsv_builder *b);

/* Empties the score and sets the number of parts (1..RSVB_MAX_PARTS). */
void rsvb_clear(rsv_builder *b, long parts);
long rsvb_parts(const rsv_builder *b);
int  rsvb_is_empty(const rsv_builder *b);

/* Clef names: treble, bass, alto, tenor, soprano, percussion (also
   "Treble Clef" etc.). Returns 0 for an unknown name. */
int  rsvb_clef(rsv_builder *b, long part, const char *name);
/* -7..7: flats negative, sharps positive. */
void rsvb_key(rsv_builder *b, long fifths);
long rsvb_get_key(const rsv_builder *b);
/* beats / unit, e.g. 7 8. beats 0 removes the time signature. */
int  rsvb_time(rsv_builder *b, long beats, long unit);

/* Appends a chord (count > 0) or a rest (count == 0) to a part. pitches are
   names made by rsvb_pitch_name() or rsvb_midi_name(). marks may be NULL. Returns 0 on a
   bad argument. */
int  rsvb_event(rsv_builder *b, long part, long ticks, long count, const char **pitches,
                const rsvb_marks *marks);
/* Text (e.g. "dolce", "rit.") above or below the part's last note or rest. */
int  rsvb_text(rsv_builder *b, long part, const char *text, int above);

/* Changes made between group_begin and group_end are undone as one. */
void rsvb_group_begin(rsv_builder *b);
void rsvb_group_end(rsv_builder *b);

/* A new builder with the same parts, clefs, key and time signature, and with
   the notes too when with_events (its undo log starts there). */
rsv_builder *rsvb_clone(const rsv_builder *b, int with_events);
/* Length of a part / of the longest part, in ticks. */
long rsvb_part_end(const rsv_builder *b, long part);
long rsvb_end(const rsv_builder *b);
/* Ticks per bar, 0 without a time signature. */
long rsvb_measure(const rsv_builder *b);

/* Undoes the last change. Returns 0 when there is nothing to undo. */
int  rsvb_undo(rsv_builder *b);
/* Removes the last note or rest of a part (with its text). 0 if it has none. */
int  rsvb_delete_last(rsv_builder *b, long part);

/* "pp", "mf", "sfz", "fp" ...: only the letters p m f r s z n. */
int  rsvb_is_dynamic(const char *s);

/* Duration "a/b" of a whole note ("1/4", "3/8", "1/12"); 0 if not exact. */
long rsvb_ticks_from_ratio(const char *s);
/* Duration in quarter notes (1 = quarter, 1.5 = dotted quarter). Decimals are
   taken as the simplest nearby value (0.333 = triplet eighth); 0 if there is none. */
long rsvb_ticks_from_quarters(double q);

/* Checks a pitch name and writes it in its standard form: "C4", "F#4", "Bb3",
   "Ebb5", "Cx4" (or "C##4"), "Bn4" (= "B4"). A q or d before the octave is a
   quarter tone up or down: "Cq4", "F#q4", "Bd3". Returns 0 if it is no pitch. */
int  rsvb_pitch_name(const char *in, char *out, long size);
/* MIDI key -> pitch name, spelled with flats when prefer_flats. Rounded to
   quarter tones: 60.5 = "Cq4". */
void rsvb_midi_name(double key, int prefer_flats, char *out, long size);

/* The score as MusicXML 4.0 (malloc'd, free() it), or NULL if empty. With
   fill_last_bar, the last bar is completed with rests in all parts. */
char *rsvb_musicxml(const rsv_builder *b, int fill_last_bar, long *len);

#ifdef __cplusplus
}
#endif

#endif
