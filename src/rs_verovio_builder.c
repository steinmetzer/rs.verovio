/*
  rs_verovio_builder.c — see rs_verovio_builder.h. Plain C, no Max or Verovio headers.
*/

#include "rs_verovio_builder.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    long       start, ticks;
    long       count;                    /* 0 = rest */
    char       pitch[RSVB_MAX_CHORD][32];
    rsvb_marks marks;
    char       text[64];                 /* "" = none */
    int        text_above;
} rsvb_ev;

// One logged change. The score is the replay of the log.
enum { OP_CLEAR = 1, OP_CLEF, OP_KEY, OP_TIME, OP_EVENT, OP_TEXT };
typedef struct {
    int     kind;
    long    group;                       /* ops of one group are undone together */
    long    part, a, b;
    char    name[32];                    /* clef */
    rsvb_ev ev;                          /* event; text in ev.text */
} rsvb_op;

typedef struct {
    char     clef[32];
    rsvb_ev *ev;
    long     n, cap;
    long     end;                   /* ticks */
} rsvb_part;

struct rsv_builder {
    long      parts;
    rsvb_part part[RSVB_MAX_PARTS];
    long      key;
    long      beats, unit;
    rsvb_op  *ops;
    long      nops, capops;
    long      group, next_group;         /* current group id (0 = none) */
};

static void default_clef(rsv_builder *b, long p)
{
    // a second part of two reads as a piano left hand
    strcpy(b->part[p].clef, (b->parts == 2 && p == 1) ? "Bass Clef" : "Treble Clef");
}

static void apply_clear(rsv_builder *b, long parts);

rsv_builder *rsvb_new(void)
{
    rsv_builder *b = (rsv_builder *)calloc(1, sizeof(rsv_builder));
    if (b)
        apply_clear(b, 1);
    return b;
}

void rsvb_free(rsv_builder *b)
{
    if (!b) return;
    for (long p = 0; p < RSVB_MAX_PARTS; p++)
        free(b->part[p].ev);
    free(b->ops);
    free(b);
}

static void apply_clear(rsv_builder *b, long parts)
{
    if (parts < 1) parts = 1;
    if (parts > RSVB_MAX_PARTS) parts = RSVB_MAX_PARTS;
    b->parts = parts;
    for (long p = 0; p < RSVB_MAX_PARTS; p++) {
        b->part[p].n = 0;
        b->part[p].end = 0;
        default_clef(b, p);
    }
    b->key = 0;
    b->beats = 0;
    b->unit = 4;
}

long rsvb_parts(const rsv_builder *b) { return b->parts; }

int rsvb_is_empty(const rsv_builder *b)
{
    for (long p = 0; p < b->parts; p++)
        if (b->part[p].n)
            return 0;
    return 1;
}

static int apply_clef(rsv_builder *b, long part, const char *name)
{
    static const char *map[][2] = {
        {"treble", "Treble Clef"}, {"g", "Treble Clef"}, {"violin", "Treble Clef"},
        {"bass", "Bass Clef"}, {"f", "Bass Clef"},
        {"alto", "Alto Clef"}, {"c", "Alto Clef"}, {"viola", "Alto Clef"},
        {"tenor", "Tenor Clef"}, {"soprano", "Soprano Clef"},
        {"percussion", "Percussion Clef"}, {"neutral", "Neutral Clef"},
    };
    if (part < 0 || part >= b->parts || !name)
        return 0;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcasecmp(name, map[i][0]) || !strcasecmp(name, map[i][1])) {
            strcpy(b->part[part].clef, map[i][1]);
            return 1;
        }
    return 0;
}

static void apply_key(rsv_builder *b, long fifths)
{
    b->key = fifths < -7 ? -7 : fifths > 7 ? 7 : fifths;
}

long rsvb_get_key(const rsv_builder *b) { return b->key; }

static int apply_time(rsv_builder *b, long beats, long unit)
{
    if (beats <= 0) {
        b->beats = 0;
        return 1;
    }
    if (unit <= 0 || (RSVB_TICKS_PER_WHOLE % unit) != 0)
        return 0;
    b->beats = beats;
    b->unit = unit;
    return 1;
}

static int apply_event(rsv_builder *b, long part, const rsvb_ev *src)
{
    long ticks = src->ticks, count = src->count;
    if (part < 0 || part >= b->parts || ticks <= 0 || count < 0 || count > RSVB_MAX_CHORD)
        return 0;
    rsvb_part *P = &b->part[part];
    if (P->n == P->cap) {
        long cap = P->cap ? P->cap * 2 : 64;
        rsvb_ev *ev = (rsvb_ev *)realloc(P->ev, (size_t)cap * sizeof(rsvb_ev));
        if (!ev) return 0;
        P->ev = ev;
        P->cap = cap;
    }
    rsvb_ev *e = &P->ev[P->n++];
    *e = *src;
    e->start = P->end;
    P->end += ticks;
    return 1;
}

static int apply_text(rsv_builder *b, long part, const rsvb_ev *src)
{
    if (part < 0 || part >= b->parts || !b->part[part].n)
        return 0;
    rsvb_ev *e = &b->part[part].ev[b->part[part].n - 1];
    memcpy(e->text, src->text, sizeof(e->text));
    e->text_above = src->text_above;
    return 1;
}

static int apply_op(rsv_builder *b, const rsvb_op *op)
{
    switch (op->kind) {
        case OP_CLEAR: apply_clear(b, op->part); return 1;
        case OP_CLEF:  return apply_clef(b, op->part, op->name);
        case OP_KEY:   apply_key(b, op->a); return 1;
        case OP_TIME:  return apply_time(b, op->a, op->b);
        case OP_EVENT: return apply_event(b, op->part, &op->ev);
        case OP_TEXT:  return apply_text(b, op->part, &op->ev);
    }
    return 0;
}

static void replay(rsv_builder *b)
{
    apply_clear(b, 1);
    for (long i = 0; i < b->nops; i++)
        apply_op(b, &b->ops[i]);
}

