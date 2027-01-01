// Distance classification and perspective extrapolation adapted from FullDex,
// melonDS/src/GPU3D_Wide.cpp at e0de26499a4dbddb7ff5e8ec55b6a7d607ddd71f.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU3D.h"
#include <algorithm>
#include <cmath>
#include <climits>
#include <deque>
#include <vector>

namespace melonDS
{
// Only the supplemental strips enter the presentation list. The guest polygon
// list, including the portion visible on a native DS, keeps its own vertices.
class WideScenery
{
    static constexpr int Full = 256*16;
    struct Bounds { int left=INT_MAX, right=INT_MIN, top=INT_MAX, bottom=INT_MIN, nearW=INT_MAX, farW=0; };
    struct Ends { int left, right; unsigned sides = 0; };
    struct Decision { Bounds bounds; u32 texture, vertices; int side, contrary; bool shown; };
    // Clipping one corner of a quad against the native view yields a pentagon.
    struct Strip { Polygon polygon; Vertex vertices[5]; };
    std::vector<Decision> previous;
    std::deque<Strip> strips;

    static bool IsLayer(const Polygon* poly, s32 w0, s32 w1, s32 farW)
    {
        if ((s64)w1 * 10 >= (s64)farW * 9) return (s64)w0 * 6 >= (s64)w1 * 5;
        if (!poly->Translucent || (s64)w1 * 2 < farW) return false;
        if (!((poly->TexParam >> 26) & 7)) return true;
        s32 x0 = INT32_MAX, x1 = INT32_MIN, y0 = INT32_MAX, y1 = INT32_MIN, s0 = INT32_MAX, s1 = INT32_MIN, t0 = INT32_MAX, t1 = INT32_MIN;
        for (u32 v = 0; v < poly->NumVertices; v++)
        {
            const Vertex* p = poly->Vertices[v];
            x0 = std::min(x0, p->HiresPosition[0]); x1 = std::max(x1, p->HiresPosition[0]);
            y0 = std::min(y0, p->HiresPosition[1]); y1 = std::max(y1, p->HiresPosition[1]);
            s0 = std::min(s0, (s32)p->TexCoords[0]); s1 = std::max(s1, (s32)p->TexCoords[0]);
            t0 = std::min(t0, (s32)p->TexCoords[1]); t1 = std::max(t1, (s32)p->TexCoords[1]);
        }
        // (HiresPosition is in sixteenths of a DS pixel, as texture coordinates are of a texel.)
        return (s64)(s1 - s0) * 2 <= (s64)(x1 - x0) && (s64)(t1 - t0) * 2 <= (s64)(y1 - y0);
    }

