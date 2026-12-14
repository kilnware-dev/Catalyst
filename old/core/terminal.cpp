#include "core/terminal.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <io.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace core {
    namespace terminal_detail {

        bool standard_error_is_terminal() noexcept {
#if defined(_WIN32)
            return _isatty(_fileno(stderr)) != 0;
#else
            return isatty(STDERR_FILENO) != 0;
#endif
        }

        usize standard_error_width() noexcept {
#if defined(_WIN32)
            CONSOLE_SCREEN_BUFFER_INFO info{};
            if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &info)) {
                return static_cast<usize>(info.srWindow.Right - info.srWindow.Left + 1);
            }
#else
            winsize size{};
            if (ioctl(STDERR_FILENO, TIOCGWINSZ, &size) == 0) {
                return size.ws_col;
            }
#endif
            if (const char* columns = std::getenv("COLUMNS")) {
                const std::string_view value(columns);
                usize parsed = 0;
                const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (error == std::errc{} && end == value.data() + value.size() && parsed > 0 && parsed <= 10000) {
                    return parsed;
                }
            }
            return 0;
        }

    } // namespace terminal_detail

    TerminalCapabilities standard_error_terminal_capabilities() {
        TerminalCapabilities capabilities;
        capabilities.standard_error_is_terminal = terminal_detail::standard_error_is_terminal();
        capabilities.standard_error_width = terminal_detail::standard_error_width();

        const char* no_color = std::getenv("NO_COLOR");
        capabilities.color_disabled = no_color != nullptr;
        const char* term = std::getenv("TERM");
        capabilities.terminal_is_dumb = term != nullptr && std::string_view(term) == "dumb";
        const char* color_term = std::getenv("COLORTERM");
        const std::string_view color_term_value = color_term == nullptr ? std::string_view{} : std::string_view(color_term);
        capabilities.supports_truecolor = color_term_value == "truecolor" || color_term_value == "24bit";
        const std::string_view term_value = term == nullptr ? std::string_view{} : std::string_view(term);
        capabilities.supports_ansi256 = term_value.find("256color") != std::string_view::npos;
        capabilities.supports_hyperlinks = std::getenv("WT_SESSION") != nullptr || std::getenv("VTE_VERSION") != nullptr;
        return capabilities;
    }

    bool enable_standard_error_virtual_terminal_processing() {
#if defined(_WIN32)
        const HANDLE standard_error = GetStdHandle(STD_ERROR_HANDLE);
        DWORD mode = 0;
        return GetConsoleMode(standard_error, &mode) && SetConsoleMode(standard_error, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
        return true;
#endif
    }

} // namespace core
