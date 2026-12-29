// Error cases, layout stability, concurrency. engine_stress <verovio data folder> <good score> [more scores]
#include "rs_verovio_engine.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <unistd.h>
static int Fail = 0;
#define CHECK(c, ...) do { if(!(c)) { Fail++; printf("FAIL line %d: %s  ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while(0)
static std::atomic<int> Notes(0);
static void notify(void*) { Notes++; }
static rsv_params P(double w, double h, int wrap = 1)
{ rsv_params p; memset(&p, 0, sizeof p); p.page_w = w, p.page_h = h, p.wrap = wrap, p.spacing = -1; return p; }
static rsv_reply Get(rsv_engine* e)
{
  rsv_reply r; memset(&r, 0, sizeof r);
  for(int i = 0; i < 120000; i++) { if(rsv_next_reply(e, &r)) return r; usleep(500); }
  printf("timeout\n"); Fail++; return r;
}
static rsv_reply Load(rsv_engine* e, const std::string& s, rsv_params p = P(8, 6))
{ rsv_request_load(e, s.data(), long(s.size()), &p); return Get(e); }
static std::string Slurp(const char* f)
{ std::ifstream i(f, std::ios::binary); return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>()); }
static std::string Score(const std::string& m, const std::string& attr = "")
{ return "<?xml version='1.0'?><score-partwise version='4.0'><part-list><score-part id='P1'><part-name>X</part-name></score-part></part-list><part id='P1'><measure number='1'" + attr +
  "><attributes><divisions>2</divisions><time><beats>4</beats><beat-type>4</beat-type></time><clef><sign>G</sign><line>2</line></clef></attributes>" + m + "</measure></part></score-partwise>"; }