// Applies a change and logs it when it succeeds.
static int do_op(rsv_builder *b, const rsvb_op *op)
{
    if (!apply_op(b, op))
        return 0;
    if (op->kind == OP_CLEAR) {
        // keep one previous score for undo: drop what came before its own clear
        long last = -1;
        for (long i = b->nops - 1; i >= 0 && last < 0; i--)
            if (b->ops[i].kind == OP_CLEAR)
                last = i;
        if (last > 0) {
            memmove(b->ops, b->ops + last, (size_t)(b->nops - last) * sizeof(rsvb_op));
            b->nops -= last;
        }
    }
    if (b->nops == b->capops) {
        long cap = b->capops ? b->capops * 2 : 64;
        rsvb_op *ops = (rsvb_op *)realloc(b->ops, (size_t)cap * sizeof(rsvb_op));
        if (!ops) return 1;   // applied, but cannot be undone
        b->ops = ops;
        b->capops = cap;
    }
    b->ops[b->nops] = *op;
    b->ops[b->nops++].group = b->group;
    return 1;
}

void rsvb_group_begin(rsv_builder *b) { b->group = ++b->next_group; }
void rsvb_group_end(rsv_builder *b) { b->group = 0; }

rsv_builder *rsvb_clone(const rsv_builder *b, int with_events)
{
    rsv_builder *c = rsvb_new();
    if (!c) return NULL;
    rsvb_clear(c, b->parts);
    for (long p = 0; p < b->parts; p++)
        rsvb_clef(c, p, b->part[p].clef);
    rsvb_key(c, b->key);
    rsvb_time(c, b->beats, b->unit);
    if (with_events)
        for (long p = 0; p < b->parts; p++)
            for (long i = 0; i < b->part[p].n; i++) {
                rsvb_op op;
                memset(&op, 0, sizeof(op));
                op.kind = OP_EVENT;
                op.part = p;
                op.ev = b->part[p].ev[i];
                do_op(c, &op);
            }
    return c;
}

long rsvb_part_end(const rsv_builder *b, long part)
{
    return (part >= 0 && part < b->parts) ? b->part[part].end : 0;
}

long rsvb_end(const rsv_builder *b)
{
    long end = 0;
    for (long p = 0; p < b->parts; p++)
        if (b->part[p].end > end) end = b->part[p].end;
    return end;
}

long rsvb_measure(const rsv_builder *b)
{
    return b->beats > 0 ? b->beats * (RSVB_TICKS_PER_WHOLE / b->unit) : 0;
}

void rsvb_clear(rsv_builder *b, long parts)
{
    rsvb_op op;
    memset(&op, 0, sizeof(op));
    op.kind = OP_CLEAR;
    op.part = parts < 1 ? 1 : parts > RSVB_MAX_PARTS ? RSVB_MAX_PARTS : parts;
    do_op(b, &op);
}

int rsvb_clef(rsv_builder *b, long part, const char *name)
{
    rsvb_op op;
    if (!name) return 0;
    memset(&op, 0, sizeof(op));
    op.kind = OP_CLEF;
    op.part = part;
    strncpy(op.name, name, sizeof(op.name) - 1);
    return do_op(b, &op);
}

void rsvb_key(rsv_builder *b, long fifths)
{
    rsvb_op op;
    memset(&op, 0, sizeof(op));
    op.kind = OP_KEY;
    op.a = fifths;
    do_op(b, &op);
}

int rsvb_time(rsv_builder *b, long beats, long unit)
{
    rsvb_op op;
    memset(&op, 0, sizeof(op));
    op.kind = OP_TIME;
    op.a = beats;
    op.b = unit;
    return do_op(b, &op);
}

int rsvb_event(rsv_builder *b, long part, long ticks, long count, const char **pitches,
               const rsvb_marks *marks)
{
    rsvb_op op;
    if (count < 0 || count > RSVB_MAX_CHORD)
        return 0;
    memset(&op, 0, sizeof(op));
    op.kind = OP_EVENT;
    op.part = part;
    op.ev.ticks = ticks;
    op.ev.count = count;
    for (long i = 0; i < count; i++)
        strncpy(op.ev.pitch[i], pitches[i], sizeof(op.ev.pitch[i]) - 1);
    if (marks) {
        op.ev.marks = *marks;
        op.ev.marks.dynamic[sizeof(op.ev.marks.dynamic) - 1] = 0;
        if (!count)
            op.ev.marks.articulations = 0, op.ev.marks.tie = 0, op.ev.marks.tie_mask = 0;
    }
    return do_op(b, &op);
}

int rsvb_text(rsv_builder *b, long part, const char *text, int above)
{
    rsvb_op op;
    if (!text) return 0;
    memset(&op, 0, sizeof(op));
    op.kind = OP_TEXT;
    op.part = part;
    strncpy(op.ev.text, text, sizeof(op.ev.text) - 1);
    op.ev.text_above = above;
    return do_op(b, &op);
}

int rsvb_undo(rsv_builder *b)
{
    if (!b->nops)
        return 0;
    long g = b->ops[--b->nops].group;
    while (g && b->nops && b->ops[b->nops - 1].group == g)
        b->nops--;
    replay(b);
    return 1;
}

int rsvb_delete_last(rsv_builder *b, long part)
{
    long at = -1, w;
    for (long i = b->nops - 1; i >= 0 && at < 0; i--) {
        if (b->ops[i].kind == OP_CLEAR)
            break;   // only within the current score
        if (b->ops[i].kind == OP_EVENT && b->ops[i].part == part)
            at = i;
    }
    if (at < 0)
        return 0;
    // the event and the texts given to it afterwards
    w = at;
    for (long i = at + 1; i < b->nops; i++)
        if (!(b->ops[i].kind == OP_TEXT && b->ops[i].part == part))
            b->ops[w++] = b->ops[i];
    b->nops = w;
    replay(b);
    return 1;
}

int rsvb_is_dynamic(const char *s)
{
    if (!s || !*s || strlen(s) > 6)
        return 0;
    for (; *s; s++)
        if (!strchr("pmfrszn", *s))
            return 0;
    return 1;
}

long rsvb_ticks_from_ratio(const char *s)
{
    long a = 0, b = 0;
    if (!s || sscanf(s, "%ld/%ld", &a, &b) != 2 || a <= 0 || b <= 0)
        return 0;
    if ((a * RSVB_TICKS_PER_WHOLE) % b)
        return 0;
    return a * RSVB_TICKS_PER_WHOLE / b;
}

