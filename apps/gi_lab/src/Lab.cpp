#include "Lab.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "Shaders.h"
#include "StressLighting.h"

namespace lab {

const char* const kNames[kMethods] = {"Random rays (as today)", "Fixed rays", "Wide rays", "Radiance cache", "Split cascades", "Cascades+cache+lights", "Patches", "World probes"};

namespace {

constexpr int    kRandomSide = 4;
constexpr double kGauss[4]   = {-0.8611363115940526, -0.3399810435848563, 0.3399810435848563, 0.8611363115940526};
constexpr double kWeight[4]  = {0.3478548451374538, 0.6521451548625461, 0.6521451548625461, 0.3478548451374538};

struct Face {
    int axis, side, a, b;
};
constexpr Face kFaces[6] = {{1, 1, 0, 2}, {1, 0, 0, 2}, {0, 0, 2, 1}, {0, 1, 2, 1}, {2, 0, 0, 1}, {2, 1, 0, 1}};

glm::dvec3 Point(int n, int f, double col, double row) {
    glm::dvec3 p(0.0);
    p[kFaces[f].axis] = kFaces[f].side * n, p[kFaces[f].a] = col, p[kFaces[f].b] = row;
    return p;
}

// The share of what arrives at p (on a surface across `axis`) that comes from a square (Lambert's contour
// formula). way: where the surface looks along its axis, for a square of which a part may be behind it (0: none is).
double Fills(const glm::dvec3& p, int axis, const glm::dvec3 (&c)[4], int way = 0) {
    glm::dvec3 v[8];
    int        n = 0;
    for (int i = 0; i < 4; ++i) {
        const glm::dvec3 a = c[i] - p, b = c[(i + 1) & 3] - p;
        const double     ha = a[axis] * way, hb = b[axis] * way;
        if (ha >= 0.0) v[n++] = a;
        if ((ha >= 0.0) != (hb >= 0.0)) v[n++] = a + (b - a) * (ha / (ha - hb));
    }
    double sum = 0.0;
    for (int i = 0; i < n; ++i) {
        const glm::dvec3 &a = v[i], &b = v[(i + 1) % n], x = glm::cross(a, b);
        const double     l = glm::length(x);
        if (l > 1e-12) sum += std::atan2(l, glm::dot(a, b)) * x[axis] / l;
    }
    return std::abs(sum) / (2.0 * 3.14159265358979);
}

template <typename Body>
void Parallel(int count, Body&& body) {
    const int                 workers = std::max(1, static_cast<int>(std::thread::hardware_concurrency()) / 2);
    std::vector<std::jthread> threads;
    for (int w = 0; w < workers; ++w)
        threads.emplace_back([&, w] {
            for (int i = w; i < count; i += workers) body(i);
        });
}

// Whether the box (lo to hi, its faces too) lies between a and b.
bool Blocked(const glm::dvec3& lo, const glm::dvec3& hi, const glm::dvec3& a, const glm::dvec3& b) {
    double first = 0.0, last = 1.0;
    for (int k = 0; k < 3; ++k) {
        const double d = b[k] - a[k];
        if (std::abs(d) < 1e-12) {
            if (a[k] < lo[k] || a[k] > hi[k]) return false;
            continue;
        }
        const double t0 = (lo[k] - a[k]) / d, t1 = (hi[k] - a[k]) / d;
        first = std::max(first, std::min(t0, t1)), last = std::min(last, std::max(t0, t1));
    }
    return first <= last;
}

void MakeBuffer(uint32_t& b, size_t floats) {
    const float none = 0.0f;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(std::max<size_t>(floats, 4) * sizeof(float)), nullptr, GL_DYNAMIC_COPY);
    glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, &none);
}

}  // namespace

Lab::Lab(const Settings& s) : s_(s) {
    for (int n = s_.N; n >= 2; n /= 2) ++levels_;
    marks_.On = true;
    MakeBuffer(exactBuf_, Count());
    MakeBuffer(wantedBuf_, Count());
    if (Gap() > 1) MakeBuffer(todo_, Listed());
    Place(Scene{}, false);
}

Lab::~Lab() {
    for (int m = 0; m < kMethods; ++m) Free(m);
    glDeleteBuffers(1, &exactBuf_), glDeleteBuffers(1, &wantedBuf_);
    if (todo_) glDeleteBuffers(1, &todo_);
    if (worldTimes_[0]) glDeleteQueries(6, worldTimes_);
    marks_.Release();
}

