/*
  rs_verovio_recorder.c — see rs_verovio_recorder.h.
*/

#include "rs_verovio_recorder.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double on, off;    /* ms from time 0; off < 0 while held */
    long   key, part;  /* part -1 = by split key */
} rsvr_rec;

struct rsv_recorder {
    rsvr_rec *n;
    long       count, cap;
    double     start;
    int        waiting;
};

rsv_recorder *rsvr_new(void)
{
    return (rsv_recorder *)calloc(1, sizeof(rsv_recorder));
}

void rsvr_free(rsv_recorder *r)
{
    if (!r) return;
    free(r->n);
    free(r);
}

void rsvr_start(rsv_recorder *r, double start_ms, int wait_for_note)
{
    r->count = 0;
    r->start = start_ms;
    r->waiting = wait_for_note;
}

long rsvr_count(const rsv_recorder *r) { return r->count; }
int  rsvr_started(const rsv_recorder *r) { return !r->waiting; }

static void release(rsv_recorder *r, long key, long part, double t)
{
    for (long i = r->count - 1; i >= 0; i--)
        if (r->n[i].off < 0 && r->n[i].key == key && r->n[i].part == part) {
            r->n[i].off = t < r->n[i].on ? r->n[i].on : t;
            return;
        }
}

int rsvr_note(rsv_recorder *r, double ms, long key, long velocity, long part)
{
    double t;
    if (key < 0 || key > 127)
        return 0;
    if (r->waiting) {
        if (velocity <= 0)
            return 0;
        r->start = ms;
        r->waiting = 0;
    }
    t = ms - r->start;
    if (t < 0) t = 0;
    if (velocity <= 0) {
        long held = r->count;
        release(r, key, part, t);
        return held > 0;
    }
    release(r, key, part, t);   // a key struck again while held
    if (r->count == r->cap) {
        long cap = r->cap ? r->cap * 2 : 256;
        rsvr_rec *n = (rsvr_rec *)realloc(r->n, (size_t)cap * sizeof(rsvr_rec));
        if (!n) return 0;
        r->n = n;
        r->cap = cap;
    }
    r->n[r->count].on = t;
    r->n[r->count].off = -1;
    r->n[r->count].key = key;
    r->n[r->count++].part = part;
    return 1;
}

void rsvr_release_all(rsv_recorder *r, double ms)
{
    double t = r->waiting ? 0 : ms - r->start;
    for (long i = 0; i < r->count; i++)
        if (r->n[i].off < 0)
            r->n[i].off = t < r->n[i].on ? r->n[i].on : t;
}

static long ms_to_ticks(double ms, const rsvr_settings *s)
{
    return (long)floor(ms / 60000. * s->tempo * (RSVB_TICKS_PER_WHOLE / 4) + 0.5);
}

long rsvr_ticks_at(const rsv_recorder *r, double ms, const rsvr_settings *s)
{
    if (r->waiting) return 0;
    double t = ms - r->start;
    return t > 0 ? ms_to_ticks(t, s) : 0;
}

static long q_round(long t, long g) { return (long)floor((double)t / g + 0.5) * g; }
static long q_ceil(long t, long g)  { return ((t + g - 1) / g) * g; }

typedef struct { long on, off, key; } qnote;

static int qnote_cmp(const void *a, const void *b)
{
    const qnote *x = (const qnote *)a, *y = (const qnote *)b;
    if (x->on != y->on) return x->on < y->on ? -1 : 1;
    return (int)(x->key - y->key);
}

static int long_cmp(const void *a, const void *b)
{
    long x = *(const long *)a, y = *(const long *)b;
    return x < y ? -1 : x > y;
}

static void add_rest(rsv_builder *dst, long part, long ticks)
{
    if (ticks > 0)
        rsvb_event(dst, part, ticks, 0, NULL, NULL);
}

