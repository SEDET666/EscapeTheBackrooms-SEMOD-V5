#pragma once
#include <cstdint>
namespace semod {
// Game-thread caller probe. Updated at the OUTERMOST protected native call;
// a failed VM must never be treated as a successful partial result.
inline thread_local std::uint64_t gNativeCallFailureSequence = 0;
}