int Lab::Cascades(int m) const {
    if (m != kCascadesCache && m != kWorld) return s_.Cascades > 0 ? s_.Cascades : s_.N >= 64 ? 4 : 3;
    int c = 2;  // (the last stretch ends no nearer than a cache probe is from the next)
    while (1.5958 * Gap() * std::pow(4.0, c - 1) < CacheStep()) ++c;
    return c;
}

size_t Lab::CacheRays() const {
    const size_t m = static_cast<size_t>(s_.N / CacheStep());
    return m * m * m * 512;
}

void Lab::Allocate(int m) {
    const size_t count = static_cast<size_t>(Count());
    const bool   cascades = m == kSplitCascades || m == kCascadesCache || m == kWorld, cache = m == kCacheRays || m == kCascadesCache;
    MakeBuffer(leaves_[m], count * 6), MakeBuffer(bright_[m], Lights(m) ? count * 6 : 0);
    MakeBuffer(arrives_[m], count + ExtraCells()), MakeBuffer(before_[m], count + ExtraCells());
    MakeBuffer(kept_[m], cascades ? Held(m) : count * 2);
    if (m == kWorld) {
        world_.Reset();
        for (auto& batch : worldBatches_) batch = 0;
    }
    MakeBuffer(cache_[m], m == kWorld ? WorldProbes::kFloats : cache ? CacheRays() * 2 : 0);
    sum_[m].assign(s_.N <= kExactMost ? count : 0, 0.0), square_[m] = sum_[m], total_[m].clear(), wrong_[m] = 0.0;
}

void Lab::Free(int m) {
    for (uint32_t* b : {&leaves_[m], &bright_[m], &arrives_[m], &before_[m], &kept_[m], &cache_[m]}) {
        if (*b) glDeleteBuffers(1, b);
        *b = 0;
    }
}

void Lab::SetOn(int m, bool on) {
    if (on_[m] == on) return;
    on_[m] = on;
    if (on) Allocate(m);
    else Free(m);
}

double Lab::Megabytes() const {
    double       floats = 2.0 * Count() + (todo_ ? static_cast<double>(Listed()) : 0.0);
    const double count  = Count();
    for (int m = 0; m < kMethods; ++m) {
        if (!on_[m]) continue;
        const bool cascades = m == kSplitCascades || m == kCascadesCache || m == kWorld, cache = m == kCacheRays || m == kCascadesCache;
        floats += 2.0 * ExtraCells() + count * (Lights(m) ? 14 : 8) + (cascades ? static_cast<double>(Held(m)) : count * 2) + (m == kWorld ? WorldProbes::kFloats : cache ? CacheRays() * 2.0 : 0.0);
    }
    return floats * 4.0 / 1048576.0;
}

void Lab::Restart() {
    world_.Reset();
    for (auto& batch : worldBatches_) batch = 0;
    const float none = 0.0f;
    for (int m = 0; m < kMethods; ++m) {
        if (!on_[m]) continue;
        for (uint32_t b : {leaves_[m], arrives_[m], before_[m], kept_[m], cache_[m], bright_[m]}) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
            glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, &none);
        }
        std::fill(sum_[m].begin(), sum_[m].end(), 0.0), std::fill(square_[m].begin(), square_[m].end(), 0.0), total_[m].clear(), wrong_[m] = 0.0;
    }
    marks_.Reset();
    updates_ = measured_ = 0, patchReads_ = 0.0;
}

bool Lab::IsLit(int i) const {
    const int n = s_.N, col = i % n, row = i / n;
    return i < n * n && col >= litCol_ && col < litCol_ + scene_.Size && row >= litRow_ && row < litRow_ + scene_.Size;
}

glm::vec4 Lab::Ball(int i) const {  // two rows of five, one on the floor and one above it, out of the box's way
    const float n = static_cast<float>(s_.N), r = 0.055f * n;
    if (s_.Stress) {
        constexpr float x[5] = {0.14f, 0.30f, 0.59f, 0.74f, 0.89f};
        return {n * x[i % 5], i < 5 ? r : 0.24f * n, n * 0.085f, r};
    }
    return {n * (0.14f + 0.18f * static_cast<float>(i % 5)), i < 5 ? r : 0.24f * n, 0.08f * n, r};
}

Lab::Spot Lab::At(int i) const {
    const int n = i < Room() ? s_.N : s_.N / 8, k = i < Room() ? i : i - Room();
    return {k / (n * n) + (i < Room() ? 0 : 6), k % n, (k / n) % n};
}

