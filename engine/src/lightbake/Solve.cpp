#include "engine/lightbake/Solve.h"

#include <algorithm>
#include <cmath>

#include "engine/lightbake/Aside.h"
#include "spv/solve.h"
#include "Gpu.h"
#include "shaders/solve.h"

namespace se::bake {

static_assert(sizeof(LeastSquares::Numbers) == sizeof(gpu::Numbers) && sizeof(LeastSquares::Term) == sizeof(gpu::Term));

SolveReport Solve(LeastSquares& s, int passes, float enough, int rounds) {
    using Sums = std::array<double, 32>;
    SolveReport    report;
    const uint32_t unknowns = static_cast<uint32_t>(s.x.size()), rows = static_cast<uint32_t>(s.right.size());
    if (!unknowns || !rows) return report;
    gpu::Gpu card(false);

    // The other way round: the rows of each unknown.
    std::vector<uint32_t> useStart(unknowns + 1, 0);
    for (const auto& t : s.terms) ++useStart[t.unknown + 1];
    for (uint32_t i = 0; i < unknowns; ++i) useStart[i + 1] += useStart[i];
    std::vector<LeastSquares::Term> useTerms(s.terms.size());
    {
        std::vector<uint32_t> next(useStart.begin(), useStart.end() - 1);
        for (uint32_t row = 0; row < rows; ++row)
            for (uint32_t i = s.start[row]; i < s.start[row + 1]; ++i) useTerms[next[s.terms[i].unknown]++] = {row, s.terms[i].weight};
    }
    const uint32_t       parts = (unknowns + gpu::kPart - 1) / gpu::kPart;
    std::vector<uint32_t> held(s.held.begin(), s.held.end());
    const uint64_t       each = uint64_t{unknowns} * sizeof(gpu::Numbers);
    const auto           x = card.Make(s.x), sums = card.Make(parts * sizeof(gpu::Numbers)), scale = card.Make(sizeof(gpu::Numbers)), heldAt = card.Make(held);
    gpu::Squares         at{};
    at.rowStart = card.Make(s.start).address, at.rowTerms = card.Make(s.terms).address;
    at.useStart = card.Make(useStart).address, at.useTerms = card.Make(useTerms).address;
    // Only kKnown reads the right-hand side. Each later round overwrites all rows of y before use.
    at.right = card.Make(s.right).address;
    at.y = at.right;
    at.keep = card.Make(s.keep).address, at.inverse = card.Make(uint64_t{unknowns} * 4).address, at.held = heldAt.address;
    at.low = card.Make(s.low).address, at.high = card.Make(s.high).address;
    at.x = x.address, at.sums = sums.address, at.scale = scale.address;
    for (uint64_t* one : {&at.before, &at.known, &at.r, &at.p, &at.q}) *one = card.Make(each).address;
    const auto squares = card.Make(std::vector{at});
    const auto program = card.Load(solve_spv, sizeof(gpu::SolveStep));

    // In pieces short enough for the desktop not to notice.
    const auto run = [&](uint32_t what) {
        const uint32_t count = what == gpu::kRowsOfX || what == gpu::kRowsOfP ? rows : what == gpu::kSumPQ || what == gpu::kSumRR ? parts : unknowns;
        for (uint32_t first = 0; first < count; first += 1u << 20) {
            const gpu::SolveStep step{.squares = squares.address, .what = what, .first = first, .count = std::min(count - first, 1u << 20), .unknowns = unknowns};
            report.seconds += card.Run(program, &step, sizeof step, (step.count + 63) / 64);
        }
    };
    std::vector<LeastSquares::Numbers> read(parts);
    const auto                         sum = [&](uint32_t what) {
        run(what);
        card.Read(sums, read.data(), parts * sizeof(gpu::Numbers));
        Sums all{};
        for (const auto& one : read)
            for (int c = 0; c < 32; ++c) all[c] += one[c];
        return all;
    };
    const auto send = [&](const LeastSquares::Numbers& n) { card.Write(scale, n.data(), sizeof n); };

    run(gpu::kKnown);
    // Until few unknowns meet their bounds a round only has to find which ones do: a rough answer tells.
    constexpr double kRough = 30.0;
    Sums             least{}, start{};
    bool             rough = true;
    // The later half of the rounds lets none go: a few would come and go for ever, and what came last
    // would leave the rest unsettled.
    for (; report.rounds < rounds; ++report.rounds) {
        Aside::Work(report.rounds, rounds);
        run(gpu::kRemember), run(gpu::kRowsOfX), run(report.rounds < rounds / 2 ? gpu::kLetGo : gpu::kLeft), run(gpu::kStart);
        Sums rr = sum(gpu::kSumRR);
        if (!report.rounds) start = rr;
        const double to = double(enough) * (rough ? kRough : 1.0);
        for (int c = 0; c < 32; ++c) least[c] = start[c] * to * to;
        for (int pass = 0; pass < passes; ++pass, ++report.passes) {
            if (std::none_of(rr.begin(), rr.end(), [&, c = 0](double left) mutable { return left > least[c++]; })) break;
            run(gpu::kRowsOfP), run(gpu::kThroughP);
            const Sums            pq = sum(gpu::kSumPQ);
            LeastSquares::Numbers step{}, turn{};
            for (int c = 0; c < 32; ++c) step[c] = rr[c] > least[c] && pq[c] > 0.0 ? static_cast<float>(rr[c] / pq[c]) : 0.0f;
            send(step), run(gpu::kMove);
            const Sums next = sum(gpu::kSumRR);
            for (int c = 0; c < 32; ++c) turn[c] = step[c] != 0.0f ? static_cast<float>(next[c] / rr[c]) : 0.0f;
            send(turn), run(gpu::kTurn);
            rr = next;
        }
        const std::vector<uint32_t> was = held;
        run(gpu::kLimit);
        card.Read(heldAt, held.data(), held.size() * 4);
        size_t fresh = 0;
        for (size_t i = 0; i < held.size(); ++i) fresh += held[i] != was[i];
        if (!rough && !fresh) break;
        rough = rough && fresh > held.size() / 1000;
    }
    card.Read(x, s.x.data(), each);
    return report;
}

}  // namespace se::bake
