/*
  rs_verovio_engine.cpp — the only translation unit that includes Verovio.

  Verovio: https://github.com/rism-digital/verovio (LGPL v3 or later). Built
  unmodified as a static library by verovio-lib/CMakeLists.txt. Its fonts
  (Leipzig, Bravura, Tinos; SIL OFL) are read from the external's bundle.

  Every Verovio call happens on one worker thread shared by all rs.verovio
  objects. What the Max side reads is an rsv_result: plain C++ data recorded
  by a Verovio device context on the worker, with no SVG in between.
*/

#include "toolkit.h"
#include "accid.h"
#include "devicecontext.h"
#include "doc.h"
#include "glyph.h"
#include "resources.h"
#include "fontstore.h"
#include "tempo.h"
#include "atts_shared.h"
#include "layer.h"
#include "measure.h"
#include "mrest.h"
#include "multirest.h"
#include "note.h"
#include "rest.h"
#include "staff.h"
#include "system.h"
#include "toolkitdef.h"
#include "json.hpp"
#include "pugixml.hpp"

#include "rs_verovio_engine.h"

#include <pthread.h>
#include <zlib.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//------------------------------------------------------------------------------
// Result: plain data, readable on any thread
//------------------------------------------------------------------------------

namespace
{
  enum { OpMove = 0, OpLine, OpCurve, OpClose };

  struct RecordedPath
  {
    size_t FirstOp, OpCount, FirstPoint, PointCount;   //PointCount: x,y values
    float Fill[4], Stroke[4], StrokeWidth;
    long Element;
    double X0, Y0, X1, Y1;          //bounds in page inches (y down)
  };

  struct RecordedPage
  {
    double W, H;
    std::vector<unsigned char> Ops;
    std::vector<double> Points;      //x,y pairs; a curve uses three pairs
    std::vector<RecordedPath> Paths;
  };

  struct SystemInfo
  {
    long Page;
    double X0, Y0, X1, Y1;           //staff area, page inches (y down)
    double Start, End;               //quarter notes
    std::vector<std::pair<double, double> > Timeline;   //(quarters, x)
  };
}

struct rsv_result
{
  std::vector<RecordedPage> Pages;
  std::vector<rsv_element> Elements;
  std::vector<SystemInfo> Systems;
  std::vector<std::pair<double, double> > Tempi;   //(quarters, quarters per minute)
  double Length;
  rsv_result() : Length(0.) {}
};

//------------------------------------------------------------------------------
// Notes and rests: pitch and time
//------------------------------------------------------------------------------

namespace
{
  /*Alteration in semitones, quarter tones included. The sounding accidental
  wins; a written one is only a fallback. Returns false for accidentals of
  other tuning systems (Turkish commas), which Verovio itself rounds.*/
  bool Alteration(const vrv::Note* N, double& Alter)
  {
    using namespace vrv;
    Alter = 0.;
    const Accid* A = N->GetDrawingAccid();
    if(not A)
      return true;
    switch(A->GetAccidGes())
    {
      case ACCIDENTAL_GESTURAL_NONE: break;
      case ACCIDENTAL_GESTURAL_n: return true;
      case ACCIDENTAL_GESTURAL_s: Alter = 1.; return true;
      case ACCIDENTAL_GESTURAL_f: Alter = -1.; return true;
      case ACCIDENTAL_GESTURAL_ss: Alter = 2.; return true;
      case ACCIDENTAL_GESTURAL_ff: Alter = -2.; return true;
      case ACCIDENTAL_GESTURAL_ts: Alter = 3.; return true;
      case ACCIDENTAL_GESTURAL_tf: Alter = -3.; return true;
      case ACCIDENTAL_GESTURAL_su: Alter = 1.5; return true;
      case ACCIDENTAL_GESTURAL_sd: Alter = 0.5; return true;
      case ACCIDENTAL_GESTURAL_fu: Alter = -0.5; return true;
      case ACCIDENTAL_GESTURAL_fd: Alter = -1.5; return true;
      case ACCIDENTAL_GESTURAL_xu: Alter = 2.5; return true;
      case ACCIDENTAL_GESTURAL_ffd: Alter = -2.5; return true;
      default: return false;
    }
    switch(A->GetAccid())
    {
      case ACCIDENTAL_WRITTEN_NONE: case ACCIDENTAL_WRITTEN_n: return true;
      case ACCIDENTAL_WRITTEN_s: case ACCIDENTAL_WRITTEN_ns: Alter = 1.; return true;
      case ACCIDENTAL_WRITTEN_f: case ACCIDENTAL_WRITTEN_nf: Alter = -1.; return true;
      case ACCIDENTAL_WRITTEN_ss: case ACCIDENTAL_WRITTEN_x: Alter = 2.; return true;
      case ACCIDENTAL_WRITTEN_ff: Alter = -2.; return true;
      case ACCIDENTAL_WRITTEN_xs: case ACCIDENTAL_WRITTEN_sx:
      case ACCIDENTAL_WRITTEN_ts: Alter = 3.; return true;
      case ACCIDENTAL_WRITTEN_tf: Alter = -3.; return true;
      case ACCIDENTAL_WRITTEN_1qs: case ACCIDENTAL_WRITTEN_sd:
      case ACCIDENTAL_WRITTEN_nu: case ACCIDENTAL_WRITTEN_sori: Alter = 0.5; return true;
      case ACCIDENTAL_WRITTEN_1qf: case ACCIDENTAL_WRITTEN_fu:
      case ACCIDENTAL_WRITTEN_nd: case ACCIDENTAL_WRITTEN_koron: Alter = -0.5; return true;
      case ACCIDENTAL_WRITTEN_3qs: case ACCIDENTAL_WRITTEN_su:
      case ACCIDENTAL_WRITTEN_xd: Alter = 1.5; return true;
      case ACCIDENTAL_WRITTEN_3qf: case ACCIDENTAL_WRITTEN_fd:
      case ACCIDENTAL_WRITTEN_ffu: Alter = -1.5; return true;
      case ACCIDENTAL_WRITTEN_xu: Alter = 2.5; return true;
      case ACCIDENTAL_WRITTEN_ffd: Alter = -2.5; return true;
      default: return false;
    }
  }

  //"F#4", "Bb3", "Cq4" (quarter tone up), "Bbd3" (flat and a quarter down).
  void SetPitch(const vrv::Note* N, rsv_element& E)
  {
    E.key = N->GetMIDIPitch();
    if(not N->HasPname() or not N->HasOct())
      return;
    static const char Letters[] = "CDEFGAB";
    static const int Classes[] = {0, 2, 4, 5, 7, 9, 11};
    int i = int(N->GetPname()) - int(vrv::PITCHNAME_c);
    if(i < 0 or i > 6)
      return;
    double Alter = 0.;
    std::string Sign;
    if(Alteration(N, Alter))
    {
      if(not N->HasPnum() and not N->HasPnameGes() and not N->HasOctGes())
        E.key = Classes[i] + (N->GetOct() + 1) * 12 + Alter;
      int Whole = int(std::fabs(Alter));
      Sign.assign(size_t(Whole), Alter < 0. ? 'b' : '#');
      if(std::fabs(Alter) > Whole)
        Sign += Alter < 0. ? 'd' : 'q';
    }
    else
      Sign = "?";
    snprintf(E.pitch, sizeof(E.pitch), "%c%s%d", Letters[i], Sign.c_str(), int(N->GetOct()));
  }

  //Fills everything but the graphics; false for elements that are not reported.
  bool Describe(const vrv::Object* O, rsv_element& E)
  {
    using namespace vrv;
    memset(&E, 0, sizeof(E));
    E.page = E.system = -1;
    E.key = -1.;
    const Measure* M = dynamic_cast<const Measure*>(O->GetFirstAncestor(MEASURE));
    const Staff* St = dynamic_cast<const Staff*>(O->GetFirstAncestor(STAFF));
    if(not M or not St)
      return false;
    E.part = St->GetN() - 1;
    double Start = M->GetScoreTimeOnset().ToDouble();
    if(const Note* N = dynamic_cast<const Note*>(O))
    {
      E.kind = RSV_ELEMENT_NOTE;
      E.onset = Start + N->GetScoreTimeOnset().ToDouble();
      E.duration = N->GetScoreTimeDuration().ToDouble();
      double Tied = N->GetScoreTimeTiedDuration().ToDouble();
      E.tied_duration = Tied < 0. ? 0. : E.duration + Tied;
      SetPitch(N, E);
    }
    else if(const Rest* R = dynamic_cast<const Rest*>(O))
    {
      E.kind = RSV_ELEMENT_REST;
      E.onset = Start + R->GetScoreTimeOnset().ToDouble();
      E.duration = E.tied_duration = R->GetScoreTimeDuration().ToDouble();
    }
    else   //rest for a whole bar or several
    {
      E.kind = RSV_ELEMENT_REST;
      E.onset = Start;
      E.duration = E.tied_duration = M->GetScoreTimeOffset().ToDouble() - Start;
    }
    return true;
  }
}