glm::dvec3 Lab::PointOn(int f, double col, double row) const {
    if (f < 6) return Point(s_.N, f, col, row);
    const Face& on = kFaces[f - 6];
    glm::dvec3  p  = boxLo_;
    p[on.axis] = on.side ? boxHi_[on.axis] : boxLo_[on.axis], p[on.a] += col, p[on.b] += row;
    return p;
}

void Lab::Place(const Scene& scene, bool exact) {
    const int   n = s_.N, count = Count(), face = n * n;
    const float side = static_cast<float>(n);
    scene_       = scene;
    scene_.Box   = ((scene.Box % kSteps) + kSteps) % kSteps, scene_.Light = ((scene.Light % kSteps) + kSteps) % kSteps;
    scene_.Size  = std::clamp(scene.Size, 1, n / 2);
    boxLo_ = boxHi_ = glm::vec3(0.0f);
    if (s_.Box) {
        const float half = side / 16.0f, turn = 6.2831853f * static_cast<float>(scene_.Box) / kSteps;
        const float x = s_.Stress ? side * (0.24f + 0.12f * std::cos(scene_.Phase)) : 0.5f * side + 0.25f * side * std::cos(turn);
        const float z = s_.Stress ? side * (0.62f + 0.09f * std::sin(scene_.Phase)) : 0.5f * side + 0.25f * side * std::sin(turn);
        boxLo_ = {x - half, 0.0f, z - half}, boxHi_ = {x + half, 2.0f * half, z + half};
    }
    // (the light begins its round across the room from the box)
    const float turn = 6.2831853f * static_cast<float>(scene_.Light) / kSteps + 3.14159265f, size = static_cast<float>(scene_.Size);
    litCol_ = std::clamp(static_cast<int>(std::lround(0.5f * side + 0.25f * side * std::cos(turn) - 0.5f * size)), 0, n - scene_.Size);
    litRow_ = std::clamp(static_cast<int>(std::lround(0.5f * side + 0.25f * side * std::sin(turn) - 0.5f * size)), 0, n - scene_.Size);
    if (s_.Stress) {
        stress_.Place(scene_.Opening);
        hasExact_ = false;
        return;
    }
    // (the floor is face 1: its columns along x, its rows along z)
    hidden_.assign(count, 0);
    for (int i = Room(); i < count; ++i) hidden_[i] = !s_.Box || At(i).f == 7;
    for (int i = face; i < 2 * face && s_.Box; ++i)
        hidden_[i] = (i % n) + 1 > boxLo_.x + 1e-6 && (i % n) < boxHi_.x - 1e-6 && ((i / n) % n) + 1 > boxLo_.z + 1e-6 && ((i / n) % n) < boxHi_.z - 1e-6;

    hasExact_ = false;
    if (n > kExactMost || s_.Balls > 0) return;
    auto it = solved_.find(scene_.Key());
    if (it == solved_.end()) {
        if (!exact) return;
        if (!share_) SolveShares();
        if (s_.Box && shareBoxAt_ != scene_.Box) SharesWithBox();
        it = solved_.emplace(scene_.Key(), Solve()).first;
    }
    hasExact_ = true;
    exact_ = it->second.exact, direct_ = it->second.direct, exactEnergy_ = it->second.energy;
    wanted_ = exact_;
    for (int i = 0; i < count && s_.Part != 0; ++i) wanted_[i] = s_.Part == 1 ? direct_[i] : exact_[i] - direct_[i];
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(count * sizeof(float));
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, exactBuf_), glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, exact_.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, wantedBuf_), glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, wanted_.data());
}