    static bool SeeThrough(const Polygon* poly)
    {
        const u32 fmt = (poly->TexParam >> 26) & 7;
        return poly->Translucent || fmt == 1 || fmt == 6 || (fmt >= 2 && fmt <= 4 && (poly->TexParam & (1 << 29)));
    }
    static bool SharesCorner(const Polygon& a, const Polygon& b)
    {
        for (unsigned i=0; i<a.NumVertices; ++i)
            for (unsigned j=0; j<b.NumVertices; ++j)
            {
                if (a.Vertices[i] == b.Vertices[j]) return true;
                const auto* p = a.Vertices[i]->HiresPosition;
                const auto* q = b.Vertices[j]->HiresPosition;
                // Clipping can put unrelated panels at the same screen edge.
                if (p[0]==q[0] && p[1]==q[1] && p[0]>0 && p[0]<Full && p[1]>0 && p[1]<192*16)
                    return true;
            }
        return false;
    }
    static bool Continue(Polygon* poly, int side, s32 nearX, s32 limit, s32 edge, bool layer, int mode)
    {
        const u32 n = poly->NumVertices;
        // A layer of the distance whose end the DS screen shows part of really ends there, the
        // game having cut it off nowhere: one of its end's corners past the screen's edge and the
        // next, also in the outer half, on the screen by more than two DS pixels (a corner a few
        // sixteenths inside the edge is where the DS's own clipping cut it: the fence running
        // down beside the street below the lookout). Moving the first alone would make a wedge
        // (the far hillside at Aspertia's lookout, its end running from inside the DS screen's
        // right edge to past it: grass drawn over the cliff in a thin wedge to the view's edge,
        // and only in the frames where the hillside counted as a layer, a flicker). So for a
        // layer the corners of its end within a twelfth of the view inside the DS screen's edge
        // are moved out too, the whole end: the game left out the layer's next panel, which
        // would have filled that corner of the DS screen as well. (Left where they were, the
        // white mountain at the lookout, its end's lower corner a little inside the edge,
        // stopped in a slanted cut near the view's right edge as the camera moved, the sky
        // beyond.) A corner further inside means the layer really ends there.
        const s32 inside = layer ? 256 * 16 / 12 : 0;
        auto isOut = [&](s32 x) {
            return side == 1 ? x <= nearX && x < limit + inside : x >= nearX && x > limit - inside;
        };
        auto beyond = [&](u32 v) {
            const s32 x = poly->Vertices[v]->HiresPosition[0];
            return side == 1 ? x <= nearX && x < limit : x >= nearX && x > limit;
        };
        auto deepInside = [&](u32 v) {
            const s32 x = poly->Vertices[v]->HiresPosition[0];
            return side == 1 ? x <= nearX && x >= limit + inside : x >= nearX && x <= limit - inside;
        };
        for (u32 v = 0; v < n && layer; v++)
        {
            const u32 w = (v + 1) % n;
            if (mode != 2 && ((beyond(v) && deepInside(w)) || (deepInside(v) && beyond(w)))) return false;
        }
        struct Corner { s32 x, y, z; float invW, s, t, r, g, b; s32 rs, rt; };
        Corner c[10];
        for (u32 v = 0; v < n; v++)
        {
            const Vertex* p = poly->Vertices[v];
            const float invW = poly->FinalW[v] > 0 ? 1.0f / (float)poly->FinalW[v] : 1.0f;
            c[v] = { p->HiresPosition[0], p->HiresPosition[1], poly->FinalZ[v], invW,
                p->TexCoords[0] * invW, p->TexCoords[1] * invW,
                p->FinalColor[0] * invW, p->FinalColor[1] * invW, p->FinalColor[2] * invW,
                p->TexCoords[0], p->TexCoords[1] };
        }
        // The new corners, worked out first: all of them are continued, or none.
        struct Moved { bool out; s32 y, z, w; s16 s, t; s32 r, g, b; };
        Moved m[10];
        const u32 tp = poly->TexParam;
        const bool textured = (tp >> 26) & 7;
        const float sMax = (float)((8 << ((tp >> 20) & 7)) * 16), tMax = (float)((8 << ((tp >> 23) & 7)) * 16);
        bool carry = true, steep = false;
        for (u32 v = 0; v < n && carry; v++)
        {
            const Corner& o = c[v];
            m[v].out = isOut(o.x);
            if (!m[v].out) continue;
            // The neighbour furthest inwards: the other end of the polygon's top or bottom edge.
            const Corner& a = c[(v + n - 1) % n];
            const Corner& b = c[(v + 1) % n];
            const Corner& in = side == 1 ? (a.x > b.x ? a : b) : (a.x < b.x ? a : b);
            const s32 dx = o.x - in.x;
            const float t = dx != 0 ? (float)(edge - in.x) / (float)dx : 0.0f;
            auto at = [&](float from, float to) { return from + (to - from) * t; };
            const float invW = at(in.invW, o.invW);
            if ((side == 1 ? dx > -16 : dx < 16) || t < 1.0f || t > 4.0f || invW <= 0)
            {
                carry = false;
                break;
            }
            // (Along an edge steeper than it is long across, a corner goes further down or up the
            // view than out to its edge: that is the side of something running down the view, not
            // the top or bottom edge of something cut off at the side. Such a polygon is held to the
            // limit for anything near, below, even if it counts as a layer of the distance: from
            // above, the fence round a planter by the stairs to Aspertia's lookout did, and its
            // thin side ran on down across the street to the view's corner as one long rail. The
            // street's paving beside it, as steep but wide, is still continued.)
            if (std::abs(o.y - in.y) > std::abs(dx)) steep = true;
            // A texture that ends exactly at the corner, at a whole number of its repeats (Castelia's
            // sky: each panel one repeat of its own picture), goes on in the panel beside it,
            // which the game left out and which may show another picture: carried on, it starts
            // again with a seam where the polygon ended. Stretched, it has none. (Unless the
            // polygon itself shows the picture over more than once: then it repeats without a
            // seam, and stretched it would change shape as the camera moved, the mountains on
            // the left of the view from Aspertia's lookout.)
            if (textured)
            {
                const bool alongS = std::abs(o.rs - in.rs) >= std::abs(o.rt - in.rt);
                const s32 size = alongS ? (s32)sMax : (s32)tMax, at0 = alongS ? o.rs : o.rt;
                const s32 phase = ((at0 % size) + size) % size;
                s32 lo = INT32_MAX, hi = INT32_MIN;
                for (u32 u = 0; u < n; u++)
                {
                    lo = std::min(lo, alongS ? c[u].rs : c[u].rt);
                    hi = std::max(hi, alongS ? c[u].rs : c[u].rt);
                }
                const bool repeats = (tp & (1 << (alongS ? 16 : 17))) && hi - lo > size + 16;
                if (!repeats && (phase < 16 || phase > size - 16))
                {
                    carry = false;
                    break;
                }
            }
            const float s = at(in.s, o.s) / invW, tt = at(in.t, o.t) / invW;
            // (Half a texel of slack for rounding. Only past where the corner already was: a
            // texture that the polygon itself already shows past its end, its edge row drawn on,
            // goes on as it was, the haze at Aspertia's lookout fading out in its first row.)
            auto past = [](float to, float from, float end) {
                return (to < -8 && to < from - 8) || (to > end + 8 && to > from + 8);
            };
            if (textured && ((!(tp & (1 << 16)) && past(s, (float)o.rs, sMax)) || (!(tp & (1 << 17)) && past(tt, (float)o.rt, tMax))))
            {
                carry = false;
                break;
            }
            m[v].y = (s32)std::lround(at((float)in.y, (float)o.y));
            m[v].z = (s32)std::clamp(at((float)in.z, (float)o.z), 0.0f, 16777215.0f);
            m[v].w = (s32)std::clamp(1.0f / invW, 1.0f, 65535.0f);
            m[v].s = (s16)std::clamp(s, -32768.0f, 32767.0f);
            m[v].t = (s16)std::clamp(tt, -32768.0f, 32767.0f);
            m[v].r = (s32)std::clamp(at(in.r, o.r) / invW, 0.0f, 511.0f);
            m[v].g = (s32)std::clamp(at(in.g, o.g) / invW, 0.0f, 511.0f);
            m[v].b = (s32)std::clamp(at(in.b, o.b) / invW, 0.0f, 511.0f);
        }
        // Stretched by more than a fifth of its width, a polygon shows it: a tree or a house at the
        // end of the view grown wide (SoulSilver and HeartGold, Route 29 by New Bark Town); and
        // carried on by more than half of it, a piece of a model turns into long slivers (a tree
        // in Castelia City's plaza, out of the game's own view). Only the layers that end a
        // little short (a sky's panels, the haze from a lookout) are continued; anything else
        // stays as the game drew it.
        // And a thin strip, a rail or a curb seen from above, is not continued at all when it
        // runs down the view (its end, moved out along its sides, drew a rail on down the view),
        // nor across it when it is nearer than the distance (the bar along its foot, without
        // its sides, drew a rail across the street): the fence round the planter by the stairs to
        // Aspertia's lookout, walking up them. Its thickness: twice its area over its longest
        // stretch between two corners; thin: under a twelfth of the view running down it (the
        // paving beside that planter is about an eighth), a twenty-fourth across it.
        {
            double area2 = 0, longest = 0;
            for (u32 v = 0; v < n; v++)
            {
                const Corner& a = c[v];
                const Corner& b = c[(v + 1) % n];
                area2 += (double)a.x * b.y - (double)b.x * a.y;
                for (u32 u = v + 1; u < n; u++)
                    longest = std::max(longest, std::hypot((double)(c[u].x - a.x), (double)(c[u].y - a.y)));
            }
            const double thick = longest > 0 ? std::abs(area2) / longest : 0;
            if (mode != 2 && steep && thick < 256 * 16 / 12.0) return false;
            if (mode != 2 && !layer && thick < 256 * 16 / 24.0) return false;
        }
        {
            s32 x0 = INT32_MAX, x1 = INT32_MIN;
            for (u32 v = 0; v < n; v++)
            {
                x0 = std::min(x0, c[v].x);
                x1 = std::max(x1, c[v].x);
            }
            const s32 added = side == 1 ? x0 - edge : edge - x1;
            if (mode != 2 && (s64)added * (carry ? (layer && !steep ? 1 : 2) : 5) > (s64)(x1 - x0)) return false;
        }
        if (mode == 0) return true;
        for (u32 v = 0; v < n; v++)
        {
            const bool out = isOut(c[v].x);
            if (!out) continue;
            Vertex* p = poly->Vertices[v];
            p->HiresPosition[0] = edge;
            if (!carry) continue;
            p->HiresPosition[1] = m[v].y;
            poly->FinalZ[v] = m[v].z;
            poly->FinalW[v] = m[v].w;
            p->TexCoords[0] = m[v].s;
            p->TexCoords[1] = m[v].t;
            p->FinalColor[0] = m[v].r;
            p->FinalColor[1] = m[v].g;
            p->FinalColor[2] = m[v].b;
        }
        return true;
    }

