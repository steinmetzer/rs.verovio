/*
  rs_verovio_engine.h — plain C interface to the Verovio music engraver.

  Threading: all Verovio work runs on one shared worker thread. Requests return
  at once; when a reply is ready the worker calls the notify function (from
  the worker thread), and the caller collects it with rsv_next_reply() on its
  own thread. Replies carry an rsv_result: plain data (drawing paths per page,
  notes and rests with timing and position, systems) that never touches Verovio
  and can be read on any thread until rsv_result_free().

  Units: page coordinates are inches with y pointing down from the page top.
  Musical time is in quarter notes from the start of the score.
*/

#ifndef RS_VEROVIO_ENGINE_H
#define RS_VEROVIO_ENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rsv_engine rsv_engine;
typedef struct rsv_result rsv_result;

/* Called on the worker thread when a reply is waiting. Keep it short
   (for example qelem_set). Never called again after rsv_free() returns. */
typedef void (*rsv_notify_fn)(void *ctx);

/* Folder that holds fonts/ (Verovio's data folder). Call before rsv_new(). */
void rsv_set_resource_path(const char *path);

rsv_engine *rsv_new(rsv_notify_fn notify, void *ctx);
void rsv_free(rsv_engine *e);

typedef struct rsv_params {
    double page_w, page_h;      /* inches; <= 0: convert the source but don't engrave */
    double staff_space;         /* inches; <= 0: default (5.5 mm staff) */
    int    wrap;                /* 0: one long system */
    int    header;              /* title, composer and page numbers from the file */
    double spacing;             /* 0..1; 1 = widths proportional to durations; < 0: default */
    char   font[32];            /* "Leipzig" or "Bravura"; "" = Leipzig */
} rsv_params;

/* Loads MusicXML (also compressed .mxl), MEI, ABC or Plaine & Easie code,
   then engraves it with the given parameters. */
void rsv_request_load(rsv_engine *e, const char *data, long len, const rsv_params *p);
/* Lays the loaded source out again. */
void rsv_request_layout(rsv_engine *e, const rsv_params *p);
/* Writes the loaded source as an A4 PDF (absolute path). */
void rsv_request_pdf(rsv_engine *e, const char *path);
/* Forgets the loaded source. */
void rsv_request_clear(rsv_engine *e);
/* 1 while requests are queued or running. */
int rsv_busy(rsv_engine *e);

enum { RSV_REPLY_RESULT = 1, RSV_REPLY_LOADED, RSV_REPLY_ERROR, RSV_REPLY_PDF };

typedef struct rsv_reply {
    int         kind;           /* RSV_REPLY_* */
    int         ok;
    int         from_load;      /* RESULT/LOADED: answers rsv_request_load */
    char        text[1024];     /* ERROR: message; PDF: path */
    rsv_result *result;         /* RESULT: owned by the caller */
} rsv_reply;

/* Takes the oldest waiting reply; returns 0 when there is none. */
int rsv_next_reply(rsv_engine *e, rsv_reply *out);

/*------------------------------------------------------------------------------
  Results
------------------------------------------------------------------------------*/

void rsv_result_free(rsv_result *r);

long rsv_result_page_count(const rsv_result *r);
void rsv_result_page_size(const rsv_result *r, long page, double *w, double *h);
long rsv_result_system_count(const rsv_result *r);
double rsv_result_length(const rsv_result *r);          /* quarter notes */

/* Receives the paths of a page in pixels (y down). */
typedef struct rsv_sink {
    void *ctx;
    void (*move_to)(void *ctx, double x, double y);
    void (*line_to)(void *ctx, double x, double y);
    void (*curve_to)(void *ctx, double x1, double y1, double x2, double y2,
                     double x3, double y3);
    void (*close_path)(void *ctx);
    /* Ends the current path. Colors are 0..1; stroke_width 0 = no stroke,
       fill_a 0 = no fill. element: index of the note or rest the path belongs
       to, or -1. */
    void (*draw)(void *ctx, long element,
                 double fill_r, double fill_g, double fill_b, double fill_a,
                 double stroke_r, double stroke_g, double stroke_b,
                 double stroke_a, double stroke_width);
} rsv_sink;

/* Paints a page: pixel = (ox + x * scale, oy + y * scale). Paths entirely
   outside the pixel rectangle (clip_x, clip_y, clip_w, clip_h) are skipped. */
void rsv_result_paint_page(const rsv_result *r, long page, const rsv_sink *sink,
                           double scale, double ox, double oy,
                           double clip_x, double clip_y, double clip_w, double clip_h);

enum { RSV_ELEMENT_NOTE = 1, RSV_ELEMENT_REST };

typedef struct rsv_element {
    int    kind;                /* RSV_ELEMENT_* */
    long   page, system, part;  /* part: staff index from the top */
    double x, y, w, h;          /* page inches, y down; w = 0 if never drawn */
    double onset;               /* quarter notes from the score start */
    double duration;            /* written duration, quarter notes */
    double tied_duration;       /* sounding duration incl. ties; 0 = tied continuation */
    double key;                 /* MIDI key, 60.5 = C4 a quarter tone sharp; -1 for rests */
    char   pitch[32];           /* "F#4", "Bb3"; quarter tones: "Cq4" (up), "Bd3" (down) */
    double head_x;              /* left edge of the notehead or rest, page inches */
} rsv_element;

long rsv_result_element_count(const rsv_result *r);
int  rsv_result_element(const rsv_result *r, long index, rsv_element *out);

/* Element under a point of a page (inches), or -1. The smallest match wins. */
long rsv_result_hit(const rsv_result *r, long page, double x, double y, double slack);

/* Cursor position for a time: page, x and the system's vertical extent.
   Returns 0 if the time is outside the score. */
int rsv_result_cursor(const rsv_result *r, double quarters,
                      long *page, double *x, double *y0, double *y1);

/* Sets flags[i] = 1 for elements sounding at the time (onset <= t < onset +
   duration), 0 otherwise. flags must hold rsv_result_element_count() chars. */
void rsv_result_sounding(const rsv_result *r, double quarters, char *flags);

/* Tempo markings of the score, as positions in quarter notes and quarter notes per minute. */
long rsv_result_tempo_count(const rsv_result *r);
int  rsv_result_tempo(const rsv_result *r, long index, double *quarters, double *qpm);
/* Score position reached after ms milliseconds, following the tempo markings;
   default_qpm applies before the first marking (and throughout without any). */
double rsv_result_ms_to_quarters(const rsv_result *r, double ms, double default_qpm);

#ifdef __cplusplus
}
#endif

#endif
