// Builder and recorder outside Max.
// builder_test <verovio data folder> <output folder> [rounds] [first seed]
//  fixed scores (XML files) and random round trips:
// every score built is engraved, and each note must come back with its onset, key and length.
#include "rs_verovio_engine.h"
#include "rs_verovio_builder.h"
#include "rs_verovio_recorder.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <unistd.h>
#include <vector>

static int Failures = 0;
static const double Q = RSVB_TICKS_PER_WHOLE / 4;
struct N { long part; double on, key, dur; };

static bool Less(const N& a, const N& b)
{ return std::make_tuple(a.part, std::lround(a.on * 6720), a.key) < std::make_tuple(b.part, std::lround(b.on * 6720), b.key); }

static bool RoundTrip(rsv_engine* e, const char* xml, long len, std::vector<N> want, const char* name, double length)
{
  rsv_params p;
  memset(&p, 0, sizeof(p));
  p.page_w = 8, p.page_h = 6, p.wrap = 1, p.spacing = 0.6;
  rsv_request_load(e, xml, len, &p);
  rsv_reply r;
  int i = 0;
  while(!rsv_next_reply(e, &r)) { if(++i > 60000) { printf("%s: no reply\n", name); return false; } usleep(500); }
  if(r.kind != RSV_REPLY_RESULT) { printf("%s: %s\n", name, r.text); return false; }
  std::vector<N> got;
  long undrawn = 0;
  for(long k = 0; k < rsv_result_element_count(r.result); k++)
  {
    rsv_element x;
    rsv_result_element(r.result, k, &x);
    if(x.w <= 0) undrawn++;
    if(x.kind == RSV_ELEMENT_NOTE && x.tied_duration > 0) got.push_back({x.part, x.onset, x.key, x.tied_duration});
  }
  double L = rsv_result_length(r.result);
  rsv_result_free(r.result);
  std::sort(got.begin(), got.end(), Less);
  std::sort(want.begin(), want.end(), Less);
  bool ok = true;
  if(undrawn) printf("%s: %ld undrawn\n", name, undrawn), ok = false;
  if(std::fabs(L - length) > 0.002) printf("%s: length %g, expected %g\n", name, L, length), ok = false;
  if(got.size() != want.size()) printf("%s: %zu notes, expected %zu\n", name, got.size(), want.size()), ok = false;
  for(size_t k = 0; k < std::min(got.size(), want.size()); k++)
    if(got[k].part != want[k].part || std::fabs(got[k].on - want[k].on) > 0.002 || got[k].key != want[k].key
      || std::fabs(got[k].dur - want[k].dur) > 0.002)
    {
      printf("%s: note %zu part %ld on %g key %g dur %g, expected part %ld on %g key %g dur %g\n", name, k,
        got[k].part, got[k].on, got[k].key, got[k].dur, want[k].part, want[k].on, want[k].key, want[k].dur);
      ok = false;
      break;
    }
  return ok;
}

static void Save(const std::string& path, const char* xml, long len)
{ FILE* f = fopen(path.c_str(), "wb"); if(f) { fwrite(xml, 1, len, f); fclose(f); } }

static void Add(rsv_builder* b, long part, const char* dur, std::vector<const char*> pitches, rsvb_marks m = {})
{
  std::vector<std::string> s(pitches.size());
  std::vector<const char*> c;
  for(size_t i = 0; i < pitches.size(); i++)
  {
    char n[32];
    if(!rsvb_pitch_name(pitches[i], n, 32)) printf("bad pitch %s\n", pitches[i]), Failures++;
    s[i] = n;
  }
  for(auto& x : s) c.push_back(x.c_str());
  if(!rsvb_event(b, part, rsvb_ticks_from_ratio(dur), long(c.size()), c.data(), &m))
    printf("event refused\n"), Failures++;
}

static void Expect(bool c, const char* what) { if(!c) printf("FAILED: %s\n", what), Failures++; }