// The exact light. No sampling of directions anywhere: the share of each texel in each other's view,
// over the receiving texel's own area (4 x 4 Gauss points), then as many bounces as it takes.
// The shares of an empty room are the same for every lab of a size: worked out once.
void Lab::SolveShares() {
    static std::map<int, std::weak_ptr<std::vector<double>>> made;
    if ((share_ = made[s_.N].lock())) return;
    const int n = s_.N, count = Room(), face = n * n;
    share_ = std::make_shared<std::vector<double>>(static_cast<size_t>(count) * count, 0.0);
    made[n] = share_;
    std::vector<double>& share = *share_;
    Parallel(count, [&](int i) {
        const int f = i / face, row = (i / n) % n, col = i % n;
        for (int j = 0; j < count; ++j) {
            const int g = j / face, r = (j / n) % n, c = j % n;
            if (g == f) continue;
            const glm::dvec3 corner[4] = {Point(n, g, c, r), Point(n, g, c + 1, r), Point(n, g, c + 1, r + 1), Point(n, g, c, r + 1)};
            double           v         = 0.0;
            for (int a = 0; a < 4; ++a)
                for (int b = 0; b < 4; ++b)
                    v += kWeight[a] * kWeight[b] * 0.25 * Fills(Point(n, f, col + 0.5 + 0.5 * kGauss[a], row + 0.5 + 0.5 * kGauss[b]), kFaces[f].axis, corner);
            share[static_cast<size_t>(i) * count + j] = v;
        }
    });
}

// With the box where it is: each pair of the room's texels that it may come between is worked out again, each
// of the 16 points of the one seeing or not each quarter of the other. Then what the room's texels see of
// the box's and the box's of the room's (nothing is ever between those two).
void Lab::SharesWithBox() {
    const int        n = s_.N, room = Room(), count = Count();
    const glm::dvec3 a = boxLo_, b = boxHi_, mid = 0.5 * (a + b);
    const double     reach = 0.5 * glm::length(b - a) + 1.5;
    shareBox_.assign(static_cast<size_t>(count) * count, 0.0);
    shareBoxAt_ = scene_.Box;
    const auto seen = [&](const Spot& to, const Spot& from, int way) {
        const glm::dvec3 corner[4] = {PointOn(from.f, from.col, from.row), PointOn(from.f, from.col + 1, from.row), PointOn(from.f, from.col + 1, from.row + 1), PointOn(from.f, from.col, from.row + 1)};
        double           v         = 0.0;
        for (int p = 0; p < 16; ++p)
            v += kWeight[p % 4] * kWeight[p / 4] * 0.25 * Fills(PointOn(to.f, to.col + 0.5 + 0.5 * kGauss[p % 4], to.row + 0.5 + 0.5 * kGauss[p / 4]), kFaces[to.f % 6].axis, corner, way);
        return v;
    };
    Parallel(count, [&](int i) {
        const Spot       me   = At(i);
        double*          mine = shareBox_.data() + static_cast<size_t>(i) * count;
        const glm::dvec3 from = PointOn(me.f, me.col + 0.5, me.row + 0.5);
        if (me.f == 7) return;
        if (me.f > 7 || me.f == 6) {
            for (int j = 0; j < room; ++j) mine[j] = seen(me, At(j), 2 * kFaces[me.f - 6].side - 1);
            return;
        }
        std::copy_n(share_->data() + static_cast<size_t>(i) * room, room, mine);
        for (int j = room; j < count; ++j) {
            const Spot  it = At(j);
            const Face& on = kFaces[it.f - 6];
            if (it.f != 7 && (from[on.axis] - PointOn(it.f, 0.0, 0.0)[on.axis]) * (2 * on.side - 1) > 1e-9) mine[j] = seen(me, it, 0);
        }
        for (int j = 0; j < room; ++j) {
            const auto [g, c, r] = At(j);
            if (g == me.f) continue;
            const glm::dvec3 along = Point(n, g, c + 0.5, r + 0.5) - from;
            if (glm::distance(mid, from + along * std::clamp(glm::dot(mid - from, along) / glm::dot(along, along), 0.0, 1.0)) > reach) continue;
            double v = 0.0;
            for (int p = 0; p < 16; ++p) {
                const glm::dvec3 at = Point(n, me.f, me.col + 0.5 + 0.5 * kGauss[p % 4], me.row + 0.5 + 0.5 * kGauss[p / 4]);
                for (int q = 0; q < 4; ++q) {
                    const double     x = c + 0.5 * (q & 1), y = r + 0.5 * (q >> 1);
                    const glm::dvec3 corner[4] = {Point(n, g, x, y), Point(n, g, x + 0.5, y), Point(n, g, x + 0.5, y + 0.5), Point(n, g, x, y + 0.5)};
                    if (!Blocked(a, b, at, Point(n, g, x + 0.25, y + 0.25))) v += kWeight[p % 4] * kWeight[p / 4] * 0.25 * Fills(at, kFaces[me.f].axis, corner);
                }
            }
            mine[j] = v;
        }
    });
}

