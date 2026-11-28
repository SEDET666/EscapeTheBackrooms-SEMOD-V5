#pragma once

namespace semod {

struct FunctionEvent;

// Native module event entry points.
// The old module switchboard is preserved as an explicit layer instead of
// hiding it behind anonymous callback pointers.
class Modules final {
public:
    static void OnFunctionHook(FunctionEvent* event);
    static void OnPostFunctionHook(FunctionEvent* event);
};

} // namespace semod
