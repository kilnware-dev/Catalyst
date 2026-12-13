#include "core/scoped_timer.hpp"

namespace core {
    ScopedTimer::ScopedTimer(double& _elapsed_milliseconds) noexcept
        : _elapsed_milliseconds(&_elapsed_milliseconds), _start(std::chrono::steady_clock::now()) {}

    ScopedTimer::ScopedTimer(std::optional<double>& _elapsed_milliseconds) noexcept
        : _optional_elapsed_milliseconds(&_elapsed_milliseconds), _start(std::chrono::steady_clock::now()) {}

    ScopedTimer::~ScopedTimer() noexcept { stop(); }

    void ScopedTimer::stop() noexcept {
        if (_stopped) {
            return;
        }
        _stopped = true;
        const double elapsed_milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _start).count();
        if (_elapsed_milliseconds != nullptr) {
            *_elapsed_milliseconds = elapsed_milliseconds;
        } else if (_optional_elapsed_milliseconds != nullptr) {
            _optional_elapsed_milliseconds->emplace(elapsed_milliseconds);
        }
    }
} // namespace core
