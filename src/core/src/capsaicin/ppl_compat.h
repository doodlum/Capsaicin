#pragma once

// MSVC's Parallel Patterns Library, or a serial stand-in for the parts Capsaicin uses when building
// with other toolchains (e.g. MinGW-w64 when cross-compiling from macOS).
#ifdef _MSC_VER
#include <ppl.h>
#else
#include <cstddef>

namespace concurrency
{
template<typename Index, typename Function>
void parallel_for(Index first, Index last, Index step, Function const &function)
{
    for (Index i = first; i < last; i += step)
    {
        function(i);
    }
}

template<typename Index, typename Function>
void parallel_for(Index first, Index last, Function const &function)
{
    parallel_for(first, last, Index(1), function);
}

template<typename Iterator, typename Value, typename RangeFunction, typename Combine>
Value parallel_reduce(Iterator first, Iterator last, Value const &identity, RangeFunction const &range_function,
    Combine const & /*combine*/)
{
    return range_function(first, last, identity);
}
} // namespace concurrency
#endif
