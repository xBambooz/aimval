#include "map_occlusion.hpp"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <immintrin.h>

namespace av::map_detail {
namespace {

using Point = std::array<float, 3>;

// Smaller faces cost more to project than the pieces they hide.
constexpr float min_area = .25f;
// Metres two joined triangles may be off one plane, and how close to that plane the eye may be
// for its depth to stay inside the headroom below.
constexpr float flat_tolerance = 1e-5f;
constexpr float min_height = .05f;
constexpr double min_pixels = 128;
// A face keeps its place while it improves this many tiles.
constexpr unsigned min_filled = 8;
// Every face gets another try within this many frames, 32 neighbours at a time.
constexpr unsigned retry_frames = 64;
// Headroom in 1/w for the depth bias of overlay materials, see depth_bias_clamp, plus rounding.
constexpr float bias_steps = 128.0f / (1 << 24);
// Pixels a GPU edge may be off ours: it rounds vertices to 1/256 pixel after its own transform.
constexpr double edge_rounding = 1.0 / 32;

// Pixels from the centre to the farthest sample of the standard patterns, along either axis.
double sample_reach(unsigned samples)
{
    return samples >= 8 ? 7.0 / 16 : samples >= 4 ? 6.0 / 16 : samples == 2 ? 4.0 / 16 : 0;
}

Point subtract(const Point& a, const Point& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
float dot(const Point& a, const Point& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Point cross(const Point& a, const Point& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
// MSVC takes AVX2 intrinsics anywhere. build() checks the CPU before these run.
#ifdef __GNUC__
#pragma GCC push_options
#pragma GCC target("avx2")
#endif
int lowest(__m256i value)
{
    auto low = _mm_min_epi32(_mm256_castsi256_si128(value), _mm256_extracti128_si256(value, 1));
    low = _mm_min_epi32(low, _mm_shuffle_epi32(low, _MM_SHUFFLE(1, 0, 3, 2)));
    low = _mm_min_epi32(low, _mm_shuffle_epi32(low, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(low);
}
#ifdef __GNUC__
#pragma GCC pop_options
#endif

}

void MapOccluders::build(const Geometry& geometry, unsigned workers)
{
    faces_.clear();
    ranges_.assign(geometry.batches.size(), {});
    if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) {
        return;
    }
    for (std::size_t i = 0; i < geometry.batches.size(); ++i) {
        const auto& batch = geometry.batches[i];
        const auto begin = faces_.size();
        // Doors move, and foliage cards are cutouts.
        if (batch.door.empty() && !batch.foliage) {
            for (unsigned at = batch.start; at + 2 < batch.start + batch.count; at += 3) {
                Face face;
                face.corners = 3;
                for (unsigned k = 0; k < 3; ++k) {
                    face.points[k] = geometry.vertices[geometry.indices[at + k]].surface.position;
                }
                face.normal = cross(subtract(face.points[1], face.points[0]),
                                    subtract(face.points[2], face.points[0]));
                if (dot(face.normal, face.normal) >= min_area * min_area) {
                    faces_.push_back(face);
                }
            }
            join(faces_, begin);
        }
        ranges_[i] = {static_cast<unsigned>(begin), static_cast<unsigned>(faces_.size())};
    }
    // Spare bytes let the scan load whole vectors.
    useful_.assign(faces_.size() + 32, 0);
    if (workers && !faces_.empty()) {
        jobs_ = std::make_unique<render_mt::RenderJobPool>(render_mt::JobPoolConfig{
            .workers = workers, .min_grain = 1, .inline_threshold = 1,
            // The frame waits for these. At normal priority another program can push one off its
            // core for a whole time slice, a 10 to 18 ms hitch.
            .on_worker_start = [] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            }});
    }
}

void MapOccluders::join(std::vector<Face>& faces, std::size_t begin)
{
    // Joins triangles across their longest edge when the result is flat and convex. Points must
    // match bit for bit, as the GPU only closes such seams.
    struct Side {
        std::array<Point, 2> ends;
        unsigned face{}, edge{};
    };
    std::vector<Side> sides;
    for (auto i = begin; i < faces.size(); ++i) {
        const auto& p = faces[i].points;
        unsigned longest = 0;
        float length = 0;
        for (unsigned k = 0; k < 3; ++k) {
            const auto side = subtract(p[(k + 1) % 3], p[k]);
            if (dot(side, side) > length) {
                length = dot(side, side);
                longest = k;
            }
        }
        std::array ends{p[longest], p[(longest + 1) % 3]};
        if (ends[1] < ends[0]) {
            std::swap(ends[0], ends[1]);
        }
        sides.push_back({ends, static_cast<unsigned>(i), longest});
    }
    std::ranges::sort(sides, {}, &Side::ends);
    for (std::size_t i = 0; i + 1 < sides.size(); ++i) {
        if (sides[i].ends != sides[i + 1].ends) {
            continue;
        }
        auto& a = faces[sides[i].face];
        auto& b = faces[sides[i + 1].face];
        const unsigned edge = sides[i].edge;
        const auto& far_point = b.points[(sides[i + 1].edge + 2) % 3];
        // Neighbours with the same facing walk the shared edge in opposite directions.
        if (a.points[edge] != b.points[(sides[i + 1].edge + 1) % 3]) {
            continue;
        }
        const std::array quad{a.points[(edge + 1) % 3], a.points[(edge + 2) % 3], a.points[edge],
                              far_point};
        const float size = std::sqrt(dot(a.normal, a.normal));
        const float height = dot(a.normal, subtract(far_point, a.points[edge]));
        bool convex = std::abs(height) <= flat_tolerance * size;
        for (unsigned k = 0; k < 4 && convex; ++k) {
            const auto turn = cross(subtract(quad[(k + 1) % 4], quad[k]),
                                    subtract(quad[(k + 2) % 4], quad[(k + 1) % 4]));
            convex = dot(turn, a.normal) > 0;
        }
        if (!convex) {
            continue;
        }
        a.points = quad;
        a.corners = 4;
        b.corners = 0;
        ++i;
    }
    const auto dropped = [](const Face& face) {
        const float area = dot(face.normal, face.normal);
        return !face.corners || (face.corners == 3 && area < 4 * min_area * min_area);
    };
    faces.erase(std::remove_if(faces.begin() + static_cast<std::ptrdiff_t>(begin), faces.end(), dropped),
                faces.end());
}

void MapOccluders::begin(const OcclusionView& view)
{
    view_ = view;
    columns_ = static_cast<int>((view.width + 7) / 8);
    rows_ = static_cast<int>((view.height + 7) / 8);
    // Eight spare tiles let the row loops load whole vectors.
    const auto tiles = static_cast<std::size_t>(columns_) * rows_ + 8;
    full_.resize(tiles);
    partial_.resize(tiles);
    coverage_.resize(tiles);
    queued_.clear();
    ++frame_;
}

void MapOccluders::add(unsigned batch, const BoundingBox& box, bool two_sided)
{
    if (ranges_[batch].begin == ranges_[batch].end) {
        return;
    }
    const auto gap = [](float center, float extent, float eye) {
        const float outside = std::max(std::abs(center - eye) - extent, 0.0f);
        return outside * outside;
    };
    queued_.push_back({gap(box.Center.x, box.Extents.x, view_.eye[0]) +
                           gap(box.Center.y, box.Extents.y, view_.eye[1]) +
                           gap(box.Center.z, box.Extents.z, view_.eye[2]),
                       batch, two_sided});
}

#ifdef __GNUC__
#pragma GCC push_options
#pragma GCC target("avx2")
#endif
void MapOccluders::collect(const Queued& queued, std::vector<Polygon>& polygons)
{
    const auto [begin, end] = ranges_[queued.batch];
    for (unsigned block = begin / 32; block * 32 < end; ++block) {
        const unsigned first = block * 32;
        auto wanted = (block + frame_) % retry_frames == 0
            ? ~0u
            : static_cast<unsigned>(_mm256_movemask_epi8(_mm256_loadu_si256(
                  reinterpret_cast<const __m256i*>(useful_.data() + first))));
        if (first < begin) {
            wanted &= ~0u << (begin - first);
        }
        if (end - first < 32) {
            wanted &= (1u << (end - first)) - 1;
        }
        for (; wanted; wanted &= wanted - 1) {
            const unsigned index = first + std::countr_zero(wanted);
            if (!project(index, queued.two_sided, polygons)) {
                useful_[index] = 0;
            }
        }
    }
}
#ifdef __GNUC__
#pragma GCC pop_options
#endif

bool MapOccluders::project(unsigned index, bool two_sided, std::vector<Polygon>& polygons) const
{
    const auto& face = faces_[index];
    const float facing = dot(face.normal, subtract(view_.eye, face.points[0]));
    if ((!two_sided && facing <= 0) ||
        facing * facing < min_height * min_height * dot(face.normal, face.normal)) {
        return false;
    }
    std::array<Point, 4> clip;
    unsigned outside = 15;
    unsigned behind = 0;
    for (unsigned k = 0; k < face.corners; ++k) {
        const auto offset = subtract(face.points[k], view_.eye);
        const float w = dot(offset, view_.forward);
        clip[k] = {dot(offset, view_.right) / view_.tan_x, dot(offset, view_.up) / view_.tan_y, w};
        outside &= (clip[k][0] > w ? 1u : 0u) | (clip[k][0] < -w ? 2u : 0u) |
                   (clip[k][1] > w ? 4u : 0u) | (clip[k][1] < -w ? 8u : 0u);
        behind += w < view_.near_plane;
    }
    // Off screen says nothing about its use, so it keeps its place for the turn back.
    if (outside || behind == face.corners) {
        return true;
    }
    std::array<std::array<double, 2>, 5> points;
    unsigned count = 0;
    float nearest = 0;
    float farthest = std::numeric_limits<float>::max();
    const auto emit = [&](double x, double y, double w) {
        points[count++] = {(x / w * .5 + .5) * view_.width, (.5 - y / w * .5) * view_.height};
        nearest = std::max(nearest, static_cast<float>(1 / w));
        farthest = std::min(farthest, static_cast<float>(1 / w));
    };
    for (unsigned k = 0; k < face.corners; ++k) {
        const auto& a = clip[k];
        const auto& b = clip[(k + 1) % face.corners];
        const bool a_in = a[2] >= view_.near_plane;
        const bool b_in = b[2] >= view_.near_plane;
        if (a_in) {
            emit(a[0], a[1], a[2]);
        }
        if (a_in != b_in) {
            // Always walk from the visible end, so both faces of an edge cut it alike.
            const auto& from = a_in ? a : b;
            const auto& to = a_in ? b : a;
            const double t = (from[2] - double(view_.near_plane)) / (double(from[2]) - to[2]);
            emit(from[0] + t * (double(to[0]) - from[0]), from[1] + t * (double(to[1]) - from[1]),
                 view_.near_plane);
        }
    }
    double area = 0;
    double top = points[0][1], bottom = top;
    for (unsigned k = 0; k < count; ++k) {
        const auto& a = points[k];
        const auto& b = points[(k + 1) % count];
        area += a[0] * b[1] - b[0] * a[1];
        top = std::min(top, a[1]);
        bottom = std::max(bottom, a[1]);
    }
    if (std::abs(area) < 2 * min_pixels) {
        return false;
    }
    // Pulls every edge in, so a covered pixel centre means that all samples are covered too.
    const double margin = sample_reach(view_.samples) + edge_rounding;
    top += margin;
    bottom -= margin;
    Polygon polygon;
    polygon.top = static_cast<int>(std::ceil(std::clamp(top, 0.0, double(view_.height)) - .5));
    polygon.bottom = static_cast<int>(std::ceil(std::clamp(bottom, 0.0, double(view_.height)) - .5));
    if (polygon.top >= polygon.bottom) {
        return true;
    }
    for (unsigned k = 0; k < count; ++k) {
        const auto& a = points[k];
        const auto& b = points[(k + 1) % count];
        if (a[1] == b[1]) {
            continue;
        }
        const bool down = b[1] > a[1];
        const auto& high = down ? a : b;
        const auto& low = down ? b : a;
        const double slope = (low[0] - high[0]) / (low[1] - high[1]);
        const double x = high[0] - high[1] * slope;
        const double inset = margin * (1 + std::abs(slope));
        if (down == (area > 0)) {
            polygon.right[polygon.rights++] = {x - inset, slope};
        } else {
            polygon.left[polygon.lefts++] = {x + inset, slope};
        }
    }
    // 1/w of the face's plane along the ray through a pixel, exact for any clipping.
    const float scale = -1 / facing;
    const float along_x = dot(face.normal, view_.right) * view_.tan_x * scale;
    const float along_y = dot(face.normal, view_.up) * view_.tan_y * scale;
    polygon.depth = dot(face.normal, view_.forward) * scale - along_x + along_y;
    polygon.depth_x = along_x * 2 / static_cast<float>(view_.width);
    polygon.depth_y = -along_y * 2 / static_cast<float>(view_.height);
    polygon.farthest = farthest;
    polygon.face = index;
    polygons.push_back(polygon);
    return true;
}

void MapOccluders::prepare()
{
    // Near walls first: they fill the tiles that then reject what is behind them.
    std::ranges::sort(queued_, {}, &Queued::distance);
}

void MapOccluders::collect(std::size_t part)
{
    polygons_[part].clear();
    for (auto i = queued_.size() * part / parts; i < queued_.size() * (part + 1) / parts; ++i) {
        collect(queued_[i], polygons_[part]);
    }
}

void MapOccluders::count()
{
    for (std::size_t part = 0; part < parts; ++part) {
        offsets_[part + 1] = offsets_[part] + polygons_[part].size();
    }
    filled_.assign(offsets_[parts] * parts, 0);
}

void MapOccluders::rasterize(std::size_t band)
{
    const auto begin = rows_ * band / parts;
    const auto end = rows_ * (band + 1) / parts;
    const auto tiles = begin * columns_;
    const auto size = (end - begin) * columns_;
    std::fill_n(full_.begin() + tiles, size, 0.0f);
    std::fill_n(partial_.begin() + tiles, size, 0.0f);
    std::fill_n(coverage_.begin() + tiles, size, 0);
    for (std::size_t part = 0; part < parts; ++part) {
        rasterize_rows(static_cast<int>(begin), static_cast<int>(end), polygons_[part],
                       std::span(filled_).subspan(offsets_[parts] * band + offsets_[part]));
    }
}

void MapOccluders::remember()
{
    for (std::size_t part = 0; part < parts; ++part) {
        for (std::size_t i = 0; i < polygons_[part].size(); ++i) {
            unsigned filled = 0;
            for (std::size_t band = 0; band < parts; ++band) {
                filled += filled_[band * offsets_[parts] + offsets_[part] + i];
            }
            useful_[polygons_[part][i].face] = filled >= min_filled ? 255 : 0;
        }
    }
}

#ifdef __GNUC__
#pragma GCC push_options
#pragma GCC target("avx2")
#endif
void MapOccluders::rasterize_rows(int begin, int end, std::span<const Polygon> polygons,
                                  std::span<unsigned> filled)
{
    const auto counting = _mm256_setr_ps(.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, 6.5f, 7.5f);
    const auto indices = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const auto half = _mm256_set1_ps(.5f);
    const auto zero = _mm256_setzero_ps();
    const auto edge_limit = _mm256_set1_ps(static_cast<float>(view_.width));
    const auto low_bytes = _mm256_setr_epi8(
        0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    for (std::size_t i = 0; i < polygons.size(); ++i) {
        const auto& polygon = polygons[i];
        unsigned improved = 0;
        const int last_row = std::min((polygon.bottom - 1) / 8, end - 1);
        for (int row = std::max(polygon.top / 8, begin); row <= last_row; ++row) {
            const int first_line = row * 8;
            auto left = zero;
            auto right = edge_limit;
            const auto edge_at = [&](const Edge& edge) {
                return _mm256_add_ps(
                    _mm256_set1_ps(static_cast<float>(edge.x + edge.slope * first_line)),
                    _mm256_mul_ps(counting, _mm256_set1_ps(static_cast<float>(edge.slope))));
            };
            for (unsigned k = 0; k < polygon.lefts; ++k) {
                left = _mm256_max_ps(left, edge_at(polygon.left[k]));
            }
            for (unsigned k = 0; k < polygon.rights; ++k) {
                right = _mm256_min_ps(right, edge_at(polygon.right[k]));
            }
            left = _mm256_min_ps(left, edge_limit);
            right = _mm256_max_ps(right, zero);
            // First pixel whose centre is inside, and the first one past the end.
            auto from = _mm256_cvtps_epi32(_mm256_ceil_ps(_mm256_sub_ps(left, half)));
            auto to = _mm256_cvtps_epi32(_mm256_ceil_ps(_mm256_sub_ps(right, half)));
            const auto line = _mm256_add_epi32(_mm256_set1_epi32(first_line), indices);
            const auto inside = _mm256_and_si256(
                _mm256_cmpgt_epi32(line, _mm256_set1_epi32(polygon.top - 1)),
                _mm256_cmpgt_epi32(_mm256_set1_epi32(polygon.bottom), line));
            to = _mm256_and_si256(to, inside);
            from = _mm256_blendv_epi8(_mm256_set1_epi32(static_cast<int>(view_.width)), from, inside);
            const int min_start = lowest(from);
            const int max_start = -lowest(_mm256_sub_epi32(_mm256_setzero_si256(), from));
            const int min_end = lowest(to);
            const int max_end = -lowest(_mm256_sub_epi32(_mm256_setzero_si256(), to));
            if (min_start >= max_end) {
                continue;
            }
            const int first = min_start / 8;
            const int last = (max_end + 7) / 8;
            const int solid_first = std::clamp((max_start + 7) / 8, first, last);
            const int solid_last = std::clamp(min_end / 8, solid_first, last);
            // The farthest corner of each tile, never past the farthest vertex.
            const float base = polygon.depth +
                polygon.depth_y * static_cast<float>(polygon.depth_y > 0 ? first_line : first_line + 8) +
                (polygon.depth_x > 0 ? 0.0f : polygon.depth_x * 8);
            const float step = polygon.depth_x * 8;
            const auto offset = static_cast<std::size_t>(row) * columns_;
            const auto partial = [&](int tile) {
                const auto at = offset + tile;
                const float depth = std::max(base + step * static_cast<float>(tile), polygon.farthest);
                if (depth <= full_[at]) {
                    return;
                }
                ++improved;
                const auto origin = _mm256_set1_epi32(tile * 8);
                const auto clamp = [&](__m256i value) {
                    return _mm256_min_epi32(_mm256_max_epi32(_mm256_sub_epi32(value, origin),
                                                             _mm256_setzero_si256()),
                                            _mm256_set1_epi32(8));
                };
                const auto ones = _mm256_set1_epi32(255);
                // Bits from start up to end. An empty line has its start past its end.
                const auto bits = _mm256_andnot_si256(_mm256_sllv_epi32(ones, clamp(to)),
                                                      _mm256_and_si256(ones, _mm256_sllv_epi32(ones, clamp(from))));
                const auto packed = _mm256_shuffle_epi8(bits, low_bytes);
                const auto mask =
                    static_cast<std::uint64_t>(static_cast<std::uint32_t>(_mm256_extract_epi32(packed, 0))) |
                    static_cast<std::uint64_t>(static_cast<std::uint32_t>(_mm256_extract_epi32(packed, 4))) << 32;
                auto& layer = partial_[at];
                auto& covered = coverage_[at];
                // A much nearer surface starts the layer over instead of dragging it back.
                if (!covered || layer <= full_[at] || depth - layer > layer - full_[at]) {
                    covered = mask;
                    layer = depth;
                } else {
                    covered |= mask;
                    layer = std::min(layer, depth);
                }
                if (covered == ~std::uint64_t{}) {
                    full_[at] = layer;
                    covered = 0;
                }
            };
            int tile = first;
            for (; tile < solid_first; ++tile) {
                partial(tile);
            }
            for (; tile + 8 <= solid_last; tile += 8) {
                const auto depth = _mm256_max_ps(
                    _mm256_add_ps(_mm256_set1_ps(base), _mm256_mul_ps(_mm256_set1_ps(step),
                        _mm256_cvtepi32_ps(_mm256_add_epi32(_mm256_set1_epi32(tile), indices)))),
                    _mm256_set1_ps(polygon.farthest));
                auto* out = full_.data() + offset + tile;
                const auto old = _mm256_loadu_ps(out);
                improved += std::popcount(static_cast<unsigned>(
                    _mm256_movemask_ps(_mm256_cmp_ps(depth, old, _CMP_GT_OQ))));
                _mm256_storeu_ps(out, _mm256_max_ps(old, depth));
            }
            for (; tile < solid_last; ++tile) {
                auto& out = full_[offset + tile];
                const float depth = std::max(base + step * static_cast<float>(tile), polygon.farthest);
                improved += depth > out;
                out = std::max(out, depth);
            }
            for (; tile < last; ++tile) {
                partial(tile);
            }
        }
        filled[i] = improved;
    }
    _mm256_zeroupper();
}
#ifdef __GNUC__
#pragma GCC pop_options
#endif

#ifdef __GNUC__
#pragma GCC push_options
#pragma GCC target("avx2")
#endif
bool MapOccluders::hidden(const BoundingBox& box) const
{
    const auto offset = subtract({box.Center.x, box.Center.y, box.Center.z}, view_.eye);
    const auto project = [&](const Point& axis, float scale) {
        return std::array{dot(offset, axis) / scale, axis[0] * box.Extents.x / scale,
                          axis[1] * box.Extents.y / scale, axis[2] * box.Extents.z / scale};
    };
    const auto x = project(view_.right, view_.tan_x);
    const auto y = project(view_.up, view_.tan_y);
    const auto w = project(view_.forward, 1);
    const float front = w[0] - std::abs(w[1]) - std::abs(w[2]) - std::abs(w[3]);
    if (front <= view_.near_plane) {
        return false;
    }
    float left = 2, right = -2, bottom = 2, top = -2;
    for (unsigned corner = 0; corner < 8; ++corner) {
        const float a = corner & 1 ? 1.0f : -1.0f;
        const float b = corner & 2 ? 1.0f : -1.0f;
        const float c = corner & 4 ? 1.0f : -1.0f;
        const float inverse = 1 / (w[0] + a * w[1] + b * w[2] + c * w[3]);
        const float px = (x[0] + a * x[1] + b * x[2] + c * x[3]) * inverse;
        const float py = (y[0] + a * y[1] + b * y[2] + c * y[3]) * inverse;
        left = std::min(left, px);
        right = std::max(right, px);
        bottom = std::min(bottom, py);
        top = std::max(top, py);
    }
    const auto pixel = [](float value, unsigned size) {
        return static_cast<int>(std::floor((std::clamp(value, -1.0f, 1.0f) * .5f + .5f) *
                                           static_cast<float>(size)));
    };
    // One pixel of room covers multisample positions and rounding.
    const int x0 = std::max(pixel(left, view_.width) - 1, 0);
    const int x1 = std::min(pixel(right, view_.width) + 2, static_cast<int>(view_.width));
    const int y0 = std::max(pixel(-top, view_.height) - 1, 0);
    const int y1 = std::min(pixel(-bottom, view_.height) + 2, static_cast<int>(view_.height));
    const float depth = 1 / front + bias_steps / view_.near_plane;
    const auto wanted = _mm256_set1_ps(depth);
    const int first = x0 / 8;
    const int last = (x1 + 7) / 8;
    for (int row = y0 / 8; row * 8 < y1; ++row) {
        const auto base = static_cast<std::size_t>(row) * columns_;
        for (int block = first; block < last; block += 8) {
            const auto farther = _mm256_cmp_ps(wanted, _mm256_loadu_ps(full_.data() + base + block),
                                               _CMP_GE_OQ);
            auto open = static_cast<unsigned>(_mm256_movemask_ps(farther));
            if (last - block < 8) {
                open &= (1u << (last - block)) - 1;
            }
            for (; open; open &= open - 1) {
                const int tile = block + std::countr_zero(open);
                const auto at = base + tile;
                if (depth >= partial_[at]) {
                    return false;
                }
                const int from = std::clamp(x0 - tile * 8, 0, 8);
                const int to = std::clamp(x1 - tile * 8, 0, 8);
                const std::uint64_t line = (0xffu << from) & 0xffu & ~(0xffu << to);
                const int start = std::clamp(y0 - row * 8, 0, 8);
                const int end = std::clamp(y1 - row * 8, 0, 8);
                std::uint64_t needed = line * 0x0101010101010101ull;
                needed &= ~std::uint64_t{} << (start * 8);
                if (end < 8) {
                    needed &= (std::uint64_t{1} << (end * 8)) - 1;
                }
                if ((coverage_[at] & needed) != needed) {
                    return false;
                }
            }
        }
    }
    return true;
}
#ifdef __GNUC__
#pragma GCC pop_options
#endif

}