//------------------------------------------------------------------------------
// Device context that records Verovio's drawing (worker thread only)
//------------------------------------------------------------------------------

namespace
{
  struct Affine2
  {
    double a, b, c, d, e, f;         //x' = a x + c y + e, y' = b x + d y + f
    Affine2() : a(1), b(0), c(0), d(1), e(0), f(0) {}
    void Map(double x, double y, double& X, double& Y) const
      { X = a * x + c * y + e; Y = b * x + d * y + f; }
    Affine2 After(const Affine2& m) const    //this applied after m
    {
      Affine2 r;
      r.a = a * m.a + c * m.b, r.b = b * m.a + d * m.b;
      r.c = a * m.c + c * m.d, r.d = b * m.c + d * m.d;
      r.e = a * m.e + c * m.f + e, r.f = b * m.e + d * m.f + f;
      return r;
    }
  };

  struct Outline
  {
    std::vector<unsigned char> Ops;
    std::vector<double> Points;
  };

  //Font outlines ("M x y L x y Q ... C ... Z", y up), parsed once per glyph.
  const Outline& OutlineOf(const vrv::Resources& R, uint64_t Face, int GlyphID)
  {
    static std::map<std::pair<uint64_t, int>, Outline>* Cache =
      new std::map<std::pair<uint64_t, int>, Outline>;
    std::pair<uint64_t, int> Key(Face, GlyphID);
    std::map<std::pair<uint64_t, int>, Outline>::iterator it = Cache->find(Key);
    if(it != Cache->end())
      return it->second;
    Outline& O = (*Cache)[Key];
    vrv::FontStore::FaceIdentity ID;
    ID.m_value = Face;
    std::optional<std::string> S = R.GetFontStore().GetGlyphOutline(ID, GlyphID);
    if(not S)
      return O;
    const char* p = S->c_str();
    double x = 0., y = 0., v[6];
    while(*p)
    {
      char Op = *p++;
      int n = Op == 'M' or Op == 'L' ? 2 : Op == 'Q' ? 4 : Op == 'C' ? 6 : 0;
      for(int i = 0; i < n; i++)
      {
        char* End = 0;
        v[i] = strtod(p, &End);
        p = End;
      }
      if(Op == 'M' or Op == 'L')
      {
        O.Ops.push_back(Op == 'M' ? OpMove : OpLine);
        O.Points.insert(O.Points.end(), v, v + 2);
        x = v[0], y = v[1];
      }
      else if(Op == 'Q')
      {
        double C[6] = {x + 2. / 3. * (v[0] - x), y + 2. / 3. * (v[1] - y),
          v[2] + 2. / 3. * (v[0] - v[2]), v[3] + 2. / 3. * (v[1] - v[3]), v[2], v[3]};
        O.Ops.push_back(OpCurve);
        O.Points.insert(O.Points.end(), C, C + 6);
        x = v[2], y = v[3];
      }
      else if(Op == 'C')
      {
        O.Ops.push_back(OpCurve);
        O.Points.insert(O.Points.end(), v, v + 6);
        x = v[4], y = v[5];
      }
      else if(Op == 'Z')
        O.Ops.push_back(OpClose);
    }
    return O;
  }

  bool ParseColor(const std::string& s, int& Color)
  {
    if(s.size() == 7 and s[0] == '#')
    {
      Color = int(strtol(s.c_str() + 1, 0, 16));
      return true;
    }
    static const std::map<std::string, int> Names = {{"black", 0}, {"white", 0xffffff},
      {"red", 0xff0000}, {"green", 0x008000}, {"lime", 0x00ff00}, {"blue", 0x0000ff},
      {"cyan", 0x00ffff}, {"aqua", 0x00ffff}, {"magenta", 0xff00ff}, {"fuchsia", 0xff00ff},
      {"yellow", 0xffff00}, {"orange", 0xffa500}, {"gray", 0x808080}, {"grey", 0x808080},
      {"silver", 0xc0c0c0}, {"purple", 0x800080}, {"brown", 0xa52a2a}, {"navy", 0x000080},
      {"maroon", 0x800000}, {"olive", 0x808000}, {"teal", 0x008080}, {"pink", 0xffc0cb}};
    std::map<std::string, int>::const_iterator it = Names.find(s);
    if(it == Names.end())
      return false;
    Color = it->second;
    return true;
  }

  class RecordingContext : public vrv::DeviceContext
  {
    struct Level
    {
      long Element;
      int Color;                     //what "current color" means here
      Affine2 A;
      bool Rotated, IsStaff;
    };

    rsv_result& R;
    std::map<const vrv::Object*, long>& Known;
    double Inch;                     //drawing units per inch
    RecordedPage* Page;
    std::vector<Level> Stack;
    int OriginX, OriginY;

    //the current line of text
    double TextX, TextWidth;
    int TextY;
    size_t TextFirstPath;
    vrv::data_HORIZONTALALIGNMENT TextAlign;

    RecordedPath Path;               //under construction

    void PushLevel(const vrv::Object* O)
    {
      Level L = Stack.back();
      L.Rotated = false;
      L.IsStaff = false;
      if(O)
      {
        L.IsStaff = O->Is(vrv::STAFF);
        if(O->IsAnyOf(std::array{vrv::NOTE, vrv::REST, vrv::MREST, vrv::MULTIREST}))
          L.Element = Register(O);
        else if(O->IsAnyOf(std::array{vrv::MEASURE, vrv::STAFF, vrv::LAYER}))
          L.Element = -1;
        if(O->HasAttClass(vrv::ATT_COLOR))
        {
          const vrv::AttColor* C = dynamic_cast<const vrv::AttColor*>(O);
          int Color;
          if(C and C->HasColor() and ParseColor(C->GetColor(), Color))
            L.Color = Color;
        }
      }
      Stack.push_back(L);
    }

    void PopLevel()
    {
      if(Stack.size() > 1)
        Stack.pop_back();
    }

    long Register(const vrv::Object* O)
    {
      std::map<const vrv::Object*, long>::iterator it = Known.find(O);
      if(it != Known.end())
        return it->second;
      rsv_element E;
      long Index = -1;
      if(Describe(O, E))
      {
        E.system = long(R.Systems.size()) - 1;
        E.head_x = (O->GetDrawingX() + OriginX) / Inch;
        Index = long(R.Elements.size());
        R.Elements.push_back(E);
      }
      Known[O] = Index;
      return Index;
    }

    void Begin()
    {
      memset(&Path, 0, sizeof(Path));
      Path.FirstOp = Page->Ops.size();
      Path.FirstPoint = Page->Points.size();
      Path.Element = Stack.back().Element;
      Path.X0 = Path.Y0 = 1e30;
      Path.X1 = Path.Y1 = -1e30;
    }

    void Pt(double x, double y)
    {
      double X, Y;
      Stack.back().A.Map(x, y, X, Y);
      X = (X + OriginX) / Inch, Y = (Y + OriginY) / Inch;
      Page->Points.push_back(X);
      Page->Points.push_back(Y);
      Path.X0 = std::min(Path.X0, X), Path.X1 = std::max(Path.X1, X);
      Path.Y0 = std::min(Path.Y0, Y), Path.Y1 = std::max(Path.Y1, Y);
    }

    void Move(double x, double y) { Page->Ops.push_back(OpMove); Pt(x, y); }
    void Line(double x, double y) { Page->Ops.push_back(OpLine); Pt(x, y); }
    void Close() { Page->Ops.push_back(OpClose); }
    void Curve(double a, double b, double c, double d, double e, double f)
    {
      Page->Ops.push_back(OpCurve);
      Pt(a, b), Pt(c, d), Pt(e, f);
    }

    void SetColor(float* Out, int Color, float Opacity)
    {
      if(Color == COLOR_NONE)
        Color = Stack.back().Color;
      Out[0] = float((Color >> 16) & 255) / 255.f;
      Out[1] = float((Color >> 8) & 255) / 255.f;
      Out[2] = float(Color & 255) / 255.f;
      Out[3] = Opacity < 0.f ? 1.f : Opacity;
    }

    void End(bool Fill, bool Stroke)
    {
      Path.OpCount = Page->Ops.size() - Path.FirstOp;
      Path.PointCount = Page->Points.size() - Path.FirstPoint;
      if(not Path.OpCount or not Path.PointCount)
        return;
      const vrv::Brush& B = m_brushStack.top();
      const vrv::Pen& P = m_penStack.top();
      if(Fill)
        SetColor(Path.Fill, B.GetColor(), B.GetOpacity());
      if(Stroke and P.GetWidth() > 0)
      {
        SetColor(Path.Stroke, P.GetColor(), P.GetOpacity());
        Path.StrokeWidth = float(P.GetWidth() / Inch);
      }
      Page->Paths.push_back(Path);
    }

