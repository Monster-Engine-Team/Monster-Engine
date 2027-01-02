#include "engine/impostor/CardStrips.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace se::impostor {

namespace {

constexpr int   kMask       = 128;    // the outline is worked out on a square of so many points a side, or a picture's own if fewer
constexpr int   kLeastCover = 8;      // of 255: a texel covered less never reaches the cut-off
constexpr int   kLeastField = 96;     // ... and one half a texel outside the outline: between two such the outline may pass
constexpr float kPadding    = 1.5f;   // points left free round the outline
constexpr int   kDirections = 5;      // tried in a cell: its corners and its middle

using Mask = std::vector<uint8_t>;

// The three views round a direction and their shares, as octahedral.vert chooses them.
struct Views {
    std::array<int, 3>   cells{};
    std::array<float, 3> shares{};
};

class Measurer {
   public:
    Measurer(const AtlasPixels& atlas, const ViewGrid& grid, const StripOptions& o)
        : grid_(grid), options_(o), step_(std::max(1, atlas.frame / kMask)), side_(atlas.frame / step_), points_(static_cast<size_t>(grid.Count())) {
        for (int cell = 0; cell < grid.Count(); ++cell) Gather(atlas, cell);
        bits_.resize(static_cast<size_t>(side_) * side_);
        drawn_.resize(bits_.size());
    }

    // What is drawn from anywhere in a cell of directions, on the card's square.
    const Mask& Outline(int column, int row) {
        static constexpr float kAt[kDirections][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {0.5f, 0.5f}};
        std::fill(drawn_.begin(), drawn_.end(), uint8_t{0});
        const glm::vec3 middleUp = grid_.FrameAt(Place(column + 0.5f, row + 0.5f)).up;
        for (const auto& at : kAt) {
            const glm::vec2 place = Place(column + at[0], row + at[1]);
            const glm::vec3 toEye = grid_.ToEyeAt(place), right = glm::normalize(glm::cross(middleUp, toEye));
            Draw({toEye, right, glm::cross(toEye, right)}, ViewsAt(place));
        }
        return drawn_;
    }

    int Side() const { return side_; }

   private:
    static glm::vec2 Place(float column, float row) { return glm::vec2(column, row) / static_cast<float>(StripTable::kCells) * 2.0f - 1.0f; }

    // A picture's covered texels as points of the model, in half widths of a picture from its center.
    void Gather(const AtlasPixels& atlas, int cell) {
        const int       column = cell % grid_.Side(), row = cell / grid_.Side();
        const ViewFrame view = grid_.Frame(column, row);
        for (int y = 0; y < side_; ++y)
            for (int x = 0; x < side_; ++x) {
                int cover = 0, height = 0;
                for (int i = 0; i < step_ * step_; ++i) {
                    const size_t at = (static_cast<size_t>(row * atlas.frame + y * step_ + i / step_) * atlas.size + column * atlas.frame + x * step_ + i % step_) * 4 + 3;
                    if (atlas.colour[at] > cover) cover = atlas.colour[at], height = atlas.normalDepth[at];
                }
                if (cover < (options_.field ? kLeastField : kLeastCover)) continue;
                const glm::vec2 on    = (glm::vec2(x, y) + 0.5f) / static_cast<float>(side_) * 2.0f - 1.0f;
                const float     front = (static_cast<float>(height) / 255.0f * 2.0f - 1.0f) * options_.relief;
                points_[static_cast<size_t>(cell)].push_back(view.right * on.x + view.up * on.y + view.toEye * front);
            }
    }

    Views ViewsAt(const glm::vec2& place) const {
        const glm::vec2  at   = (place * 0.5f + 0.5f) * static_cast<float>(grid_.Side() - 1);
        const glm::ivec2 base = glm::clamp(glm::ivec2(glm::floor(at)), glm::ivec2(0), glm::ivec2(grid_.Side() - 2));
        const glm::vec2  f    = at - glm::vec2(base);
        const int        low  = base.y * grid_.Side() + base.x;
        Views v{{low, low + (f.x > f.y ? 1 : grid_.Side()), low + grid_.Side() + 1}, {1.0f - std::max(f.x, f.y), std::abs(f.x - f.y), std::min(f.x, f.y)}};
        float all = 0.0f;
        for (float& share : v.shares) share = std::pow(share, options_.sharp), all += share;
        for (float& share : v.shares) share /= all;
        if (options_.blended < 2) {
            const size_t nearest = static_cast<size_t>(std::max_element(v.shares.begin(), v.shares.end()) - v.shares.begin());
            v.cells[0]           = v.cells[nearest];
            v.shares             = {1.0f, 0.0f, 0.0f};
        }
        return v;
    }

