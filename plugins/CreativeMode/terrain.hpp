#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>
#include <nlohmann/json.hpp>

namespace creative_mode {
// Local centimetres, +X contiguous. A one-sample halo supplies the neighbours
// needed to calculate identical normals on shared tile boundaries.
struct Terrain {
    static constexpr int MaxSide = 129;
    static constexpr int MaxSamples = (MaxSide+2)*(MaxSide+2);
    int columns{},rows{},border{},material_slot{};
    float spacing{},uv_scale{400};
    std::vector<float> heights;
    // Ordered left/right pairs in local centimetres. Unlike a heightfield,
    // the two rails need not be straight or parallel to either world axis.
    using Section = std::array<float,6>;
    std::vector<Section> strip;
    std::array<float,4> strip_uv{}; // U,V origin, U across, V per cm; zero = world XY
    bool IsStrip() const { return !strip.empty(); }
    bool ValidDimensions() const {
        return columns >= 2 && columns <= MaxSide && rows >= 2 && rows <= MaxSide &&
            (border == 0 || border == 1) && material_slot >= 0 && material_slot <= 255 &&
            spacing >= 1 && spacing <= 100000 && uv_scale >= 1 && uv_scale <= 100000;
    }
    std::size_t SampleCount() const { return (columns+2*border)*(rows+2*border); }
    bool Valid() const {
        if (IsStrip()) {
            if (!ValidDimensions() || !heights.empty() || strip.size() != rows+2*border ||
                !std::all_of(strip_uv.begin(),strip_uv.end(),[](float v) { return std::abs(v)<=100000; })) return false;
            for (std::size_t i=0;i<strip.size();++i) {
                const auto& s = strip[i];
                if (!std::all_of(s.begin(),s.end(),[](float v) { return std::abs(v)<=10000000; })) return false;
                if (!i) continue;
                // Both triangles must face up. Reject folded or zero-area cells.
                const auto& p = strip[i-1];
                const auto area = [](const Section& a,const Section& b,int k) {
                    return (double(a[3])-a[0])*(b[k+1]-a[k+1])-(double(a[4])-a[1])*(b[k]-a[k]);
                };
                for (int k : {0,3}) if (area(p,s,k)>=0 || area(s,p,k)<=0) return false;
            }
            return true;
        }
        return ValidDimensions() && heights.size() == SampleCount() &&
            std::all_of(heights.begin(),heights.end(),[](float z) { return std::abs(z) <= 10000000; });
    }
    std::size_t Index(int x,int y) const { return (y+border)*(columns+2*border)+x+border; }
    float Height(int x,int y) const { return heights[Index(x,y)]; }
    bool operator==(const Terrain&) const = default;
};
using TerrainPtr = std::shared_ptr<const Terrain>;
enum class TerrainOp { raise, lower, smooth, flatten };
inline bool SameTerrain(const TerrainPtr& a,const TerrainPtr& b) {
    return a == b || (a && b && *a == *b);
}
inline nlohmann::json TerrainInfo(const Terrain& t) {
    if (t.IsStrip()) return {{"columns",t.columns},{"rows",t.rows},{"border",t.border},
        {"material_slot",t.material_slot},{"uv_scale",t.uv_scale},{"strip_uv",t.strip_uv},{"type","strip"}};
    return {{"columns",t.columns},{"rows",t.rows},{"spacing",t.spacing},{"border",t.border},
        {"material_slot",t.material_slot},{"uv_scale",t.uv_scale}};
}
inline TerrainPtr DecodeTerrain(const nlohmann::json& json) {
    auto t = std::make_shared<Terrain>();
    const auto integer = [&](const char* field) {
        const auto& value = json.at(field);
        if (!value.is_number_integer() || value < 0 || value > 255) throw std::invalid_argument("terrain_dimension");
        return value.get<int>();
    };
    t->columns = integer("columns");
    if (json.contains("border")) t->border = integer("border");
    if (json.contains("material_slot")) t->material_slot = integer("material_slot");
    t->uv_scale = json.value("uv_scale",400.f);
    if (json.contains("strip")) {
        const auto& pairs = json.at("strip");
        if (!pairs.is_array() || pairs.size() > Terrain::MaxSide+2 || json.contains("heights"))
            throw std::invalid_argument("terrain_strip");
        for (const auto& pair : pairs) if (!pair.is_array() || pair.size()!=6) throw std::invalid_argument("terrain_pair");
        t->rows = static_cast<int>(pairs.size())-2*t->border;
        t->spacing = 1;
        pairs.get_to(t->strip);
        if (json.contains("strip_uv")) json.at("strip_uv").get_to(t->strip_uv);
        if (!t->Valid()) throw std::invalid_argument("terrain_strip");
        return t;
    }
    t->rows = integer("rows");
    t->spacing = json.at("spacing").get<float>();
    const auto& samples = json.at("heights");
    if (!t->ValidDimensions() || !samples.is_array() || samples.size() != t->SampleCount())
        throw std::invalid_argument("terrain_dimensions");
    samples.get_to(t->heights);
    if (!t->Valid()) throw std::invalid_argument("terrain_sample");
    return t;
}

struct TerrainMesh {
    using Point = std::array<double,3>;
    std::vector<Point> vertices,normals;
    std::vector<std::int32_t> triangles;
    std::vector<std::array<double,2>> uv;
    Point low{},high{};
    void BuildStrip(const Terrain& t,const Point& origin) {
        const auto point = [&](int row,double fraction) {
            const auto& s = t.strip[row+t.border];
            Point p{};
            for (int k=0;k<3;++k) p[k] = std::lerp(double(s[k]),double(s[k+3]),fraction);
            return p;
        };
        const auto delta = [](const Point& a,const Point& b) -> Point { return {a[0]-b[0],a[1]-b[1],a[2]-b[2]}; };
        const auto length = [](const Point& p) { return std::hypot(p[0],p[1],p[2]); };
        low = high = point(0,0);
        const auto& tex = t.strip_uv;
        double distance{};
        for (int y=0;y<t.rows;++y) {
            if (y) distance += length(delta(point(y,.5),point(y-1,.5)));
            const auto across = delta(point(y,1),point(y,0));
            const int prev = std::max(-t.border,y-1), next = std::min(t.rows-1+t.border,y+1);
            for (int x=0;x<t.columns;++x) {
                const double u = double(x)/(t.columns-1);
                const auto p = point(y,u), along = delta(point(next,u),point(prev,u));
                Point normal{};
                for (int k=0;k<3;++k) {
                    low[k] = std::min(low[k],p[k]); high[k] = std::max(high[k],p[k]);
                    const int a = (k+1)%3, b = (k+2)%3;
                    normal[k] = along[a]*across[b]-along[b]*across[a];
                }
                const auto magnitude = length(normal);
                for (auto& v : normal) v /= magnitude;
                vertices.push_back(p); normals.push_back(normal);
                if (tex != std::array<float,4>{}) uv.push_back({tex[0]+u*tex[2],tex[1]+distance*tex[3]});
                else uv.push_back({(std::remainder(origin[0],t.uv_scale)+p[0])/t.uv_scale,
                                   (std::remainder(origin[1],t.uv_scale)+p[1])/t.uv_scale});
                if (!x || !y) continue;
                const int d = y*t.columns+x, c = d-1, a = c-t.columns, b = a+1;
                triangles.insert(triangles.end(),{a,b,d,a,d,c});
            }
        }
    }
    TerrainMesh(const Terrain& t,const Point& origin) {
        const std::size_t count = t.columns*t.rows;
        vertices.reserve(count); normals.reserve(count); uv.reserve(count);
        triangles.reserve(6*(t.columns-1)*(t.rows-1));
        if (t.IsStrip()) { BuildStrip(t,origin); return; }
        const double step = t.spacing, u0 = std::remainder(origin[0],t.uv_scale), v0 = std::remainder(origin[1],t.uv_scale);
        low[2] = high[2] = t.Height(0,0);
        high[0] = (t.columns-1)*step; high[1] = (t.rows-1)*step;
        for (int y=0;y<t.rows;++y) for (int x=0;x<t.columns;++x) {
            const double z = t.Height(x,y);
            low[2] = std::min(low[2],z); high[2] = std::max(high[2],z);
            vertices.push_back({x*step,y*step,z});
            uv.push_back({(u0+x*step)/t.uv_scale,(v0+y*step)/t.uv_scale});
            const int l = std::max(-t.border,x-1), r = std::min(t.columns-1+t.border,x+1);
            const int b = std::max(-t.border,y-1), f = std::min(t.rows-1+t.border,y+1);
            const double dx = (t.Height(r,y)-t.Height(l,y))/((r-l)*step);
            const double dy = (t.Height(x,f)-t.Height(x,b))/((f-b)*step);
            const double inverse = 1/std::sqrt(1+dx*dx+dy*dy);
            normals.push_back({-dx*inverse,-dy*inverse,inverse});
            if (!x || !y) continue;
            // Face +Z in UE. Prefer the diagonal with the smaller height step.
            const int d = y*t.columns+x, c = d-1, a = c-t.columns, b0 = a+1;
            if (std::abs(vertices[a][2]-z) < std::abs(vertices[b0][2]-vertices[c][2]))
                triangles.insert(triangles.end(),{a,c,d,a,d,b0});
            else triangles.insert(triangles.end(),{a,c,b0,b0,c,d});
        }
    }
};

// The original is immutable and shared by scene, clipboard and history.
// A brush stroke uses the same world-space falloff on both sides of a seam,
// including the halo that contributes normals to the neighbouring tile.
inline TerrainPtr SculptTerrain(const Terrain& source,const TerrainMesh::Point& origin,
                                double x,double y,double radius,double delta) {
    std::shared_ptr<Terrain> edited;
    for (int j=-source.border;j<source.rows+source.border;++j)
        for (int i=-source.border;i<source.columns+source.border;++i) {
            const double dx = origin[0]+i*double(source.spacing)-x, dy = origin[1]+j*double(source.spacing)-y;
            const double d2 = dx*dx+dy*dy;
            if (d2 >= radius*radius) continue;
            const double w = 1-d2/(radius*radius);
            const auto index = source.Index(i,j);
            const float height = static_cast<float>(source.heights[index]+delta*w*w);
            if (height == source.heights[index]) continue;
            if (!edited) edited = std::make_shared<Terrain>(source);
            edited->heights[index] = height;
        }
    return edited;
}
}