    //Strokes a polyline, cut into dashes if the pen has them.
    void Polyline(const std::vector<std::pair<double, double> >& P, bool Closed)
    {
      const vrv::Pen& Pen = m_penStack.top();
      double Dash = Pen.GetDashLength(), Gap = Pen.GetGapLength() > 0 ? Pen.GetGapLength() : Dash;
      if(P.size() < 2)
        return;
      Begin();
      if(Dash <= 0.)
      {
        Move(P[0].first, P[0].second);
        for(size_t i = 1; i < P.size(); i++)
          Line(P[i].first, P[i].second);
        if(Closed)
          Close();
      }
      else
      {
        std::vector<std::pair<double, double> > Q(P);
        if(Closed)
          Q.push_back(P[0]);
        bool On = true;
        double Left = Dash;
        Move(Q[0].first, Q[0].second);
        for(size_t i = 1; i < Q.size(); i++)
        {
          double x = Q[i - 1].first, y = Q[i - 1].second;
          double dx = Q[i].first - x, dy = Q[i].second - y;
          double Len = std::sqrt(dx * dx + dy * dy), At = 0.;
          while(Len - At > Left)
          {
            At += Left;
            if(On)
              Line(x + dx * At / Len, y + dy * At / Len);
            else
              Move(x + dx * At / Len, y + dy * At / Len);
            On = not On;
            Left = On ? Dash : Gap;
          }
          Left -= Len - At;
          if(On)
            Line(Q[i].first, Q[i].second);
        }
      }
      End(false, true);
    }

    void DashedOrPlainCurve(const double* b)     //8 values: cubic
    {
      if(m_penStack.top().GetDashLength() > 0)
      {
        std::vector<std::pair<double, double> > P;
        for(int i = 0; i <= 48; i++)
        {
          double t = i / 48., u = 1. - t;
          double w[4] = {u * u * u, 3 * u * u * t, 3 * u * t * t, t * t * t};
          P.push_back(std::make_pair(w[0] * b[0] + w[1] * b[2] + w[2] * b[4] + w[3] * b[6],
            w[0] * b[1] + w[1] * b[3] + w[2] * b[5] + w[3] * b[7]));
        }
        Polyline(P, false);
        return;
      }
      Begin();
      Move(b[0], b[1]);
      Curve(b[2], b[3], b[4], b[5], b[6], b[7]);
      End(false, true);
    }

    void DrawOutline(const Outline& O, double x, double y, double sx, double sy)
    {
      if(O.Ops.empty())
        return;
      Begin();
      const double* p = O.Points.data();
      for(size_t i = 0; i < O.Ops.size(); i++)
        switch(O.Ops[i])
        {
          case OpMove: Move(x + p[0] * sx, y - p[1] * sy); p += 2; break;
          case OpLine: Line(x + p[0] * sx, y - p[1] * sy); p += 2; break;
          case OpCurve:
            Curve(x + p[0] * sx, y - p[1] * sy, x + p[2] * sx, y - p[3] * sy,
              x + p[4] * sx, y - p[5] * sy);
            p += 6;
            break;
          default: Close();
        }
      End(true, false);
    }

    //Shifts what was drawn since the line began, for centred and right-aligned text.
    void FinishTextLine()
    {
      double Shift = TextAlign == vrv::HORIZONTALALIGNMENT_right ? -TextWidth :
        TextAlign == vrv::HORIZONTALALIGNMENT_center ? -TextWidth / 2. : 0.;
      Shift /= Inch;
      if(Shift != 0.)
        for(size_t i = TextFirstPath; i < Page->Paths.size(); i++)
        {
          RecordedPath& P = Page->Paths[i];
          for(size_t j = 0; j < P.PointCount; j += 2)
            Page->Points[P.FirstPoint + j] += Shift;
          P.X0 += Shift, P.X1 += Shift;
        }
      TextWidth = 0.;
      TextFirstPath = Page->Paths.size();
    }

    public:

    RecordingContext(rsv_result& Result, std::map<const vrv::Object*, long>& K, double UnitsPerInch)
      : R(Result), Known(K), Inch(UnitsPerInch), Page(0), OriginX(0), OriginY(0),
        TextX(0.), TextWidth(0.), TextY(0), TextFirstPath(0),
        TextAlign(vrv::HORIZONTALALIGNMENT_left)
    {
      Level L;
      L.Element = -1;
      L.Color = COLOR_BLACK;
      L.Rotated = L.IsStaff = false;
      Stack.push_back(L);
    }

    void StartPage() override
    {
      R.Pages.push_back(RecordedPage());
      Page = &R.Pages.back();
      //width and height are in page units, a tenth of the drawing resolution
      Page->W = GetWidth() * DEFINITION_FACTOR / Inch;
      Page->H = GetContentHeight() * DEFINITION_FACTOR / Inch;
    }
    void EndPage() override {}

    void SetBackground(int, int) override {}
    void SetBackgroundImage(void*, double) override {}
    void SetBackgroundMode(int) override {}
    void SetTextForeground(int Color) override { m_brushStack.top().SetColor(Color); }
    void SetTextBackground(int) override {}
    void SetLogicalOrigin(int x, int y) override { OriginX = -x, OriginY = -y; }
    vrv::Point GetLogicalOrigin() override { return vrv::Point(OriginX, OriginY); }

    void DrawQuadBezierPath(vrv::Point p[3]) override
    {
      double b[8] = {double(p[0].x), double(p[0].y),
        p[0].x + 2. / 3. * (p[1].x - p[0].x), p[0].y + 2. / 3. * (p[1].y - p[0].y),
        p[2].x + 2. / 3. * (p[1].x - p[2].x), p[2].y + 2. / 3. * (p[1].y - p[2].y),
        double(p[2].x), double(p[2].y)};
      DashedOrPlainCurve(b);
    }
    void DrawCubicBezierPath(vrv::Point p[4]) override
    {
      double b[8];
      for(int i = 0; i < 4; i++)
        b[2 * i] = p[i].x, b[2 * i + 1] = p[i].y;
      DashedOrPlainCurve(b);
    }
    void DrawCubicBezierPathFilled(vrv::Point p[4], vrv::Point q[4]) override
    {
      Begin();
      Move(p[0].x, p[0].y);
      Curve(p[1].x, p[1].y, p[2].x, p[2].y, p[3].x, p[3].y);
      Line(q[3].x, q[3].y);
      Curve(q[2].x, q[2].y, q[1].x, q[1].y, q[0].x, q[0].y);
      Close();
      End(true, true);
    }
    void DrawBentParallelogramFilled(vrv::Point s[4], int h) override
    {
      Begin();
      Move(s[0].x, s[0].y);
      Curve(s[1].x, s[1].y, s[2].x, s[2].y, s[3].x, s[3].y);
      Line(s[3].x, s[3].y + h);
      Curve(s[2].x, s[2].y + h, s[1].x, s[1].y + h, s[0].x, s[0].y + h);
      Close();
      End(true, true);
    }
    void DrawCircle(int x, int y, int r) override { DrawEllipse(x - r, y - r, 2 * r, 2 * r); }
    void DrawEllipse(int x, int y, int w, int h) override
    {
      double rx = w / 2., ry = h / 2., cx = x + rx, cy = y + ry, k = 0.5522847498;
      Begin();
      Move(cx + rx, cy);
      Curve(cx + rx, cy + k * ry, cx + k * rx, cy + ry, cx, cy + ry);
      Curve(cx - k * rx, cy + ry, cx - rx, cy + k * ry, cx - rx, cy);
      Curve(cx - rx, cy - k * ry, cx - k * rx, cy - ry, cx, cy - ry);
      Curve(cx + k * rx, cy - ry, cx + rx, cy - k * ry, cx + rx, cy);
      Close();
      End(true, true);
    }
    void DrawEllipticArc(int x, int y, int w, int h, double Start, double Stop) override
    {
      double rx = w / 2., ry = h / 2.;
      if(Stop <= Start)
        Stop += 360.;
      std::vector<std::pair<double, double> > P;
      for(int i = 0; i <= 48; i++)
      {
        double a = (Start + (Stop - Start) * i / 48.) * M_PI / 180.;
        P.push_back(std::make_pair(x + rx + rx * cos(a), y + ry - ry * sin(a)));
      }
      Polyline(P, false);
    }
    void DrawLine(int x1, int y1, int x2, int y2) override
    {
      if(Stack.back().IsStaff and y1 == y2 and not R.Systems.empty())
      {
        //staff lines give the system its extent
        SystemInfo& S = R.Systems.back();
        double X0 = (std::min(x1, x2) + OriginX) / Inch, X1 = (std::max(x1, x2) + OriginX) / Inch;
        double Y = (y1 + OriginY) / Inch;
        S.X0 = std::min(S.X0, X0), S.X1 = std::max(S.X1, X1);
        S.Y0 = std::min(S.Y0, Y), S.Y1 = std::max(S.Y1, Y);
      }
      std::vector<std::pair<double, double> > P;
      P.push_back(std::make_pair(double(x1), double(y1)));
      P.push_back(std::make_pair(double(x2), double(y2)));
      Polyline(P, false);
    }
    void DrawPolyline(int n, vrv::Point p[], bool Closed) override
    {
      std::vector<std::pair<double, double> > P;
      for(int i = 0; i < n; i++)
        P.push_back(std::make_pair(double(p[i].x), double(p[i].y)));
      Polyline(P, Closed);
    }
    void DrawPolygon(int n, vrv::Point p[]) override
    {
      if(n < 1)
        return;
      Begin();
      Move(p[0].x, p[0].y);
      for(int i = 1; i < n; i++)
        Line(p[i].x, p[i].y);
      Close();
      End(true, true);
    }
    void DrawRectangle(int x, int y, int w, int h) override { DrawRoundedRectangle(x, y, w, h, 0); }
    void DrawRoundedRectangle(int x, int y, int w, int h, int) override
    {
      Begin();
      Move(x, y), Line(x + w, y), Line(x + w, y + h), Line(x, y + h), Close();
      End(true, true);
    }