    // Intersect a projected strip edge with the margin boundary. Screen Y and
    // projected Z are linear, while W, texture coordinates and colors follow
    // the same perspective interpolation as the continued panel.
    static void Intersect(Polygon& p, unsigned i, const Polygon& from, unsigned a,
                          const Polygon& to, unsigned b, int limit)
    {
        auto& v = *p.Vertices[i];
        const auto& u = *to.Vertices[b];
        const int x = v.HiresPosition[0];
        const double t = double(limit - x) / (u.HiresPosition[0] - x);
        const double wa = std::max(1, from.FinalW[a]), wb = std::max(1, to.FinalW[b]);
        const double w = 1.0 / ((1.0 - t) / wa + t / wb);
        const double perspective = t * w / wb;
        auto mix = [](int x, int y, double f) { return s32(std::lround(x + (y - x) * f)); };

        v.HiresPosition[0] = limit;
        v.HiresPosition[1] = mix(v.HiresPosition[1], u.HiresPosition[1], t);
        p.FinalZ[i] = mix(from.FinalZ[a], to.FinalZ[b], p.WBuffer ? perspective : t);
        p.FinalW[i] = s32(std::lround(w));
        for (int k=0; k<2; ++k)
            v.TexCoords[k] = s16(mix(v.TexCoords[k], u.TexCoords[k], perspective));
        for (int k=0; k<3; ++k)
            v.FinalColor[k] = mix(v.FinalColor[k], u.FinalColor[k], perspective);
    }

