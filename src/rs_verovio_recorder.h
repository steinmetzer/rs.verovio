/*
  rs_verovio_recorder.h — records played MIDI notes and writes them into a
  builder score, quantized. Plain C, no Max or Verovio headers; not locked.

  Notes are kept as played (milliseconds). Rendering quantizes onsets and
  releases to a grid, splits each part's timeline wherever a note starts or
  ends, and writes each stretch as a chord (the notes sounding there, tied
  on from the previous one where they continue) or a rest. A note still held
  lasts until "now".
*/

#ifndef RS_VEROVIO_RECORDER_H
#define RS_VEROVIO_RECORDER_H

#include "rs_verovio_builder.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rsv_recorder rsv_recorder;

typedef struct rsvr_settings {
    double tempo;        /* quarters per minute */
    long   grid;         /* quantize step in ticks (> 0) */
    long   split;        /* MIDI key: below goes to part 2 when the score has 2+ parts; 0 = off */
    int    prefer_flats; /* spelling of MIDI keys */
} rsvr_settings;

rsv_recorder *rsvr_new(void);
void rsvr_free(rsv_recorder *r);

/* Forgets all notes. Time 0 is start_ms, or the first note-on when
   wait_for_note. */
void rsvr_start(rsv_recorder *r, double start_ms, int wait_for_note);
/* Note-on (velocity > 0) or note-off. part: -1 = choose by the split key,
   otherwise a part index from 0. Returns 1 when something changed. */
int  rsvr_note(rsv_recorder *r, double ms, long key, long velocity, long part);
/* Releases held notes at ms. */
void rsvr_release_all(rsv_recorder *r, double ms);
long rsvr_count(const rsv_recorder *r);
/* 1 once time 0 is known (always, unless waiting for the first note). */
int  rsvr_started(const rsv_recorder *r);

/* Position of ms in ticks from time 0 (not quantized). */
long rsvr_ticks_at(const rsv_recorder *r, double ms, const rsvr_settings *s);

/* Appends the recording to dst, where absolute tick T is written at T - from.
   Time 0 of the recording is at absolute tick origin. Each part of dst is
   first filled with rests up to origin - from (dst holds the score before
   origin when from is 0, or only the header when from >= origin). Notes
   before from are cut off there. With now_ms >= 0, held notes last until now
   and every part runs on with rests until now; with now_ms < 0 the recording
   ends at its last release. Returns the end in absolute ticks. */
long rsvr_render(const rsv_recorder *r, const rsvr_settings *s, double now_ms,
                 rsv_builder *dst, long origin, long from);

#ifdef __cplusplus
}
#endif

#endif
