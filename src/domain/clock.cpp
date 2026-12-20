#include "domain/clock.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

namespace st::domain {

struct SystemClock::Entry final : public ITimer {
    uint64_t id{0};
    SteadyTimePoint deadline{};
    std::mutex cbMutex;
    std::function<void()> callback;
    std::atomic<bool> active{true};

    void cancel() noexcept override {
        if (!active.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        std::function<void()> dropped;
        {
            std::lock_guard lock(cbMutex);
            dropped = std::move(callback);
        }
        // Destroy dropped outside cbMutex to avoid deadlock if destructor touches timer/clock.
    }

    [[nodiscard]] bool is_active() const noexcept override {
        return active.load(std::memory_order_acquire);
    }

    std::function<void()> take_for_execution() {
        if (!active.exchange(false, std::memory_order_acq_rel)) {
            return {};
        }
        std::lock_guard lock(cbMutex);
        return std::move(callback);
    }
};

struct SystemClock::EntryCompare {
    bool operator()(const std::shared_ptr<Entry>& a, const std::shared_ptr<Entry>& b) const noexcept {
        if (a->deadline != b->deadline) {
            return a->deadline > b->deadline;  // min-heap by earliest deadline
        }
        return a->id > b->id;
    }
};

SystemClock::SystemClock() {
    worker_ = std::thread([this]() { scheduler_loop(); });
}

SystemClock::~SystemClock() {
    std::vector<std::shared_ptr<Entry>> cancelled;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        cancelled.swap(heap_);
    }
    cv_.notify_all();
    for (const auto& entry : cancelled) {
        if (entry) {
            entry->cancel();
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
}

SteadyTimePoint SystemClock::now() const noexcept {
    return std::chrono::steady_clock::now();
}

std::shared_ptr<ITimer> SystemClock::schedule_after(Duration delay, std::function<void()> callback) {
    auto entry = std::make_shared<Entry>();
    const auto clampedDelay = delay > Duration::zero() ? delay : Duration::zero();
    entry->deadline = std::chrono::steady_clock::now() + clampedDelay;
    entry->callback = std::move(callback);

    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            entry->active.store(false, std::memory_order_release);
            entry->callback = nullptr;
            return entry;
        }
        entry->id = nextId_++;
        heap_.push_back(entry);
        std::push_heap(heap_.begin(), heap_.end(), EntryCompare{});
    }
    cv_.notify_one();
    return entry;
}

void SystemClock::scheduler_loop() {
    std::unique_lock lock(mutex_);
    while (true) {
        // Prune cancelled entries from the top of the heap promptly.
        while (!heap_.empty() && (!heap_.front() || !heap_.front()->is_active())) {
            std::pop_heap(heap_.begin(), heap_.end(), EntryCompare{});
            heap_.pop_back();
        }

        if (stopping_) {
            break;
        }

        if (heap_.empty()) {
            cv_.wait(lock, [this]() { return stopping_ || !heap_.empty(); });
            continue;
        }

        const auto nextDeadline = heap_.front()->deadline;
        const auto nowTp = std::chrono::steady_clock::now();
        if (nextDeadline > nowTp) {
            const uint64_t prevTopId = heap_.front()->id;
            cv_.wait_until(lock, nextDeadline, [this, prevTopId]() {
                return stopping_ || heap_.empty() ||
                       !heap_.front() || !heap_.front()->is_active() ||
                       heap_.front()->id != prevTopId;
            });
            continue;
        }

        auto due = std::move(heap_.front());
        std::pop_heap(heap_.begin(), heap_.end(), EntryCompare{});
        heap_.pop_back();

        if (!due || !due->is_active()) {
            continue;
        }

        auto cb = due->take_for_execution();
        if (cb) {
            lock.unlock();
            cb();
            lock.lock();
        }
    }
}

struct FakeClock::Entry : public ITimer {
    uint64_t id{0};
    SteadyTimePoint deadline{};
    std::function<void()> callback;
    std::atomic<bool> active{true};

    void cancel() noexcept override { active.store(false, std::memory_order_release); }
    [[nodiscard]] bool is_active() const noexcept override { return active.load(std::memory_order_acquire); }
};

FakeClock::FakeClock(SteadyTimePoint initial) noexcept : now_(initial) {}

SteadyTimePoint FakeClock::now() const noexcept {
    std::lock_guard lock(mutex_);
    return now_;
}

std::shared_ptr<ITimer> FakeClock::schedule_after(Duration delay, std::function<void()> callback) {
    auto entry = std::make_shared<Entry>();
    std::unique_lock lock(mutex_);
    entry->id = nextId_++;
    entry->deadline = now_ + (delay > Duration::zero() ? delay : Duration::zero());
    entry->callback = std::move(callback);
    entry->active.store(true, std::memory_order_release);
    entries_.push_back(entry);
    if (delay <= Duration::zero()) {
        fire_due_locked(lock);
    }
    return entry;
}

void FakeClock::advance(Duration delta) {
    std::unique_lock lock(mutex_);
    if (delta > Duration::zero()) {
        now_ += delta;
    }
    fire_due_locked(lock);
}

void FakeClock::set_now(SteadyTimePoint tp) {
    std::unique_lock lock(mutex_);
    if (tp > now_) {
        now_ = tp;
    }
    fire_due_locked(lock);
}

std::size_t FakeClock::pending_timer_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t count = 0;
    for (const auto& e : entries_) {
        if (e && e->is_active()) {
            ++count;
        }
    }
    return count;
}

void FakeClock::fire_due_locked(std::unique_lock<std::mutex>& lock) {
    while (true) {
        std::shared_ptr<Entry> nextDue;
        for (const auto& e : entries_) {
            if (!e || !e->is_active() || e->deadline > now_) {
                continue;
            }
            if (!nextDue || e->deadline < nextDue->deadline ||
                (e->deadline == nextDue->deadline && e->id < nextDue->id)) {
                nextDue = e;
            }
        }
        if (!nextDue) {
            break;
        }
        nextDue->active.store(false, std::memory_order_release);
        auto cb = std::move(nextDue->callback);
        if (cb) {
            lock.unlock();
            cb();
            lock.lock();
        }
    }
    std::erase_if(entries_, [](const std::shared_ptr<Entry>& e) {
        return !e || !e->is_active();
    });
}

}  // namespace st::domain