    void AddStrips(const Polygon& original, const Polygon& extended, int edge, int limit, unsigned budget)
    {
        for (u32 a=0; a<original.NumVertices && strips.size()<budget; ++a)
        {
            const u32 b=(a+1)%original.NumVertices;
            const auto* av=original.Vertices[a]; const auto* bv=original.Vertices[b];
            const int ax=av->HiresPosition[0], bx=bv->HiresPosition[0];
            // Continue can select a slanted end with one corner inside the DS
            // view. Keep its outside portion instead of dropping the whole strip.
            if (edge ? std::max(ax,bx)<limit : std::min(ax,bx)>limit) continue;
            if (extended.Vertices[a]->HiresPosition[0]!=edge || extended.Vertices[b]->HiresPosition[0]!=edge ||
                (ax==edge && bx==edge) || av->HiresPosition[1]==bv->HiresPosition[1]) continue;
            // Traverse the common edge in reverse so the new face has the old winding.
            auto& strip=strips.emplace_back();
            auto& p=strip.polygon;
            p=original; p.NumVertices=0; p.UnclippedSource.Valid=false;
            const u32 indices[]={b,a,a,b};
            const int xs[]={bx,ax,edge,edge};
            for (unsigned j=0; j<4; ++j)
            {
                const auto& src = j<2 ? original : extended;
                const unsigned k = indices[j];
                const unsigned next = (j+1)%4;
                const int x = xs[j], nx = xs[next];
                auto append = [&]() {
                    const unsigned i = p.NumVertices++;
                    p.Vertices[i] = &strip.vertices[i];
                    strip.vertices[i] = *src.Vertices[k];
                    p.FinalW[i] = src.FinalW[k];
                    p.FinalZ[i] = src.FinalZ[k];
                    return i;
                };
                if (edge ? x>=limit : x<=limit) append();
                // An endpoint on the boundary is already included exactly once.
                if ((x<limit && nx>limit) || (x>limit && nx<limit))
                    Intersect(p, append(), src, k, next<2 ? original : extended, indices[next], limit);
            }
            p.VTop=p.VBottom=0;
            for (unsigned i=0; i<p.NumVertices; ++i)
            {
                auto& v=strip.vertices[i];
                v.HiresPosition[1]=std::clamp(v.HiresPosition[1],0,192*16);
                v.FinalPosition[0]=v.HiresPosition[0]/16;
                v.FinalPosition[1]=v.HiresPosition[1]/16;
                v.NativeSourceValid=false;
                if (v.FinalPosition[1]<p.Vertices[p.VTop]->FinalPosition[1]) p.VTop=i;
                const auto* bot=p.Vertices[p.VBottom]->FinalPosition;
                if (v.FinalPosition[1]>bot[1] || (v.FinalPosition[1]==bot[1] && v.FinalPosition[0]>bot[0])) p.VBottom=i;
            }
            p.YTop=p.Vertices[p.VTop]->FinalPosition[1]; p.YBottom=p.Vertices[p.VBottom]->FinalPosition[1];
            p.XTop=p.Vertices[p.VTop]->FinalPosition[0]; p.XBottom=p.Vertices[p.VBottom]->FinalPosition[0];
            if (p.YTop==p.YBottom) { strips.pop_back(); continue; }
            list.push_back(&p);
        }
    }

public:
    std::vector<Polygon*> list;
    void Build(Polygon* const* polygons, unsigned count, int width)
    {
        strips.clear(); list.clear();
        std::vector<Bounds> bounds(count);
        int farW=0;
        for (unsigned i=0;i<count;++i)
        {
            const auto& p=*polygons[i];
            if (p.Degenerate || p.Type || p.WideOrthographic || p.NumVertices<3) continue;
            auto& r=bounds[i];
            for (unsigned k=0;k<p.NumVertices;++k)
            {
                auto& v=*p.Vertices[k];
                r.left=std::min(r.left,v.HiresPosition[0]); r.right=std::max(r.right,v.HiresPosition[0]);
                r.top=std::min(r.top,v.HiresPosition[1]); r.bottom=std::max(r.bottom,v.HiresPosition[1]);
                r.nearW=std::min(r.nearW,v.Position[3]); r.farW=std::max(r.farW,v.Position[3]);
            }
            farW=std::max(farW,r.farW);
        }
        // Round the margin down so neither cut can reach into the native
        // picture after conversion to raster pixels (e.g. 342-wide at 16:9).
        const int dsLeft = Full * (width - 256) / (2 * width);
        std::vector<Ends> ends(count);
        for (unsigned i=0; i<count; ++i)
        {
            const Bounds& r=bounds[i];
            const Polygon& p=*polygons[i];
            Ends& end=ends[i];
            end={r.left,r.right};
            if (!r.farW || r.right-r.left<Full/10 || !IsLayer(&p,r.nearW,r.farW,farW)) continue;
            if (!p.Translucent && r.top<=0 && ((r.left<=0)!=(r.right>=Full)))
            {
                // One corner reaches the view edge while the horizon ends short.
                int tl=INT_MAX, bl=INT_MAX, tr=INT_MIN, br=INT_MIN;
                for (unsigned k=0; k<p.NumVertices; ++k)
                {
                    const auto* v=p.Vertices[k]->HiresPosition;
                    if (v[1]==r.top) { tl=std::min(tl,v[0]); tr=std::max(tr,v[0]); }
                    if (v[1]==r.bottom) { bl=std::min(bl,v[0]); br=std::max(br,v[0]); }
                }
                if (r.left<=0) end.left=std::max(tl,bl);
                if (r.right>=Full) end.right=std::min(tr,br);
            }
            if (end.left>0 && end.left<dsLeft) end.sides|=1;
            if (end.right<Full && end.right>Full-dsLeft) end.sides|=2;
        }
        std::vector<Decision> next;
        std::vector<bool> matched(previous.size());
        for (unsigned i=0;i<count;++i)
        {
            auto& p=*polygons[i];
            list.push_back(&p);
            const auto& r=bounds[i];
            if (!r.farW || r.right-r.left<Full/10) continue;
            for (int side : {1,2})
            {
                const int edge=side==1 ? 0 : Full, limit=side==1 ? dsLeft : Full-dsLeft;
                bool want=(ends[i].sides & side)!=0;
                if (!want && !(side==1 ? r.left>0 && r.left<limit : r.right<Full && r.right>limit)) continue;
                const bool farBox=s64(r.farW)*10>=s64(farW)*9;
                for (unsigned j=0;want && j<count;++j)
                {
                    const auto& o=bounds[j];
                    if (i==j || !o.farW || (ends[j].sides & side) || s64(o.farW)*21<s64(r.nearW)*20 ||
                        o.nearW>r.farW || (farBox && r.top<=0 && o.top>0)) continue;
                    if (side==1 ? o.left>ends[i].left || o.right<0 : o.right<ends[i].right || o.left>Full) continue;
                    const int overlap=std::min(r.bottom,o.bottom)-std::max(r.top,o.top);
                    if (overlap<=0 || overlap*3<=r.bottom-r.top) continue;
                    const bool reachesEdge=side==1 ? o.left<=0 : o.right>=Full;
                    if (((reachesEdge && polygons[j]->Translucent) ||
                         (farBox && (o.right-o.left<Full/10 || SeeThrough(polygons[j])))) &&
                        !SharesCorner(p,*polygons[j])) continue;
                    want=false;
                }
                Polygon extended=p;
                std::array<Vertex,10> vertices;
                for (unsigned k=0;k<p.NumVertices;++k)
                {
                    vertices[k]=*p.Vertices[k];
                    extended.Vertices[k]=&vertices[k];
                }
                const int middle=(r.left+r.right)/2;
                want=want && Continue(&extended,side,middle,limit,edge,true,0);
                Decision decision{r,p.TexParam,p.NumVertices,side,0,want};
                int bestDistance=Full/8;
                size_t best=previous.size();
                for (size_t k=0;k<previous.size();++k)
                {
                    const auto& old=previous[k];
                    if (matched[k] || old.texture!=p.TexParam || old.vertices!=p.NumVertices || old.side!=side) continue;
                    const auto& b=old.bounds;
                    const int d=std::abs(r.left-b.left)+std::abs(r.right-b.right)+std::abs(r.top-b.top)+std::abs(r.bottom-b.bottom);
                    if (d<bestDistance) { bestDistance=d; best=k; }
                }
                if (best!=previous.size())
                {
                    matched[best]=true;
                    const auto& old=previous[best];
                    if (old.shown!=want && old.contrary<3)
                    { decision.shown=old.shown; decision.contrary=old.contrary+1; }
                }
                next.push_back(decision);
                if (decision.shown && Continue(&extended,side,middle,limit,edge,true,want?1:2))
                    AddStrips(p,extended,edge,limit,2048-count);
            }
        }
        previous.swap(next);
    }
};
}