Lab::Solved Lab::Solve() const {
    const int                  count = s_.Box ? Count() : Room(), face = s_.N * s_.N;
    const std::vector<double>& share = s_.Box ? shareBox_ : *share_;
    std::vector<double>        leaves(count, 0.0), arrives(count, 0.0);
    for (int i = 0; i < count; ++i) leaves[i] = IsLit(i) ? Glow() : 0.0;
    for (double left = 1.0; left > 1e-9; left *= std::max(s_.Albedo, s_.Box ? s_.BoxAlbedo : 0.0f)) {
        Parallel(count, [&](int i) {
            double v = 0.0;
            for (int j = 0; j < count; ++j) v += share[static_cast<size_t>(i) * count + j] * leaves[j];
            arrives[i] = v;
        });
        for (int i = 0; i < count; ++i) leaves[i] = (IsLit(i) ? Glow() : 0.0) + (i < Room() ? s_.Albedo : s_.BoxAlbedo) * arrives[i];
    }
    Solved out;
    for (double v : leaves) out.energy += v / (s_.Glow / (1.0 - s_.Albedo));
    out.exact.assign(arrives.begin(), arrives.end());
    out.exact.resize(Count(), 0.0f), out.direct.resize(Count(), 0.0f);
    for (int i = 0; i < count; ++i) {
        double v = 0.0;
        for (int j = 0; j < face; ++j)
            if (IsLit(j)) v += share[static_cast<size_t>(i) * count + j] * Glow();
        out.direct[i] = static_cast<float>(v);
    }
    return out;
}

const se::ComputeShader& Lab::Use(const char* body, const char* name, int pass, bool refine, int side, bool world) {
    static std::map<std::string, std::weak_ptr<se::ComputeShader>> made;  // (the labs of the other colours use the same)
    const std::string key = std::string(name) + (s_.Stress && world ? " live" : "") + (world ? " world" : "") + (pass < 0 ? "" : " " + std::to_string(pass)) + (refine ? " refined" : "") + " " + std::to_string(s_.Balls);
    auto&             own = programs_[key];
    if (!own && !(own = made[key].lock())) {
        std::string fixed = std::string("const int uRefine = ") + (refine ? "1;\n" : "0;\n");
        if (s_.Stress && body == kSplit) fixed += "#define LIVE_SPLIT\n";
        if (pass >= 0) fixed += "const int uPass = " + std::to_string(pass) + ";\n";
        fixed += std::string("const int uWhole = ") + (body == kBallLight ? "1;\n" : "0;\n");  // (the lights taken out are read too)
        std::string common = kCommon;
        const std::string none = "const int kBalls = 0;";
        common.replace(common.find(none), none.size(), "const int kBalls = " + std::to_string(s_.Balls) + ";");
        std::string source = common + fixed;
        if (world && s_.Stress) source += kStressGeometry;
        source += kBuffers;
        source += kCacheRead;
        source += kRefine;
        source += kPatchGather;
        if (world) {
            source += "\n#define WORLD_PROBES\n";
            source += s_.Stress ? kStressTransport : kWorldMesh;
            source += kWorldRead;
        }
        own = std::make_shared<se::ComputeShader>(source + body);
        if (!own->IsValid()) std::printf("SHADER FAILED: %s\n", key.c_str());
        made[key] = own;
    }
    Common(*own, side);
    if (world && own->IsValid()) {
        if (s_.Stress) BindStress(own->GetID());
        else s_.Mesh.Bind(own->GetID(), scene_.Box);
        own->SetInt("uValid", s_.Stress ? 0 : world_.valid);
        own->SetVec3("uFocus", world_.focus);
    }
    return *own;
}

void Lab::Common(const se::ComputeShader& s, int side) const {
    s.Bind();
    s.SetInt("uN", s_.N), s.SetInt("uFrame", updates_), s.SetInt("uSide", side), s.SetInt("uCacheStep", CacheStep());
    s.SetVec3("uBoxLo", boxLo_), s.SetVec3("uBoxHi", boxHi_), s.SetVec3("uLit", Lit());
    if (s_.Balls > 0) {
        glm::vec3 lo(1e9f), hi(-1e9f);
        for (int i = 0; i < s_.Balls; ++i) {
            const glm::vec4 b = Ball(i);
            s.SetVec4("uBall[" + std::to_string(i) + "]", b);
            lo = glm::min(lo, glm::vec3(b) - b.w), hi = glm::max(hi, glm::vec3(b) + b.w);
        }
        s.SetVec3("uBallLo", lo), s.SetVec3("uBallHi", hi), s.SetFloat("uBallAlbedo", s_.BallAlbedo);
    }
    s.SetFloat("uUsual", s_.Glow / ((1.0f - s_.Albedo) * static_cast<float>(Count())));
}

