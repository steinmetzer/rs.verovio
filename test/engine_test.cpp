// Runs the engine outside Max: engine_test <verovio data folder> <score> <png prefix or -> [page_w page_h wrap spacing font]
#include "rs_verovio_engine.h"
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

static double Now()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static bool Wait(rsv_engine* e, rsv_reply& r)
{
  for(int i = 0; i < 60000; i++)
  {
    if(rsv_next_reply(e, &r)) return true;
    usleep(1000);
  }
  return false;
}
static CGContextRef C(void* c) { return (CGContextRef)c; }
static void mv(void* c, double x, double y) { CGContextMoveToPoint(C(c), x, y); }
static void ln(void* c, double x, double y) { CGContextAddLineToPoint(C(c), x, y); }
static void cv(void* c, double a, double b, double d, double e, double f, double g)
{ CGContextAddCurveToPoint(C(c), a, b, d, e, f, g); }
static void cl(void* c) { CGContextClosePath(C(c)); }
static void dr(void* c, long el, double r, double g, double b, double a,
  double sr, double sg, double sb, double sa, double w)
{
  if(el >= 0) b = 0.8;   //notes in blue: shows which paths are tagged
  CGContextSetRGBFillColor(C(c), r, g, b, a);
  CGContextSetRGBStrokeColor(C(c), sr, sg, sb, sa);
  CGContextSetLineWidth(C(c), w);
  CGContextDrawPath(C(c), a > 0 && w > 0 ? kCGPathFillStroke : a > 0 ? kCGPathFill : kCGPathStroke);
}
static void SavePNG(const rsv_result* R, long pg, const char* path, double scale)
{
  double w, h;
  rsv_result_page_size(R, pg, &w, &h);
  size_t W = size_t(std::min(w * scale, 6000.)), H = size_t(h * scale);
  CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
  CGContextRef c = CGBitmapContextCreate(0, W, H, 8, 0, cs, kCGImageAlphaPremultipliedLast);
  CGContextSetRGBFillColor(c, 1, 1, 1, 1);
  CGContextFillRect(c, CGRectMake(0, 0, W, H));
  CGContextTranslateCTM(c, 0, H);
  CGContextScaleCTM(c, 1, -1);
  rsv_sink s = {c, mv, ln, cv, cl, dr};
  rsv_result_paint_page(R, pg, &s, scale, 0, 0, 0, 0, W, H);
  CGImageRef im = CGBitmapContextCreateImage(c);
  CFURLRef u = CFURLCreateFromFileSystemRepresentation(0, (const UInt8*)path, strlen(path), false);
  CGImageDestinationRef d = CGImageDestinationCreateWithURL(u, CFSTR("public.png"), 1, 0);
  CGImageDestinationAddImage(d, im, 0);
  CGImageDestinationFinalize(d);
}
int main(int n, char** a)
{
  if(n < 4) return 2;
  rsv_set_resource_path(a[1]);
  std::ifstream f(a[2], std::ios::binary);
  std::string Data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  rsv_params p;
  memset(&p, 0, sizeof(p));
  p.page_w = n > 4 ? atof(a[4]) : 11, p.page_h = n > 5 ? atof(a[5]) : 8, p.wrap = n > 6 ? atoi(a[6]) : 1;
  p.spacing = n > 7 ? atof(a[7]) : -1;
  if(n > 8) strncpy(p.font, a[8], 31);
  rsv_engine* e = rsv_new(0, 0);
  rsv_reply r;
  for(int pass = 0; pass < 3; pass++)
  {
    double t = Now();
    if(pass == 1) p.page_w *= 0.9;
    if(pass < 2) pass ? rsv_request_layout(e, &p) : rsv_request_load(e, Data.data(), long(Data.size()), &p);
    else { if(a[3][0] == '-') break; rsv_request_pdf(e, (std::string(a[3]) + ".pdf").c_str()); }
    if(not Wait(e, r)) { printf("no reply\n"); return 1; }
    printf("%s kind %d ok %d %.0f ms %s\n", pass == 0 ? "load" : pass == 1 ? "layout" : "pdf",
      r.kind, r.ok, (Now() - t) * 1000., r.text);
    if(r.kind != RSV_REPLY_RESULT) continue;
    const rsv_result* R = r.result;
    if(pass == 0)
    {
      long E = rsv_result_element_count(R), Bad = 0;
      printf("%ld pages %ld systems %ld elements length %g tempi %ld\n", rsv_result_page_count(R),
        rsv_result_system_count(R), E, rsv_result_length(R), rsv_result_tempo_count(R));
      for(long i = 0; i < E; i++)
      {
        rsv_element x;
        rsv_result_element(R, i, &x);
        if(x.w <= 0) Bad++;
        if(i < 14) printf("  %d p%ld s%ld part%ld on %.3f dur %.3f tied %.3f key %.1f %s x %.2f head %.2f\n",
          x.kind, x.page, x.system, x.part, x.onset, x.duration, x.tied_duration, x.key, x.pitch, x.x, x.head_x);
      }
      printf("  undrawn %ld\n", Bad);
      double Px = -1; long Pp = -1; int Back = 0;
      for(double q = 0; q < rsv_result_length(R); q += 0.125)
      {
        long pg; double x, y0, y1;
        if(not rsv_result_cursor(R, q, &pg, &x, &y0, &y1)) { printf("  no cursor at %g\n", q); break; }
        static double Py = -1;
        if(pg == Pp and y0 == Py and x < Px - 1e-6) Back++;
        Px = x, Pp = pg, Py = y0;
      }
      printf("  cursor steps backwards: %d\n", Back);
      if(a[3][0] != '-')
        for(long i = 0; i < std::min(rsv_result_page_count(R), 2L); i++)
          SavePNG(R, i, (std::string(a[3]) + "-" + std::to_string(i + 1) + ".png").c_str(), 110);
    }
    rsv_result_free(r.result);
  }
  rsv_free(e);
}
