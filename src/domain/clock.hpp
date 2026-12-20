#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace st::domain {

using SteadyTimePoint = std::chrono::steady_clock::time_point;
using Duration = std::chrono::steady_clock::duration;

class ITimer {
public:
    virtual ~ITimer() = default;
    virtual void cancel() noexcept = 0;
    [[nodiscard]] virtual bool is_active() const noexcept = 0;
};

class IClock {
public:
    virtual ~IClock() = default;
    [[nodiscard]] virtual SteadyTimePoint now() const noexcept = 0;
    virtual std::shared_ptr<ITimer> schedule_after(Duration delay, std::function<void()> callback) = 0;
};

class SystemClock final : public IClock {
public:
    SystemClock();
    ~SystemClock() override;

    SystemClock(const SystemClock&) = delete;
    SystemClock& operator=(const SystemClock&) = delete;

    [[nodiscard]] SteadyTimePoint now() const noexcept override;
    std::shared_ptr<ITimer> schedule_after(Duration delay, std::function<void()> callback) override;

private:
    struct Entry;
    struct EntryCompare;
    void scheduler_loop();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool stopping_{false};
    uint64_t nextId_{1};
    std::vector<std::shared_ptr<Entry>> heap_;
    std::thread worker_;
};

class FakeClock final : public IClock {
public:
    explicit FakeClock(SteadyTimePoint initial = SteadyTimePoint{}) noexcept;

    [[nodiscard]] SteadyTimePoint now() const noexcept override;
    std::shared_ptr<ITimer> schedule_after(Duration delay, std::function<void()> callback) override;

    void advance(Duration delta);
    void set_now(SteadyTimePoint tp);
    [[nodiscard]] std::size_t pending_timer_count() const noexcept;

private:
    struct Entry;
    mutable std::mutex mutex_;
    SteadyTimePoint now_;
    uint64_t nextId_{1};
    std::vector<std::shared_ptr<Entry>> entries_;

    void fire_due_locked(std::unique_lock<std::mutex>& lock);
};

}  // namespace st::domain