void Lab::Run(const se::ComputeShader& s, size_t threads) const {
    const size_t groups = (threads + 63) / 64, across = std::min<size_t>(groups, 32768);
    s.Dispatch(static_cast<uint32_t>(across), static_cast<uint32_t>((groups + across - 1) / across), 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
}

void Lab::UpdateWorld() {
    const bool timed = s_.CacheMs > 0.0f && s_.WorldBudget > 0;
    if (timed && !worldTimes_[0]) glGenQueries(6, worldTimes_);
    const int slot = worldSlot_;
    auto* times = worldTimes_ + 2 * slot;
    if (timed && times[0] && worldBatches_[slot]) {
        GLint available = 0;
        glGetQueryObjectiv(times[1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            GLuint64 begin = 0, end = 0;
            glGetQueryObjectui64v(times[0], GL_QUERY_RESULT, &begin);
            glGetQueryObjectui64v(times[1], GL_QUERY_RESULT, &end);
            if (end > begin) world_.Observe(static_cast<double>(end - begin) * 1e-6, worldBatches_[slot], s_.CacheMs);
        }
    }
    const int budget = timed ? std::min(s_.WorldBudget, world_.limit) : s_.WorldBudget;
    if (world_.Schedule(*this, budget, s_.Focus * static_cast<float>(s_.N))) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, cache_[kWorld]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(world_.header), world_.header.data());
    }
    if (!world_.batch) return;
    const auto& trace = Use(kWorldTrace, "world trace", -1, false, 0, true);
    if (!trace.IsValid()) {
        world_.Reset();
        return;
    }
    trace.SetInt("uCount", world_.count);
    trace.SetInt("uFirst", world_.first);
    if (timed && times[0]) glQueryCounter(times[0], GL_TIMESTAMP);
    Run(trace, static_cast<size_t>(world_.batch) * WorldProbes::kDirections);
    if (timed && times[0]) {
        glQueryCounter(times[1], GL_TIMESTAMP);
        worldBatches_[slot] = world_.batch;
        worldSlot_ = (slot + 1) % 3;
    }
}

