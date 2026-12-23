// Numbers between 0 and 1 for the paths of a run. Any stretch of 2^k of them is spread evenly in one
// and in two dimensions: the first two dimensions of Sobol's sequence, shuffled and scrambled by
// Owen's method with the hash of Laine and Karras (Burley 2020), the constants found by Vegdahl.
// Every run and every use inside a path has its own scrambling, so runs are independent.

uint Mix(uint v) {  // PCG
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (v >> 22u) ^ v;
}
uint Mix(uint a, uint b) {
    return Mix(a ^ Mix(b + 0x9e3779b9u));
}

// Owen's scrambling of a number whose bits are in reverse.
uint Scramble(uint v, uint seed) {
    v ^= v * 0x3d20adeau;
    v += seed;
    v *= (seed >> 16) | 1u;
    v ^= v * 0x05526c56u;
    v ^= v * 0x53a22864u;
    return v;
}

float ToUnit(uint v) {
    return float(v >> 8) * (1.0 / 16777216.0);
}

struct Run {
    uint key;   // of this run of paths
    uint path;  // its number in the run
};

float Number(Run run, uint use) {
    const uint key   = Mix(run.key, use);
    const uint index = bitfieldReverse(Scramble(bitfieldReverse(run.path), key));
    return ToUnit(bitfieldReverse(Scramble(index, Mix(key + 1u))));
}

vec2 Numbers(Run run, uint use) {
    const uint key   = Mix(run.key, use);
    const uint index = bitfieldReverse(Scramble(bitfieldReverse(run.path), key));
    uint       other = index;  // times Pascal's triangle modulo 2: the second dimension, bits in reverse
    other ^= (other & 0xaaaaaaaau) >> 1;
    other ^= (other & 0xccccccccu) >> 2;
    other ^= (other & 0xf0f0f0f0u) >> 4;
    other ^= (other & 0xff00ff00u) >> 8;
    other ^= other >> 16;
    return vec2(ToUnit(bitfieldReverse(Scramble(index, Mix(key + 1u)))), ToUnit(bitfieldReverse(Scramble(other, Mix(key + 2u)))));
}
