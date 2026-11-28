#pragma once

namespace semod::script_vm {
// The switch callback publishes the physical hook flag only after success.
// Keep a hook already held by Debug/AntiLag; roll back only this transition.
template<class Switch>
bool Transition(bool enable, bool antiLag, bool internalBefore, bool localBefore,
                Switch change) noexcept {
    if (enable) {
        if (!internalBefore && !change(true, true, false)) return false;
        if (!localBefore && !change(false, true, false)) {
            if (!internalBefore) change(true, false, true);
            return false;
        }
    } else {
        if (internalBefore && !change(true, false, false)) return false;
        if (!antiLag && localBefore && !change(false, false, false)) {
            if (internalBefore) change(true, true, true);
            return false;
        }
    }
    return true;
}
inline bool FrameAlreadyObserved(const void* frame, const void* local, const void* internal,
                                 bool pendingEvent, bool sameFunction) noexcept {
    return (frame && (frame == local || frame == internal)) || (pendingEvent && sameFunction);
}
} // namespace semod::script_vm