int main(int n, char** a)
{
  rsv_set_resource_path("/nowhere");
  std::string Good = Slurp(a[2]);
  rsv_engine* e = rsv_new(notify, 0);
  rsv_reply r = Load(e, Good);
  CHECK(r.kind == RSV_REPLY_ERROR, "kind %d", r.kind); printf("no fonts: %s\n", r.text); rsv_result_free(r.result);
  rsv_set_resource_path(a[1]);

  // bad input
  std::vector<std::string> Bad = {"x", "hello world", "PKgarbage", "<score-partwise", "<score-partwise></score-partwise>",
    "<score-timewise></score-timewise>", Good.substr(0, Good.size() / 2), "<mei/>", "<?xml version='1.0'?><mei xmlns='http://www.music-encoding.org/ns/mei'/>",
    "{}", "[1,2", Score("", " non-controlling='yes'"), std::string(3000, '\0')};
  for(size_t i = 0; i < Bad.size(); i++)
  { r = Load(e, Bad[i]); printf("bad %zu: kind %d %s\n", i, r.kind, r.text); rsv_result_free(r.result); }

  // ties, chords, voices, whole-bar rests
  std::string N = "<note><pitch><step>C</step><alter>0.5</alter><octave>4</octave></pitch><duration>4</duration><tie type='start'/><voice>1</voice><type>half</type><notations><tied type='start'/></notations></note>"
    "<note><pitch><step>C</step><alter>0.5</alter><octave>4</octave></pitch><duration>4</duration><tie type='stop'/><voice>1</voice><type>half</type><notations><tied type='stop'/></notations></note>";
  r = Load(e, Score(N));
  CHECK(r.kind == RSV_REPLY_RESULT, "%s", r.text);
  if(r.result)
  {
    rsv_element x, y;
    CHECK(rsv_result_element_count(r.result) == 2, "%ld", rsv_result_element_count(r.result));
    rsv_result_element(r.result, 0, &x), rsv_result_element(r.result, 1, &y);
    CHECK(x.key == 60.5 && !strcmp(x.pitch, "Cq4"), "%g %s", x.key, x.pitch);
    CHECK(x.tied_duration == 4 && x.duration == 2 && y.tied_duration == 0, "%g %g %g", x.tied_duration, x.duration, y.tied_duration);
    CHECK(rsv_result_hit(r.result, x.page, x.x + x.w / 2, x.y + x.h / 2, 0) == 0, "hit");
    char fl[2]; rsv_result_sounding(r.result, 1., fl); CHECK(fl[0] == 1 && fl[1] == 0, "sounding");
  }
  rsv_result_free(r.result);
  r = Load(e, Score("<note><rest measure='yes'/><duration>8</duration><voice>1</voice></note>"));
  if(r.result) { rsv_element x; CHECK(rsv_result_element(r.result, 0, &x) && x.kind == RSV_ELEMENT_REST && x.duration == 4, "bar rest"); }
  rsv_result_free(r.result);

  // other formats
  r = Load(e, "X:1\nT:t\nM:4/4\nL:1/4\nK:C\nCDEF|GABc|]\n");
  CHECK(r.kind == RSV_REPLY_RESULT && rsv_result_element_count(r.result) == 8, "abc %d %s", r.kind, r.text); rsv_result_free(r.result);
  r = Load(e, "@clef:G-2\n@keysig:\n@timesig:4/4\n@data:4'CDEF/GAB''C\n");
  CHECK(r.kind == RSV_REPLY_RESULT && rsv_result_element_count(r.result) == 8, "pae %d %s", r.kind, r.text); rsv_result_free(r.result);

  // load without a size, then layouts: indices and times must not change
  for(int f = 2; f < n; f++)
  {
    std::string D = Slurp(a[f]);
    r = Load(e, D, P(0, 0)); CHECK(r.kind == RSV_REPLY_LOADED, "%d %s", r.kind, r.text);
    std::vector<rsv_element> Ref;
    double Sizes[][3] = {{8, 6, 1}, {3, 2, 1}, {20, 12, 1}, {8, 6, 0}, {0.3, 0.2, 1}, {120, 80, 1}, {8, 6, 1}};
    for(auto& s : Sizes)
    {
      rsv_params p = P(s[0], s[1], int(s[2]));
      rsv_request_layout(e, &p); r = Get(e);
      CHECK(r.kind == RSV_REPLY_RESULT, "%s", r.text);
      if(!r.result) continue;
      std::vector<rsv_element> E;
      for(long i = 0; i < rsv_result_element_count(r.result); i++) { rsv_element x; rsv_result_element(r.result, i, &x); E.push_back(x); }
      if(Ref.empty()) Ref = E;
      CHECK(E.size() == Ref.size(), "size %g: %zu vs %zu", s[0], E.size(), Ref.size());
      int D2 = 0, Out = 0;
      for(size_t i = 0; i < std::min(E.size(), Ref.size()); i++)
      {
        double w, h; rsv_result_page_size(r.result, E[i].page, &w, &h);
        if(E[i].w > 0 && (E[i].x < -0.01 || E[i].x + E[i].w > w + 0.01 || E[i].y + E[i].h > h + 0.01)) Out++;
        if(fabs(E[i].onset - Ref[i].onset) > 1e-9 || E[i].key != Ref[i].key || E[i].part != Ref[i].part || E[i].duration != Ref[i].duration) D2++;
      }
      CHECK(!D2, "size %g: %d differ", s[0], D2);
      if(Out) printf("  %s at %g x %g: %d of %zu elements outside the page\n", strrchr(a[f], '/') ? strrchr(a[f], '/') + 1 : a[f], s[0], s[1], Out, E.size());
      rsv_result_free(r.result);
    }
    rsv_request_pdf(e, "/tmp/rsv_stress.pdf"); r = Get(e); CHECK(r.ok, "pdf"); unlink("/tmp/rsv_stress.pdf");
    rsv_request_pdf(e, "/nowhere/x.pdf"); r = Get(e); CHECK(!r.ok, "pdf to nowhere");
    rsv_params p = P(8, 6); rsv_request_layout(e, &p); r = Get(e); CHECK(r.result && size_t(rsv_result_element_count(r.result)) == Ref.size(), "after pdf"); rsv_result_free(r.result);
  }
  rsv_free(e);

  // several objects, freed while the worker is busy
  for(int k = 0; k < 25; k++)
  {
    rsv_engine* v[4];
    for(auto& q : v)
    {
      q = rsv_new(notify, 0);
      rsv_params p = P(8, 6);
      rsv_request_load(q, Good.data(), long(Good.size()), &p);
      for(int i = 0; i < 6; i++) { p.page_w = 4 + i; rsv_request_layout(q, &p); }
      if(k % 3 == 0) rsv_request_clear(q);
    }
    usleep(useconds_t(k * 4000));
    for(auto& q : v) { if(rsv_next_reply(q, &r)) rsv_result_free(r.result); rsv_free(q); }
  }
  printf("notifications %d, failures %d\n", int(Notes), Fail);
  return Fail != 0;
}
