#pragma once

#include "domain/clock.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace st::domain {

// §10.3 Token bucket rate limiter (default 5 req/s, burst 8).
class TokenBucket {
public:
    TokenBucket(double ratePerSecond, double burstCapacity, SteadyTimePoint initialNow) noexcept
        : ratePerSecond_(ratePerSecond > 0.0 ? ratePerSecond : 1.0),
          burstCapacity_(burstCapacity >= 1.0 ? burstCapacity : 1.0),
          tokens_(burstCapacity_),
          lastRefill_(initialNow) {}

    [[nodiscard]] bool try_acquire(SteadyTimePoint now, double cost = 1.0) noexcept {
        refill(now);
        if (tokens_ + 1e-9 >= cost) {
            tokens_ = std::max(0.0, tokens_ - cost);
            return true;
        }
        return false;
    }

    [[nodiscard]] int retry_after_seconds(SteadyTimePoint now) noexcept {
        refill(now);
        if (tokens_ >= 1.0) {
            return 0;
        }
        const double deficit = 1.0 - tokens_;
        const int secs = static_cast<int>(std::ceil(deficit / ratePerSecond_));
        return std::max(1, secs);
    }

    void reconfigure(double ratePerSecond, double burstCapacity, SteadyTimePoint now) noexcept {
        refill(now);
        ratePerSecond_ = ratePerSecond > 0.0 ? ratePerSecond : 1.0;
        burstCapacity_ = burstCapacity >= 1.0 ? burstCapacity : 1.0;
        tokens_ = std::min(tokens_, burstCapacity_);
    }

    [[nodiscard]] double available_tokens(SteadyTimePoint now) noexcept {
        refill(now);
        return tokens_;
    }

private:
    void refill(SteadyTimePoint now) noexcept {
        if (now <= lastRefill_) {
            return;
        }
        const double elapsedSec = std::chrono::duration<double>(now - lastRefill_).count();
        tokens_ = std::min(burstCapacity_, tokens_ + elapsedSec * ratePerSecond_);
        lastRefill_ = now;
    }

    double ratePerSecond_;
    double burstCapacity_;
    double tokens_;
    SteadyTimePoint lastRefill_;
};

}  // namespace st::domain