    void StartText(int x, int y, vrv::data_HORIZONTALALIGNMENT Align) override
    {
      PushLevel(0);
      TextX = x, TextY = y, TextWidth = 0., TextAlign = Align;
      TextFirstPath = Page->Paths.size();
    }
    void EndText() override
    {
      FinishTextLine();
      PopLevel();
    }
    void MoveTextTo(int x, int y, vrv::data_HORIZONTALALIGNMENT Align) override
    {
      FinishTextLine();
      TextX = x, TextY = y;
      if(Align != vrv::HORIZONTALALIGNMENT_NONE)
        TextAlign = Align;
    }
    void MoveTextVerticallyTo(int y) override { TextY = y; }

    void DrawText(const std::string&, const std::u32string& Text, int x, int y, int, int) override
    {
      vrv::FontInfo* F = m_fontStack.top();
      const vrv::Resources* Res = GetResources();
      if(x != VRV_UNSET and y != VRV_UNSET)
        TextX = x, TextY = y;
      if(F->GetSmuflFont() != vrv::SMUFL_NONE)
      {
        DrawMusicText(Text, int(std::round(TextX)), TextY, false);
        vrv::TextExtend Extent;
        GetSmuflTextExtent(Text, &Extent);
        TextX += Extent.m_width;
        TextWidth += Extent.m_width;
        return;
      }
      std::optional<vrv::FontStore::ShapedRun> Run = Res->ShapeText(*F, Text);
      if(not Run)
        return;
      int Cluster = 0;
      for(size_t i = 0; i < Run->m_glyphs.size(); i++)
      {
        const vrv::FontStore::GlyphPlacement& G = Run->m_glyphs[i];
        double Advance = 0.;
        if(i and G.m_cluster != Cluster)
          Advance = F->GetLetterSpacing();
        TextX += Advance, TextWidth += Advance;
        Cluster = G.m_cluster;
        double s = double(F->GetPointSize()) / G.m_unitsPerEm;
        DrawOutline(OutlineOf(*Res, G.m_face.m_value, G.m_glyphId),
          TextX + G.m_offsetX * s, TextY - G.m_offsetY * s, s * F->GetWidthToHeightRatio(), s);
        TextX += G.m_advanceX * s, TextWidth += G.m_advanceX * s;
      }
    }
    void DrawRotatedText(const std::string&, int, int, double) override {}

    void DrawMusicText(const std::u32string& Text, int x, int y, bool) override
    {
      vrv::FontInfo* F = m_fontStack.top();
      const vrv::Resources* Res = GetResources();
      for(char32_t c : Text)
      {
        const vrv::Glyph* G = GetMusicGlyph(c);
        if(not G)
          continue;
        //glyph metrics are ten times the font's units, outlines are not
        double s = double(F->GetPointSize()) / G->GetUnitsPerEm() * DEFINITION_FACTOR;
        DrawOutline(OutlineOf(*Res, G->GetFaceIdentity(), G->GetGlyphId()), x, y,
          s * F->GetWidthToHeightRatio(), s);
        if(G->GetHorizAdvX() > 0)
          x += G->GetHorizAdvX() * F->GetPointSize() / G->GetUnitsPerEm();
        else
        {
          int gx, gy, w, h;
          G->GetBoundingBox(gx, gy, w, h);
          x += w * F->GetPointSize() / G->GetUnitsPerEm();
        }
      }
    }

    void DrawSpline(int, vrv::Point[]) override {}
    void DrawGraphicUri(int, int, int, int, const std::string&) override {}
    void DrawSvgShape(int, int, int, int, double, pugi::xml_node) override {}
    void DrawBackgroundImage(int, int) override {}

    void StartGraphic(vrv::Object* O, const std::string&, const std::string&,
      vrv::GraphicID, bool) override
    {
      if(O and O->Is(vrv::SYSTEM))
      {
        SystemInfo S;
        S.Page = long(R.Pages.size()) - 1;
        S.X0 = S.Y0 = 1e30, S.X1 = S.Y1 = -1e30;
        S.Start = 1e30, S.End = -1e30;
        R.Systems.push_back(S);
      }
      else if(O and O->Is(vrv::MEASURE) and not R.Systems.empty())
      {
        const vrv::Measure* M = dynamic_cast<const vrv::Measure*>(O);
        SystemInfo& S = R.Systems.back();
        S.Start = std::min(S.Start, M->GetScoreTimeOnset().ToDouble());
        S.End = std::max(S.End, M->GetScoreTimeOffset().ToDouble());
      }
      PushLevel(O);
    }
    void EndGraphic(vrv::Object*, vrv::View*) override { PopLevel(); }
    void ResumeGraphic(vrv::Object* O, std::string) override { PushLevel(O); }
    void EndResumedGraphic(vrv::Object*, vrv::View*) override { PopLevel(); }
    void StartCustomGraphic(const std::string&, std::string, std::string) override { PushLevel(0); }
    void EndCustomGraphic() override { PopLevel(); }
    void SetCustomGraphicColor(const std::string& s) override
    {
      int Color;
      if(ParseColor(s, Color))
        Stack.back().Color = Color;
    }
    void RotateGraphic(vrv::Point const& O, double Angle) override
    {
      if(Stack.back().Rotated)
        return;
      double t = Angle * M_PI / 180.;
      Affine2 M;
      M.a = cos(t), M.b = sin(t), M.c = -sin(t), M.d = cos(t);
      M.e = O.x - M.a * O.x - M.c * O.y;
      M.f = O.y - M.b * O.x - M.d * O.y;
      Stack.back().A = Stack.back().A.After(M);
      Stack.back().Rotated = true;
    }
  };
}

//------------------------------------------------------------------------------
// Engraving (worker thread only)
//------------------------------------------------------------------------------

namespace
{
  const double DefaultSpace = 5.5 / 25.4 / 4.;   //inches, a 5.5 mm staff
  const double PageUnitsPerSpace = 18.;          //Verovio page units (unit = 9)

  class Kit : public vrv::Toolkit
  {
    public:
    Kit() : vrv::Toolkit(true) {}
    vrv::Doc& Document() { return m_doc; }
  };

  double SpaceOf(const rsv_params& p)
  {
    return p.staff_space > 0. ? p.staff_space : DefaultSpace;
  }

  double Clamp(double v, double lo, double hi) { return std::min(std::max(v, lo), hi); }

  std::string OptionsFor(const rsv_params& p, bool Print)
  {
    double PerInch = PageUnitsPerSpace / SpaceOf(p);
    nlohmann::json o = nlohmann::json::object();
    bool Sized = p.page_w > 0. and p.page_h > 0.;
    o["pageWidth"] = int(Clamp((Sized ? p.page_w : 6.) * PerInch, 100., 100000.));
    o["pageHeight"] = int(Clamp((Sized ? p.page_h : 6.) * PerInch, 100., 60000.));
    int Margin = Print ? int(0.5 * PerInch) : 30;
    for(const char* m : {"pageMarginLeft", "pageMarginRight", "pageMarginTop", "pageMarginBottom"})
      o[m] = int(Clamp(Margin, 0., 500.));
    o["breaks"] = p.wrap ? "auto" : "none";
    o["adjustPageHeight"] = not Print;   //screen pages end where the music ends
    o["header"] = p.header ? "auto" : "none";
    o["footer"] = "none";
    o["font"] = p.font[0] ? std::string(p.font) : std::string("Leipzig");
    o["spacingNonLinear"] = p.spacing >= 0. ? Clamp(p.spacing, 0., 1.) : 0.6;
    o["expandNever"] = true;             //the score as written, repeats not unfolded
    return o.dump();
  }