void Lab::Update() {
    const size_t count = static_cast<size_t>(Count());
    // (a mark keeps its name by pointer)
    static const std::vector<std::string> names = [] {
        std::vector<std::string> all;
        for (const char* m : kNames)
            for (const char* part : {"", ": leaving light", ": cache", ": rays", ": joining", ": gathering", ": near surfaces", ": lights", ": balls"}) all.push_back(std::string(m) + part);
        return all;
    }();
    const auto clock = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const auto mark  = [&](int m, int part) {
        marks_.Mark(names[m * 9 + part].c_str());
        if (!s_.Timed) return;
        glFinish();
        const double now = clock();
        timed_[names[m * 9 + part]] += now - timedFrom_, timedFrom_ = now;
    };
    marks_.Frame();
    if (resetSplitTiming_ > 0) --resetSplitTiming_, marks_.Reset();
    if (s_.Timed) glFinish(), timedFrom_ = clock();
    for (int m = 0; m < kMethods; ++m) {
        if (!on_[m]) continue;
        glBindBuffer(GL_COPY_READ_BUFFER, arrives_[m]), glBindBuffer(GL_COPY_WRITE_BUFFER, before_[m]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>((count + ExtraCells()) * sizeof(float)));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, leaves_[m]), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, arrives_[m]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, kept_[m]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, cache_[m]), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, bright_[m]);
        const float bright = m == kCascadesCache ? s_.Bright : 0.0f;
        const bool  given  = s_.Part != 0 && hasExact_ && !ExtraGeometry(m);  // (a part of the light is asked for from the exact light)
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        marks_.Mark("copies");

        const auto& leave = Use(kLeave, "leave", -1, false, 0);
        leave.SetFloat("uBright", bright);
        leave.SetFloat("uGlow", s_.Stress || (given && s_.Part == 2) ? 0.0f : Glow());
        leave.SetFloat("uAlbedo", given && s_.Part == 1 ? 0.0f : s_.Albedo), leave.SetFloat("uBoxAlbedo", given && s_.Part == 1 ? 0.0f : s_.BoxAlbedo);
        if (given) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, exactBuf_);
        for (int l = 0; l <= levels_; ++l) leave.SetInt("uLevel", l), Run(leave, Cells(1 << l));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, arrives_[m]);
        mark(m, 1);
        if (s_.Balls > 0 || s_.Stress) {
            // The furniture and spheres both read the previous bounce and write disjoint atlas regions.
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, before_[m]), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, arrives_[m]);
            if (s_.Stress) Run(Use(kStressSurfaces, "room surfaces", -1, false, 0, true), StressScene::kCells);
            if (s_.Balls > 0) {
                const auto& balls = Use(kBallLight, "balls", -1, false, 0, m == kWorld || ExtraGeometry(m));
                balls.SetFloat("uBright", bright);
                Run(balls, BallCells());
            }
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, arrives_[m]), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, kept_[m]);
            mark(m, 8);
        }

        if (m == kWorld) {
            UpdateWorld();
            mark(m, 2);
        }
        if (m == kCacheRays || m == kCascadesCache) {
            const auto& fill = Use(kFixed, "fixed", 0, m == kCascadesCache && s_.Refine, s_.Side);
            fill.SetFloat("uSlack", s_.Slack), Run(fill, CacheRays());
            mark(m, 2);
        }
        if (m == kRandomRays) {
            const auto& random = Use(kRandom, "random", -1, false, kRandomSide);
            random.SetInt("uPass", 0), Run(random, count / 4);
            random.SetInt("uPass", 1), Run(random, count);
        } else if (m == kFixedRays || m == kWideRays || m == kCacheRays) {
            const auto& fixed = Use(kFixed, "fixed", 1, false, s_.Side);
            fixed.SetInt("uWide", m == kFixedRays ? 0 : 1), fixed.SetInt("uParallax", 0);
            // (Lumen hands a ray over to the cache past a cache cell's diagonal)
            fixed.SetFloat("uHand", m == kCacheRays ? static_cast<float>(CacheStep()) * 1.7320508f : 0.0f), Run(fixed, count);
        } else if (m == kPatchesMethod) {
            const auto& patches = Use(kPatches, "patches", -1, false, 0);
            patches.SetFloat("uSlack", s_.Slack), patches.SetFloat("uBright", 0.0f), Run(patches, count);
        } else {
            const bool contact = s_.Contact && Gap() > 1;
            const auto split   = [&](int pass) -> const se::ComputeShader& {
                const auto& p = Use(kSplit, "split", pass, pass == 0 && s_.Refine && !ExtraGeometry(m), 0, m == kWorld || ExtraGeometry(m));
                p.SetInt("uCascades", Cascades(m)), p.SetInt("uFar", m == kCascadesCache ? 1 : 0), p.SetInt("uParallax", s_.Parallax ? 1 : 0);
                p.SetFloat("uBright", bright), p.SetFloat("uSlack", s_.Slack);
                if (s_.Stress) {
                    p.SetFloat("kT0", s_.FirstRange);
                    p.SetFloat("kNear", s_.ContactRadius);
                    p.SetInt("uProbeGrid", s_.ProbeGrid);
                    p.SetInt("contactGrid", s_.ContactGrid);
                }
                p.SetInt("uGap", Gap()), p.SetInt("uBoxProbes", BoxProbes(m)), p.SetInt("uContact", contact ? 1 : 0);
                return p;
            };
            Run(split(0), Probes(m));
            mark(m, 3);
            const auto& join = split(1);
            for (int c = Cascades(m) - 1; c >= 0; --c) join.SetInt("uLevel", c), Run(join, Probes(m) * 4);
            mark(m, 4);
            Run(split(2), Probes(m));
            if (contact) {
                uint32_t none[32];
                for (int i = 0; i < 32; ++i) none[i] = i % 4 == 1 || i % 4 == 2 ? 1u : 0u;
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, todo_), glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(none), none);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, todo_), glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, todo_);
            }
            // From the probes' grid down to the texels': each level drawn from the one above, and looked at again where a
            // surface is near. What a level finds near is the next one's list: the CPU never learns how long it is.
            for (int s = std::max(Gap() / 2, 1); s >= 1; s /= 2) {
                const auto& draw = split(3);
                draw.SetInt("uStep", s), Run(draw, Cells(s));
                mark(m, 5);
                if (!contact) continue;
                glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
                split(4).SetInt("uStep", s), glDispatchComputeIndirect(static_cast<GLintptr>(std::countr_zero(static_cast<unsigned>(s)) * 16));
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
                mark(m, 6);
            }
            if (s_.Stress) Run(Use(kStressDirect, "ceiling light", -1, false, 0, true), count), mark(m, 7);
            else if (bright > 0.0f) Run(split(5), count), mark(m, 7);
        }
        mark(m, 0);
    }
    ++updates_;
    // The numbers need every texel back from the GPU: only where there is an exact answer to hold them against.
    if (!hasExact_) return;
    const bool         measured = updates_ > kSettled;
    std::vector<float> now(count);
    for (int m = 0; m < kMethods; ++m) {
        if (!on_[m] || ExtraGeometry(m)) continue;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, arrives_[m]);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(float)), now.data());
        double total = 0.0;
        for (size_t i = 0; i < count; ++i) {
            total += now[i];
            if (!measured || hidden_[i]) continue;  // (under the box: no light to find)
            const double e = (now[i] - wanted_[i]) / exact_[i];
            sum_[m][i] += e, square_[m][i] += e * e, wrong_[m] += e * e;
        }
        total_[m].push_back(total);
    }
    if (measured) ++measured_;
    if (!on_[kPatchesMethod]) return;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, kept_[kPatchesMethod]);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(float)), now.data());
    patchReads_ = 0.0;
    for (float v : now) patchReads_ += v / static_cast<double>(count);
}

