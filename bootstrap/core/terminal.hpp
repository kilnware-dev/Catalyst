#pragma once

#include "core/types.hpp"

namespace core {

    struct TerminalCapabilities {
        bool standard_error_is_terminal = false;
        usize standard_error_width = 0;
        bool color_disabled = false;
        bool terminal_is_dumb = false;
        bool supports_truecolor = false;
        bool supports_ansi256 = false;
        bool supports_hyperlinks = false;
    };

    TerminalCapabilities standard_error_terminal_capabilities();
    bool enable_standard_error_virtual_terminal_processing();

} // namespace core
