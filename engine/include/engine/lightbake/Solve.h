#pragma once
// Least squares on the graphics card: every unknown is 32 numbers that share the same equations.
#include <array>
#include <cstdint>
#include <vector>

#include <glm.hpp>

namespace se::bake {

struct LeastSquares {
    using Numbers = std::array<float, 32>;
    struct Term {
        uint32_t unknown;
        float    weight;
    };
    // Row i says: the sum of its terms, start[i] to start[i + 1], should be right[i].
    std::vector<uint32_t> start{0};
    std::vector<Term>     terms;
    std::vector<Numbers>  right;
    // Unknown k should also stay where it starts, `keep[k]` strongly. A held one does not move. The
    // first three numbers may not go under `low` nor over `high`.
    std::vector<Numbers>   x;
    std::vector<float>     keep;
    std::vector<uint8_t>   held;
    std::vector<glm::vec3> low, high;
};

struct SolveReport {
    int    rounds = 0, passes = 0;
    double seconds = 0.0;  // on the card
};

// Moves `x` to the least sum of squares. A round ends when what is left has fallen to `enough` of what
// it was, or after `passes`; then the unknowns past their bounds are held at them and the rest goes on.
// Short rounds: a long one runs far past the bounds, and many are held where they should not be.
SolveReport Solve(LeastSquares& squares, int passes = 4, float enough = 1e-3f, int rounds = 24);

}  // namespace se::bake