std::vector<se::GpuMarks::Mean> Lab::Times() const {
    if (!s_.Timed) return marks_.Means();
    std::vector<se::GpuMarks::Mean> out;
    for (const auto& [name, ms] : timed_) out.push_back({name, ms / std::max(updates_, 1), updates_});
    return out;
}

Report Lab::Measure(int m) const {
    Report       r;
    const int    n = s_.N, count = Count();
    const double cache = static_cast<double>(CacheRays()) / count, cascade = 16.0 * static_cast<double>(m == kSplitCascades || m == kCascadesCache || m == kWorld ? Probes(m) : 0) / count;
    r.Over  = measured_;
    r.Reads = s_.Side * s_.Side;
    if (m == kRandomRays) r.Reads = kRandomSide * kRandomSide / 16.0;
    if (m == kCacheRays) r.Reads += cache;
    if (m == kSplitCascades) r.Reads = cascade * s_.ProbeGrid * s_.ProbeGrid;
    if (m == kCascadesCache) r.Reads = cascade + cache;
    if (m == kWorld) r.Reads = cascade + static_cast<double>(world_.batch * WorldProbes::kDirections) / count;
    if (m == kPatchesMethod) r.Reads = patchReads_;
    for (const auto& mean : Times())
        if (mean.Name.rfind(kNames[m], 0) == 0) r.Ms += mean.Ms;
    if (ExtraGeometry(m) || r.Over < 2 || !on_[m] || !hasExact_ || sum_[m].empty()) return r.Over = 0, r;
    std::vector<double> e(count);
    double              fixed = 0.0, moves = 0.0, steps = 0.0, energy = 0.0, whole = 0.0;
    for (int i = 0; i < count; ++i) {
        e[i] = sum_[m][i] / r.Over;
        fixed += e[i] * e[i], moves += std::max(square_[m][i] / r.Over - e[i] * e[i], 0.0);
        r.Worst = std::max(r.Worst, 100.0 * std::abs(e[i]));
        energy += wanted_[i] + e[i] * exact_[i], whole += wanted_[i];
    }
    int pairs = 0;
    for (int i = 0; i < Room(); ++i) {
        if (i % n + 1 < n) steps += (e[i + 1] - e[i]) * (e[i + 1] - e[i]), ++pairs;
        if ((i / n) % n + 1 < n) steps += (e[i + n] - e[i]) * (e[i + n] - e[i]), ++pairs;
    }
    r.Noise  = 100.0 * std::sqrt(moves / count);
    r.Error  = 100.0 * std::sqrt(wrong_[m] / count / r.Over);
    r.Fixed  = 100.0 * std::sqrt(fixed / count);
    r.Uneven = 100.0 * std::sqrt(steps / pairs);
    r.Energy = 100.0 * energy / whole;
    while (r.Settle < static_cast<int>(total_[m].size()) && std::abs(total_[m][r.Settle] / energy - 1.0) > 0.05) ++r.Settle;
    ++r.Settle;
    return r;
}

}  // namespace lab
