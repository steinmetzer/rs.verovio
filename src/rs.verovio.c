/*
  rs.verovio — music notation display for Max, engraved by Verovio
  (https://github.com/rism-digital/verovio, LGPL v3 or later).

  Reads MusicXML, MEI, ABC and Plaine & Easie files, or builds a score from note
  messages or played notes, wraps the music to the box width at the engraving
  size set by "scale", and stacks box-sized pages vertically. Scrollbars and a
  zoom box (as in rs.waveform) navigate the result; zooming magnifies the
  engraved pages without re-engraving. Clicking a note reports it; a playback
  cursor can follow a position in quarter notes or milliseconds and highlight
  the sounding notes.

  Engraving runs on a worker thread (rs_verovio_engine.cpp). Its replies are
  collected on the main thread by a qelem; the object then only draws a
  recorded display list, so Max stays responsive while a score is engraved.
  The interface code is shared by origin with rs.belle.
*/

#include "ext.h"
#include "ext_obex.h"
#include "ext_path.h"
#include "ext_sysfile.h"
#include "ext_critical.h"
#include "jpatcher_api.h"
#include "jgraphics.h"
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>

#include "rs_verovio_engine.h"
#include "rs_verovio_builder.h"
#include "rs_verovio_recorder.h"

#define RSV_PAGE_GAP            6.0     // pixels between stacked pages (unmagnified)
#define RSV_RELAYOUT_DELAY      120     // ms of quiet before re-engraving after a resize
#define RSV_BUILD_DELAY         30      // ms that note messages are gathered before engraving
#define RSV_RECORD_MIN_INTERVAL 150.    // ms between redraws of a recording at least
#define RSV_HIT_SLACK           3.0     // pixels around a note that still count as a click on it

// Scrollbars and zoom box, sized as in rs.waveform
#define SCROLLBARHEIGHT         15.
#define ZOOMBOXWIDTH            100.
#define SCROLLBARKNOB_MINSIZE   18.
#define SCROLLBARKNOB_THICKNESS 8.
#define ZOOMKNOBSIZE            12.
#define ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE  7
#define ZOOMBOX_MAXIMUM_KNOBPOSITION_SPACE  7

#define RSV_MAX_MAGNIFICATION   8.0     // zoom 1 = 8x, zoom 0 = pages fit the box width
// Max reports one mouse-wheel notch as an increment of about WHEEL_NOTCH (as in
// rs.waveform); each notch scrolls WHEEL_VIEW_FRACTION of the view, so the
// speed feels the same at every zoom and box size. Trackpads send smaller steps.
#define WHEEL_NOTCH             0.039062
#define WHEEL_VIEW_FRACTION     0.15
#define WHEEL_ZOOM_PER_NOTCH    0.04    // zoom change per notch with the option key
#define RSV_PAGING_DELAY        500.    // ms before a held click in a scrollbar track repeats
#define RSV_PAGING_INTERVAL     40.     // ms between repeats

enum { BAR_NONE = 0, BAR_V, BAR_H };
enum { DRAG_NONE = 0, DRAG_VKNOB, DRAG_HKNOB, DRAG_ZOOMKNOB, DRAG_VPAGE, DRAG_HPAGE };

// One scrollbar: its track, its knob, and how far the knob can travel.
typedef struct {
    t_rect track;
    t_rect knob;
    double range;       // knob travel in pixels (0 = everything visible)
    double scrollable;  // content pixels the view can move
} t_rsv_bar;

typedef struct _rsverovio {
    t_jbox      box;
    void       *outlet;
    void       *relayout_clock;
    void       *build_clock;
    void       *paging_clock;
    t_qelem    *relayout_qelem;      // the clocks' work, run on the main thread
    t_qelem    *build_qelem;
    t_qelem    *paging_qelem;
    t_qelem    *reply_qelem;         // set by the engine's worker thread

    rsv_engine *engine;
    rsv_result *result;              // what is drawn; main thread only
    char       *sounding;            // per element, filled in paint
    long        nelements;

    rsv_builder *builder;            // score built from note messages
    t_critical  builder_lock;        // note messages may come from the scheduler
    rsv_recorder *recorder;          // played notes while recording (under builder_lock)
    long        recording;
    long        rec_origin;          // builder end when recording started, in ticks
    void       *rec_clock;           // redraws a recording while notes are held

    // attributes
    t_symbol   *file;
    double      scale;               // engraving size (re-engraves)
    double      zoom;                // 0..1 view magnification (no re-engraving)
    long        wrap;
    double      spacing;             // 0..1, 1 = widths proportional to durations
    t_symbol   *font;
    long        header;              // title, composer from the file
    long        scrollbars;
    long        follow;              // keep the cursor in view
    long        highlight;           // color the notes under the cursor
    double      tempo;               // quarter notes per minute, for cursorms
    long        scoretempo;          // cursorms follows the score's tempo markings
    t_symbol   *quantize;            // record grid, e.g. "1/16"
    long        quantize_ticks;
    long        split;               // MIDI key: lower notes go to part 2
    long        recordwindow;        // bars shown while recording, 0 = all
    long        recordwait;          // recording starts at the first note
    t_jrgba     bgcolor;
    t_jrgba     pagecolor;
    t_jrgba     inkcolor;
    t_jrgba     cursorcolor;
    t_jrgba     highlightcolor;
    t_jrgba     selectioncolor;
    t_jrgba     scrollbarcolor;
    t_jrgba     scrollknobcolor;
    t_jrgba     scrollknobhovercolor;
    t_jrgba     zoomboxcolor;
    t_jrgba     zoomrailcolor;
    t_jrgba     zoomtrackcolor;
    t_jrgba     zoomknobcolor;
    t_jrgba     zoomknobbordercolor;

    // source and layout requests
    long        has_source;          // a score was sent to the engine
    t_symbol   *load_path;           // file of the load in flight ("" = built score)
    double      box_w, box_h;        // box size seen by the last paint
    double      view_w, view_h;      // score area (box minus scrollbars)
    double      req_w, req_h;        // score area of the last request
    double      req_scale;
    long        req_wrap;
    double      req_spacing;
    t_symbol   *req_font;
    long        req_header;
    long        pending;             // a layout request is scheduled

    // view state
    double      scroll_x, scroll_y;  // view origin in content pixels
    double      zoom_anchor_x;       // view point kept still by the next zoom change
    double      zoom_anchor_y;       // (negative = view centre)
    long        loading;             // set while the file attribute is set internally
    long        selected;            // clicked element, -1 = none
    double      cursor_q;            // playback cursor in quarter notes, < 0 = hidden
    double      followed_q;          // cursor position the view last followed

    // scrollbars and zoom box (computed in paint, used by the mouse)
    t_rsv_bar   vbar, hbar;
    t_rect      zoomboxrect;
    t_rect      zoomknobrect;
    long        hover;               // BAR_NONE, BAR_V or BAR_H
    long        drag;                // DRAG_* while the mouse is down
    double      drag_grab;           // mouse offset inside the knob when grabbed
    long        paging_dir;          // -1 / +1 while a track click repeats
    t_pt        mouse_pt;
} t_rsverovio;

static t_class *s_rsverovio_class = NULL;

void *rsverovio_new(t_symbol *s, long argc, t_atom *argv);
void rsverovio_free(t_rsverovio *x);
void rsverovio_paint(t_rsverovio *x, t_object *view);
void rsverovio_mousedown(t_rsverovio *x, t_object *view, t_pt pt, long modifiers);
void rsverovio_mousedrag(t_rsverovio *x, t_object *view, t_pt pt, long modifiers);
void rsverovio_mouseup(t_rsverovio *x, t_object *view, t_pt pt, long modifiers);
void rsverovio_mousemove(t_rsverovio *x, t_object *view, t_pt pt, long modifiers);
void rsverovio_mouseleave(t_rsverovio *x, t_object *view, t_pt pt, long modifiers);
void rsverovio_mousewheel(t_rsverovio *x, t_object *view, t_pt pt, long modifiers, double x_inc, double y_inc);
void rsverovio_assist(t_rsverovio *x, void *b, long m, long a, char *s);
t_max_err rsverovio_notify(t_rsverovio *x, t_symbol *s, t_symbol *msg, void *sender, void *data);