  //Orders elements by time and staff, so an index means the same note in any layout.
  void SortElements(rsv_result& R)
  {
    std::vector<size_t> Order(R.Elements.size());
    std::iota(Order.begin(), Order.end(), size_t(0));
    std::stable_sort(Order.begin(), Order.end(), [&R](size_t i, size_t j)
    {
      const rsv_element& a = R.Elements[i];
      const rsv_element& b = R.Elements[j];
      if(std::fabs(a.onset - b.onset) > 1e-6)
        return a.onset < b.onset;
      if(a.part != b.part)
        return a.part < b.part;
      return a.key < b.key;
    });
    std::vector<rsv_element> Sorted(Order.size());
    std::vector<long> NewIndex(Order.size());
    for(size_t i = 0; i < Order.size(); i++)
      Sorted[i] = R.Elements[Order[i]], NewIndex[Order[i]] = long(i);
    R.Elements.swap(Sorted);
    for(size_t pg = 0; pg < R.Pages.size(); pg++)
      for(size_t i = 0; i < R.Pages[pg].Paths.size(); i++)
      {
        long& e = R.Pages[pg].Paths[i].Element;
        if(e >= 0)
          e = NewIndex[size_t(e)];
      }
  }

  rsv_result* BuildResult(Kit& K, double Space)
  {
    std::unique_ptr<rsv_result> R(new rsv_result);
    std::map<const vrv::Object*, long> Known;
    double Inch = PageUnitsPerSpace * DEFINITION_FACTOR / Space;

    int Pages = K.GetPageCount();
    R->Pages.reserve(size_t(std::max(Pages, 0)));
    for(int i = 1; i <= Pages; i++)
    {
      RecordingContext DC(*R, Known, Inch);
      K.RenderToDeviceContext(i, &DC);
    }
    SortElements(*R);

    for(size_t pg = 0; pg < R->Pages.size(); pg++)
    {
      RecordedPage& P = R->Pages[pg];
      for(size_t i = 0; i < P.Paths.size(); i++)
      {
        const RecordedPath& Pa = P.Paths[i];
        P.H = std::max(P.H, Pa.Y1 + 0.02);        //never cut anything off
        if(Pa.Element < 0)
          continue;
        rsv_element& E = R->Elements[size_t(Pa.Element)];
        if(E.page < 0)
        {
          E.page = long(pg);
          E.x = Pa.X0, E.y = Pa.Y0;
          E.w = Pa.X1 - Pa.X0, E.h = Pa.Y1 - Pa.Y0;
        }
        else if(E.page == long(pg))
        {
          double x0 = std::min(E.x, Pa.X0), y0 = std::min(E.y, Pa.Y0);
          double x1 = std::max(E.x + E.w, Pa.X1), y1 = std::max(E.y + E.h, Pa.Y1);
          E.x = x0, E.y = y0, E.w = x1 - x0, E.h = y1 - y0;
        }
      }
    }

    std::vector<std::map<double, double> > FirstX(R->Systems.size());
    for(size_t i = 0; i < R->Elements.size(); i++)
    {
      const rsv_element& E = R->Elements[i];
      if(E.system < 0 or size_t(E.system) >= FirstX.size() or E.page < 0)
        continue;
      //a rest alone in its bar is centred: its place says nothing about time
      std::map<double, double>& T = FirstX[size_t(E.system)];
      double x = E.kind == RSV_ELEMENT_REST ? std::min(E.head_x, E.x) : E.head_x;
      std::map<double, double>::iterator it = T.find(E.onset);
      if(it == T.end() or x < it->second)
        T[E.onset] = x;
    }
    for(size_t s = 0; s < R->Systems.size(); s++)
    {
      SystemInfo& S = R->Systems[s];
      if(S.X1 < S.X0)
        S.X0 = S.Y0 = S.X1 = S.Y1 = 0.;
      if(S.End < S.Start)
        S.Start = S.End = R->Length;
      R->Length = std::max(R->Length, S.End);
      for(std::map<double, double>::iterator it = FirstX[s].begin(); it != FirstX[s].end(); ++it)
        S.Timeline.push_back(*it);
    }
    return R.release();
  }

  //Tempo per bar, for formats whose markings are not read from the source.
  std::vector<std::pair<double, double> > MeasureTempi(vrv::Doc& D)
  {
    std::vector<std::pair<double, double> > T;
    double Last = 0.;
    vrv::ListOfObjects Ms = D.FindAllDescendantsByType(vrv::MEASURE);
    if(not D.FindDescendantByType(vrv::TEMPO))
      return T;
    for(vrv::Object* O : Ms)
      if(const vrv::Measure* M = dynamic_cast<const vrv::Measure*>(O))
        if(M->GetCurrentTempo() > 0. and M->GetCurrentTempo() != Last)
        {
          Last = M->GetCurrentTempo();
          T.push_back(std::make_pair(M->GetScoreTimeOnset().ToDouble(), Last));
        }
    return T;
  }

  //----------------------------------------------------------------------------
  // PDF: the recorded paths, compressed
  //----------------------------------------------------------------------------

  void Num(std::string& Out, double v)
  {
    char b[32];
    snprintf(b, sizeof(b), "%.3f ", v);
    Out += b;
  }

  bool WritePDF(const rsv_result& R, const char* Path)
  {
    std::string F = "%PDF-1.4\n%\xe2\xe3\xcf\xd3\n";
    std::vector<size_t> Offsets;
    size_t N = R.Pages.size();
    auto Object = [&](const std::string& Body)
    {
      Offsets.push_back(F.size());
      F += std::to_string(Offsets.size()) + " 0 obj\n" + Body + "\nendobj\n";
    };
    if(not N)
      return false;
    Object("<< /Type /Catalog /Pages 2 0 R >>");
    std::string Kids;
    for(size_t i = 0; i < N; i++)
      Kids += std::to_string(3 + 2 * i) + " 0 R ";
    Object("<< /Type /Pages /Count " + std::to_string(N) + " /Kids [ " + Kids + "] >>");
    for(size_t pg = 0; pg < N; pg++)
    {
      const RecordedPage& P = R.Pages[pg];
      std::string C;
      for(size_t i = 0; i < P.Paths.size(); i++)
      {
        const RecordedPath& Pa = P.Paths[i];
        bool Fill = Pa.Fill[3] > 0.f, Stroke = Pa.StrokeWidth > 0.f and Pa.Stroke[3] > 0.f;
        if(not Fill and not Stroke)
          continue;
        if(Fill)
          Num(C, Pa.Fill[0]), Num(C, Pa.Fill[1]), Num(C, Pa.Fill[2]), C += "rg ";
        if(Stroke)
        {
          Num(C, Pa.Stroke[0]), Num(C, Pa.Stroke[1]), Num(C, Pa.Stroke[2]), C += "RG ";
          Num(C, Pa.StrokeWidth * 72.), C += "w ";
        }
        const double* p = &P.Points[Pa.FirstPoint];
        auto Pair = [&]() { Num(C, p[0] * 72.), Num(C, (P.H - p[1]) * 72.), p += 2; };
        for(size_t j = 0; j < Pa.OpCount; j++)
          switch(P.Ops[Pa.FirstOp + j])
          {
            case OpMove: Pair(), C += "m "; break;
            case OpLine: Pair(), C += "l "; break;
            case OpCurve: Pair(), Pair(), Pair(), C += "c "; break;
            default: C += "h ";
          }
        C += Fill ? (Stroke ? "B\n" : "f\n") : "S\n";
      }
      uLongf Size = compressBound(uLong(C.size()));
      std::string Z(Size, 0);
      if(compress((Bytef*)&Z[0], &Size, (const Bytef*)C.data(), uLong(C.size())) != Z_OK)
        return false;
      Z.resize(Size);
      std::string Box;
      Num(Box, P.W * 72.), Num(Box, P.H * 72.);
      Object("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + Box + "] /Resources << >> /Contents " +
        std::to_string(4 + 2 * pg) + " 0 R >>");
      Object("<< /Length " + std::to_string(Z.size()) + " /Filter /FlateDecode >>\nstream\n" + Z +
        "\nendstream");
    }
    size_t Xref = F.size();
    F += "xref\n0 " + std::to_string(Offsets.size() + 1) + "\n0000000000 65535 f \n";
    for(size_t i = 0; i < Offsets.size(); i++)
    {
      char b[24];
      snprintf(b, sizeof(b), "%010zu 00000 n \n", Offsets[i]);
      F += b;
    }
    F += "trailer\n<< /Size " + std::to_string(Offsets.size() + 1) +
      " /Root 1 0 R >>\nstartxref\n" + std::to_string(Xref) + "\n%%EOF\n";
    FILE* f = fopen(Path, "wb");
    if(not f)
      return false;
    bool Ok = fwrite(F.data(), 1, F.size(), f) == F.size();
    return fclose(f) == 0 and Ok;
  }
}

//------------------------------------------------------------------------------
// Compressed MusicXML and tempo markings
//------------------------------------------------------------------------------

