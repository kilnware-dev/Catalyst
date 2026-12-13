#pragma once

#include <chrono>
#include <optional>

namespace core {
    class ScopedTimer final {
      public:
        explicit ScopedTimer(double& _elapsed_milliseconds) noexcept;
        explicit ScopedTimer(std::optional<double>& _elapsed_milliseconds) noexcept;
        ScopedTimer(const ScopedTimer&) = delete;
        ScopedTimer& operator=(const ScopedTimer&) = delete;
        ScopedTimer(ScopedTimer&&) = delete;
        ScopedTimer& operator=(ScopedTimer&&) = delete;
        ~ScopedTimer() noexcept;

        void stop() noexcept;

      private:
        double* _elapsed_milliseconds = nullptr;
        std::optional<double>* _optional_elapsed_milliseconds = nullptr;
        std::chrono::steady_clock::time_point _start;
        bool _stopped = false;
    };
} // namespace core