long rsvb_ticks_from_quarters(double q)
{
    static const long odd[4] = {1, 3, 5, 7};
    double t = q * RSVB_TICKS_PER_WHOLE / 4.;
    if (!(t > 0) || t > 1e9)
        return 0;
    // simplest values first: binary, triplet, quintuplet, septuplet, then finer
    for (long base = RSVB_TICKS_PER_WHOLE / 4; base >= 105; base /= 2)
        for (int i = 0; i < 4; i++) {
            if (base % odd[i]) continue;
            long step = base / odd[i];
            long r = lround(t / step) * step;
            double tol = step > 400 ? 34 : 3;   // 34 ticks = 0.005 quarter
            if (r > 0 && fabs(t - r) <= tol)
                return r;
        }
    return 0;
}

// Splits a pitch name. alter2 is in quarter tones (sharp = 2).
static int parse_pitch(const char *in, char *step, int *alter2, int *octave)
{
    const char *p = in;
    int alt = 0;

    if (!in || !*in) return 0;
    *step = (char)toupper((unsigned char)*p++);
    if (*step < 'A' || *step > 'G') return 0;

    if (!strncmp(p, "##", 2))      alt = 4, p += 2;
    else if (*p == 'x')            alt = 4, p++;
    else if (!strncmp(p, "bb", 2)) alt = -4, p += 2;
    else if (*p == '#')            alt = 2, p++;
    else if (*p == 'b')            alt = -2, p++;
    else if (*p == 'n')            p++;
    if (*p == 'q')                 alt++, p++;
    else if (*p == 'd')            alt--, p++;
    if (alt > 4 || alt < -4) return 0;

    if (!(isdigit((unsigned char)*p) || (*p == '-' && isdigit((unsigned char)p[1]))))
        return 0;
    *octave = atoi(p);
    if (*octave < -1 || *octave > 10) return 0;
    if (*p == '-') p++;
    while (isdigit((unsigned char)*p)) p++;
    if (*p) return 0;
    *alter2 = alt;
    return 1;
}

int rsvb_pitch_name(const char *in, char *out, long size)
{
    static const char *acc[9] = {"bb", "bd", "b", "d", "", "q", "#", "#q", "x"};
    char step;
    int alter2, octave;
    if (!parse_pitch(in, &step, &alter2, &octave))
        return 0;
    snprintf(out, (size_t)size, "%c%s%d", step, acc[alter2 + 4], octave);
    return 1;
}