namespace
{
  unsigned ReadLE(const std::string& z, size_t at, int bytes)
  {
    unsigned v = 0;
    for(int i = bytes - 1; i >= 0; i--)
      v = (v << 8) | (unsigned char)z[at + size_t(i)];
    return v;
  }

  //Returns the score of a compressed MusicXML (.mxl) file, or "" if the zip
  //cannot be read. Stored and deflated entries, through the central directory.
  std::string UnzipMusicXML(const std::string& z)
  {
    if(z.size() < 22)
      return std::string();
    size_t End = std::string::npos;
    for(size_t i = z.size() - 22 + 1; i-- > 0 and z.size() - i < 70000;)
      if(ReadLE(z, i, 4) == 0x06054b50) { End = i; break; }
    if(End == std::string::npos)
      return std::string();
    size_t Entries = ReadLE(z, End + 10, 2), At = ReadLE(z, End + 16, 4);
    for(size_t e = 0; e < Entries and At + 46 <= z.size(); e++)
    {
      if(ReadLE(z, At, 4) != 0x02014b50)
        break;
      unsigned Method = ReadLE(z, At + 10, 2);
      size_t Packed = ReadLE(z, At + 20, 4), Size = ReadLE(z, At + 24, 4);
      size_t NameLen = ReadLE(z, At + 28, 2), Extra = ReadLE(z, At + 30, 2);
      size_t Comment = ReadLE(z, At + 32, 2), Local = ReadLE(z, At + 42, 4);
      std::string Name = z.substr(At + 46, NameLen);
      At += 46 + NameLen + Extra + Comment;
      if(Name.compare(0, 9, "META-INF/") == 0 or Local + 30 > z.size())
        continue;
      size_t Data = Local + 30 + ReadLE(z, Local + 26, 2) + ReadLE(z, Local + 28, 2);
      if(Data + Packed > z.size() or Size > 200000000)
        continue;
      std::string Out;
      if(Method == 0)
        Out = z.substr(Data, Packed);
      else if(Method == 8)
      {
        Out.resize(Size);
        z_stream st;
        memset(&st, 0, sizeof(st));
        st.next_in = (Bytef*)&z[Data];
        st.avail_in = uInt(Packed);
        st.next_out = (Bytef*)&Out[0];
        st.avail_out = uInt(Size);
        if(inflateInit2(&st, -MAX_WBITS) != Z_OK)
          continue;
        int rc = inflate(&st, Z_FINISH);
        inflateEnd(&st);
        if(rc != Z_STREAM_END)
          continue;
        Out.resize(st.total_out);
      }
      if(Out.find("<score-partwise") != std::string::npos)
        return Out;
    }
    return std::string();
  }

  double NumberAfter(const std::string& x, size_t at)
  {
    return atof(x.c_str() + at);
  }

  //Text content of the element whose start tag ends at TagEnd.
  double ElementNumber(const std::string& x, size_t TagEnd)
  {
    return NumberAfter(x, TagEnd + 1);
  }

  /*Tempo markings of a MusicXML score as (quarter-note position, quarters per
  minute). Positions follow the first part: note, backup and forward
  durations. <sound tempo> wins over a <metronome> mark at the same place.
  Repeats are not unfolded.*/
  std::vector<std::pair<double, double> > MusicXMLTempi(const std::string& x)
  {
    std::vector<std::pair<double, double> > Sound, Metronome;
    size_t List = x.find("</part-list>");
    size_t At = x.find("<part ", List == std::string::npos ? 0 : List);
    if(At == std::string::npos)
      return Sound;
    size_t Stop = x.find("</part>", At);
    if(Stop == std::string::npos)
      Stop = x.size();

    double Divisions = 1., Cur = 0., MeasureStart = 0., MeasureMax = 0.;
    double Dur = 0., BeatUnit = 0., PerMinute = 0.;
    bool Chord = false, Grace = false;
    std::string Unit;
    while((At = x.find('<', At)) != std::string::npos and At < Stop)
    {
      size_t TagEnd = x.find('>', At);
      if(TagEnd == std::string::npos)
        break;
      size_t NameEnd = x.find_first_of(" />", At + 2);   //a closing tag starts with '/'
      if(x[At + 1] == '?' or x[At + 1] == '!')
      {
        At = TagEnd + 1;
        continue;
      }
      std::string Name = x.substr(At + 1, NameEnd - At - 1);
      std::string Tag = x.substr(At, TagEnd - At + 1);

      if(Name == "measure")
        Cur = MeasureStart, MeasureMax = Cur;
      else if(Name == "/measure")
        MeasureStart = std::max(MeasureMax, Cur);
      else if(Name == "divisions")
        Divisions = std::max(1e-9, ElementNumber(x, TagEnd));
      else if(Name == "note")
        Chord = Grace = false, Dur = 0.;
      else if(Name == "chord")
        Chord = true;
      else if(Name == "grace")
        Grace = true;
      else if(Name == "backup" or Name == "forward")
        Dur = 0.;
      else if(Name == "duration")
        Dur = ElementNumber(x, TagEnd);
      else if(Name == "/note")
      {
        if(not Chord and not Grace)
          Cur += Dur / Divisions;
      }
      else if(Name == "/backup")
        Cur -= Dur / Divisions;
      else if(Name == "/forward")
        Cur += Dur / Divisions;
      else if(Name == "sound")
      {
        size_t t = Tag.find("tempo=");
        if(t != std::string::npos and t + 7 < Tag.size())
        {
          double q = NumberAfter(Tag, t + 7);
          if(q > 0.)
            Sound.push_back(std::make_pair(Cur, q));
        }
      }
      else if(Name == "metronome")
        Unit.clear(), BeatUnit = 0., PerMinute = 0.;
      else if(Name == "beat-unit")
      {
        size_t e = x.find('<', TagEnd);
        Unit = x.substr(TagEnd + 1, e - TagEnd - 1);
        BeatUnit = Unit == "whole" ? 4. : Unit == "half" ? 2. : Unit == "quarter" ? 1. :
          Unit == "eighth" ? 0.5 : Unit == "16th" ? 0.25 : 0.;
      }
      else if(Name == "beat-unit-dot")
        BeatUnit *= 1.5;
      else if(Name == "per-minute")
        PerMinute = ElementNumber(x, TagEnd);
      else if(Name == "/metronome")
      {
        if(BeatUnit > 0. and PerMinute > 0.)
          Metronome.push_back(std::make_pair(Cur, PerMinute * BeatUnit));
      }
      MeasureMax = std::max(MeasureMax, Cur);
      At = TagEnd + 1;
    }

    for(size_t i = 0; i < Metronome.size(); i++)
    {
      bool Covered = false;
      for(size_t j = 0; j < Sound.size(); j++)
        if(std::abs(Sound[j].first - Metronome[i].first) < 1e-6)
          Covered = true;
      if(not Covered)
        Sound.push_back(Metronome[i]);
    }
    std::stable_sort(Sound.begin(), Sound.end(),
      [](const std::pair<double, double>& a, const std::pair<double, double>& b)
      { return a.first < b.first; });
    return Sound;
  }
}

//------------------------------------------------------------------------------
// Worker thread and requests
//------------------------------------------------------------------------------

namespace
{
  std::string& ResourcePath() { static std::string* s = new std::string; return *s; }

  struct Job
  {
    enum Kinds {Load, Layout, Pdf, Clear} Kind;
    std::string Data;
    rsv_params Params;
  };

  //Verovio objects of one rs.verovio; touched by the worker only.
  struct VerovioState
  {
    std::unique_ptr<Kit> K;
    bool Loaded;
    bool Dirty;                      //the layout is not the one of Last
    std::vector<std::pair<double, double> > Tempi;
    rsv_params Last;
    VerovioState() : Loaded(false), Dirty(true) { memset(&Last, 0, sizeof(Last)); }
  };

  struct EngineShared
  {
    //guarded by WorkerMutex()
    rsv_notify_fn Notify;
    void* Ctx;
    bool Alive;
    bool Running;
    std::deque<Job> Jobs;
    std::deque<rsv_reply> Replies;
    //worker only
    std::unique_ptr<VerovioState> State;

    EngineShared() : Notify(0), Ctx(0), Alive(true), Running(false),
      State(new VerovioState) {}
    ~EngineShared()
    {
      for(size_t i = 0; i < Replies.size(); i++)
        rsv_result_free(Replies[i].result);
    }
  };

  //Never destroyed: the worker thread may still wait on them at exit.
  std::mutex& WorkerMutex() { static std::mutex* m = new std::mutex; return *m; }
  std::condition_variable& WorkerSignal()
  {
    static std::condition_variable* c = new std::condition_variable;
    return *c;
  }
  std::vector<std::shared_ptr<EngineShared> >& Registry()
  {
    static std::vector<std::shared_ptr<EngineShared> >* r =
      new std::vector<std::shared_ptr<EngineShared> >;
    return *r;
  }

