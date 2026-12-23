// What solve.comp and Solve.cpp agree on, beside shared.h.
#ifndef SE_BAKE_SOLVE_H
#define SE_BAKE_SOLVE_H
#include "shared.h"

#ifdef __cplusplus
namespace se::bake::gpu {
#define SE_BAKE_POINTER(type, name) uint64_t name
#define SE_BAKE_ARRAY(name, type)
#else
#define SE_BAKE_POINTER(type, name) type name
#define SE_BAKE_ARRAY(name, type)                                               \
    layout(buffer_reference, scalar, buffer_reference_align = 4) buffer name { \
        type at[];                                                             \
    };
#endif

// The numbers of one unknown: they share the equations and are solved side by side.
struct Numbers {
    vec4 n[8];
};
struct Term {
    uint  at;
    float weight;
};
SE_BAKE_ARRAY(NumbersOf, Numbers)
SE_BAKE_ARRAY(Terms, Term)

struct Squares {
    SE_BAKE_POINTER(Uints, rowStart);
    SE_BAKE_POINTER(Terms, rowTerms);  // unknowns
    SE_BAKE_POINTER(Uints, useStart);
    SE_BAKE_POINTER(Terms, useTerms);  // the rows each unknown is in
    SE_BAKE_POINTER(NumbersOf, right);
    SE_BAKE_POINTER(NumbersOf, y);  // of each row
    SE_BAKE_POINTER(Floats, keep);
    SE_BAKE_POINTER(Floats, inverse);  // of the diagonal
    SE_BAKE_POINTER(Uints, held);
    SE_BAKE_POINTER(Vec3s, low);
    SE_BAKE_POINTER(Vec3s, high);
    SE_BAKE_POINTER(NumbersOf, x);
    SE_BAKE_POINTER(NumbersOf, before);
    SE_BAKE_POINTER(NumbersOf, known);
    SE_BAKE_POINTER(NumbersOf, r);
    SE_BAKE_POINTER(NumbersOf, p);
    SE_BAKE_POINTER(NumbersOf, q);
    SE_BAKE_POINTER(NumbersOf, sums);  // of kPart unknowns each
    SE_BAKE_POINTER(NumbersOf, scale);  // one: the step or the turn of each number
};

const uint kPart = 1024;

// The steps of the way there, one dispatch each.
const uint kRowsOfX = 0, kRowsOfP = 1, kKnown = 2, kThroughP = 3, kLeft = 4, kStart = 5, kMove = 6, kTurn = 7, kSumPQ = 8, kSumRR = 9, kRemember = 10, kLimit = 11, kLetGo = 12;

#ifndef __cplusplus
layout(buffer_reference, scalar, buffer_reference_align = 8) buffer SquaresAt {
    Squares all;
};
#endif

struct SolveStep {
    SE_BAKE_POINTER(SquaresAt, squares);
    uint what, first, count, unknowns;
};

#ifdef __cplusplus
}  // namespace se::bake::gpu
#endif
#undef SE_BAKE_POINTER
#undef SE_BAKE_ARRAY
#endif
