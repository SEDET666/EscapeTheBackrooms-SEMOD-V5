#pragma once
#include "AdmissionPolicy.h"

namespace semod::admission {
// Shared by the actual native detours and the offline call-flow harness.
// Evaluation failure must not enter the original login or leak an empty error.
template<class Evaluate,class Original,class Reject,class Finish,class HasError>
void DispatchPre(Evaluate evaluate,Original original,Reject reject,Finish finish,HasError hasError) {
    decltype(evaluate()) context;
    try { context=evaluate(); }
    catch (...) { reject(Decision::StateUnavailable); return; }
    if(context.decision!=Decision::Allow){finish(context,false);reject(context.decision);return;}
    original();
    if(hasError())finish(context,false);
}
template<class Evaluate,class Original,class Reject,class Finish,class HasError>
auto DispatchLogin(Evaluate evaluate,Original original,Reject reject,Finish finish,HasError hasError)->decltype(original()) {
    decltype(evaluate()) context;
    try { context=evaluate(); }
    catch (...) { reject(Decision::StateUnavailable); return nullptr; }
    if(context.decision!=Decision::Allow){finish(context,nullptr,false);reject(context.decision);return nullptr;}
    auto* result=original();
    finish(context,result,result&&!hasError());
    return result;
}
}