  rsv_reply MakeReply(int Kind, int Ok)
  {
    rsv_reply r;
    memset(&r, 0, sizeof(r));
    r.kind = Kind;
    r.ok = Ok;
    return r;
  }

  void SetText(rsv_reply& r, const std::string& s)
  {
    strncpy(r.text, s.c_str(), sizeof(r.text) - 1);
    r.text[sizeof(r.text) - 1] = 0;
  }

  rsv_reply LoadError(const std::string& s)
  {
    rsv_reply r = MakeReply(RSV_REPLY_ERROR, 0);
    r.from_load = 1;
    SetText(r, s);
    return r;
  }

  rsv_reply Engrave(VerovioState& V, const rsv_params& p, bool FromLoad)
  {
    if(p.page_w <= 0. or p.page_h <= 0.)
    {
      V.Dirty = true;
      rsv_reply r = MakeReply(RSV_REPLY_LOADED, 1);
      r.from_load = FromLoad;
      return r;
    }
    if(V.Dirty or memcmp(&p, &V.Last, sizeof(p)) != 0)
    {
      V.K->SetOptions(OptionsFor(p, false));
      V.K->RedoLayout();
      V.Last = p;
      V.Dirty = false;
    }
    rsv_reply r = MakeReply(RSV_REPLY_RESULT, 1);
    r.from_load = FromLoad;
    r.result = BuildResult(*V.K, SpaceOf(p));
    r.result->Tempi = V.Tempi;
    return r;
  }

  rsv_reply LoadSource(VerovioState& V, const Job& J)
  {
    std::string Text = J.Data;
    if(Text.compare(0, 2, "PK") == 0)
    {
      Text = UnzipMusicXML(Text);
      if(Text.empty())
        return LoadError("can't unzip this compressed MusicXML file");
    }
    bool IsMusicXML = Text.find("<score-partwise") != std::string::npos;
    if(Text.find("<score-timewise") != std::string::npos)
      return LoadError("timewise MusicXML is not supported, only partwise");
    if(IsMusicXML)
    {
      pugi::xml_document X;
      if(not X.load_buffer(Text.data(), Text.size(), pugi::parse_default | pugi::parse_doctype))
        return LoadError("damaged MusicXML file");
      //Verovio calls exit() on such files, which would quit Max.
      if(X.select_node("/score-partwise/part/measure[@non-controlling='yes']"))
        return LoadError("parts with different meters at the same time are not supported by Verovio");
      if(not X.select_node("/score-partwise/part/measure"))
        return LoadError("this MusicXML file has no music in it");
    }

    //A fresh toolkit per score: a failed load leaves nothing behind.
    V.Loaded = false;
    V.Tempi.clear();
    V.K.reset();
    vrv::SetDefaultResourcePath(ResourcePath());
    std::unique_ptr<Kit> K(new Kit);
    if(not K->Document().GetResources().Ok())
      return LoadError("Verovio's fonts are missing (Contents/Resources/verovio in rs.verovio.mxo)");
    K->SetOptions(OptionsFor(J.Params, false));
    bool Ok = K->LoadData(Text);
    std::string Log = K->GetLog();
    if(not Ok or K->GetPageCount() < 1)
    {
      //the first message says what is wrong: "[Error] text\n..."
      Log = Log.substr(0, Log.find('\n'));
      if(Log.compare(0, 8, "[Error] ") == 0)
        Log = Log.substr(8);
      return LoadError(Log.empty() ? "not MusicXML, MEI, ABC or Plaine & Easie" : Log);
    }
    K->Document().CalculateTimemap();
    V.K = std::move(K);
    V.Loaded = true;
    V.Tempi = IsMusicXML ? MusicXMLTempi(Text) : MeasureTempi(V.K->Document());
    V.Last = J.Params;
    V.Dirty = false;
    return Engrave(V, J.Params, true);
  }

  rsv_reply DoProcess(VerovioState& V, const Job& J)
  {
    switch(J.Kind)
    {
      case Job::Load:
        return LoadSource(V, J);
      case Job::Layout:
        return V.Loaded ? Engrave(V, J.Params, false) : MakeReply(0, 0);
      case Job::Clear:
        V.K.reset();
        V.Loaded = false;
        V.Tempi.clear();
        return MakeReply(0, 0);
      case Job::Pdf:
      {
        rsv_reply r = MakeReply(RSV_REPLY_PDF, 0);
        SetText(r, J.Data);
        if(not V.Loaded)
          return r;
        rsv_params p = V.Last;
        p.page_w = 8.27, p.page_h = 11.69, p.staff_space = 0., p.wrap = 1;
        V.Dirty = true;              //the next screen layout starts over
        V.K->SetOptions(OptionsFor(p, true));
        V.K->RedoLayout();
        std::unique_ptr<rsv_result> R(BuildResult(*V.K, DefaultSpace));
        r.ok = WritePDF(*R, J.Data.c_str()) ? 1 : 0;
        return r;
      }
    }
    return MakeReply(0, 0);
  }

  rsv_reply Process(VerovioState& V, const Job& J)
  {
    std::string What;
    try { return DoProcess(V, J); }
    catch(const std::exception& e) { What = e.what(); }
    catch(...) { What = "unknown error"; }
    V.K.reset();
    V.Loaded = false;
    return LoadError("Verovio failed: " + What);
  }

  bool HasWork()
  {
    std::vector<std::shared_ptr<EngineShared> >& Reg = Registry();
    for(size_t i = 0; i < Reg.size(); i++)
      if(not Reg[i]->Alive or not Reg[i]->Jobs.empty())
        return true;
    return false;
  }

  void WorkerLoop()
  {
    for(;;)
    {
      std::shared_ptr<EngineShared> S, Dead;
      Job J;
      {
        std::unique_lock<std::mutex> Lock(WorkerMutex());
        WorkerSignal().wait(Lock, HasWork);
        std::vector<std::shared_ptr<EngineShared> >& Reg = Registry();
        for(size_t i = 0; i < Reg.size() and not Dead; i++)
          if(not Reg[i]->Alive)
            Dead = Reg[i], Reg.erase(Reg.begin() + long(i));
        if(not Dead)
          for(size_t i = 0; i < Reg.size(); i++)
            if(not Reg[i]->Jobs.empty())
            {
              S = Reg[i];
              J = S->Jobs.front();
              S->Jobs.pop_front();
              S->Running = true;
              //round robin between objects
              Reg.erase(Reg.begin() + long(i));
              Reg.push_back(S);
              break;
            }
      }
      if(Dead)
      {
        Dead.reset();   //last reference: Verovio objects die on this thread
        continue;
      }
      if(not S)
        continue;

      rsv_reply Reply = Process(*S->State, J);

      std::lock_guard<std::mutex> Lock(WorkerMutex());
      S->Running = false;
      if(Reply.kind and S->Alive)
        S->Replies.push_back(Reply);
      else
        rsv_result_free(Reply.result);
      if(S->Alive and S->Notify)
        S->Notify(S->Ctx);   //under the lock: rsv_free() waits for it
    }
  }

  void* WorkerMain(void*)
  {
    vrv::EnableLog(vrv::LOG_ERROR);
    vrv::EnableLogToBuffer(true);
    WorkerLoop();
    return 0;
  }

  //Verovio walks the score recursively; the 512 KB stack of a plain
  //std::thread is too small for that on macOS.
  void StartWorkerOnce()
  {
    static bool Started = false;
    if(Started)
      return;
    Started = true;
    pthread_attr_t Attr;
    pthread_t Thread;
    pthread_attr_init(&Attr);
    pthread_attr_setstacksize(&Attr, 16 * 1024 * 1024);
    pthread_attr_setdetachstate(&Attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&Thread, &Attr, WorkerMain, 0);
    pthread_attr_destroy(&Attr);
  }

  void Push(EngineShared& S, const Job& J)
  {
    std::deque<Job>& Q = S.Jobs;
    if(J.Kind == Job::Load or J.Kind == Job::Clear)
    {
      //a new source makes queued loads and layouts pointless
      for(size_t i = Q.size(); i-- > 0;)
        if(Q[i].Kind != Job::Pdf)
          Q.erase(Q.begin() + long(i));
      Q.push_back(J);
    }
    else if(J.Kind == Job::Layout and not Q.empty() and
      (Q.back().Kind == Job::Layout or Q.back().Kind == Job::Load))
    {
      Q.back().Params = J.Params;   //newest parameters win
    }
    else
      Q.push_back(J);
    WorkerSignal().notify_one();
  }
}

struct rsv_engine
{
  std::shared_ptr<EngineShared> S;
};

