#pragma once
/**
 * CallSites - which function asked for something, found from the call stack: the owner of a piece of memory.
 *
 * Here is cheap (the stack's addresses, about a microsecond). The names are looked up in the program's .pdb by a thread
 * of its own, from the first Name on; without a .pdb every owner is "(no .pdb)".
 */
#include <cstdint>
#include <string>

namespace se::perf {

class CallSites {
public:
    // The calling stack's number, the same for the same stack. 0: none.
    static uint32_t Here();
    // The first function of that stack that is not a wrapper (a buffer's, a texture's, the standard library's).
    // "(looked up)" until it is known; `wait`: for as long as that takes.
    static std::string Name(uint32_t site, bool wait = false);
};

}  // namespace se::perf
