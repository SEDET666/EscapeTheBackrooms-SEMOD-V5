#pragma once

#include <cstdint>
#include <algorithm>
#include <atomic>
#include <memory>
#include <deque>
#include <string>
#include <unordered_map>

namespace semod {

// Value-only scheduling policy. All access is protected by queueMutex_ in
// GameThreadDispatcher; no UObject, sleep, or wait is involved.
class ScriptDispatchPolicy final {
public:
    static constexpr std::uint32_t MaximumRate = 100000;
    bool Configure(const std::string& owner, std::uint32_t rate) {
        if (owner.empty() || owner.size() > 128 || rate > MaximumRate) return false;
        const auto found = states_.find(owner);
        if (found != states_.end() && Cancelled(owner)) return false;
        if (found == states_.end() && active_ >= 1024) return false;
        if (found == states_.end()) {
            states_[owner] = {rate, 0, std::make_shared<std::atomic<bool>>(false)};
            ++active_;
        } else { found->second.rate = rate; found->second.nextNs = 0; }
        return true;
    }
    bool Registered(const std::string& owner) const {
        const auto it = states_.find(owner);
        return it != states_.end() && !it->second.closed->load(std::memory_order_acquire);
    }
    bool Cancelled(const std::string& owner) const {
        const auto it = states_.find(owner);
        return it != states_.end() && it->second.closed->load(std::memory_order_acquire);
    }
    std::shared_ptr<std::atomic<bool>> CancellationSignal(const std::string& owner) const {
        const auto it = states_.find(owner);
        return it == states_.end() ? nullptr : it->second.closed;
    }
    void Cancel(const std::string& owner) {
        if (owner.empty() || owner.size() > 128 || Cancelled(owner)) return;
        if (Registered(owner)) --active_;
        const auto it = states_.find(owner);
        if (it == states_.end()) states_[owner] = {0, 0, std::make_shared<std::atomic<bool>>(true)};
        else {
            it->second.closed->store(true, std::memory_order_release);
            it->second.rate = 0; it->second.nextNs = 0;
        }
        cancelled_.push_back(owner);
        while (cancelled_.size() > 4096) {
            states_.erase(cancelled_.front());
            cancelled_.pop_front();
        }
    }
    std::int64_t ReadyAt(const std::string& owner) const {
        const auto it = states_.find(owner);
        return it == states_.end() ? 0 : it->second.nextNs;
    }
    template<class Queue>
    auto FindReady(Queue& queue, std::int64_t nowNs) const {
        return std::find_if(queue.begin(), queue.end(), [&](const auto& item) {
            return ReadyAt(item->scriptOwner) <= nowNs;
        });
    }
    bool Reserve(const std::string& owner,std::int64_t nowNs,std::uint32_t units) {
        const auto it=states_.find(owner);
        if(it==states_.end() || it->second.closed->load(std::memory_order_acquire) || units<1 || units>512)return false;
        auto& state=it->second;if(state.rate==0)return true;
        const auto cost=(1000000000LL*units+state.rate-1)/state.rate;
        // A registered synchronous transaction may borrow at most one 60 Hz
        // frame of the SAME dispatch timeline. Ordinary IPC waits for this debt;
        // it cannot overwrite it, and there is no second rate or bypass switch.
        const auto start=std::max(nowNs,state.nextNs);
        if(start>nowNs+16666667LL || cost>nowNs+16666667LL-start)return false;
        state.nextNs=start+cost;return true;
    }
    void Acquire(const std::string& owner, std::int64_t nowNs, std::uint32_t units=1) {
        const auto it = states_.find(owner);
        if (it == states_.end() || it->second.closed->load(std::memory_order_acquire)) return;
        auto& state = it->second;
        // Pace actual executions; a pause/travel never accrues a burst of slots.
        state.nextNs = state.rate == 0 ? 0 :
            std::max(nowNs,state.nextNs) + (1000000000LL * std::max(1u,units) + state.rate - 1) / state.rate;
    }
    void Clear() { states_.clear(); cancelled_.clear(); active_ = 0; }
private:
    struct State { std::uint32_t rate; std::int64_t nextNs; std::shared_ptr<std::atomic<bool>> closed; };
    std::unordered_map<std::string, State> states_;
    std::deque<std::string> cancelled_;
    std::size_t active_ = 0;
};

} // namespace semod