extern "C" {

void rsv_set_resource_path(const char* path)
{
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  ResourcePath() = path ? path : "";
}

rsv_engine* rsv_new(rsv_notify_fn notify, void* ctx)
{
  rsv_engine* e = new rsv_engine;
  e->S = std::make_shared<EngineShared>();
  e->S->Notify = notify;
  e->S->Ctx = ctx;
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  StartWorkerOnce();
  Registry().push_back(e->S);
  return e;
}

void rsv_free(rsv_engine* e)
{
  if(not e)
    return;
  {
    std::lock_guard<std::mutex> Lock(WorkerMutex());
    e->S->Alive = false;
    e->S->Notify = 0;
    e->S->Jobs.clear();
    //Drop our reference while holding the lock, so the registry's is the last
    //one and the Verovio state is destroyed on the worker thread.
    e->S.reset();
    WorkerSignal().notify_one();
  }
  delete e;
}

void rsv_request_load(rsv_engine* e, const char* data, long len,
  const rsv_params* p)
{
  if(not e or not data or len <= 0 or not p)
    return;
  Job J;
  J.Kind = Job::Load;
  J.Data.assign(data, size_t(len));
  J.Params = *p;
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  Push(*e->S, J);
}

void rsv_request_layout(rsv_engine* e, const rsv_params* p)
{
  if(not e or not p)
    return;
  Job J;
  J.Kind = Job::Layout;
  J.Params = *p;
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  Push(*e->S, J);
}

void rsv_request_pdf(rsv_engine* e, const char* path)
{
  if(not e or not path)
    return;
  Job J;
  J.Kind = Job::Pdf;
  J.Data = path;
  memset(&J.Params, 0, sizeof(J.Params));
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  Push(*e->S, J);
}

void rsv_request_clear(rsv_engine* e)
{
  if(not e)
    return;
  Job J;
  J.Kind = Job::Clear;
  memset(&J.Params, 0, sizeof(J.Params));
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  Push(*e->S, J);
}

int rsv_busy(rsv_engine* e)
{
  if(not e)
    return 0;
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  return (e->S->Running or not e->S->Jobs.empty()) ? 1 : 0;
}

int rsv_next_reply(rsv_engine* e, rsv_reply* out)
{
  if(not e or not out)
    return 0;
  std::lock_guard<std::mutex> Lock(WorkerMutex());
  if(e->S->Replies.empty())
    return 0;
  *out = e->S->Replies.front();
  e->S->Replies.pop_front();
  return 1;
}

//------------------------------------------------------------------------------
// Result queries (any thread)
//------------------------------------------------------------------------------

void rsv_result_free(rsv_result* r)
{
  delete r;
}

long rsv_result_page_count(const rsv_result* r)
{
  return r ? long(r->Pages.size()) : 0;
}

void rsv_result_page_size(const rsv_result* r, long page, double* w, double* h)
{
  double W = 0., H = 0.;
  if(r and page >= 0 and size_t(page) < r->Pages.size())
    W = r->Pages[size_t(page)].W, H = r->Pages[size_t(page)].H;
  if(w) *w = W;
  if(h) *h = H;
}

long rsv_result_system_count(const rsv_result* r)
{
  return r ? long(r->Systems.size()) : 0;
}

double rsv_result_length(const rsv_result* r)
{
  return r ? r->Length : 0.;
}

void rsv_result_paint_page(const rsv_result* r, long page, const rsv_sink* k,
  double scale, double ox, double oy,
  double cx, double cy, double cw, double ch)
{
  if(not r or not k or page < 0 or size_t(page) >= r->Pages.size())
    return;
  const RecordedPage& P = r->Pages[size_t(page)];
  for(size_t i = 0; i < P.Paths.size(); i++)
  {
    const RecordedPath& Pa = P.Paths[i];
    double pad = Pa.StrokeWidth * scale + 1.;
    if(ox + Pa.X1 * scale + pad < cx or ox + Pa.X0 * scale - pad > cx + cw or
      oy + Pa.Y1 * scale + pad < cy or oy + Pa.Y0 * scale - pad > cy + ch)
        continue;
    const double* pt = &P.Points[Pa.FirstPoint];
    for(size_t j = 0; j < Pa.OpCount; j++)
    {
      switch(P.Ops[Pa.FirstOp + j])
      {
        case OpMove:
          k->move_to(k->ctx, ox + pt[0] * scale, oy + pt[1] * scale);
          pt += 2;
          break;
        case OpLine:
          k->line_to(k->ctx, ox + pt[0] * scale, oy + pt[1] * scale);
          pt += 2;
          break;
        case OpCurve:
          k->curve_to(k->ctx, ox + pt[0] * scale, oy + pt[1] * scale,
            ox + pt[2] * scale, oy + pt[3] * scale,
            ox + pt[4] * scale, oy + pt[5] * scale);
          pt += 6;
          break;
        default:
          k->close_path(k->ctx);
      }
    }
    k->draw(k->ctx, Pa.Element,
      Pa.Fill[0], Pa.Fill[1], Pa.Fill[2], Pa.Fill[3],
      Pa.Stroke[0], Pa.Stroke[1], Pa.Stroke[2], Pa.Stroke[3],
      Pa.StrokeWidth * scale);
  }
}

long rsv_result_element_count(const rsv_result* r)
{
  return r ? long(r->Elements.size()) : 0;
}

int rsv_result_element(const rsv_result* r, long index, rsv_element* out)
{
  if(not r or not out or index < 0 or size_t(index) >= r->Elements.size())
    return 0;
  *out = r->Elements[size_t(index)];
  return 1;
}

long rsv_result_hit(const rsv_result* r, long page, double x, double y,
  double slack)
{
  if(not r)
    return -1;
  long Best = -1;
  double BestArea = 1e30;
  for(size_t i = 0; i < r->Elements.size(); i++)
  {
    const rsv_element& E = r->Elements[i];
    if(E.page != page or E.w <= 0.)
      continue;
    if(x < E.x - slack or x > E.x + E.w + slack or
      y < E.y - slack or y > E.y + E.h + slack)
        continue;
    double Area = (E.w + slack) * (E.h + slack);
    if(Area < BestArea)
      BestArea = Area, Best = long(i);
  }
  return Best;
}

int rsv_result_cursor(const rsv_result* r, double q, long* page, double* x,
  double* y0, double* y1)
{
  if(not r or r->Systems.empty() or q < 0. or q > r->Length)
    return 0;
  const SystemInfo* S = 0;
  for(size_t i = 0; i < r->Systems.size(); i++)
    if(r->Systems[i].Page >= 0 and q >= r->Systems[i].Start and
      (q < r->Systems[i].End or i + 1 == r->Systems.size()))
    {
      S = &r->Systems[i];
      break;
    }
  if(not S or S->Timeline.empty())
    return 0;

  //Interpolate between onsets; after the last onset, run to the system end.
  std::vector<std::pair<double, double> > T = S->Timeline;
  if(S->End > T.back().first)
    T.push_back(std::make_pair(S->End, S->X1));
  double X = T.front().second;
  if(q >= T.back().first)
    X = T.back().second;
  else
    for(size_t i = 0; i + 1 < T.size(); i++)
      if(q >= T[i].first and q < T[i + 1].first)
      {
        double f = (q - T[i].first) / (T[i + 1].first - T[i].first);
        X = T[i].second + f * (T[i + 1].second - T[i].second);
        break;
      }
  if(page) *page = S->Page;
  if(x) *x = X;
  if(y0) *y0 = S->Y0;
  if(y1) *y1 = S->Y1;
  return 1;
}

long rsv_result_tempo_count(const rsv_result* r)
{
  return r ? long(r->Tempi.size()) : 0;
}

int rsv_result_tempo(const rsv_result* r, long i, double* quarters, double* qpm)
{
  if(not r or i < 0 or size_t(i) >= r->Tempi.size())
    return 0;
  if(quarters) *quarters = r->Tempi[size_t(i)].first;
  if(qpm) *qpm = r->Tempi[size_t(i)].second;
  return 1;
}

double rsv_result_ms_to_quarters(const rsv_result* r, double ms, double default_qpm)
{
  double Q = 0., T = 0., Tempo = default_qpm > 0. ? default_qpm : 120.;
  if(ms <= 0.)
    return 0.;
  if(r)
    for(size_t i = 0; i < r->Tempi.size(); i++)
    {
      double Next = r->Tempi[i].first;
      if(Next > Q)
      {
        double Span = (Next - Q) * 60000. / Tempo;
        if(T + Span >= ms)
          return Q + (ms - T) * Tempo / 60000.;
        T += Span;
        Q = Next;
      }
      Tempo = r->Tempi[i].second;
    }
  return Q + (ms - T) * Tempo / 60000.;
}

void rsv_result_sounding(const rsv_result* r, double q, char* flags)
{
  if(not r or not flags)
    return;
  for(size_t i = 0; i < r->Elements.size(); i++)
  {
    const rsv_element& E = r->Elements[i];
    flags[i] = (E.kind == RSV_ELEMENT_NOTE and q >= E.onset and
      q < E.onset + E.duration) ? 1 : 0;
  }
}

} //extern "C"