    void Draw(const ViewFrame& card, const Views& views) {
        std::fill(bits_.begin(), bits_.end(), uint8_t{0});
        const float half = 0.5f * static_cast<float>(side_);
        for (size_t i = 0; i < 3; ++i) {
            if (views.shares[i] <= 0.0f) continue;
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            for (const glm::vec3& p : points_[static_cast<size_t>(views.cells[i])]) {
                // (The four points round it: the turn leaves gaps between neighbours.)
                const int x = static_cast<int>((glm::dot(p, card.right) + 1.0f) * half - 0.5f), y = static_cast<int>((glm::dot(p, card.up) + 1.0f) * half - 0.5f);
                for (int k = 0; k < 4; ++k) {
                    const int px = std::clamp(x + (k & 1), 0, side_ - 1), py = std::clamp(y + (k >> 1), 0, side_ - 1);
                    bits_[static_cast<size_t>(py) * side_ + px] |= bit;
                }
            }
        }
        bool enough[8];
        for (int b = 0; b < 8; ++b) enough[b] = b != 0 && (b & 1) * views.shares[0] + (b >> 1 & 1) * views.shares[1] + (b >> 2) * views.shares[2] >= std::max(glm::mix(options_.cutoff, 0.0f, options_.blended == 2 || options_.blended == 4 ? 1.0f : options_.soft), 0.05f) - 1e-3f;
        for (size_t i = 0; i < bits_.size(); ++i) drawn_[i] |= enough[bits_[i]] ? 1 : 0;
    }

    const ViewGrid&                     grid_;
    StripOptions                        options_;
    int                                 step_, side_;
    std::vector<std::vector<glm::vec3>> points_;
    Mask                                bits_, drawn_;
};

// The outline of each row: the first and the last point drawn, `side` and -1 where there is none.
std::vector<glm::ivec2> Rows(const Mask& mask, int side) {
    std::vector<glm::ivec2> rows(static_cast<size_t>(side), glm::ivec2(side, -1));
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            if (mask[static_cast<size_t>(y) * side + x]) rows[static_cast<size_t>(y)] = {std::min(rows[static_cast<size_t>(y)].x, x), x};
    return rows;
}

// The strips of one cell. Returns their area, of the whole square's.
float Cut(const std::vector<glm::ivec2>& rows, int across, glm::vec4* out) {
    const int side = static_cast<int>(rows.size());
    int       foot = side, top = -1;
    for (int y = 0; y < side; ++y)
        if (rows[static_cast<size_t>(y)].y >= 0) foot = std::min(foot, y), top = y;
    std::fill(out, out + across, glm::vec4(0.0f));
    if (top < 0) return 0.0f;
    const float low = std::max(static_cast<float>(foot) - kPadding, 0.0f), high = std::min(static_cast<float>(top + 1) + kPadding, static_cast<float>(side));
    const auto  unit = [&](float point) { return std::clamp(point / static_cast<float>(side) * 2.0f - 1.0f, -1.0f, 1.0f); };
    float       area = 0.0f;
    for (int k = 0; k < across; ++k) {
        const float from = glm::mix(low, high, static_cast<float>(k) / across), to = glm::mix(low, high, static_cast<float>(k + 1) / across);
        glm::ivec2  ends(side, -1);
        for (int y = std::max(static_cast<int>(from - kPadding), 0); y < std::min(static_cast<int>(std::ceil(to + kPadding)), side); ++y)
            ends = {std::min(ends.x, rows[static_cast<size_t>(y)].x), std::max(ends.y, rows[static_cast<size_t>(y)].y)};
        out[k] = {0.0f, 0.0f, unit(low), unit(high)};
        if (ends.y < 0) continue;
        out[k].x = unit(static_cast<float>(ends.x) - kPadding), out[k].y = unit(static_cast<float>(ends.y + 1) + kPadding);
        area += 0.5f * (out[k].y - out[k].x) * (to - from) / static_cast<float>(side);
    }
    return area;
}

}  // namespace

StripTable MeasureStrips(const AtlasPixels& atlas, const ViewGrid& grid, const StripOptions& o) {
    constexpr int kCells = StripTable::kCells;
    StripTable    table;
    table.across = std::max(o.strips, 1);
    table.strips.assign(static_cast<size_t>(table.across) * kCells * kCells, glm::vec4(-1.0f, 1.0f, -1.0f, 1.0f));
    if (o.strips == 0) return table;
    Measurer measurer(atlas, grid, o);
    float    area = 0.0f;
    for (int cell = 0; cell < kCells * kCells; ++cell)
        area += Cut(Rows(measurer.Outline(cell % kCells, cell / kCells), measurer.Side()), table.across, &table.strips[static_cast<size_t>(cell) * table.across]);
    table.area = area / (kCells * kCells);
    return table;
}

}  // namespace se::impostor