long rsvr_render(const rsv_recorder *r, const rsvr_settings *s, double now_ms,
                 rsv_builder *dst, long origin, long from)
{
    long parts = rsvb_parts(dst), g = s->grid > 0 ? s->grid : RSVB_TICKS_PER_WHOLE / 16;
    long base = origin > from ? origin - from : 0;   // where time 0 is written in dst
    long cut = from > origin ? from - origin : 0;    // recording time before this is cut
    long end = 0;                                    // recording time
    qnote *q = (qnote *)malloc((size_t)(r->count + 1) * sizeof(qnote));
    long *nq = (long *)calloc((size_t)parts, sizeof(long));
    long *partof = (long *)malloc((size_t)(r->count + 1) * sizeof(long));
    long now = (now_ms >= 0 && !r->waiting) ? q_ceil(rsvr_ticks_at(r, now_ms, s), g) : -1;

    // quantize
    for (long i = 0; i < r->count; i++) {
        const rsvr_rec *n = &r->n[i];
        long on = q_round(ms_to_ticks(n->on, s), g), off;
        if (n->off >= 0)
            off = q_round(ms_to_ticks(n->off, s), g);
        else
            off = now >= 0 ? now : q_round(ms_to_ticks(n->on, s), g);
        if (off < on + g) off = on + g;
        long p = n->part;
        if (p < 0)
            p = (s->split > 0 && parts > 1 && n->key < s->split) ? 1 : 0;
        if (p >= parts) p = parts - 1;
        partof[i] = p;
        q[i].on = on;
        q[i].off = off;
        q[i].key = n->key;
        if (off > end) end = off;
    }
    if (now > end) end = now;

    for (long p = 0; p < parts; p++) {
        long pe = rsvb_part_end(dst, p);
        if (pe < base) add_rest(dst, p, base - pe);
    }

    // each part: its notes, cut at "cut", then the timeline split at every on/off
    qnote *pn = (qnote *)malloc((size_t)(r->count + 1) * sizeof(qnote));
    long *bounds = (long *)malloc((size_t)(2 * r->count + 2) * sizeof(long));
    for (long p = 0; p < parts; p++) {
        long n = 0, nb = 0, t;
        for (long i = 0; i < r->count; i++) {
            if (partof[i] != p || q[i].off <= cut) continue;
            pn[n] = q[i];
            if (pn[n].on < cut) pn[n].on = cut;
            n++;
        }
        qsort(pn, (size_t)n, sizeof(qnote), qnote_cmp);
        bounds[nb++] = cut;
        bounds[nb++] = end > cut ? end : cut;
        for (long i = 0; i < n; i++) {
            bounds[nb++] = pn[i].on;
            bounds[nb++] = pn[i].off;
        }
        qsort(bounds, (size_t)nb, sizeof(long), long_cmp);

        t = cut;
        for (long b = 1; b < nb; b++) {
            long t1 = bounds[b];
            if (t1 <= t) continue;
            // notes sounding over [t, t1)
            char names[RSVB_MAX_CHORD][32];
            const char *ptr[RSVB_MAX_CHORD];
            long keys[RSVB_MAX_CHORD], cnt = 0;
            rsvb_marks m;
            memset(&m, 0, sizeof(m));
            for (long i = 0; i < n; i++) {
                if (pn[i].on > t || pn[i].off <= t) continue;
                int dup = 0;
                for (long k = 0; k < cnt; k++) if (keys[k] == pn[i].key) dup = 1;
                if (dup || cnt == RSVB_MAX_CHORD) continue;
                // keep keys in ascending order
                long at = cnt++;
                while (at > 0 && keys[at - 1] > pn[i].key) {
                    keys[at] = keys[at - 1];
                    at--;
                }
                keys[at] = pn[i].key;
            }
            if (!cnt) {
                add_rest(dst, p, t1 - t);
            } else {
                for (long k = 0; k < cnt; k++) {
                    rsvb_midi_name(keys[k], s->prefer_flats, names[k], sizeof(names[k]));
                    ptr[k] = names[k];
                    // tied on when the same note sounds past t1 (not struck again at t1)
                    for (long i = 0; i < n; i++)
                        if (pn[i].key == keys[k] && pn[i].on <= t && pn[i].off > t1) {
                            m.tie_mask |= 1u << k;
                            break;
                        }
                }
                rsvb_event(dst, p, t1 - t, cnt, ptr, &m);
            }
            t = t1;
        }
    }
    free(pn);
    free(bounds);
    free(q);
    free(nq);
    free(partof);
    return origin + end;
}