void rsverovio_read(t_rsverovio *x, t_symbol *s);
void rsverovio_doread(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_clear(t_rsverovio *x);
void rsverovio_page(t_rsverovio *x, long page);
void rsverovio_scrollto(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_exportpdf(t_rsverovio *x, t_symbol *s);
void rsverovio_doexportpdf(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_cursor(t_rsverovio *x, double q);
void rsverovio_cursorms(t_rsverovio *x, double ms);
void rsverovio_select(t_rsverovio *x, long index);
void rsverovio_dump(t_rsverovio *x);
void rsverovio_relayout_tick(t_rsverovio *x);
void rsverovio_do_relayout(t_rsverovio *x);
void rsverovio_paging_tick(t_rsverovio *x);
void rsverovio_do_paging(t_rsverovio *x);
void rsverovio_do_replies(t_rsverovio *x);
t_max_err rsverovio_file_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv);
t_max_err rsverovio_zoom_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv);
void rsverovio_newscore(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_clef(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_key(t_rsverovio *x, long fifths);
void rsverovio_time(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_note(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_rest(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_text(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_undo(t_rsverovio *x);
void rsverovio_deletelast(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_write(t_rsverovio *x, t_symbol *s);
void rsverovio_record(t_rsverovio *x, long on);
void rsverovio_midi(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_rec_tick(t_rsverovio *x);
t_max_err rsverovio_quantize_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv);
void rsverovio_dowrite(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv);
void rsverovio_build_tick(t_rsverovio *x);
void rsverovio_do_build(t_rsverovio *x);
t_max_err rsverovio_font_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv);

//----------------------------------------------------------------------------------------------

// Verovio's fonts are in the bundle: rs.verovio.mxo/Contents/Resources/verovio/fonts
static void rsverovio_find_resources(void)
{
    Dl_info info;
    char path[4096];
    char *slash;
    if (!dladdr((const void *)rsverovio_new, &info) || !info.dli_fname)
        return;
    snprintf(path, sizeof(path) - 32, "%s", info.dli_fname);
    for (int i = 0; i < 2; i++)     // strip /MacOS/rs.verovio
        if ((slash = strrchr(path, '/')))
            *slash = 0;
    strcat(path, "/Resources/verovio");
    rsv_set_resource_path(path);
}

void ext_main(void *r)
{
    rsverovio_find_resources();

    t_class *c = class_new("rs.verovio",
                           (method)rsverovio_new,
                           (method)rsverovio_free,
                           sizeof(t_rsverovio),
                           0L,
                           A_GIMME,
                           0);

    c->c_flags |= CLASS_FLAG_NEWDICTIONARY;
    jbox_initclass(c, JBOX_FIXWIDTH);

    class_addmethod(c, (method)rsverovio_paint,      "paint",      A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mousedown,  "mousedown",  A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mousedrag,  "mousedrag",  A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mouseup,    "mouseup",    A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mousemove,  "mousemove",  A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mousemove,  "mouseenter", A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mouseleave, "mouseleave", A_CANT, 0);
    class_addmethod(c, (method)rsverovio_mousewheel, "mousewheel", A_CANT, 0);
    class_addmethod(c, (method)rsverovio_assist,     "assist",     A_CANT, 0);
    class_addmethod(c, (method)rsverovio_notify,     "notify",     A_CANT, 0);

    class_addmethod(c, (method)rsverovio_read,       "read",       A_DEFSYM, 0);
    class_addmethod(c, (method)rsverovio_clear,      "clear",      0);
    class_addmethod(c, (method)rsverovio_page,       "page",       A_LONG, 0);
    class_addmethod(c, (method)rsverovio_scrollto,   "scroll",     A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_exportpdf,  "exportpdf",  A_DEFSYM, 0);
    class_addmethod(c, (method)rsverovio_cursor,     "cursor",     A_FLOAT, 0);
    class_addmethod(c, (method)rsverovio_cursorms,   "cursorms",   A_FLOAT, 0);
    class_addmethod(c, (method)rsverovio_select,     "select",     A_LONG, 0);
    class_addmethod(c, (method)rsverovio_dump,       "dump",       0);
    class_addmethod(c, (method)rsverovio_newscore,   "newscore",   A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_clef,       "clef",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_key,        "keysig",     A_LONG, 0);
    class_addmethod(c, (method)rsverovio_time,       "time",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_note,       "note",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_rest,       "rest",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_text,       "text",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_undo,       "undo",       0);
    class_addmethod(c, (method)rsverovio_deletelast, "deletelast", A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_write,      "write",      A_DEFSYM, 0);
    class_addmethod(c, (method)rsverovio_record,     "record",     A_LONG, 0);
    class_addmethod(c, (method)rsverovio_midi,       "midi",       A_GIMME, 0);
    class_addmethod(c, (method)rsverovio_midi,       "list",       A_GIMME, 0);

    CLASS_ATTR_SYM(c, "file", 0, t_rsverovio, file);
    CLASS_ATTR_LABEL(c, "file", 0, "Score File");
    CLASS_ATTR_ACCESSORS(c, "file", NULL, rsverovio_file_set);
    CLASS_ATTR_SAVE(c, "file", 0);
    CLASS_ATTR_CATEGORY(c, "file", 0, "Score");

    CLASS_ATTR_DOUBLE(c, "scale", 0, t_rsverovio, scale);
    CLASS_ATTR_LABEL(c, "scale", 0, "Engraving Size");
    CLASS_ATTR_DEFAULT(c, "scale", 0, "1.5");
    CLASS_ATTR_FILTER_CLIP(c, "scale", 0.25, 8.0);
    CLASS_ATTR_SAVE(c, "scale", 0);
    CLASS_ATTR_CATEGORY(c, "scale", 0, "Score");

    CLASS_ATTR_DOUBLE(c, "zoom", 0, t_rsverovio, zoom);
    CLASS_ATTR_LABEL(c, "zoom", 0, "Zoom (0-1)");
    CLASS_ATTR_DEFAULT(c, "zoom", 0, "0.");
    CLASS_ATTR_ACCESSORS(c, "zoom", NULL, rsverovio_zoom_set);
    CLASS_ATTR_SAVE(c, "zoom", 0);
    CLASS_ATTR_CATEGORY(c, "zoom", 0, "Score");

    CLASS_ATTR_LONG(c, "wrap", 0, t_rsverovio, wrap);
    CLASS_ATTR_STYLE_LABEL(c, "wrap", 0, "onoff", "Wrap Systems To Box Width");
    CLASS_ATTR_DEFAULT(c, "wrap", 0, "1");
    CLASS_ATTR_SAVE(c, "wrap", 0);
    CLASS_ATTR_CATEGORY(c, "wrap", 0, "Score");

    CLASS_ATTR_DOUBLE(c, "spacing", 0, t_rsverovio, spacing);
    CLASS_ATTR_LABEL(c, "spacing", 0, "Note Spacing (1 = Proportional To Duration)");
    CLASS_ATTR_DEFAULT(c, "spacing", 0, "0.6");
    CLASS_ATTR_FILTER_CLIP(c, "spacing", 0., 1.);
    CLASS_ATTR_SAVE(c, "spacing", 0);
    CLASS_ATTR_CATEGORY(c, "spacing", 0, "Score");

    CLASS_ATTR_SYM(c, "font", 0, t_rsverovio, font);
    CLASS_ATTR_LABEL(c, "font", 0, "Music Font");
    CLASS_ATTR_ENUM(c, "font", 0, "Leipzig Bravura");
    CLASS_ATTR_ACCESSORS(c, "font", NULL, rsverovio_font_set);
    CLASS_ATTR_DEFAULT(c, "font", 0, "Leipzig");
    CLASS_ATTR_SAVE(c, "font", 0);
    CLASS_ATTR_CATEGORY(c, "font", 0, "Score");

    CLASS_ATTR_LONG(c, "header", 0, t_rsverovio, header);
    CLASS_ATTR_STYLE_LABEL(c, "header", 0, "onoff", "Show Title And Composer");
    CLASS_ATTR_DEFAULT(c, "header", 0, "0");
    CLASS_ATTR_SAVE(c, "header", 0);
    CLASS_ATTR_CATEGORY(c, "header", 0, "Score");

    CLASS_ATTR_DOUBLE(c, "tempo", 0, t_rsverovio, tempo);
    CLASS_ATTR_LABEL(c, "tempo", 0, "Tempo (Quarters Per Minute, For cursorms)");
    CLASS_ATTR_DEFAULT(c, "tempo", 0, "120.");
    CLASS_ATTR_FILTER_MIN(c, "tempo", 1.);
    CLASS_ATTR_SAVE(c, "tempo", 0);
    CLASS_ATTR_CATEGORY(c, "tempo", 0, "Playback");

    CLASS_ATTR_LONG(c, "scoretempo", 0, t_rsverovio, scoretempo);
    CLASS_ATTR_STYLE_LABEL(c, "scoretempo", 0, "onoff", "cursorms Follows The Score's Tempo Markings");
    CLASS_ATTR_DEFAULT(c, "scoretempo", 0, "1");
    CLASS_ATTR_SAVE(c, "scoretempo", 0);
    CLASS_ATTR_CATEGORY(c, "scoretempo", 0, "Playback");

    CLASS_ATTR_SYM(c, "quantize", 0, t_rsverovio, quantize);
    CLASS_ATTR_LABEL(c, "quantize", 0, "Record Quantize Grid (e.g. 1/16)");
    CLASS_ATTR_ACCESSORS(c, "quantize", NULL, rsverovio_quantize_set);
    CLASS_ATTR_DEFAULT(c, "quantize", 0, "1/16");
    CLASS_ATTR_SAVE(c, "quantize", 0);
    CLASS_ATTR_CATEGORY(c, "quantize", 0, "Record");

    CLASS_ATTR_LONG(c, "split", 0, t_rsverovio, split);
    CLASS_ATTR_LABEL(c, "split", 0, "Record Split Key (Lower Notes To Part 2, 0 = Off)");
    CLASS_ATTR_DEFAULT(c, "split", 0, "60");
    CLASS_ATTR_FILTER_CLIP(c, "split", 0, 127);
    CLASS_ATTR_SAVE(c, "split", 0);
    CLASS_ATTR_CATEGORY(c, "split", 0, "Record");

    CLASS_ATTR_LONG(c, "recordwindow", 0, t_rsverovio, recordwindow);
    CLASS_ATTR_LABEL(c, "recordwindow", 0, "Bars Shown While Recording (0 = All)");
    CLASS_ATTR_DEFAULT(c, "recordwindow", 0, "8");
    CLASS_ATTR_FILTER_MIN(c, "recordwindow", 0);
    CLASS_ATTR_SAVE(c, "recordwindow", 0);
    CLASS_ATTR_CATEGORY(c, "recordwindow", 0, "Record");

    CLASS_ATTR_LONG(c, "recordwait", 0, t_rsverovio, recordwait);
    CLASS_ATTR_STYLE_LABEL(c, "recordwait", 0, "onoff", "Recording Starts At The First Note");
    CLASS_ATTR_DEFAULT(c, "recordwait", 0, "1");
    CLASS_ATTR_SAVE(c, "recordwait", 0);
    CLASS_ATTR_CATEGORY(c, "recordwait", 0, "Record");

    CLASS_ATTR_LONG(c, "follow", 0, t_rsverovio, follow);
    CLASS_ATTR_STYLE_LABEL(c, "follow", 0, "onoff", "Scroll To Follow The Cursor");
    CLASS_ATTR_DEFAULT(c, "follow", 0, "1");
    CLASS_ATTR_SAVE(c, "follow", 0);
    CLASS_ATTR_CATEGORY(c, "follow", 0, "Playback");

    CLASS_ATTR_LONG(c, "highlight", 0, t_rsverovio, highlight);
    CLASS_ATTR_STYLE_LABEL(c, "highlight", 0, "onoff", "Highlight Notes Under The Cursor");
    CLASS_ATTR_DEFAULT(c, "highlight", 0, "1");
    CLASS_ATTR_SAVE(c, "highlight", 0);
    CLASS_ATTR_CATEGORY(c, "highlight", 0, "Playback");

    CLASS_ATTR_LONG(c, "scrollbars", 0, t_rsverovio, scrollbars);
    CLASS_ATTR_STYLE_LABEL(c, "scrollbars", 0, "onoff", "Show Scrollbars And Zoom Box");
    CLASS_ATTR_DEFAULT(c, "scrollbars", 0, "1");
    CLASS_ATTR_SAVE(c, "scrollbars", 0);
    CLASS_ATTR_CATEGORY(c, "scrollbars", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "bgcolor", 0, t_rsverovio, bgcolor);
    CLASS_ATTR_STYLE_LABEL(c, "bgcolor", 0, "rgba", "Background Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "bgcolor", 0, "0.75 0.75 0.75 1.");
    CLASS_ATTR_CATEGORY(c, "bgcolor", 0, "Color");

    CLASS_ATTR_RGBA(c, "pagecolor", 0, t_rsverovio, pagecolor);
    CLASS_ATTR_STYLE_LABEL(c, "pagecolor", 0, "rgba", "Page Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "pagecolor", 0, "1. 1. 1. 1.");
    CLASS_ATTR_CATEGORY(c, "pagecolor", 0, "Color");

    CLASS_ATTR_RGBA(c, "inkcolor", 0, t_rsverovio, inkcolor);
    CLASS_ATTR_STYLE_LABEL(c, "inkcolor", 0, "rgba", "Ink Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "inkcolor", 0, "0. 0. 0. 1.");
    CLASS_ATTR_CATEGORY(c, "inkcolor", 0, "Color");

    CLASS_ATTR_RGBA(c, "cursorcolor", 0, t_rsverovio, cursorcolor);
    CLASS_ATTR_STYLE_LABEL(c, "cursorcolor", 0, "rgba", "Cursor Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "cursorcolor", 0, "0.23 0.6 0.99 0.8");
    CLASS_ATTR_CATEGORY(c, "cursorcolor", 0, "Color");

    CLASS_ATTR_RGBA(c, "highlightcolor", 0, t_rsverovio, highlightcolor);
    CLASS_ATTR_STYLE_LABEL(c, "highlightcolor", 0, "rgba", "Sounding Note Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "highlightcolor", 0, "0.1 0.45 0.9 1.");
    CLASS_ATTR_CATEGORY(c, "highlightcolor", 0, "Color");

    CLASS_ATTR_RGBA(c, "selectioncolor", 0, t_rsverovio, selectioncolor);
    CLASS_ATTR_STYLE_LABEL(c, "selectioncolor", 0, "rgba", "Clicked Note Color");
    CLASS_ATTR_DEFAULT_SAVE_PAINT(c, "selectioncolor", 0, "0.9 0.35 0.1 1.");
    CLASS_ATTR_CATEGORY(c, "selectioncolor", 0, "Color");

    // Same names and defaults as rs.waveform
    CLASS_ATTR_RGBA(c, "scrollbarcolor", 0, t_rsverovio, scrollbarcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "scrollbarcolor", 0, "0.98 0.98 0.98 0.98");
    CLASS_ATTR_STYLE_LABEL(c, "scrollbarcolor", 0, "rgba", "Scrollbar Background Color");
    CLASS_ATTR_CATEGORY(c, "scrollbarcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "scrollknobcolor", 0, t_rsverovio, scrollknobcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "scrollknobcolor", 0, "0.761 0.761 0.761 1.");
    CLASS_ATTR_STYLE_LABEL(c, "scrollknobcolor", 0, "rgba", "Scrollbar Knob Color");
    CLASS_ATTR_CATEGORY(c, "scrollknobcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "scrollknobhovercolor", 0, t_rsverovio, scrollknobhovercolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "scrollknobhovercolor", 0, "0.49 0.49 0.49 1.");
    CLASS_ATTR_STYLE_LABEL(c, "scrollknobhovercolor", 0, "rgba", "Scrollbar Knob Hover Color");
    CLASS_ATTR_CATEGORY(c, "scrollknobhovercolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "zoomboxcolor", 0, t_rsverovio, zoomboxcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "zoomboxcolor", 0, "1. 1. 1. 1.");
    CLASS_ATTR_STYLE_LABEL(c, "zoomboxcolor", 0, "rgba", "Zoom Slider Background Color");
    CLASS_ATTR_CATEGORY(c, "zoomboxcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "zoomrailcolor", 0, t_rsverovio, zoomrailcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "zoomrailcolor", 0, "0.23 0.6 0.99 1.");
    CLASS_ATTR_STYLE_LABEL(c, "zoomrailcolor", 0, "rgba", "Zoom Rail Color (Left of Knob)");
    CLASS_ATTR_CATEGORY(c, "zoomrailcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "zoomtrackcolor", 0, t_rsverovio, zoomtrackcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "zoomtrackcolor", 0, "0.69 0.69 0.69 1.");
    CLASS_ATTR_STYLE_LABEL(c, "zoomtrackcolor", 0, "rgba", "Zoom Rail Color (Right of Knob)");
    CLASS_ATTR_CATEGORY(c, "zoomtrackcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "zoomknobcolor", 0, t_rsverovio, zoomknobcolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "zoomknobcolor", 0, "1. 1. 1. 1.");
    CLASS_ATTR_STYLE_LABEL(c, "zoomknobcolor", 0, "rgba", "Zoom Knob Color");
    CLASS_ATTR_CATEGORY(c, "zoomknobcolor", 0, "Scrollbar");

    CLASS_ATTR_RGBA(c, "zoomknobbordercolor", 0, t_rsverovio, zoomknobbordercolor);
    CLASS_ATTR_DEFAULTNAME_SAVE_PAINT(c, "zoomknobbordercolor", 0, "0. 0. 0. 0.3");
    CLASS_ATTR_STYLE_LABEL(c, "zoomknobbordercolor", 0, "rgba", "Zoom Knob Border Color");
    CLASS_ATTR_CATEGORY(c, "zoomknobbordercolor", 0, "Scrollbar");

    CLASS_ATTR_DEFAULT(c, "patching_rect", 0, "0. 0. 400. 300.");

    class_register(CLASS_BOX, c);
    s_rsverovio_class = c;
}

//----------------------------------------------------------------------------------------------

// Called by the engine's worker thread: only hand over to the main thread.
static void rsverovio_engine_notify(void *ctx)
{
    qelem_set(((t_rsverovio *)ctx)->reply_qelem);
}

void *rsverovio_new(t_symbol *s, long argc, t_atom *argv)
{
    t_rsverovio *x = NULL;
    t_dictionary *d = NULL;

    if (!(d = object_dictionaryarg(argc, argv)))
        return NULL;

    x = (t_rsverovio *)object_alloc(s_rsverovio_class);
    if (!x)
        return NULL;

    long boxflags = 0
                  | JBOX_DRAWFIRSTIN
                  | JBOX_NODRAWBOX
                  | JBOX_DRAWINLAST
                  | JBOX_GROWBOTH
                  ;
    jbox_new(&x->box, boxflags, argc, argv);
    x->box.b_firstin = (t_object *)x;

    x->outlet = outlet_new((t_object *)x, NULL);
    x->build_clock = clock_new((t_object *)x, (method)rsverovio_build_tick);
    x->relayout_clock = clock_new((t_object *)x, (method)rsverovio_relayout_tick);
    x->paging_clock = clock_new((t_object *)x, (method)rsverovio_paging_tick);
    x->build_qelem = qelem_new((t_object *)x, (method)rsverovio_do_build);
    x->relayout_qelem = qelem_new((t_object *)x, (method)rsverovio_do_relayout);
    x->paging_qelem = qelem_new((t_object *)x, (method)rsverovio_do_paging);
    x->reply_qelem = qelem_new((t_object *)x, (method)rsverovio_do_replies);

    x->result = NULL;
    x->sounding = NULL;
    x->nelements = 0;

    x->file = gensym("");
    x->scale = 1.5;
    x->zoom = 0;
    x->wrap = 1;
    x->builder = rsvb_new();
    critical_new(&x->builder_lock);
    x->recorder = rsvr_new();
    x->recording = 0;
    x->rec_origin = 0;
    x->rec_clock = clock_new((t_object *)x, (method)rsverovio_rec_tick);
    x->quantize = gensym("1/16");
    x->quantize_ticks = RSVB_TICKS_PER_WHOLE / 16;
    x->split = 60;
    x->recordwindow = 8;
    x->recordwait = 1;
    x->spacing = 0.6;
    x->font = gensym("Leipzig");
    x->header = 0;
    x->scrollbars = 1;
    x->follow = 1;
    x->highlight = 1;
    x->tempo = 120.;
    x->scoretempo = 1;
    x->has_source = 0;
    x->load_path = gensym("");
    x->box_w = x->box_h = 0;
    x->view_w = x->view_h = 0;
    x->req_w = x->req_h = -1;
    x->req_scale = 0;
    x->req_wrap = -1;
    x->req_spacing = -1;
    x->req_font = NULL;
    x->req_header = -1;
    x->pending = 0;
    x->scroll_x = x->scroll_y = 0;
    x->zoom_anchor_x = x->zoom_anchor_y = -1;
    x->loading = 0;
    x->selected = -1;
    x->cursor_q = -1;
    x->followed_q = -1;
    x->hover = BAR_NONE;
    x->drag = DRAG_NONE;
    x->paging_dir = 0;

    x->engine = rsv_new(rsverovio_engine_notify, x);

    attr_dictionary_process(x, d);   // may set "file", which defers a read
    jbox_ready(&x->box);
    return x;
}

void rsverovio_free(t_rsverovio *x)
{
    jbox_free(&x->box);
    // After rsv_free() returns the worker never calls back, so the qelem can go.
    if (x->engine)
        rsv_free(x->engine);
    object_free(x->relayout_clock);
    object_free(x->paging_clock);
    object_free(x->build_clock);
    object_free(x->rec_clock);
    qelem_free(x->relayout_qelem);   // also cancels pending work
    qelem_free(x->paging_qelem);
    qelem_free(x->build_qelem);
    qelem_free(x->reply_qelem);
    rsv_result_free(x->result);
    if (x->sounding)
        sysmem_freeptr(x->sounding);
    rsvb_free(x->builder);
    rsvr_free(x->recorder);
    critical_free(x->builder_lock);
}

void rsverovio_assist(t_rsverovio *x, void *b, long m, long a, char *s)
{
    if (m == ASSIST_INLET)
        sprintf(s, "read, write, note, rest, text, undo, deletelast, record, midi, cursor, cursorms, dump, page, exportpdf");
    else
        sprintf(s, "click, note (dump), pages, systems, length, tempi, record, read, write, exportpdf, error");
}

//----------------------------------------------------------------------------------------------
// Geometry

static double rsverovio_magnification(double zoom)
{
    return pow(RSV_MAX_MAGNIFICATION, CLAMP(zoom, 0., 1.));
}

// Pixels per inch for layout (box-sized pages) and for drawing (magnified).
static double rsverovio_layout_ppi(t_rsverovio *x)
{
    return 72.0 * x->scale;
}

static double rsverovio_draw_ppi(t_rsverovio *x)
{
    return rsverovio_layout_ppi(x) * rsverovio_magnification(x->zoom);
}

static double rsverovio_gap(t_rsverovio *x)
{
    return RSV_PAGE_GAP * rsverovio_magnification(x->zoom);
}

// Top of a page in content pixels.
static double rsverovio_page_top(t_rsverovio *x, long page)
{
    double s = rsverovio_draw_ppi(x), y = 0, w, h;
    for (long i = 0; i < page; i++) {
        rsv_result_page_size(x->result, i, &w, &h);
        y += h * s + rsverovio_gap(x);
    }
    return y;
}

static void rsverovio_content_size(t_rsverovio *x, double *cw, double *ch)
{
    double s = rsverovio_draw_ppi(x), w, h, maxw = 0, total = 0;
    long n = rsv_result_page_count(x->result);
    for (long i = 0; i < n; i++) {
        rsv_result_page_size(x->result, i, &w, &h);
        total += h * s + (i ? rsverovio_gap(x) : 0);
        if (w * s > maxw) maxw = w * s;
    }
    *cw = maxw;
    *ch = total;
}

static void rsverovio_clamp_scroll(t_rsverovio *x)
{
    double cw, ch;
    rsverovio_content_size(x, &cw, &ch);
    x->scroll_x = CLAMP(x->scroll_x, 0., MAX(0., cw - x->view_w));
    x->scroll_y = CLAMP(x->scroll_y, 0., MAX(0., ch - x->view_h));
}

// The score area is the box minus the scrollbars (right and bottom).
static void rsverovio_calc_view(t_rsverovio *x, double box_w, double box_h)
{
    double bar = x->scrollbars ? SCROLLBARHEIGHT : 0.;
    x->box_w = box_w;
    x->box_h = box_h;
    x->view_w = MAX(1., box_w - bar);
    x->view_h = MAX(1., box_h - bar);
}

// Knob geometry for one bar, as rs.waveform: 3 px inset, rounded knob whose
// length shows the visible fraction.
static void rsverovio_calc_bar(t_rsv_bar *b, int vertical, double view, double content, double scroll)
{
    double track_len = (vertical ? b->track.height : b->track.width) - 6.;
    double knob_len = track_len;

    b->scrollable = MAX(0., content - view);
    if (b->scrollable > 0 && content > 0)
        knob_len = MAX(SCROLLBARKNOB_MINSIZE, track_len * view / content);
    knob_len = MIN(knob_len, track_len);
    b->range = MAX(0., track_len - knob_len);

    double pos = b->scrollable > 0 ? scroll / b->scrollable * b->range : 0.;
    if (vertical) {
        b->knob.x = b->track.x + (SCROLLBARHEIGHT - SCROLLBARKNOB_THICKNESS) / 2.;
        b->knob.y = b->track.y + 3. + pos;
        b->knob.width = SCROLLBARKNOB_THICKNESS;
        b->knob.height = knob_len;
    } else {
        b->knob.x = b->track.x + 3. + pos;
        b->knob.y = b->track.y + (SCROLLBARHEIGHT - SCROLLBARKNOB_THICKNESS) / 2.;
        b->knob.width = knob_len;
        b->knob.height = SCROLLBARKNOB_THICKNESS;
    }
}

static void rsverovio_calc_bars(t_rsverovio *x)
{
    double cw, ch, W = x->box_w, H = x->box_h, B = SCROLLBARHEIGHT;
    rsverovio_content_size(x, &cw, &ch);

    x->vbar.track.x = W - B;
    x->vbar.track.y = 0;
    x->vbar.track.width = B;
    x->vbar.track.height = MAX(0., H - B);
    rsverovio_calc_bar(&x->vbar, 1, x->view_h, ch, x->scroll_y);

    x->hbar.track.x = 0;
    x->hbar.track.y = H - B;
    x->hbar.track.width = MAX(0., W - ZOOMBOXWIDTH);
    x->hbar.track.height = B;
    rsverovio_calc_bar(&x->hbar, 0, x->view_w, cw, x->scroll_x);

    x->zoomboxrect.x = W - ZOOMBOXWIDTH;
    x->zoomboxrect.y = H - B;
    x->zoomboxrect.width = ZOOMBOXWIDTH;
    x->zoomboxrect.height = B;

    x->zoomknobrect.x = x->zoomboxrect.x + ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE
        + CLAMP(x->zoom, 0., 1.) * (ZOOMBOXWIDTH - ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE
                                    - ZOOMBOX_MAXIMUM_KNOBPOSITION_SPACE - ZOOMKNOBSIZE);
    x->zoomknobrect.y = x->zoomboxrect.y + (B - ZOOMKNOBSIZE) / 2.;
    x->zoomknobrect.width = ZOOMKNOBSIZE;
    x->zoomknobrect.height = ZOOMKNOBSIZE;
}

static double rsverovio_zoomknob_to_zoom(t_rsverovio *x, double knob_x)
{
    double travel = ZOOMBOXWIDTH - ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE
                  - ZOOMBOX_MAXIMUM_KNOBPOSITION_SPACE - ZOOMKNOBSIZE;
    return CLAMP((knob_x - x->zoomboxrect.x - ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE) / travel, 0., 1.);
}

//----------------------------------------------------------------------------------------------
// Engine requests and replies

static void rsverovio_current_params(t_rsverovio *x, rsv_params *p)
{
    double s = rsverovio_layout_ppi(x);
    memset(p, 0, sizeof(*p));
    // before the first paint the size is unknown: convert only, engrave later
    p->page_w = x->view_w > 1 ? x->view_w / s : 0;
    p->page_h = x->view_h > 1 ? x->view_h / s : 0;
    p->staff_space = 0;
    p->wrap = x->wrap != 0;
    p->spacing = x->spacing;
    p->header = x->header != 0;
    strncpy_zero(p->font, x->font->s_name, sizeof(p->font));
}

static void rsverovio_mark_requested(t_rsverovio *x)
{
    x->req_w = x->view_w > 1 ? x->view_w : -1;
    x->req_h = x->view_h > 1 ? x->view_h : -1;
    x->req_scale = x->scale;
    x->req_wrap = x->wrap;
    x->req_spacing = x->spacing;
    x->req_font = x->font;
    x->req_header = x->header;
}

static int rsverovio_needs_layout(t_rsverovio *x)
{
    return x->has_source && x->view_w > 1 && x->view_h > 1 &&
        (x->view_w != x->req_w || x->view_h != x->req_h ||
         x->scale != x->req_scale || x->wrap != x->req_wrap ||
         x->spacing != x->req_spacing || x->font != x->req_font || x->header != x->req_header);
}

static void rsverovio_load(t_rsverovio *x, const char *data, long len, t_symbol *origin)
{
    rsv_params p;
    rsverovio_current_params(x, &p);
    rsv_request_load(x->engine, data, len, &p);
    rsverovio_mark_requested(x);
    x->has_source = 1;
    x->load_path = origin;
    jbox_redraw(&x->box);
}

static void rsverovio_schedule_layout(t_rsverovio *x)
{
    x->pending = 1;
    clock_delay(x->relayout_clock, RSV_RELAYOUT_DELAY);
    jbox_redraw(&x->box);
}

// Clocks fire on the scheduler thread when Overdrive is on: they only queue
// the work, which qelems run on the main thread.
void rsverovio_relayout_tick(t_rsverovio *x)
{
    qelem_set(x->relayout_qelem);
}

void rsverovio_do_relayout(t_rsverovio *x)
{
    rsv_params p;
    x->pending = 0;
    if (!rsverovio_needs_layout(x))
        return;
    rsverovio_current_params(x, &p);
    rsv_request_layout(x->engine, &p);
    rsverovio_mark_requested(x);
    jbox_redraw(&x->box);
}

static void rsverovio_error(t_rsverovio *x, const char *text)
{
    t_atom a;
    atom_setsym(&a, gensym(text));
    outlet_anything(x->outlet, gensym("error"), 1, &a);
    object_error((t_object *)x, "%s", text);
}

static void rsverovio_output_read(t_rsverovio *x, int ok)
{
    t_atom a[2];
    if (x->load_path == gensym(""))
        return;   // built from messages
    atom_setsym(a, x->load_path);
    atom_setlong(a + 1, ok);
    outlet_anything(x->outlet, gensym("read"), 2, a);
}

static void rsverovio_set_result(t_rsverovio *x, rsv_result *r, int new_score)
{
    t_atom a;
    long n = rsv_result_element_count(r);

    rsv_result_free(x->result);
    x->result = r;
    if (x->sounding)
        sysmem_freeptr(x->sounding);
    x->sounding = n > 0 ? (char *)sysmem_newptrclear(n) : NULL;
    x->nelements = x->sounding ? n : 0;
    // element indices stay the same while only the layout changes
    if (new_score || x->selected >= x->nelements)
        x->selected = -1;
    x->followed_q = -1;   // follow the cursor again in the new layout
    rsverovio_clamp_scroll(x);

    atom_setlong(&a, rsv_result_page_count(r));
    outlet_anything(x->outlet, gensym("pages"), 1, &a);
    atom_setlong(&a, rsv_result_system_count(r));
    outlet_anything(x->outlet, gensym("systems"), 1, &a);
    atom_setfloat(&a, rsv_result_length(r));
    outlet_anything(x->outlet, gensym("length"), 1, &a);

    // tempo markings as "tempi <quarters> <qpm> ..." (nothing when there are none)
    long nt = rsv_result_tempo_count(r);
    if (nt > 0) {
        t_atom *ta = (t_atom *)sysmem_newptr(sizeof(t_atom) * nt * 2);
        if (ta) {
            for (long i = 0; i < nt; i++) {
                double q, qpm;
                rsv_result_tempo(r, i, &q, &qpm);
                atom_setfloat(ta + 2 * i, q);
                atom_setfloat(ta + 2 * i + 1, qpm);
            }
            outlet_anything(x->outlet, gensym("tempi"), nt * 2, ta);
            sysmem_freeptr(ta);
        }
    }
    jbox_redraw(&x->box);
}

void rsverovio_do_replies(t_rsverovio *x)
{
    rsv_reply r;
    while (rsv_next_reply(x->engine, &r)) {
        switch (r.kind) {
            case RSV_REPLY_RESULT:
                if (r.from_load) {
                    x->scroll_x = x->scroll_y = 0;
                    rsverovio_output_read(x, r.ok);
                }
                rsverovio_set_result(x, r.result, r.from_load);
                break;
            case RSV_REPLY_LOADED:
                rsverovio_output_read(x, 1);   // engraved once the box size is known
                break;
            case RSV_REPLY_ERROR: {
                char msg[1200];
                rsverovio_output_read(x, 0);
                if (x->load_path != gensym(""))
                    snprintf(msg, sizeof(msg), "%s: %s", x->load_path->s_name, r.text);
                else
                    snprintf(msg, sizeof(msg), "%s", r.text);
                rsverovio_error(x, msg);
                rsv_result_free(r.result);
                break;
            }
            case RSV_REPLY_PDF: {
                t_atom a[2];
                atom_setsym(a, gensym(r.text));
                atom_setlong(a + 1, r.ok);
                outlet_anything(x->outlet, gensym("exportpdf"), 2, a);
                if (!r.ok)
                    rsverovio_error(x, "PDF export failed");
                rsv_result_free(r.result);
                break;
            }
            default:
                rsv_result_free(r.result);
        }
    }
    jbox_redraw(&x->box);
}

//----------------------------------------------------------------------------------------------
// Drawing: recorded paths -> jgraphics

typedef struct {
    t_rsverovio   *x;
    t_jgraphics *g;
} t_rsverovio_paint_ctx;

static void sink_move_to(void *c, double x, double y)
{
    jgraphics_move_to(((t_rsverovio_paint_ctx *)c)->g, x, y);
}

static void sink_line_to(void *c, double x, double y)
{
    jgraphics_line_to(((t_rsverovio_paint_ctx *)c)->g, x, y);
}

static void sink_curve_to(void *c, double x1, double y1, double x2, double y2, double x3, double y3)
{
    jgraphics_curve_to(((t_rsverovio_paint_ctx *)c)->g, x1, y1, x2, y2, x3, y3);
}

static void sink_close_path(void *c)
{
    jgraphics_close_path(((t_rsverovio_paint_ctx *)c)->g);
}

// Verovio engraves in black; black becomes the ink color (or the selection /
// highlight color for a clicked or sounding note), other colors stay.
static void sink_color(t_rsverovio_paint_ctx *p, long element, double r, double g, double b, double a, t_jrgba *out)
{
    t_rsverovio *x = p->x;
    if (r < 0.001 && g < 0.001 && b < 0.001) {
        if (element >= 0 && element == x->selected)
            *out = x->selectioncolor;
        else if (element >= 0 && element < x->nelements && x->sounding[element])
            *out = x->highlightcolor;
        else
            *out = x->inkcolor;
        out->alpha *= a;
    } else {
        out->red = r; out->green = g; out->blue = b; out->alpha = a;
    }
}

static void sink_draw(void *c, long element,
                      double fr, double fg, double fb, double fa,
                      double sr, double sg, double sb, double sa, double sw)
{
    t_rsverovio_paint_ctx *p = (t_rsverovio_paint_ctx *)c;
    t_jrgba col;
    int fill = fa > 0, stroke = sw > 0 && sa > 0;

    if (fill) {
        sink_color(p, element, fr, fg, fb, fa, &col);
        jgraphics_set_source_jrgba(p->g, &col);
        if (stroke)
            jgraphics_fill_preserve(p->g);
        else
            jgraphics_fill(p->g);
    }
    if (stroke) {
        sink_color(p, element, sr, sg, sb, sa, &col);
        jgraphics_set_source_jrgba(p->g, &col);
        jgraphics_set_line_width(p->g, sw);
        jgraphics_stroke(p->g);
    }
    if (!fill && !stroke)
        jgraphics_new_path(p->g);
}

static void rsverovio_paint_scrollbar(t_rsverovio *x, t_jgraphics *g, t_rsv_bar *b, long which)
{
    jgraphics_set_source_jrgba(g, &x->scrollbarcolor);
    jgraphics_rectangle(g, b->track.x, b->track.y, b->track.width, b->track.height);
    jgraphics_fill(g);

    if (b->scrollable > 0) {
        int hot = x->hover == which
               || (which == BAR_V && x->drag == DRAG_VKNOB)
               || (which == BAR_H && x->drag == DRAG_HKNOB);
        jgraphics_set_source_jrgba(g, hot ? &x->scrollknobhovercolor : &x->scrollknobcolor);
        jgraphics_rectangle_rounded(g, b->knob.x, b->knob.y, b->knob.width, b->knob.height, 8, 8);
        jgraphics_fill(g);
    }
}

static void rsverovio_paint_zoombox(t_rsverovio *x, t_jgraphics *g)
{
    t_rect r = x->zoomboxrect, k = x->zoomknobrect;
    double rail = 3.;
    double rail_y = r.y + r.height / 2 - rail / 2;
    double rail_left = r.x + ZOOMBOX_MINIMUM_KNOBPOSITION_SPACE;
    double rail_right = r.x + r.width - ZOOMBOX_MAXIMUM_KNOBPOSITION_SPACE;
    double knob_mid = k.x + ZOOMKNOBSIZE / 2;

    jgraphics_set_source_jrgba(g, &x->zoomboxcolor);
    jgraphics_rectangle(g, r.x, r.y, r.width, r.height);
    jgraphics_fill(g);

    jgraphics_set_source_jrgba(g, &x->zoomrailcolor);
    jgraphics_rectangle_rounded(g, rail_left, rail_y, MAX(0., knob_mid - rail_left), rail, 3, 3);
    jgraphics_fill(g);

    jgraphics_set_source_jrgba(g, &x->zoomtrackcolor);
    jgraphics_rectangle_rounded(g, knob_mid, rail_y, MAX(0., rail_right - knob_mid), rail, 3, 3);
    jgraphics_fill(g);

    // pressed: 10% darker
    t_jrgba kc = x->zoomknobcolor;
    if (x->drag == DRAG_ZOOMKNOB) {
        kc.red *= 0.9; kc.green *= 0.9; kc.blue *= 0.9;
    }
    jgraphics_set_source_jrgba(g, &kc);
    jgraphics_ellipse(g, k.x, k.y, ZOOMKNOBSIZE, ZOOMKNOBSIZE);
    jgraphics_fill(g);

    jgraphics_set_line_width(g, 0.5);
    jgraphics_set_source_jrgba(g, &x->zoomknobbordercolor);
    jgraphics_ellipse(g, k.x, k.y, ZOOMKNOBSIZE, ZOOMKNOBSIZE);
    jgraphics_stroke(g);
}

// The cursor in content pixels: x and the staff area of its system.
static int rsverovio_cursor_rect(t_rsverovio *x, double *cx, double *top, double *bottom)
{
    long page;
    double px, y0, y1, s = rsverovio_draw_ppi(x), pt;
    if (x->cursor_q < 0 || !x->result ||
        !rsv_result_cursor(x->result, x->cursor_q, &page, &px, &y0, &y1))
        return 0;
    pt = rsverovio_page_top(x, page);
    *cx = px * s;
    *top = pt + y0 * s;
    *bottom = pt + y1 * s;
    return 1;
}

// Scrolls once per cursor position when the cursor's system leaves the view,
// so the view can still be scrolled by hand while the cursor stands still.
static void rsverovio_follow_cursor(t_rsverovio *x)
{
    double cx, top, bottom, margin;
    if (!x->follow || x->cursor_q < 0 || x->cursor_q == x->followed_q)
        return;
    x->followed_q = x->cursor_q;
    if (!rsverovio_cursor_rect(x, &cx, &top, &bottom))
        return;
    margin = MIN(20., x->view_h * 0.1);
    if (top < x->scroll_y || bottom > x->scroll_y + x->view_h)
        x->scroll_y = top - margin;
    if (cx < x->scroll_x || cx > x->scroll_x + x->view_w)
        x->scroll_x = cx - x->view_w * 0.1;
    rsverovio_clamp_scroll(x);
}

void rsverovio_paint(t_rsverovio *x, t_object *view)
{
    t_rect rect;
    t_jgraphics *g = (t_jgraphics *)patcherview_get_jgraphics(view);
    jbox_get_rect_for_view((t_object *)x, view, &rect);

    rsverovio_calc_view(x, rect.width, rect.height);

    // A changed score area, scale or wrap means a new layout (debounced).
    if (!x->pending && rsverovio_needs_layout(x)) {
        x->pending = 1;
        clock_delay(x->relayout_clock, RSV_RELAYOUT_DELAY);
    }

    jgraphics_set_source_jrgba(g, &x->bgcolor);
    jgraphics_rectangle(g, 0, 0, rect.width, rect.height);
    jgraphics_fill(g);

    rsverovio_clamp_scroll(x);
    rsverovio_follow_cursor(x);

    if (x->sounding) {
        if (x->highlight && x->cursor_q >= 0)
            rsv_result_sounding(x->result, x->cursor_q, x->sounding);
        else
            memset(x->sounding, 0, (size_t)x->nelements);
    }

    long pages = rsv_result_page_count(x->result);
    if (pages > 0) {
        double s = rsverovio_draw_ppi(x);
        double y = -x->scroll_y, ox = -x->scroll_x, w, h;
        t_rsverovio_paint_ctx ctx;
        rsv_sink sink;

        ctx.x = x;
        ctx.g = g;
        sink.ctx = &ctx;
        sink.move_to = sink_move_to;
        sink.line_to = sink_line_to;
        sink.curve_to = sink_curve_to;
        sink.close_path = sink_close_path;
        sink.draw = sink_draw;

        jgraphics_new_path(g);
        for (long i = 0; i < pages && y < x->view_h; i++) {
            rsv_result_page_size(x->result, i, &w, &h);
            double ph = h * s;
            if (y + ph > 0) {
                jgraphics_set_source_jrgba(g, &x->pagecolor);
                jgraphics_rectangle(g, ox, y, w * s, ph);
                jgraphics_fill(g);
                rsv_result_paint_page(x->result, i, &sink, s, ox, y, 0, 0, x->view_w, x->view_h);
            }
            y += ph + rsverovio_gap(x);
        }

        double cx, top, bottom;
        if (rsverovio_cursor_rect(x, &cx, &top, &bottom)) {
            double pad = 4. * rsverovio_magnification(x->zoom);
            jgraphics_set_source_jrgba(g, &x->cursorcolor);
            jgraphics_set_line_width(g, MAX(1.5, s * 0.02));
            jgraphics_move_to(g, cx - x->scroll_x, top - pad - x->scroll_y);
            jgraphics_line_to(g, cx - x->scroll_x, bottom + pad - x->scroll_y);
            jgraphics_stroke(g);
        }
    }

    // Status text while engraving, or when nothing is loaded.
    int busy = x->pending || rsv_busy(x->engine);
    if (busy || (pages <= 0 && !x->has_source)) {
        const char *msg = busy ? "engraving…" : "rs.verovio — read a MusicXML or MEI file, or send notes";
        t_jrgba col = x->inkcolor;
        col.alpha *= 0.6;
        jgraphics_select_font_face(g, "Arial", JGRAPHICS_FONT_SLANT_NORMAL, JGRAPHICS_FONT_WEIGHT_NORMAL);
        jgraphics_set_font_size(g, 11);
        jgraphics_set_source_jrgba(g, &col);
        jgraphics_move_to(g, 6, x->view_h - 6);
        jgraphics_show_text(g, msg);
    }

    // Scrollbars and zoom box are drawn over the score.
    if (x->scrollbars) {
        rsverovio_calc_bars(x);
        rsverovio_paint_scrollbar(x, g, &x->vbar, BAR_V);
        rsverovio_paint_scrollbar(x, g, &x->hbar, BAR_H);
        rsverovio_paint_zoombox(x, g);
    }
}

//----------------------------------------------------------------------------------------------
// Notes: click output and dump

static void rsverovio_output_element(t_rsverovio *x, t_symbol *sel, long index)
{
    rsv_element e;
    t_atom a[7];
    long n = 0;

    if (!rsv_result_element(x->result, index, &e))
        return;
    if (e.kind == RSV_ELEMENT_NOTE) {
        atom_setsym(a + n++, gensym("note"));
        // whole keys as ints, quarter tones as floats (60.5)
        if (e.key == floor(e.key))
            atom_setlong(a + n++, (t_atom_long)e.key);
        else
            atom_setfloat(a + n++, e.key);
        atom_setsym(a + n++, gensym(e.pitch));
    } else {
        atom_setsym(a + n++, gensym("rest"));
    }
    atom_setfloat(a + n++, e.onset);
    // a note's sounding length includes its ties; a tied continuation reports its own
    atom_setfloat(a + n++, e.tied_duration > 0 ? e.tied_duration : e.duration);
    atom_setlong(a + n++, e.part + 1);
    atom_setlong(a + n++, index);
    outlet_anything(x->outlet, sel, n, a);
}

// Finds the note or rest under a point of the view.
static long rsverovio_hit(t_rsverovio *x, t_pt pt)
{
    double s = rsverovio_draw_ppi(x), w, h, top = 0;
    double cx = pt.x + x->scroll_x, cy = pt.y + x->scroll_y;
    long pages = rsv_result_page_count(x->result);

    for (long i = 0; i < pages; i++) {
        rsv_result_page_size(x->result, i, &w, &h);
        if (cy >= top && cy < top + h * s)
            return rsv_result_hit(x->result, i, cx / s, (cy - top) / s, RSV_HIT_SLACK / s);
        top += h * s + rsverovio_gap(x);
    }
    return -1;
}

void rsverovio_select(t_rsverovio *x, long index)
{
    x->selected = (index >= 0 && index < x->nelements) ? index : -1;
    jbox_redraw(&x->box);
}

// Outputs every note as "note key pitch onset duration part index" (tied
// continuations are left out: the first note carries the tied duration),
// then "dump done".
void rsverovio_dump(t_rsverovio *x)
{
    long n = rsv_result_element_count(x->result);
    rsv_element e;
    for (long i = 0; i < n; i++)
        if (rsv_result_element(x->result, i, &e) && e.kind == RSV_ELEMENT_NOTE && e.tied_duration > 0)
            rsverovio_output_element(x, gensym("note"), i);
    outlet_anything(x->outlet, gensym("dump"), 0, NULL);
}

//----------------------------------------------------------------------------------------------
// Playback cursor

void rsverovio_cursor(t_rsverovio *x, double q)
{
    x->cursor_q = q < 0 ? -1 : q;
    jbox_redraw(&x->box);
}

// Milliseconds from the start: with scoretempo, through the score's tempo
// markings (MusicXML), with "tempo" before the first one and without any.
void rsverovio_cursorms(t_rsverovio *x, double ms)
{
    double q;
    if (ms < 0)
        q = -1;
    else if (x->scoretempo && x->result)
        q = rsv_result_ms_to_quarters(x->result, ms, x->tempo);
    else
        q = ms / 60000. * x->tempo;
    rsverovio_cursor(x, q);
}

//----------------------------------------------------------------------------------------------
// Mouse

static int rsverovio_pt_in_knob(t_pt pt, t_rect k, int vertical)
{
    // a little slack along the bar, as in rs.waveform
    if (vertical)
        return pt.y >= k.y - 3 && pt.y <= k.y + k.height + 3;
    return pt.x >= k.x - 3 && pt.x <= k.x + k.width + 3;
}

// Moves the view one screen towards the mouse; false once the knob reaches it.
static int rsverovio_page_step(t_rsverovio *x)
{
    int vertical = x->drag == DRAG_VPAGE;
    t_rsv_bar *b = vertical ? &x->vbar : &x->hbar;

    if (rsverovio_pt_in_knob(x->mouse_pt, b->knob, vertical))
        return 0;
    if (vertical)
        x->scroll_y += x->paging_dir * x->view_h * 0.9;
    else
        x->scroll_x += x->paging_dir * x->view_w * 0.9;
    rsverovio_clamp_scroll(x);
    rsverovio_calc_bars(x);
    jbox_redraw(&x->box);
    return 1;
}

void rsverovio_paging_tick(t_rsverovio *x)
{
    qelem_set(x->paging_qelem);
}

void rsverovio_do_paging(t_rsverovio *x)
{
    if ((x->drag == DRAG_VPAGE || x->drag == DRAG_HPAGE) && rsverovio_page_step(x))
        clock_fdelay(x->paging_clock, RSV_PAGING_INTERVAL);
}

static void rsverovio_bar_mousedown(t_rsverovio *x, t_pt pt, int vertical)
{
    t_rsv_bar *b = vertical ? &x->vbar : &x->hbar;
    if (b->scrollable <= 0)
        return;

    if (rsverovio_pt_in_knob(pt, b->knob, vertical)) {
        x->drag = vertical ? DRAG_VKNOB : DRAG_HKNOB;
        x->drag_grab = vertical ? pt.y - b->knob.y : pt.x - b->knob.x;
    } else {
        double knob_start = vertical ? b->knob.y : b->knob.x;
        x->drag = vertical ? DRAG_VPAGE : DRAG_HPAGE;
        x->paging_dir = (vertical ? pt.y : pt.x) < knob_start ? -1 : 1;
        if (rsverovio_page_step(x))
            clock_fdelay(x->paging_clock, RSV_PAGING_DELAY);
    }
}

static void rsverovio_set_zoom_from_knob(t_rsverovio *x, double knob_x)
{
    x->zoom_anchor_x = x->zoom_anchor_y = -1;   // keep the view centre still
    object_attr_setfloat(x, gensym("zoom"), rsverovio_zoomknob_to_zoom(x, knob_x));
}

void rsverovio_mousedown(t_rsverovio *x, t_object *view, t_pt pt, long modifiers)
{
    x->mouse_pt = pt;
    x->drag = DRAG_NONE;

    if (x->scrollbars && jgraphics_ptinrect(pt, x->vbar.track)) {
        rsverovio_bar_mousedown(x, pt, 1);
    } else if (x->scrollbars && jgraphics_ptinrect(pt, x->hbar.track)) {
        rsverovio_bar_mousedown(x, pt, 0);
    } else if (x->scrollbars && jgraphics_ptinrect(pt, x->zoomboxrect)) {
        if (jgraphics_ptinrect(pt, x->zoomknobrect)) {
            x->drag_grab = pt.x - x->zoomknobrect.x;
        } else {
            // click on the rail: jump there and keep dragging
            x->drag_grab = ZOOMKNOBSIZE / 2;
            rsverovio_set_zoom_from_knob(x, pt.x - x->drag_grab);
        }
        x->drag = DRAG_ZOOMKNOB;
    } else if (pt.x < x->view_w && pt.y < x->view_h && x->result) {
        // click in the score: report the note or rest under the mouse
        long hit = rsverovio_hit(x, pt);
        x->selected = hit;
        if (hit >= 0)
            rsverovio_output_element(x, gensym("click"), hit);
        else {
            t_atom a;
            atom_setsym(&a, gensym("none"));
            outlet_anything(x->outlet, gensym("click"), 1, &a);
        }
    }
    jbox_redraw(&x->box);
}

void rsverovio_mousedrag(t_rsverovio *x, t_object *view, t_pt pt, long modifiers)
{
    x->mouse_pt = pt;
    switch (x->drag) {
        case DRAG_VKNOB:
            if (x->vbar.range > 0)
                x->scroll_y = CLAMP(pt.y - x->drag_grab - x->vbar.track.y - 3., 0., x->vbar.range)
                              / x->vbar.range * x->vbar.scrollable;
            break;
        case DRAG_HKNOB:
            if (x->hbar.range > 0)
                x->scroll_x = CLAMP(pt.x - x->drag_grab - x->hbar.track.x - 3., 0., x->hbar.range)
                              / x->hbar.range * x->hbar.scrollable;
            break;
        case DRAG_ZOOMKNOB:
            rsverovio_set_zoom_from_knob(x, pt.x - x->drag_grab);
            return;
        default:
            return;   // paging follows mouse_pt from its clock
    }
    rsverovio_clamp_scroll(x);
    jbox_redraw(&x->box);
}

void rsverovio_mouseup(t_rsverovio *x, t_object *view, t_pt pt, long modifiers)
{
    x->drag = DRAG_NONE;
    x->paging_dir = 0;
    clock_unset(x->paging_clock);
    jbox_redraw(&x->box);
}

void rsverovio_mousemove(t_rsverovio *x, t_object *view, t_pt pt, long modifiers)
{
    long hover = BAR_NONE;
    if (x->scrollbars) {
        if (jgraphics_ptinrect(pt, x->vbar.track))
            hover = BAR_V;
        else if (jgraphics_ptinrect(pt, x->hbar.track))
            hover = BAR_H;
    }
    if (hover != x->hover) {
        x->hover = hover;
        jbox_redraw(&x->box);
    }
}

void rsverovio_mouseleave(t_rsverovio *x, t_object *view, t_pt pt, long modifiers)
{
    if (x->hover != BAR_NONE) {
        x->hover = BAR_NONE;
        jbox_redraw(&x->box);
    }
}

// Wheel scrolls (trackpads scroll both ways); with the option key it zooms
// around the mouse.
void rsverovio_mousewheel(t_rsverovio *x, t_object *view, t_pt pt, long modifiers, double x_inc, double y_inc)
{
    if (modifiers & eAltKey) {
        x->zoom_anchor_x = CLAMP(pt.x, 0., x->view_w);
        x->zoom_anchor_y = CLAMP(pt.y, 0., x->view_h);
        object_attr_setfloat(x, gensym("zoom"), x->zoom + y_inc / WHEEL_NOTCH * WHEEL_ZOOM_PER_NOTCH);
        return;
    }
    x->scroll_y -= y_inc / WHEEL_NOTCH * WHEEL_VIEW_FRACTION * x->view_h;
    x->scroll_x -= x_inc / WHEEL_NOTCH * WHEEL_VIEW_FRACTION * x->view_w;
    rsverovio_clamp_scroll(x);
    jbox_redraw(&x->box);
}

// Zoom keeps the content under the anchor (default: the view centre) in place.
t_max_err rsverovio_zoom_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv)
{
    double newzoom = (argc && argv) ? CLAMP(atom_getfloat(argv), 0., 1.) : 0.;
    double ax = x->zoom_anchor_x >= 0 ? x->zoom_anchor_x : x->view_w / 2;
    double ay = x->zoom_anchor_y >= 0 ? x->zoom_anchor_y : x->view_h / 2;
    double ratio = rsverovio_magnification(newzoom) / rsverovio_magnification(x->zoom);

    x->scroll_x = (x->scroll_x + ax) * ratio - ax;
    x->scroll_y = (x->scroll_y + ay) * ratio - ay;
    x->zoom = newzoom;
    x->zoom_anchor_x = x->zoom_anchor_y = -1;
    rsverovio_clamp_scroll(x);
    jbox_redraw(&x->box);
    return MAX_ERR_NONE;
}

t_max_err rsverovio_font_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv)
{
    t_symbol *s = (argc && argv) ? atom_getsym(argv) : gensym("");
    if (s == gensym("Leipzig") || s == gensym("Bravura"))
        x->font = s;
    else
        object_error((t_object *)x, "font: Leipzig or Bravura");
    return MAX_ERR_NONE;
}

t_max_err rsverovio_notify(t_rsverovio *x, t_symbol *s, t_symbol *msg, void *sender, void *data)
{
    if (msg == gensym("attr_modified")) {
        t_symbol *name = (t_symbol *)object_method((t_object *)data, gensym("getname"));
        if (name == gensym("scale") || name == gensym("wrap") || name == gensym("scrollbars") ||
            name == gensym("spacing") || name == gensym("font") || name == gensym("header"))
            rsverovio_schedule_layout(x);
    }
    return jbox_notify((t_jbox *)x, s, msg, sender, data);
}

//----------------------------------------------------------------------------------------------
// Files

// Reads a whole file (binary, so compressed .mxl survives) and sends it to the engine.
static int rsverovio_load_path(t_rsverovio *x, const char *filename, short path, t_symbol *fullpath)
{
    t_filehandle fh = NULL;
    t_ptr_size size = 0;
    char *buf = NULL, msg[600];
    int ok = 0;

    if (path_opensysfile(filename, path, &fh, READ_PERM)) {
        snprintf(msg, sizeof(msg), "can't open %s", filename);
        rsverovio_error(x, msg);
        return 0;
    }
    sysfile_geteof(fh, &size);
    if (size > 0 && (buf = (char *)sysmem_newptr(size))) {
        if (sysfile_read(fh, &size, buf) == MAX_ERR_NONE) {
            rsverovio_load(x, buf, (long)size, fullpath);   // the engine copies the data
            ok = 1;
        } else {
            snprintf(msg, sizeof(msg), "can't read %s", filename);
            rsverovio_error(x, msg);
        }
        sysmem_freeptr(buf);
    } else {
        snprintf(msg, sizeof(msg), "%s is empty", filename);
        rsverovio_error(x, msg);
    }
    sysfile_close(fh);
    return ok;
}

void rsverovio_read(t_rsverovio *x, t_symbol *s)
{
    defer_low(x, (method)rsverovio_doread, s, 0, NULL);
}

void rsverovio_doread(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    char filename[MAX_PATH_CHARS];
    char fullpath[MAX_PATH_CHARS];
    short path = 0;
    t_fourcc outtype = 0;
    t_atom a[2];

    if (s == gensym("")) {
        if (open_dialog(filename, &path, &outtype, NULL, 0))
            return;   // cancelled
    } else {
        strncpy_zero(filename, s->s_name, MAX_PATH_CHARS);
        if (locatefile_extended(filename, &path, &outtype, NULL, 0)) {
            object_error((t_object *)x, "%s: file not found", s->s_name);
            atom_setsym(a, s);
            atom_setlong(a + 1, 0);
            outlet_anything(x->outlet, gensym("read"), 2, a);
            return;
        }
    }

    // Remember the absolute path so the patcher reopens the same score.
    path_toabsolutesystempath(path, filename, fullpath);
    if (!rsverovio_load_path(x, filename, path, gensym(fullpath))) {
        atom_setsym(a, gensym(fullpath));
        atom_setlong(a + 1, 0);
        outlet_anything(x->outlet, gensym("read"), 2, a);
        return;
    }
    x->loading = 1;
    object_attr_setsym(x, gensym("file"), gensym(fullpath));
    x->loading = 0;
    // "read <path> 1" follows when the engine has parsed the file
}

t_max_err rsverovio_file_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv)
{
    t_symbol *s = (argc && argv) ? atom_getsym(argv) : gensym("");
    x->file = s;
    if (!x->loading && s != gensym(""))
        defer_low(x, (method)rsverovio_doread, s, 0, NULL);
    return MAX_ERR_NONE;
}

void rsverovio_clear(t_rsverovio *x)
{
    rsv_request_clear(x->engine);
    rsv_result_free(x->result);
    x->result = NULL;
    if (x->sounding)
        sysmem_freeptr(x->sounding);
    x->sounding = NULL;
    x->nelements = 0;
    x->selected = -1;
    x->has_source = 0;
    x->load_path = gensym("");
    x->loading = 1;
    object_attr_setsym(x, gensym("file"), gensym(""));
    x->loading = 0;
    x->scroll_x = x->scroll_y = 0;
    jbox_redraw(&x->box);
}

void rsverovio_page(t_rsverovio *x, long page)
{
    long n = rsv_result_page_count(x->result);
    if (page > n) page = n;
    if (page < 1) page = 1;
    x->scroll_y = rsverovio_page_top(x, page - 1);
    rsverovio_clamp_scroll(x);
    jbox_redraw(&x->box);
}

// scroll <y> or scroll <x> <y>, in pixels of the magnified score
void rsverovio_scrollto(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    if (argc == 1) {
        x->scroll_y = atom_getfloat(argv);
    } else if (argc >= 2) {
        x->scroll_x = atom_getfloat(argv);
        x->scroll_y = atom_getfloat(argv + 1);
    }
    rsverovio_clamp_scroll(x);
    jbox_redraw(&x->box);
}

void rsverovio_exportpdf(t_rsverovio *x, t_symbol *s)
{
    defer_low(x, (method)rsverovio_doexportpdf, s, 0, NULL);
}

void rsverovio_doexportpdf(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    char filename[MAX_PATH_CHARS] = "score.pdf";
    char fullpath[MAX_PATH_CHARS];
    short path = 0;
    t_fourcc type = 'PDF ';

    if (!x->has_source) {
        rsverovio_error(x, "nothing to export");
        return;
    }

    if (s == gensym("")) {
        if (saveasdialog_extended(filename, &path, &type, &type, 1))
            return;   // cancelled
        path_toabsolutesystempath(path, filename, fullpath);
    } else if (!strchr(s->s_name, '/') && !strchr(s->s_name, ':')) {
        // a bare file name goes into Max's default folder (usually the patcher's)
        strncpy_zero(filename, s->s_name, MAX_PATH_CHARS);
        path_toabsolutesystempath(path_getdefault(), filename, fullpath);
    } else if (s->s_name[0] == '/' ||
               path_nameconform(s->s_name, fullpath, PATH_STYLE_NATIVE, PATH_TYPE_BOOT)) {
        strncpy_zero(fullpath, s->s_name, MAX_PATH_CHARS);
    }
    rsv_request_pdf(x->engine, fullpath);   // "exportpdf <path> <ok>" follows
}

//----------------------------------------------------------------------------------------------
// Building a score from messages. Parts are numbered from 1 (top staff).
// Note messages may arrive on the scheduler thread, so the builder is locked.

static void rsverovio_build_changed(t_rsverovio *x)
{
    clock_delay(x->build_clock, RSV_BUILD_DELAY);
}

void rsverovio_build_tick(t_rsverovio *x)
{
    qelem_set(x->build_qelem);
}

static char *rsverovio_record_preview(t_rsverovio *x, long *len);

void rsverovio_do_build(t_rsverovio *x)
{
    long len = 0;
    char *text;

    critical_enter(x->builder_lock);
    if (x->recording)
        text = rsverovio_record_preview(x, &len);
    else
        text = rsvb_musicxml(x->builder, 0, &len);
    critical_exit(x->builder_lock);

    if (!text) {
        // an empty new score: show nothing
        if (x->has_source && x->load_path == gensym("")) {
            rsv_request_clear(x->engine);
            rsv_result_free(x->result);
            x->result = NULL;
            x->nelements = 0;
            x->selected = -1;
            x->has_source = 0;
            jbox_redraw(&x->box);
        }
        return;
    }
    if (x->file != gensym("")) {
        x->loading = 1;
        object_attr_setsym(x, gensym("file"), gensym(""));
        x->loading = 0;
    }
    rsverovio_load(x, text, len, gensym(""));
    free(text);
}

// Duration: a float/int in quarter notes (1 = quarter, 1.5 = dotted quarter),
// or a symbol "a/b" of a whole note ("1/8", "3/8", "1/12"), optionally dotted ("1/4.").
static long rsverovio_parse_duration(t_atom *a)
{
    if (atom_gettype(a) == A_SYM) {
        char buf[64];
        long dots = 0, ticks;
        strncpy_zero(buf, atom_getsym(a)->s_name, sizeof(buf));
        for (long n = (long)strlen(buf); n > 0 && buf[n - 1] == '.'; n--) {
            buf[n - 1] = 0;
            dots++;
        }
        ticks = rsvb_ticks_from_ratio(buf);
        if (ticks && dots) {
            long add = ticks;
            for (long i = 0; i < dots; i++) {
                if (add % 2) return 0;
                add /= 2;
                ticks += add;
            }
        }
        return ticks;
    }
    return rsvb_ticks_from_quarters(atom_getfloat(a));
}

static long rsverovio_parse_part(t_rsverovio *x, t_atom *a, const char *msg)
{
    long part = atom_getlong(a) - 1;
    if (part < 0 || part >= rsvb_parts(x->builder)) {
        object_error((t_object *)x, "%s: part %ld does not exist (newscore <parts> sets how many)",
                     msg, part + 1);
        return -1;
    }
    return part;
}

// newscore [parts]: starts an empty score (default one part).
void rsverovio_newscore(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long parts = argc ? atom_getlong(argv) : 1;
    critical_enter(x->builder_lock);
    rsvb_clear(x->builder, parts);
    if (x->recording)
        x->rec_origin = 0;
    critical_exit(x->builder_lock);
    rsverovio_build_changed(x);
}

// clef <part> <treble|bass|alto|tenor|soprano|percussion>
void rsverovio_clef(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long part;
    int ok;
    if (argc < 2 || atom_gettype(argv + 1) != A_SYM) {
        object_error((t_object *)x, "clef <part> <name>");
        return;
    }
    if ((part = rsverovio_parse_part(x, argv, "clef")) < 0)
        return;
    critical_enter(x->builder_lock);
    ok = rsvb_clef(x->builder, part, atom_getsym(argv + 1)->s_name);
    critical_exit(x->builder_lock);
    if (!ok)
        object_error((t_object *)x, "clef: unknown clef %s", atom_getsym(argv + 1)->s_name);
    else
        rsverovio_build_changed(x);
}

// keysig <fifths>: -7..7, flats negative
void rsverovio_key(t_rsverovio *x, long fifths)
{
    critical_enter(x->builder_lock);
    rsvb_key(x->builder, fifths);
    critical_exit(x->builder_lock);
    rsverovio_build_changed(x);
}

// time <beats> <unit>, time 0 = none
void rsverovio_time(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long beats = argc ? atom_getlong(argv) : 0;
    long unit = argc > 1 ? atom_getlong(argv + 1) : 4;
    int ok;
    critical_enter(x->builder_lock);
    ok = rsvb_time(x->builder, beats, unit);
    critical_exit(x->builder_lock);
    if (!ok)
        object_error((t_object *)x, "time: unsupported unit %ld", unit);
    else
        rsverovio_build_changed(x);
}

// Marks in a note or rest message. Returns 0 if the word is not a mark.
static int rsverovio_parse_mark(const char *w, rsvb_marks *m)
{
    static const struct { const char *word; unsigned flag; } artic[] = {
        {"staccato", RSVB_STACCATO}, {".", RSVB_STACCATO},
        {"staccatissimo", RSVB_STACCATISSIMO}, {"wedge", RSVB_STACCATISSIMO},
        {"tenuto", RSVB_TENUTO}, {"-", RSVB_TENUTO},
        {"accent", RSVB_ACCENT}, {">", RSVB_ACCENT},
        {"marcato", RSVB_MARCATO}, {"^", RSVB_MARCATO},
    };
    for (size_t i = 0; i < sizeof(artic) / sizeof(artic[0]); i++)
        if (!strcmp(w, artic[i].word)) {
            m->articulations |= artic[i].flag;
            return 1;
        }
    if (!strcmp(w, "tie") || !strcmp(w, "~"))
        m->tie = 1;
    else if (!strcmp(w, "(") || !strcmp(w, "slur"))
        m->slur_start = 1;
    else if (!strcmp(w, ")") || !strcmp(w, "endslur"))
        m->slur_end = 1;
    else if (rsvb_is_dynamic(w))
        strncpy_zero(m->dynamic, w, sizeof(m->dynamic));
    else
        return 0;
    return 1;
}

// note <part> <duration> <pitch> [pitch...] [marks...]: pitches are names
// (C4, F#4, Bb3; quarter tones Cq4 up, Bd3 down) or MIDI keys (spelled with
// flats in flat keys; 60.5 = a quarter tone above C4). Marks:
// staccato . staccatissimo tenuto - accent > marcato ^ tie ~ ( ) and
// dynamics (pp, mf, sfz ...).
void rsverovio_note(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    char names[RSVB_MAX_CHORD][32];
    const char *ptrs[RSVB_MAX_CHORD];
    long part, ticks, count = 0, key;
    rsvb_marks marks;
    int ok;

    if (argc < 3) {
        object_error((t_object *)x, "note <part> <duration> <pitch> [pitch...] [marks...]");
        return;
    }
    if ((part = rsverovio_parse_part(x, argv, "note")) < 0)
        return;
    if (!(ticks = rsverovio_parse_duration(argv + 1))) {
        object_error((t_object *)x, "note: bad duration");
        return;
    }
    critical_enter(x->builder_lock);
    key = rsvb_get_key(x->builder);
    critical_exit(x->builder_lock);

    memset(&marks, 0, sizeof(marks));
    for (long i = 2; i < argc; i++) {
        if (atom_gettype(argv + i) == A_SYM) {
            const char *w = atom_getsym(argv + i)->s_name;
            if (rsverovio_parse_mark(w, &marks))
                continue;
            if (count >= RSVB_MAX_CHORD)
                continue;
            if (!rsvb_pitch_name(w, names[count], 32)) {
                object_error((t_object *)x, "note: %s is neither a pitch nor a mark", w);
                return;
            }
        } else {
            if (count >= RSVB_MAX_CHORD)
                continue;
            rsvb_midi_name(atom_getfloat(argv + i), key < 0, names[count], 32);
        }
        ptrs[count] = names[count];
        count++;
    }
    if (!count) {
        object_error((t_object *)x, "note: no pitch");
        return;
    }
    critical_enter(x->builder_lock);
    ok = rsvb_event(x->builder, part, ticks, count, ptrs, &marks);
    critical_exit(x->builder_lock);
    if (ok)
        rsverovio_build_changed(x);
}

// rest <part> <duration> [marks...]: dynamics and slur ends apply to rests
void rsverovio_rest(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long part, ticks;
    rsvb_marks marks;
    int ok;
    if (argc < 2) {
        object_error((t_object *)x, "rest <part> <duration> [marks...]");
        return;
    }
    if ((part = rsverovio_parse_part(x, argv, "rest")) < 0)
        return;
    if (!(ticks = rsverovio_parse_duration(argv + 1))) {
        object_error((t_object *)x, "rest: bad duration");
        return;
    }
    memset(&marks, 0, sizeof(marks));
    for (long i = 2; i < argc; i++)
        if (atom_gettype(argv + i) != A_SYM || !rsverovio_parse_mark(atom_getsym(argv + i)->s_name, &marks))
            object_error((t_object *)x, "rest: ignoring an unknown mark");
    critical_enter(x->builder_lock);
    ok = rsvb_event(x->builder, part, ticks, 0, NULL, &marks);
    critical_exit(x->builder_lock);
    if (ok)
        rsverovio_build_changed(x);
}

// text <part> [above|below] <words...>: text under (or over) the part's last
// note or rest, e.g. "text 1 dolce", "text 1 above rit."
void rsverovio_text(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    char text[64] = "", word[64];
    long part, first = 1;
    int above = 0, ok;

    if (argc < 2) {
        object_error((t_object *)x, "text <part> [above|below] <words...>");
        return;
    }
    if ((part = rsverovio_parse_part(x, argv, "text")) < 0)
        return;
    if (atom_gettype(argv + 1) == A_SYM &&
        (atom_getsym(argv + 1) == gensym("above") || atom_getsym(argv + 1) == gensym("below"))) {
        above = atom_getsym(argv + 1) == gensym("above");
        first = 2;
    }
    for (long i = first; i < argc; i++) {
        if (atom_gettype(argv + i) == A_SYM)
            strncpy_zero(word, atom_getsym(argv + i)->s_name, sizeof(word));
        else if (atom_gettype(argv + i) == A_FLOAT)
            snprintf(word, sizeof(word), "%g", atom_getfloat(argv + i));
        else
            snprintf(word, sizeof(word), "%ld", (long)atom_getlong(argv + i));
        if (text[0])
            strncat(text, " ", sizeof(text) - strlen(text) - 1);
        strncat(text, word, sizeof(text) - strlen(text) - 1);
    }
    critical_enter(x->builder_lock);
    ok = rsvb_text(x->builder, part, text, above);
    critical_exit(x->builder_lock);
    if (ok)
        rsverovio_build_changed(x);
    else
        object_error((t_object *)x, "text: part %ld has no note yet", part + 1);
}

// undo: takes back the last note-entry message (newscore included)
void rsverovio_undo(t_rsverovio *x)
{
    int ok;
    critical_enter(x->builder_lock);
    ok = rsvb_undo(x->builder);
    critical_exit(x->builder_lock);
    if (ok)
        rsverovio_build_changed(x);
}

// deletelast [part]: removes the last note or rest of a part (default 1)
void rsverovio_deletelast(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long part = 0;
    int ok;
    if (argc && (part = rsverovio_parse_part(x, argv, "deletelast")) < 0)
        return;
    critical_enter(x->builder_lock);
    ok = rsvb_delete_last(x->builder, part);
    critical_exit(x->builder_lock);
    if (ok)
        rsverovio_build_changed(x);
}

//----------------------------------------------------------------------------------------------
// Saving a built score

void rsverovio_write(t_rsverovio *x, t_symbol *s)
{
    defer_low(x, (method)rsverovio_dowrite, s, 0, NULL);
}

// Creates or replaces a file by its system path; 0 or an errno value. Not with
// Max's path functions: they fail for paths like "/Volumes/<startup disk>/...",
// which its own save dialog returns.
static int rsverovio_save(const char *path, const char *text, long len)
{
    int err = 0;
    FILE *f = fopen(path, "wb");
    if (!f)
        return errno ? errno : EIO;
    if (fwrite(text, 1, (size_t)len, f) != (size_t)len)
        err = errno ? errno : EIO;
    if (fclose(f) && !err)
        err = errno ? errno : EIO;
    return err;
}

// write [file]: saves the score built from messages as MusicXML, which "read" and
// other notation programs open. The last bar is completed with rests.
void rsverovio_dowrite(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    char filename[MAX_PATH_CHARS] = "score.musicxml";
    char fullpath[MAX_PATH_CHARS];
    char msg[MAX_PATH_CHARS + 128];
    short path = 0;
    t_fourcc type = 'TEXT';
    t_atom a[2];
    long len = 0;
    int err;
    char *text;

    critical_enter(x->builder_lock);
    text = rsvb_musicxml(x->builder, 1, &len);
    critical_exit(x->builder_lock);
    if (!text) {
        rsverovio_error(x, "write: nothing to save (write saves scores built from note messages)");
        return;
    }

    if (s == gensym("")) {
        if (saveasdialog_extended(filename, &path, &type, NULL, 0)) {
            free(text);
            return;   // cancelled
        }
        if (!strchr(filename, '.'))
            strncat(filename, ".musicxml", MAX_PATH_CHARS - strlen(filename) - 1);
        path_toabsolutesystempath(path, filename, fullpath);
    } else if (!strchr(s->s_name, '/') && !strchr(s->s_name, ':')) {
        // a bare file name goes into Max's default folder (usually the patcher's)
        strncpy_zero(filename, s->s_name, MAX_PATH_CHARS);
        path_toabsolutesystempath(path_getdefault(), filename, fullpath);
    } else if (s->s_name[0] == '/' ||
               path_nameconform(s->s_name, fullpath, PATH_STYLE_NATIVE, PATH_TYPE_BOOT)) {
        strncpy_zero(fullpath, s->s_name, MAX_PATH_CHARS);
    }

    err = rsverovio_save(fullpath, text, len);
    free(text);

    atom_setsym(a, gensym(fullpath));
    atom_setlong(a + 1, !err);
    outlet_anything(x->outlet, gensym("write"), 2, a);
    if (err) {
        snprintf(msg, sizeof(msg), "write: %s: %s", fullpath, strerror(err));
        rsverovio_error(x, msg);
    }
}

//----------------------------------------------------------------------------------------------
// Recording played notes. "midi" messages usually come from the scheduler; the
// recorder is guarded by builder_lock. While recording, each build shows the
// built score plus the recording quantized so far; "record 0" writes the
// recording into the built score as one undoable change.

t_max_err rsverovio_quantize_set(t_rsverovio *x, t_object *attr, long argc, t_atom *argv)
{
    long ticks = 0;
    char buf[64];
    if (!argc || !argv)
        return MAX_ERR_NONE;
    if (atom_gettype(argv) == A_SYM) {
        ticks = rsverovio_parse_duration(argv);
        strncpy_zero(buf, atom_getsym(argv)->s_name, sizeof(buf));
    } else {
        // a number: quarters (0.25 = sixteenth)
        ticks = rsvb_ticks_from_quarters(atom_getfloat(argv));
        snprintf(buf, sizeof(buf), "%g", atom_getfloat(argv));
    }
    if (ticks <= 0) {
        object_error((t_object *)x, "quantize: %s is not a note value (e.g. 1/16, 1/8, 1/12)", buf);
        return MAX_ERR_NONE;
    }
    critical_enter(x->builder_lock);
    x->quantize_ticks = ticks;
    x->quantize = gensym(buf);
    critical_exit(x->builder_lock);
    return MAX_ERR_NONE;
}

static void rsverovio_rec_settings(t_rsverovio *x, rsvr_settings *st)
{
    st->tempo = x->tempo > 1 ? x->tempo : 1;
    st->grid = x->quantize_ticks > 0 ? x->quantize_ticks : RSVB_TICKS_PER_WHOLE / 16;
    st->split = x->split;
    st->prefer_flats = rsvb_get_key(x->builder) < 0;
}

// Called with builder_lock held.
static char *rsverovio_record_preview(t_rsverovio *x, long *len)
{
    rsvr_settings st;
    rsv_builder *dst;
    char *text;
    long now_t, measure, from = 0;
    double now = gettime();

    if (!rsvr_started(x->recorder))
        return rsvb_musicxml(x->builder, 0, len);
    rsverovio_rec_settings(x, &st);
    now_t = x->rec_origin + rsvr_ticks_at(x->recorder, now, &st);
    if (x->recordwindow > 0) {
        measure = rsvb_measure(x->builder);
        if (measure <= 0) measure = RSVB_TICKS_PER_WHOLE;
        from = (now_t > 0 ? (now_t - 1) / measure : 0) - (x->recordwindow - 1);
        from = from > 0 ? from * measure : 0;
        if (from <= x->rec_origin)
            from = 0;   // the window still reaches into the score before the recording
    }
    if (!(dst = rsvb_clone(x->builder, from == 0)))
        return NULL;
    rsvr_render(x->recorder, &st, now, dst, x->rec_origin, from);
    text = rsvb_musicxml(dst, 0, len);
    rsvb_free(dst);
    // the cursor marks "now"; with follow the view scrolls along
    x->cursor_q = (double)(now_t - from) / (RSVB_TICKS_PER_WHOLE / 4);
    return text;
}

static double rsverovio_rec_interval(t_rsverovio *x)
{
    double grid_ms = (double)x->quantize_ticks / (RSVB_TICKS_PER_WHOLE / 4) * 60000. /
                     (x->tempo > 1 ? x->tempo : 1);
    return grid_ms > RSV_RECORD_MIN_INTERVAL ? grid_ms : RSV_RECORD_MIN_INTERVAL;
}

void rsverovio_rec_tick(t_rsverovio *x)
{
    if (!x->recording)
        return;
    qelem_set(x->build_qelem);   // not postponed by a stream of notes
    clock_fdelay(x->rec_clock, rsverovio_rec_interval(x));
}

// record 1: starts recording after the end of the built score; record 0: stops
// and writes what was played into it.
void rsverovio_record(t_rsverovio *x, long on)
{
    t_atom a[2];
    long count = 0;

    if (on) {
        critical_enter(x->builder_lock);
        rsvr_start(x->recorder, gettime(), (int)x->recordwait);
        x->rec_origin = rsvb_end(x->builder);
        x->recording = 1;
        critical_exit(x->builder_lock);
        clock_fdelay(x->rec_clock, rsverovio_rec_interval(x));
        atom_setlong(a, 1);
        outlet_anything(x->outlet, gensym("record"), 1, a);
        return;
    }
    if (!x->recording)
        return;
    critical_enter(x->builder_lock);
    rsvr_release_all(x->recorder, gettime());
    count = rsvr_count(x->recorder);
    if (count > 0) {
        rsvr_settings st;
        rsverovio_rec_settings(x, &st);
        rsvb_group_begin(x->builder);
        rsvr_render(x->recorder, &st, -1, x->builder, x->rec_origin, 0);
        rsvb_group_end(x->builder);
    }
    x->recording = 0;
    critical_exit(x->builder_lock);
    clock_unset(x->rec_clock);
    x->cursor_q = -1;
    rsverovio_build_changed(x);
    atom_setlong(a, 0);
    atom_setlong(a + 1, count);
    outlet_anything(x->outlet, gensym("record"), 2, a);
}

// midi <key> <velocity> [part]: a played note (velocity 0 = release), recorded
// while "record" is on. Without a part, notes below "split" go to part 2.
void rsverovio_midi(t_rsverovio *x, t_symbol *s, long argc, t_atom *argv)
{
    long key, vel, part = -1;
    int changed;

    if (argc < 2) {
        object_error((t_object *)x, "midi <key> <velocity> [part]");
        return;
    }
    if (!x->recording)
        return;
    key = atom_getlong(argv);
    vel = atom_getlong(argv + 1);
    if (argc > 2) {
        part = atom_getlong(argv + 2) - 1;
        if (part < 0) part = -1;
    }
    critical_enter(x->builder_lock);
    if (part >= rsvb_parts(x->builder))
        part = rsvb_parts(x->builder) - 1;
    changed = rsvr_note(x->recorder, gettime(), key, vel, part);
    critical_exit(x->builder_lock);
    if (changed)
        qelem_set(x->build_qelem);
}
