#pragma once
#include "terrain.hpp"
#include <span>

namespace creative_mode {
// Input grids stay immutable for a full pass. In particular, smoothing the
// second tile must not read the result already computed for the first tile.
struct TerrainPatch {
    std::size_t index{};
    TerrainMesh::Point origin{};
    TerrainPtr grid;
    bool frozen{};

    double Right() const { return origin[0]+(grid->columns-1)*double(grid->spacing); }
    double Top() const { return origin[1]+(grid->rows-1)*double(grid->spacing); }
    bool Contains(double x,double y,double margin = 0) const {
        return x>=origin[0]-margin && x<=Right()+margin && y>=origin[1]-margin && y<=Top()+margin;
    }
    // Match the diagonal chosen by TerrainMesh, including in saddle cells.
    double Elevation(double x,double y) const {
        const auto& t = *grid;
        const double u = std::clamp((x-origin[0])/t.spacing,0.,double(t.columns-1));
        const double v = std::clamp((y-origin[1])/t.spacing,0.,double(t.rows-1));
        const int i = std::min(int(u),t.columns-2), j = std::min(int(v),t.rows-2);
        const double a = t.Height(i,j), b = t.Height(i+1,j), c = t.Height(i,j+1), d = t.Height(i+1,j+1);
        const double s = u-i, r = v-j;
        if (std::abs(a-d)<std::abs(b-c))
            return origin[2]+a+(s>=r ? (b-a)*s+(d-b)*r : (d-c)*s+(c-a)*r);
        return origin[2]+(s+r<=1 ? a+(b-a)*s+(c-a)*r : d+(c-d)*(1-s)+(b-d)*(1-r));
    }
    bool Adjoins(const TerrainPatch& other) const {
        if (grid->spacing!=other.grid->spacing) return false;
        const double left = std::max(origin[0],other.origin[0]), right = std::min(Right(),other.Right());
        const double bottom = std::max(origin[1],other.origin[1]), top = std::min(Top(),other.Top());
        if (left>right || bottom>top || (right>left && top>bottom)) return false;
        for (int axis=0;axis<2;++axis)
            if (std::abs(std::remainder(origin[axis]-other.origin[axis],grid->spacing))>.01) return false;
        return std::abs(Elevation(left,bottom)-other.Elevation(left,bottom))<1.;
    }
};

// Restrict the brush to the connected surface picked by the cursor. A second
// layer at the same XY must not move with it. Include one row for normals and
// another for the smoothing kernel, even if the footprint ends at a seam.
inline std::vector<TerrainPatch> TerrainRegion(std::span<const TerrainPatch> tiles,const TerrainPatch& hit,
    const TerrainMesh::Point& start,const TerrainMesh::Point& end,double radius) {
    const double pad = radius+2*hit.grid->spacing;
    std::vector<TerrainPatch> out{hit};
    for (std::size_t i=0;i<out.size();++i) for (const auto& tile : tiles) {
        if (tile.Right()<std::min(start[0],end[0])-pad || tile.origin[0]>std::max(start[0],end[0])+pad ||
            tile.Top()<std::min(start[1],end[1])-pad || tile.origin[1]>std::max(start[1],end[1])+pad ||
            !out[i].Adjoins(tile)) continue;
        if (std::none_of(out.begin(),out.end(),[&](const auto& p) {
            return p.origin[0]<tile.Right() && tile.origin[0]<p.Right() &&
                p.origin[1]<tile.Top() && tile.origin[1]<p.Top();
        }))
            out.push_back(tile);
    }
    return out;
}

struct TerrainDab {
    TerrainMesh::Point start{},end{};
    TerrainOp op{};
    double radius{},strength{},level{},seconds{};
    bool tail{};
};
inline TerrainPtr PaintTerrain(const TerrainPatch& patch,std::span<const TerrainPatch> region,const TerrainDab& dab) {
    if (patch.frozen) return {};
    const auto& t = *patch.grid;
    const double step = t.spacing;
    const auto& o = patch.origin;
    const auto& a = dab.start;
    const auto& b = dab.end;
    const double dx = b[0]-a[0],dy = b[1]-a[1],length2 = dx*dx+dy*dy;
    // Brush is the swept disc between input samples. A fast drag leaves no holes.
    const auto range = [&](int axis,int n) {
        const double lower = (std::min(a[axis],b[axis])-dab.radius-o[axis])/step;
        const double upper = (std::max(a[axis],b[axis])+dab.radius-o[axis])/step;
        return std::pair{int(std::max(-double(t.border),std::ceil(lower))),
                         int(std::min(n-1.+t.border,std::floor(upper)))};
    };
    const auto [x0,x1] = range(0,t.columns);
    const auto [y0,y1] = range(1,t.rows);
    const auto sample = [&](int i,int j) -> double {
        if (i>=0 && i<t.columns && j>=0 && j<t.rows) return o[2]+t.Height(i,j);
        const double x = o[0]+i*step,y = o[1]+j*step;
        for (const auto& p : region) if (p.Contains(x,y,.01)) return p.Elevation(x,y);
        return o[2]+t.Height(std::clamp(i,-t.border,t.columns-1+t.border),std::clamp(j,-t.border,t.rows-1+t.border));
    };
    std::shared_ptr<Terrain> edited;
    for (int j=y0;j<=y1;++j) for (int i=x0;i<=x1;++i) {
        const double x = o[0]+i*step,y = o[1]+j*step;
        const double u = length2 ? std::clamp(((x-a[0])*dx+(y-a[1])*dy)/length2,0.,1.) : 0.;
        const double rx = x-a[0]-dx*u,ry = y-a[1]-dy*u;
        const double falloff = 1-(rx*rx+ry*ry)/(dab.radius*dab.radius);
        if (falloff<=0) continue;
        // A locked neighbour owns its seam and the samples used for its normals.
        if (std::any_of(region.begin(),region.end(),[&](const auto& p) {
            return p.frozen && p.Contains(x,y,p.grid->border*step+.01);
        })) continue;
        // A release can follow a press within the same interval. Include the
        // final segment without applying a second full dose to the last spot.
        const double initial = dab.tail ? std::max(0.,1-((x-a[0])*(x-a[0])+(y-a[1])*(y-a[1]))/(dab.radius*dab.radius)) : 0.;
        const double profile = std::max(0.,falloff*falloff-initial*initial);
        if (!profile) continue;
        const double w = profile*dab.strength;
        const double z = sample(i,j);
        double target{};
        if (dab.op==TerrainOp::raise || dab.op==TerrainOp::lower) {
            target = z+(dab.op==TerrainOp::raise ? 1 : -1)*w*500*dab.seconds;
        } else {
            // A separable 1:2:1 kernel preserves planes and damps checkerboard
            // noise even at full strength. Flatten has a level inner disc.
            const bool flatten = dab.op==TerrainOp::flatten;
            const double goal = flatten ? dab.level :
                (4*z+2*(sample(i-1,j)+sample(i+1,j)+sample(i,j-1)+sample(i,j+1))+
                   sample(i-1,j-1)+sample(i-1,j+1)+sample(i+1,j-1)+sample(i+1,j+1))/16;
            const double weight = flatten ? std::min(1.,profile*(16./9.))*dab.strength : w;
            const double blend = 1-std::pow(1-weight,dab.seconds*10);
            target = z+(goal-z)*blend;
        }
        const float height = static_cast<float>(std::clamp(target-o[2],-10000000.,10000000.));
        if (height==t.Height(i,j)) continue;
        if (!edited) edited = std::make_shared<Terrain>(t);
        edited->heights[t.Index(i,j)] = height;
    }
    return edited;
}
}