void rsvb_midi_name(double key, int prefer_flats, char *out, long size)
{
    static const char *sharps[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    static const char *flats[12]  = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    long k2, k, pc, oct;
    const char *quarter = "";

    if (!(key >= 0)) key = 0;
    if (key > 127) key = 127;
    k2 = lround(key * 2);
    k = k2 / 2;
    if (k2 % 2) {
        // a quarter tone: from the natural note next to it
        if (sharps[k % 12][1]) k++, quarter = "d";
        else quarter = "q";
    }
    pc = k % 12;
    oct = k / 12 - 1;
    snprintf(out, (size_t)size, "%s%s%ld", (prefer_flats ? flats : sharps)[pc], quarter, oct);
}

static long gcd(long a, long b)
{
    while (b) { long t = a % b; a = b; b = t; }
    return a < 0 ? -a : a;
}

// Growing text buffer
typedef struct { char *s; long n, cap; int failed; } rsvb_buf;

static void text_add(rsvb_buf *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void text_add(rsvb_buf *t, const char *fmt, ...)
{
    va_list ap;
    while (!t->failed) {
        long room = t->cap - t->n;
        va_start(ap, fmt);
        int w = vsnprintf(t->s ? t->s + t->n : NULL, (size_t)room, fmt, ap);
        va_end(ap);
        if (w < 0) { t->failed = 1; return; }
        if (w < room) { t->n += w; return; }
        long cap = (t->cap ? t->cap * 2 : 16384) + w;
        char *s = (char *)realloc(t->s, (size_t)cap);
        if (!s) { t->failed = 1; return; }
        t->s = s;
        t->cap = cap;
    }
}

//----------------------------------------------------------------------------------------------
// Rhythm. Events are cut at barlines into segments, and segments into written
// pieces (plain, dotted, double dotted), tied together. A position in a bar is
// "plain" when it is a multiple of 105 ticks (1/256); a run of segments that
// leaves the plain grid is a tuplet, up to where it comes back to it.

#define PLAIN    105L
#define QUARTER  (RSVB_TICKS_PER_WHOLE / 4)
#define WSCALE   64L                               // written values are in ticks * WSCALE
#define WWHOLE   (RSVB_TICKS_PER_WHOLE * WSCALE)

typedef struct {
    long start, ticks;
    const rsvb_ev *ev;
    int  tied;                  // continues in the next segment
} rsvb_seg;

typedef struct {
    long start, ticks;          // sounding
    const rsvb_ev *ev;
    int  tied;
    int  first, last;           // piece of its event
    long measure;
    int  type, dots;            // written value: index into s_types
    int  whole_bar;             // a rest that fills its bar
    long tuplet;                // 0 = none, else a number per part
    long tup_a, tup_n;          // actual : normal
    long tup_start, tup_end;    // ticks
    int  tup_first, tup_last;
    int  beamed;                // joined to the next piece
} rsvb_piece;

typedef struct { rsvb_seg *v; long n, cap; } seg_list;
typedef struct { rsvb_piece *v; long n, cap; long tuplets; } piece_list;

static const char *s_types[] = {
    "breve", "whole", "half", "quarter", "eighth", "16th", "32nd", "64th", "128th", "256th", "512th", "1024th"
};
#define NTYPES 12
#define TYPE_QUARTER 3

static const rsvb_ev s_filler_rest;   // count 0: a rest

static int seg_insert(seg_list *l, long at, rsvb_seg s)
{
    if (l->n == l->cap) {
        long cap = l->cap ? l->cap * 2 : 64;
        rsvb_seg *v = (rsvb_seg *)realloc(l->v, (size_t)cap * sizeof(*v));
        if (!v) return 0;
        l->v = v;
        l->cap = cap;
    }
    memmove(l->v + at + 1, l->v + at, (size_t)(l->n - at) * sizeof(*l->v));
    l->v[at] = s;
    l->n++;
    return 1;
}

// Cuts segment i at tick t (inside it).
static int seg_split(seg_list *l, long i, long t)
{
    rsvb_seg b = l->v[i];
    b.ticks = b.start + b.ticks - t;
    b.start = t;
    if (!seg_insert(l, i + 1, b))
        return 0;
    l->v[i].ticks = t - l->v[i].start;
    l->v[i].tied = l->v[i].ev->count > 0;   // rests are not tied
    return 1;
}

static rsvb_piece *piece_new(piece_list *l)
{
    if (l->n == l->cap) {
        long cap = l->cap ? l->cap * 2 : 64;
        rsvb_piece *v = (rsvb_piece *)realloc(l->v, (size_t)cap * sizeof(*v));
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    memset(&l->v[l->n], 0, sizeof(rsvb_piece));
    return &l->v[l->n++];
}

// Largest plain, dotted or double dotted value <= w; 0 when w is too small.
static long writable(long w, int *type, int *dots)
{
    long best = 0;
    for (int i = 0; i < NTYPES; i++)
        for (int d = 0; d < 3; d++) {
            long base = (WWHOLE * 2) >> i;
            long v = d == 0 ? base : d == 1 ? base + base / 2 : base + base / 2 + base / 4;
            if (v <= w && v > best) best = v, *type = i, *dots = d;
        }
    return best;
}

// Writes a segment as tied pieces; a:n is its tuplet ratio (1:1 = none).
static int write_segment(piece_list *out, const rsvb_seg *s, long measure, long a, long n)
{
    long left = s->ticks, w = s->ticks * WSCALE / n * a, t = s->start;
    while (left > 0) {
        int type = NTYPES - 1, dots = 0;
        long v = writable(w, &type, &dots);
        long ticks = v / a * n / WSCALE;
        if (!v || v == w || ticks <= 0 || ticks > left) ticks = left;
        rsvb_piece *p = piece_new(out);
        if (!p) return 0;
        w -= v;
        left -= ticks;
        p->start = t;
        p->ticks = ticks;
        p->ev = s->ev;
        p->measure = measure;
        p->type = type;
        p->dots = dots;
        p->tup_a = a;
        p->tup_n = n;
        p->tied = left > 0 ? s->ev->count > 0 : s->tied;
        t += ticks;
    }
    return 1;
}

// Can the segments i..j be written with one value each in a tuplet a:n?
static int fits(const seg_list *l, long i, long j, long a, long n)
{
    int type, dots;
    for (; i <= j; i++) {
        long w = l->v[i].ticks * WSCALE / n * a;
        if (writable(w, &type, &dots) != w) return 0;
    }
    return 1;
}

// Writes the segments i..j of a bar as one tuplet.
static int write_tuplet(piece_list *out, const seg_list *l, long i, long j, long measure)
{
    long t0 = l->v[i].start, g = PLAIN, a, n = 1, from = out->n;
    for (long k = i; k <= j; k++)
        g = gcd(g, l->v[k].start + l->v[k].ticks - t0);
    a = PLAIN / g;                    // 3, 5, 7, 15 ...
    while (n * 2 < a) n *= 2;         // in the time of 2, 4, 4, 8 ...
    if (a > 7 && !fits(l, i, j, a, n)) {
        // the rest of a clash (say 8/105 of a quarter): one note with its own
        // ratio keeps the time exact
        long v = 2 * WWHOLE, w = l->v[i].ticks * WSCALE;
        while (v / 2 >= w && v > (2 * WWHOLE) >> (NTYPES - 1)) v /= 2;
        g = gcd(v, w);
        a = v / g;
        n = w / g;
    }
    for (long k = i; k <= j; k++)
        if (!write_segment(out, &l->v[k], measure, a, n))
            return 0;
    out->tuplets++;
    for (long k = from; k < out->n; k++) {
        rsvb_piece *p = &out->v[k];
        p->tuplet = out->tuplets;
        p->tup_start = t0;
        p->tup_end = l->v[j].start + l->v[j].ticks;
        p->tup_first = k == from;
        p->tup_last = k == out->n - 1;
    }
    return 1;
}

// 1 for plain values, 3 for triplets, 5, 7, 15 ...
static long odd_part(long ticks) { return PLAIN / gcd(ticks, PLAIN); }

// Writes the segments of one bar.
static int write_bar(piece_list *out, seg_list *l, long measure)
{
    for (long i = 0; i < l->n;) {
        long t0 = l->v[i].start, len = l->v[i].ticks, j, g = PLAIN, d = 0;

        if (len % PLAIN == 0) {
            if (!write_segment(out, &l->v[i], measure, 1, 1)) return 0;
            i++;
            continue;
        }
        // where does it come back to the plain grid?
        long own = odd_part(len), k = i;
        for (j = i; j < l->n; j++) {
            long o = odd_part(l->v[j].ticks);
            if (o != 1 && o != own) break;
            if (o == own) k = j;
            long pos = l->v[j].start + l->v[j].ticks - t0;
            g = gcd(g, pos);
            d = gcd(d, pos);
            if (pos % PLAIN == 0) break;
        }
        if (j < l->n && own <= 7 && odd_part(l->v[j].ticks) != 1 && odd_part(l->v[j].ticks) != own) {
            // another kind of tuplet begins first (a triplet eighth followed by
            // quintuplets): an incomplete tuplet, or the two would share a
            // bracket like 15:8
            if (!write_tuplet(out, l, i, k, measure)) return 0;
            i = k + 1;
            continue;
        }
        if (own > 7) {
            // values that only a combined tuplet can hold
            long a = own, n = 1;
            while (n * 2 < a) n *= 2;
            if (j == l->n || (l->v[j].start + l->v[j].ticks - t0) % PLAIN || !fits(l, i, j, a, n)) {
                if (len > QUARTER) {
                    if (!seg_split(l, i, t0 + len / QUARTER * QUARTER)) return 0;
                    continue;
                }
                j = i;
            }
            if (!write_tuplet(out, l, i, j, measure)) return 0;
            i = j + 1;
            continue;
        }
        if (j < l->n) {
            // one bracket, if it is short or evenly filled (e.g. half note triplets)
            long span = l->v[j].start + l->v[j].ticks - t0;
            if (span <= 2 * QUARTER || d * (PLAIN / g) * 2 >= span) {
                if (!write_tuplet(out, l, i, j, measure)) return 0;
                i = j + 1;
                continue;
            }
        }
        // otherwise cut at a beat, so that the bracket stays short
        if (len > QUARTER) {
            if (!seg_split(l, i, t0 + len / QUARTER * QUARTER)) return 0;
            continue;
        }
        for (j = i; j < l->n - 1 && l->v[j].start + l->v[j].ticks < t0 + QUARTER; j++) {}
        if (l->v[j].start + l->v[j].ticks > t0 + QUARTER && !seg_split(l, j, t0 + QUARTER))
            return 0;
        if (!write_tuplet(out, l, i, j, measure)) return 0;
        i = j + 1;
    }
    return 1;
}

static int long_cmp(const void *a, const void *b)
{
    long x = *(const long *)a, y = *(const long *)b;
    return x < y ? -1 : x > y;
}

// Bar starts, and the end as the last entry: bars[0..*n].
static long *make_bars(const rsv_builder *b, long measure, long end, long *n)
{
    long cap, *bars, nb = 0;

    if (measure > 0) {
        cap = (end + measure - 1) / measure;
        if (!(bars = (long *)malloc((size_t)(cap + 1) * sizeof(long)))) return NULL;
        for (long i = 0; i < cap; i++)
            bars[i] = i * measure;
        bars[cap] = end;
        *n = cap;
        return bars;
    }

    // No time signature: cut where an event starts in every part (parts that
    // have ended don't count), preferably on a beat, at least a half note apart.
    long total = 0, nc = 0, *cand, last = 0;
    const long least = 2 * QUARTER, most = 16 * RSVB_TICKS_PER_WHOLE;
    long at[RSVB_MAX_PARTS] = {0};
    for (long p = 0; p < b->parts; p++) total += b->part[p].n;
    cand = (long *)malloc((size_t)(total + 1) * sizeof(long));
    bars = (long *)malloc((size_t)(total + end / least + 3) * sizeof(long));
    if (!cand || !bars) { free(cand); free(bars); return NULL; }
    for (long p = 0; p < b->parts; p++)
        for (long i = 0; i < b->part[p].n; i++)
            cand[nc++] = b->part[p].ev[i].start;
    qsort(cand, (size_t)nc, sizeof(long), long_cmp);
    long w = 0;
    for (long i = 0; i < nc; i++) {
        int all = (!i || cand[i] != cand[i - 1]);
        for (long p = 0; all && p < b->parts; p++) {
            const rsvb_part *P = &b->part[p];
            while (at[p] < P->n && P->ev[at[p]].start < cand[i]) at[p]++;
            if (at[p] < P->n ? P->ev[at[p]].start != cand[i] : P->end > cand[i]) all = 0;
        }
        if (all) cand[w++] = cand[i];
    }
    nc = w;

    bars[nb++] = 0;
    for (long i = 0;;) {
        long pick = -1, plain = -1;
        while (i < nc && cand[i] < last + least) i++;
        for (long k = i; k < nc && cand[k] <= last + most; k++) {
            if ((cand[k] - last) % PLAIN) continue;
            if (cand[k] % QUARTER == 0 && (plain < 0 || cand[k] - last <= 2 * RSVB_TICKS_PER_WHOLE)) {
                pick = cand[k];
                break;
            }
            if (plain < 0) plain = cand[k];
        }
        if (pick < 0) pick = plain;
        if (pick < 0) {
            if (end - last <= most) break;
            pick = last + most;      // nowhere to cut: ties over the invisible barline
        }
        bars[nb++] = last = pick;
    }
    free(cand);
    bars[nb] = end;
    *n = nb;
    return bars;
}

// Beam groups: beats of the time signature (quarters; dotted quarters in
// compound time; 2+2+...+3 eighths in other x/8 times). Returns an id that is
// the same for two times in the same group.
static long beam_group(const rsv_builder *b, long measure, long t)
{
    const long q = QUARTER, e = QUARTER / 2;
    long bar = 0, in = t;
    if (measure > 0) {
        bar = t / measure;
        in = t % measure;
    }
    if (b->beats > 0 && b->unit == 8) {
        if (b->beats % 3 == 0)
            return bar * 1000 + in / (3 * e);
        // pairs of eighths, the last group takes three when the count is odd
        long pairs = b->beats / 2, g = in / (2 * e);
        if (b->beats % 2 && pairs && g >= pairs) g = pairs - 1;
        return bar * 1000 + g;
    }
    return measure > 0 ? bar * 1000 + in / q : in / q;
}

static int in_one_group(const rsv_builder *b, long measure, long start, long end)
{
    return beam_group(b, measure, start) == beam_group(b, measure, end - 1);
}

static int joined(const rsv_builder *b, long measure, const rsvb_piece *x, const rsvb_piece *y)
{
    if (x->measure != y->measure || !x->ev->count || !y->ev->count ||
        x->type <= TYPE_QUARTER || y->type <= TYPE_QUARTER ||
        !in_one_group(b, measure, x->start, y->start + y->ticks))
        return 0;
    // a beam may hold whole tuplets, or lie inside one, but not overlap one
    if (x->tuplet != y->tuplet &&
        ((x->tuplet && !in_one_group(b, measure, x->tup_start, x->tup_end)) ||
         (y->tuplet && !in_one_group(b, measure, y->tup_start, y->tup_end))))
        return 0;
    return 1;
}

// Is the tuplet of piece k under one beam, from k to its first (dir -1) or
// last (dir 1) piece?
static int all_beamed(const rsvb_piece *p, long k, int dir)
{
    if (!p[k].tuplet) return 1;
    for (; dir < 0 ? !p[k].tup_first : !p[k].tup_last; k += dir)
        if (!p[dir < 0 ? k - 1 : k].beamed) return 0;
    return 1;
}

static int make_pieces(const rsv_builder *b, long p, long measure, const long *bars, long nbars,
                       piece_list *out)
{
    const rsvb_part *P = &b->part[p];
    seg_list l = {0, 0, 0};
    long i = 0, ok = 1;

    for (long m = 0; m < nbars && ok; m++) {
        long t = bars[m], end = bars[m + 1], from = out->n;
        l.n = 0;
        for (; ok && i < P->n && P->ev[i].start < end; i++) {
            const rsvb_ev *e = &P->ev[i];
            long e_end = e->start + e->ticks;
            rsvb_seg s = {t, (e_end < end ? e_end : end) - t, e, e_end > end && e->count > 0};
            ok = seg_insert(&l, l.n, s);
            t = s.start + s.ticks;
            if (e_end > end) break;   // goes on in the next bar
        }
        // a part that ends early is filled with rests, first up to the next beat
        while (ok && t < end) {
            long beat = bars[m] + ((t - bars[m]) / QUARTER + 1) * QUARTER;
            long to = ((t - bars[m]) % QUARTER && beat < end) ? beat : end;
            rsvb_seg s = {t, to - t, &s_filler_rest, 0};
            ok = seg_insert(&l, l.n, s);
            t = to;
        }
        if (ok && measure > 0 && l.n == 1 && !l.v[0].ev->count && l.v[0].ticks == measure) {
            rsvb_piece *r = piece_new(out);
            if ((ok = r != NULL)) {
                r->start = l.v[0].start;
                r->ticks = measure;
                r->ev = l.v[0].ev;
                r->measure = m;
                r->type = 1;
                r->whole_bar = 1;
            }
        } else if (ok) {
            ok = write_bar(out, &l, m);
        }
        for (long k = from; k + 1 < out->n; k++)
            out->v[k].beamed = joined(b, measure, &out->v[k], &out->v[k + 1]);
        for (long k = from; k + 1 < out->n; k++)
            if (out->v[k].beamed && out->v[k].tuplet != out->v[k + 1].tuplet &&
                (!all_beamed(out->v, k, -1) || !all_beamed(out->v, k + 1, 1)))
                out->v[k].beamed = 0;
    }
    free(l.v);
    for (long k = 0; k < out->n; k++) {
        rsvb_piece *q = out->v;
        q[k].first = !k || q[k - 1].ev != q[k].ev;
        q[k].last = k + 1 == out->n || q[k + 1].ev != q[k].ev;
    }
    return (int)ok;
}

//----------------------------------------------------------------------------------------------
// Slurs: every slur_start event is paired with a slur_end event further on
// (the innermost open one). Slurs without an end are not written.

typedef struct { int start, stop[8], nstop; } rsvb_slurs;   // slur numbers, 0 = none

static rsvb_slurs *make_slurs(const rsvb_part *P)
{
    rsvb_slurs *s = (rsvb_slurs *)calloc((size_t)P->n + 1, sizeof(rsvb_slurs));
    long *end = (long *)malloc((size_t)(P->n + 1) * sizeof(long));
    long open[64], nopen = 0;
    if (!s || !end) { free(s); free(end); return NULL; }
    for (long i = 0; i < P->n; i++) {
        end[i] = -1;
        if (P->ev[i].marks.slur_end && nopen > 0)
            end[open[--nopen]] = i;
        if (P->ev[i].marks.slur_start && nopen < 64)
            open[nopen++] = i;
    }
    // numbers: the lowest one free from start to end
    long busy[17] = {0};
    for (long i = 0; i < P->n; i++) {
        if (end[i] < 0) continue;
        for (int k = 1; k <= 16; k++)
            if (busy[k] <= i && s[end[i]].nstop < 8) {
                busy[k] = end[i];
                s[i].start = k;
                s[end[i]].stop[s[end[i]].nstop++] = k;
                break;
            }
    }
    free(end);
    return s;
}

//----------------------------------------------------------------------------------------------
// MusicXML

// Text for XML: markup escaped, control characters dropped, and no UTF-8
// sequence cut in the middle or malformed.
static void escape_text(const char *in, char *out, size_t size)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t n = 0;
    while (*p && n + 8 < size) {
        int more = *p < 0x80 ? 0 : (*p >= 0xC2 && *p < 0xE0) ? 1 : (*p >= 0xE0 && *p < 0xF0) ? 2 :
                   (*p >= 0xF0 && *p < 0xF5) ? 3 : -1;
        if (more < 0) { p++; continue; }
        if (!more) {
            const char *esc = *p == '&' ? "&amp;" : *p == '<' ? "&lt;" : *p == '>' ? "&gt;" :
                              *p == '"' ? "&quot;" : NULL;
            if (esc) { strcpy(out + n, esc); n += strlen(esc); }
            else out[n++] = (*p < 32 || *p == 127) ? ' ' : (char)*p;
            p++;
            continue;
        }
        int k = 1;
        while (k <= more && (p[k] & 0xC0) == 0x80) k++;
        // also refuse overlong forms, surrogates and values past U+10FFFF
        if (k <= more || (*p == 0xE0 && p[1] < 0xA0) || (*p == 0xED && p[1] > 0x9F) ||
            (*p == 0xF0 && p[1] < 0x90) || (*p == 0xF4 && p[1] > 0x8F)) { p++; continue; }
        memcpy(out + n, p, (size_t)more + 1);
        n += (size_t)more + 1;
        p += more + 1;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

static int key_alter2(long fifths, char step)
{
    static const char order[] = "FCGDAEB";
    long at = strchr(order, step) - order;
    if (fifths > 0) return at < fifths ? 2 : 0;
    if (fifths < 0) return at >= 7 + fifths ? -2 : 0;
    return 0;
}

static void write_clef(rsvb_buf *t, const char *clef)
{
    const char *sign = "G";
    int line = 2;
    if (!strcmp(clef, "Bass Clef"))         sign = "F", line = 4;
    else if (!strcmp(clef, "Alto Clef"))    sign = "C", line = 3;
    else if (!strcmp(clef, "Tenor Clef"))   sign = "C", line = 4;
    else if (!strcmp(clef, "Soprano Clef")) sign = "C", line = 1;
    else if (!strcmp(clef, "Percussion Clef") || !strcmp(clef, "Neutral Clef"))
        sign = "percussion", line = 0;
    text_add(t, "        <clef><sign>%s</sign>", sign);
    if (line) text_add(t, "<line>%d</line>", line);
    text_add(t, "</clef>\n");
}

static void write_directions(rsvb_buf *t, const rsvb_ev *e)
{
    static const char *known[] = {
        "p", "pp", "ppp", "pppp", "ppppp", "pppppp", "f", "ff", "fff", "ffff", "fffff", "ffffff",
        "mp", "mf", "sf", "sfp", "sfpp", "fp", "rf", "rfz", "sfz", "sffz", "fz", "n", "pf", "sfzp"
    };
    if (e->marks.dynamic[0] && rsvb_is_dynamic(e->marks.dynamic)) {
        int found = 0;
        for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
            if (!strcmp(known[i], e->marks.dynamic)) found = 1;
        text_add(t, "      <direction placement=\"below\"><direction-type><dynamics>");
        if (found) text_add(t, "<%s/>", e->marks.dynamic);
        else text_add(t, "<other-dynamics>%s</other-dynamics>", e->marks.dynamic);
        text_add(t, "</dynamics></direction-type></direction>\n");
    }
    if (e->text[0]) {
        char words[512];
        escape_text(e->text, words, sizeof(words));
        if (words[0])
            text_add(t, "      <direction placement=\"%s\"><direction-type><words%s>%s</words>"
                     "</direction-type></direction>\n", e->text_above ? "above" : "below",
                     e->text_above ? "" : " font-style=\"italic\"", words);
    }
}

// Beam elements of note i: how it joins its neighbours on every beam level.
static void write_beams(rsvb_buf *t, const rsvb_piece *p, long n, long i)
{
    int left = i > 0 && p[i - 1].beamed, right = i + 1 < n && p[i].beamed;
    if (!left && !right) return;
    for (int level = 1; level <= p[i].type - TYPE_QUARTER && level <= 8; level++) {
        int l = left && p[i - 1].type - TYPE_QUARTER >= level;
        int r = right && p[i + 1].type - TYPE_QUARTER >= level;
        text_add(t, "        <beam number=\"%d\">%s</beam>\n", level,
                 l && r ? "continue" : l ? "end" : r ? "begin" : left ? "backward hook" : "forward hook");
    }
}

typedef struct { signed char alt[7][16]; } acc_state;   // last alteration per step and octave

static void reset_accidentals(acc_state *a, long fifths)
{
    for (int s = 0; s < 7; s++)
        memset(a->alt[s], key_alter2(fifths, (char)('A' + s)), sizeof(a->alt[s]));
}

static int same_pitch_in(const rsvb_ev *e, const char *pitch)
{
    for (long m = 0; e && m < e->count; m++)
        if (!strcmp(e->pitch[m], pitch)) return 1;
    return 0;
}

// Does chord member k of piece i tie to the next piece?
static int ties_on(const rsvb_piece *p, long n, long i, long k)
{
    const rsvb_marks *m = &p[i].ev->marks;
    if (i + 1 >= n) return 0;
    if (!p[i].last) return p[i].tied;
    if (!(m->tie_mask ? (m->tie_mask & (1u << k)) != 0 : m->tie)) return 0;
    return same_pitch_in(p[i + 1].ev, p[i].ev->pitch[k]);
}

static int tied_from(const rsvb_piece *p, long n, long i, const char *pitch)
{
    if (i <= 0) return 0;
    for (long k = 0; k < p[i - 1].ev->count; k++)
        if (!strcmp(p[i - 1].ev->pitch[k], pitch) && ties_on(p, n, i - 1, k))
            return 1;
    return 0;
}

static void write_note(rsvb_buf *t, const rsv_builder *b, const piece_list *l, long i, long k,
                       long div, const rsvb_slurs *slurs, acc_state *acc)
{
    static const char *acc_names[9] = {
        "flat-flat", "three-quarters-flat", "flat", "quarter-flat", "natural",
        "quarter-sharp", "sharp", "three-quarters-sharp", "double-sharp"
    };
    static const struct { unsigned flag; const char *name; } artic[] = {
        {RSVB_STACCATISSIMO, "staccatissimo"}, {RSVB_STACCATO, "staccato"}, {RSVB_TENUTO, "tenuto"},
        {RSVB_ACCENT, "accent"}, {RSVB_MARCATO, "strong-accent"}
    };
    const rsvb_piece *p = &l->v[i];
    const rsvb_ev *e = p->ev;
    const char *accidental = NULL;
    int tie_in = 0, tie_out = 0;

    text_add(t, "      <note>\n");
    if (k > 0) text_add(t, "        <chord/>\n");
    if (!e->count) {
        text_add(t, "        <rest%s/>\n", p->whole_bar ? " measure=\"yes\"" : "");
    } else {
        char step;
        int alter2, octave;
        parse_pitch(e->pitch[k], &step, &alter2, &octave);
        tie_in = tied_from(l->v, l->n, i, e->pitch[k]);
        tie_out = ties_on(l->v, l->n, i, k);
        signed char *state = &acc->alt[step - 'A'][octave + 1];
        if (!tie_in) {
            // without barlines every altered note shows its accidental
            if (alter2 != *state || (b->beats <= 0 && alter2 != key_alter2(b->key, step)))
                accidental = acc_names[alter2 + 4];
            *state = (signed char)alter2;
        }
        text_add(t, "        <pitch><step>%c</step>", step);
        if (alter2) text_add(t, "<alter>%g</alter>", alter2 / 2.);
        text_add(t, "<octave>%d</octave></pitch>\n", octave);
    }
    text_add(t, "        <duration>%ld</duration>\n", p->ticks / div);
    if (tie_in) text_add(t, "        <tie type=\"stop\"/>\n");
    if (tie_out) text_add(t, "        <tie type=\"start\"/>\n");
    text_add(t, "        <voice>1</voice>\n");
    if (!p->whole_bar) {
        text_add(t, "        <type>%s</type>\n", s_types[p->type]);
        for (int d = 0; d < p->dots; d++) text_add(t, "        <dot/>\n");
    }
    if (accidental) text_add(t, "        <accidental>%s</accidental>\n", accidental);
    if (p->tuplet)
        text_add(t, "        <time-modification><actual-notes>%ld</actual-notes>"
                 "<normal-notes>%ld</normal-notes></time-modification>\n", p->tup_a, p->tup_n);
    if (k == 0) write_beams(t, l->v, l->n, i);

    // notations
    rsvb_buf no = {0, 0, 0, 0};
    if (tie_in) text_add(&no, "<tied type=\"stop\"/>");
    if (tie_out) text_add(&no, "<tied type=\"start\"/>");
    if (k == 0) {
        if (slurs && p->last)
            for (int s = 0; s < slurs->nstop; s++)
                text_add(&no, "<slur type=\"stop\" number=\"%d\"/>", slurs->stop[s]);
        if (slurs && p->first && slurs->start)
            text_add(&no, "<slur type=\"start\" number=\"%d\"/>", slurs->start);
        if (p->tup_first) {
            // no bracket when one beam holds the whole tuplet
            long j = i;
            while (!l->v[j].tup_last && l->v[j].beamed) j++;
            int alone = l->v[j].tup_last && !(i > 0 && l->v[i - 1].beamed) && !l->v[j].beamed && j > i;
            text_add(&no, "<tuplet type=\"start\" number=\"1\" bracket=\"%s\"/>", alone ? "no" : "yes");
        }
        if (p->tup_last) text_add(&no, "<tuplet type=\"stop\" number=\"1\"/>");
        if (p->first && e->count && e->marks.articulations) {
            text_add(&no, "<articulations>");
            for (size_t a = 0; a < sizeof(artic) / sizeof(artic[0]); a++)
                if (e->marks.articulations & artic[a].flag)
                    text_add(&no, "<%s/>", artic[a].name);
            text_add(&no, "</articulations>");
        }
    }
    if (no.n) text_add(t, "        <notations>%s</notations>\n", no.s);
    if (no.failed) t->failed = 1;
    free(no.s);
    text_add(t, "      </note>\n");
}

static void write_part(rsvb_buf *t, const rsv_builder *b, long p, const piece_list *l,
                       long nbars, long div, const rsvb_slurs *slurs)
{
    acc_state acc;
    long i = 0;

    reset_accidentals(&acc, b->key);
    text_add(t, "  <part id=\"P%ld\">\n", p + 1);
    for (long m = 0; m < nbars; m++) {
        text_add(t, "    <measure number=\"%ld\"%s>\n", m + 1, b->beats > 0 ? "" : " implicit=\"yes\"");
        if (!m) {
            text_add(t, "      <attributes>\n        <divisions>%ld</divisions>\n", QUARTER / div);
            text_add(t, "        <key><fifths>%ld</fifths></key>\n", b->key);
            if (b->beats > 0)
                text_add(t, "        <time><beats>%ld</beats><beat-type>%ld</beat-type></time>\n",
                         b->beats, b->unit);
            else
                text_add(t, "        <time print-object=\"no\"><senza-misura/></time>\n");
            write_clef(t, b->part[p].clef);
            text_add(t, "      </attributes>\n");
        }
        if (b->beats > 0)
            reset_accidentals(&acc, b->key);
        for (; i < l->n && l->v[i].measure == m; i++) {
            const rsvb_ev *e = l->v[i].ev;
            const rsvb_slurs *s = e == &s_filler_rest ? NULL : &slurs[e - b->part[p].ev];
            if (l->v[i].first)
                write_directions(t, e);
            for (long k = 0; k < (e->count ? e->count : 1); k++)
                write_note(t, b, l, i, k, div, s, &acc);
        }
        if (m == nbars - 1)
            text_add(t, "      <barline location=\"right\"><bar-style>light-heavy</bar-style></barline>\n");
        else if (b->beats <= 0)
            text_add(t, "      <barline location=\"right\"><bar-style>none</bar-style></barline>\n");
        text_add(t, "    </measure>\n");
    }
    text_add(t, "  </part>\n");
}

char *rsvb_musicxml(const rsv_builder *b, int fill_last_bar, long *len)
{
    rsvb_buf t = {0, 0, 0, 0};
    piece_list pieces[RSVB_MAX_PARTS];
    long measure = rsvb_measure(b), end = rsvb_end(b), nbars = 0, div = QUARTER;
    long *bars;
    int ok = 1;

    if (rsvb_is_empty(b))
        return NULL;
    if (fill_last_bar && measure > 0)
        end = (end + measure - 1) / measure * measure;
    if (!(bars = make_bars(b, measure, end, &nbars)))
        return NULL;
    memset(pieces, 0, sizeof(pieces));
    for (long p = 0; p < b->parts && ok; p++) {
        ok = make_pieces(b, p, measure, bars, nbars, &pieces[p]);
        for (long i = 0; i < pieces[p].n; i++)
            div = gcd(div, pieces[p].v[i].ticks);
    }

    if (ok) {
        text_add(&t, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                 "<!DOCTYPE score-partwise PUBLIC \"-//Recordare//DTD MusicXML 4.0 Partwise//EN\" "
                 "\"http://www.musicxml.org/dtds/partwise.dtd\">\n"
                 "<score-partwise version=\"4.0\">\n"
                 "  <identification><encoding><software>rs.verovio</software></encoding></identification>\n"
                 "  <part-list>\n");
        // two parts read as a piano, more as an ensemble
        if (b->parts > 1)
            text_add(&t, "    <part-group type=\"start\" number=\"1\"><group-symbol>%s</group-symbol>"
                     "<group-barline>yes</group-barline></part-group>\n", b->parts == 2 ? "brace" : "bracket");
        for (long p = 0; p < b->parts; p++)
            text_add(&t, "    <score-part id=\"P%ld\"><part-name print-object=\"no\">Part %ld</part-name>"
                     "</score-part>\n", p + 1, p + 1);
        if (b->parts > 1)
            text_add(&t, "    <part-group type=\"stop\" number=\"1\"/>\n");
        text_add(&t, "  </part-list>\n");
        for (long p = 0; p < b->parts && ok; p++) {
            rsvb_slurs *slurs = make_slurs(&b->part[p]);
            if ((ok = slurs != NULL))
                write_part(&t, b, p, &pieces[p], nbars, div, slurs);
            free(slurs);
        }
        text_add(&t, "</score-partwise>\n");
    }
    for (long p = 0; p < RSVB_MAX_PARTS; p++)
        free(pieces[p].v);
    free(bars);
    if (!ok || t.failed) {
        free(t.s);
        return NULL;
    }
    if (len) *len = t.n;
    return t.s;
}