int main(int n, char** a)
{
  if(n < 3) return 2;
  std::string Out = a[2];
  rsv_set_resource_path(a[1]);
  rsv_engine* e = rsv_new(0, 0);

  // names and durations
  char s[32];
  auto midi = [&](double k, int f) { rsvb_midi_name(k, f, s, 32); return std::string(s); };
  Expect(midi(60, 0) == "C4" && midi(61, 0) == "C#4" && midi(61, 1) == "Db4" && midi(60.5, 0) == "Cq4"
    && midi(61.5, 0) == "Dd4" && midi(59.5, 1) == "Bq3" && midi(0, 0) == "C-1" && midi(127, 0) == "G9", "midi names");
  Expect(rsvb_pitch_name("f#q4", s, 32) && !strcmp(s, "F#q4") && rsvb_pitch_name("Bn4", s, 32) && !strcmp(s, "B4")
    && !rsvb_pitch_name("H4", s, 32) && !rsvb_pitch_name("C", s, 32) && !rsvb_pitch_name("xxq4", s, 32), "pitch names");
  Expect(rsvb_ticks_from_quarters(1) == 6720 && rsvb_ticks_from_quarters(0.333) == 2240 &&
    rsvb_ticks_from_quarters(0.3333333) == 2240 && rsvb_ticks_from_quarters(0.2) == 1344 &&
    rsvb_ticks_from_quarters(1.75) == 11760 && rsvb_ticks_from_quarters(0) == 0, "durations");

  // a score to look at
  {
    rsv_builder* b = rsvb_new();
    rsvb_clear(b, 2); rsvb_time(b, 4, 4); rsvb_key(b, -1);
    rsvb_marks m, z;
    auto M = [](unsigned art, int tie, int ss, int se, const char* d)
    { rsvb_marks k; memset(&k, 0, sizeof k); k.articulations = art; k.tie = tie; k.slur_start = ss; k.slur_end = se; strcpy(k.dynamic, d); return k; };
    Add(b, 0, "1/4", {"F4", "A4"}, M(0, 0, 1, 0, "mf"));
    Add(b, 0, "1/8", {"Bb4"}); Add(b, 0, "1/8", {"B4"}, M(0, 0, 0, 1, ""));
    for(const char* k : {"C5", "D5", "E5"}) Add(b, 0, "1/12", {k}, M(RSVB_STACCATO, 0, 0, 0, ""));
    Add(b, 0, "1/16", {"F#5"}, M(RSVB_ACCENT, 0, 1, 0, "sfz")); Add(b, 0, "1/16", {"G5"}); Add(b, 0, "1/8", {"F5"}, M(0, 0, 1, 1, ""));
    Add(b, 0, "3/4", {"C5", "F5"}, M(RSVB_MARCATO, 1, 0, 0, ""));
    Add(b, 0, "3/4", {"C5", "F5"}, M(0, 0, 0, 1, "")); rsvb_text(b, 0, "rit. <\xC3\xA9>&", 1);
    for(int i = 0; i < 5; i++) Add(b, 0, "1/20", {i % 2 ? "Cq5" : "Bd4"});
    for(const char* k : {"C5", "D5", "E5"}) Add(b, 0, "1/6", {k});
    Add(b, 0, "1/12", {"A4"}); Add(b, 0, "5/12", {"G4"}); 
    Add(b, 1, "1/1", {}, M(0, 0, 0, 0, "pppp")); Add(b, 1, "1/2", {"F3"}, M(RSVB_TENUTO, 0, 0, 0, "pfz"));
    Add(b, 1, "3/8", {"F2", "C3"}); rsvb_text(b, 1, "dolce", 0);
    long len; char* x = rsvb_musicxml(b, 0, &len);
    Save(Out + "/metric.musicxml", x, len);
    free(x);
    x = rsvb_musicxml(b, 1, &len);
    Save(Out + "/metric-filled.musicxml", x, len);
    free(x);
    rsvb_time(b, 0, 4);
    x = rsvb_musicxml(b, 0, &len);
    Save(Out + "/free.musicxml", x, len);
    free(x);
    Expect(rsvb_undo(b) && rsvb_measure(b) == RSVB_TICKS_PER_WHOLE, "undo time");
    Expect(rsvb_undo(b) && rsvb_delete_last(b, 0), "undo, deletelast");
    rsvb_free(b);
  }

  // recorder: a triplet, a held chord over the bar, overlapping notes
  {
    rsv_builder* b = rsvb_new();
    rsvb_clear(b, 2); rsvb_time(b, 4, 4);
    rsv_recorder* r = rsvr_new();
    rsvr_settings st = {120, RSVB_TICKS_PER_WHOLE / 24, 60, 0};
    rsvr_start(r, 1000, 1);
    auto play = [&](double on, double off, long k) { rsvr_note(r, on, k, 90, -1); rsvr_note(r, off, k, 0, -1); };
    play(5000, 5160, 60); play(5170, 5330, 62); play(5335, 5500, 64);
    rsvr_note(r, 6500, 67, 90, -1); rsvr_note(r, 6510, 48, 90, -1); play(7010, 7490, 71);
    rsvr_note(r, 8000, 67, 0, -1); rsvr_note(r, 7990, 48, 0, -1);
    rsvr_render(r, &st, -1, b, 0, 0);
    long len; char* x = rsvb_musicxml(b, 0, &len);
    Save(Out + "/recorded.musicxml", x, len);
    if(!RoundTrip(e, x, len, {{0, 0, 60, 1/3.}, {0, 1/3., 62, 1/3.}, {0, 2/3., 64, 1/3.}, {0, 3, 67, 3}, {0, 4, 71, 1}, {1, 3, 48, 3}}, "recorded", 6)) Failures++;
    free(x); rsvr_free(r); rsvb_free(b);
  }

  // random scores
  int Rounds = n > 3 ? atoi(a[3]) : 400;
  static const long meters[][2] = {{4,4},{3,4},{7,8},{6,8},{5,16},{0,4},{0,4},{5,4},{2,2},{4,12},{3,20}};
  static const char* durs[] = {"1/4","1/8","1/16","3/8","3/16","1/2","1/1","5/8","1/32","7/16","1/12","1/12","1/12","1/6",
    "1/24","1/20","1/10","1/28","1/14","5/12","1/3","2/5","9/4","1/64","1/96","1/60"};
  int First = n > 4 ? atoi(a[4]) : 0;
  for(int R = First; R < First + Rounds; R++)
  {
    srand(R + 1);
    rsv_builder* b = rsvb_new();
    long parts = 1 + rand() % 4;
    const long* mt = meters[rand() % 11];
    rsvb_clear(b, parts); rsvb_time(b, mt[0], mt[1]); rsvb_key(b, rand() % 15 - 7);
    static const char* clefs[] = {"treble", "bass", "alto", "tenor", "soprano", "percussion"};
    std::vector<N> want;
    int simple = rand() % 2;   // runs of equal values, as people write
    for(long p = 0; p < parts; p++)
    {
      rsvb_clef(b, p, clefs[rand() % 6]);
      long E = 1 + rand() % 25, tied = 0;
      double t = 0;
      std::map<double, size_t> open;   // tied keys -> index in want
      for(long i = 0; i < E; i++)
      {
        const char* d = durs[rand() % 26];
        int run = simple ? 3 + rand() % 5 : 1;
        while(run-- > 0)
        {
          long ticks = rsvb_ticks_from_ratio(d);
          long cnt = rand() % 5 ? 1 + rand() % 3 : 0;
          std::vector<std::string> names; std::vector<const char*> c; std::vector<double> keys;
          for(long k = 0; k < cnt; k++)
          {
            double key = 48 + (rand() % 60) / 2.;
            if(tied && k < (long)open.size()) key = std::next(open.begin(), k)->first;
            // Verovio cannot tell two notes on the same line apart when it ties them
            if(std::any_of(keys.begin(), keys.end(), [&](double x) { return std::fabs(x - key) < 3; })) continue;
            keys.push_back(key);
          }
          std::sort(keys.begin(), keys.end());
          for(double k : keys) { char s[32]; rsvb_midi_name(k, 0, s, 32); names.push_back(s); }
          for(auto& x : names) c.push_back(x.c_str());
          rsvb_marks m; memset(&m, 0, sizeof m);
          m.articulations = rand() % 4 ? 0 : 1u << (rand() % 5);
          m.tie = rand() % 5 == 0; m.slur_start = rand() % 6 == 0; m.slur_end = rand() % 6 == 0;
          if(rand() % 8 == 0) strcpy(m.dynamic, rand() % 2 ? "pp" : "zz");
          Expect(rsvb_event(b, p, ticks, long(c.size()), c.data(), &m), "event");
          if(rand() % 10 == 0) rsvb_text(b, p, "a<b>\xC3", rand() % 2);
          std::map<double, size_t> now;
          for(double k : keys)
          {
            size_t at;
            if(tied && open.count(k)) at = open[k], want[at].dur += ticks / Q;
            else at = want.size(), want.push_back({p, t / Q, k, ticks / Q});
            now[k] = at;
          }
          open = now, tied = m.tie, t += ticks;
        }
      }
    }
    long len; int fill = rand() % 2;
    char* x = rsvb_musicxml(b, fill, &len);
    char name[32]; snprintf(name, 32, "random-%d", R + 1);
    if(!x) printf("%s: no score\n", name), Failures++;
    else
    {
      double L = rsvb_end(b), me = rsvb_measure(b);
      if(fill && me > 0) L = std::ceil(L / me) * me;
      if(!RoundTrip(e, x, len, want, name, L / Q)) { Failures++; Save(Out + "/" + name + ".musicxml", x, len); }
      free(x);
    }
    rsvb_free(b);
  }
  rsv_free(e);
  printf("%d failures\n", Failures);
  return Failures != 0;
}
