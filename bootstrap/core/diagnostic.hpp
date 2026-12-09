#pragma once

#include "types.hpp"

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace core {

    enum class ErrorCode {
        UnexpectedToken = 1,
        UnexpectedEOF,
        ExpectedToken,
        InvalidIntegerLiteral,
        UnregisteredExpression,
        SemanticError,
        UnsupportedFeature,
    };

    inline std::string_view diagnostic_code(ErrorCode code) noexcept {
        switch (code) {
        case ErrorCode::UnexpectedToken:
            return "CAT1001";
        case ErrorCode::UnexpectedEOF:
            return "CAT1002";
        case ErrorCode::ExpectedToken:
            return "CAT1003";
        case ErrorCode::InvalidIntegerLiteral:
            return "CAT1004";
        case ErrorCode::UnregisteredExpression:
            return "CAT1005";
        case ErrorCode::SemanticError:
            return "CAT1006";
        case ErrorCode::UnsupportedFeature:
            return "CAT1007";
        }
        return "CAT1099";
    }

    class ErrorCategory final : public std::error_category {
      public:
        const char* name() const noexcept override { return "catalyst"; }
        std::string message(int value) const override {
            switch (static_cast<ErrorCode>(value)) {
            case ErrorCode::UnexpectedToken:
                return "Unexpected token";
            case ErrorCode::UnexpectedEOF:
                return "Unexpected end of input";
            case ErrorCode::ExpectedToken:
                return "Expected token";
            case ErrorCode::InvalidIntegerLiteral:
                return "Invalid integer literal";
            case ErrorCode::UnregisteredExpression:
                return "Unregistered expression";
            case ErrorCode::SemanticError:
                return "Semantic error";
            case ErrorCode::UnsupportedFeature:
                return "Unsupported feature";
            }
            return "Unknown compiler error";
        }
    };

    inline const std::error_category& error_category() noexcept {
        static ErrorCategory category;
        return category;
    }

    inline std::error_code make_error_code(ErrorCode code) noexcept { return {static_cast<int>(code), error_category()}; }

    struct SourceSpan {
        usize offset{};
        usize length{};
    };

    class Error {
      public:
        Error(ErrorCode code, SourceSpan span, std::string message = {})
            : code_(make_error_code(code)), span_(span), message_(std::move(message)) {
            if (!code_) {
                throw std::invalid_argument("Error requires a nonzero error code");
            }
        }
        const std::error_code& code() const noexcept { return code_; }
        SourceSpan span() const noexcept { return span_; }
        const std::string& message() const noexcept { return message_; }

      private:
        std::error_code code_;
        SourceSpan span_;
        std::string message_;
    };

    struct Warning {
        SourceSpan span;
        std::string message;
    };
    struct Diagnostics {
        std::vector<Error> errors;
        std::vector<Warning> warnings;
        bool has_errors() const noexcept { return !errors.empty(); }
        bool has_warnings() const noexcept { return !warnings.empty(); }
        bool ok() const noexcept { return errors.empty(); }
    };

    inline void render_diagnostics(std::string_view source, std::string_view filename, const Diagnostics& diagnostics,
                                   std::ostream& out) {
        struct Line {
            usize start;
            usize end;
        };

        std::vector<Line> lines;
        for (usize start = 0;;) {
            const usize newline = source.find('\n', start);
            usize end = newline == std::string_view::npos ? source.size() : newline;
            if (end > start && source[end - 1] == '\r') {
                --end;
            }
            lines.push_back(Line{start, end});
            if (newline == std::string_view::npos) {
                break;
            }
            start = newline + 1;
        }

        const auto for_each_codepoint = [](std::string_view text, auto&& visitor) {
            for (usize index = 0; index < text.size();) {
                const usize start = index;
                const auto first = static_cast<unsigned char>(text[index]);
                u32 codepoint = first;
                usize length = 1;
                if ((first & 0xE0) == 0xC0 && index + 1 < text.size()) {
                    codepoint = first & 0x1F;
                    length = 2;
                } else if ((first & 0xF0) == 0xE0 && index + 2 < text.size()) {
                    codepoint = first & 0x0F;
                    length = 3;
                } else if ((first & 0xF8) == 0xF0 && index + 3 < text.size()) {
                    codepoint = first & 0x07;
                    length = 4;
                }
                bool valid = true;
                for (usize continuation = 1; continuation < length; ++continuation) {
                    const auto byte = static_cast<unsigned char>(text[index + continuation]);
                    if ((byte & 0xC0) != 0x80) {
                        valid = false;
                        break;
                    }
                    codepoint = (codepoint << 6) | (byte & 0x3F);
                }
                if (!valid) {
                    codepoint = first;
                    length = 1;
                }
                visitor(start, length, codepoint);
                index += length;
            }
        };

        const auto is_combining = [](u32 codepoint) {
            constexpr std::array ranges{
                std::pair{0x0300u, 0x036Fu}, std::pair{0x0483u, 0x0489u}, std::pair{0x0591u, 0x05BDu},
                std::pair{0x05BFu, 0x05BFu}, std::pair{0x05C1u, 0x05C2u}, std::pair{0x0610u, 0x061Au},
                std::pair{0x064Bu, 0x065Fu}, std::pair{0x0670u, 0x0670u}, std::pair{0x06D6u, 0x06EDu},
                std::pair{0x1AB0u, 0x1AFFu}, std::pair{0x1DC0u, 0x1DFFu}, std::pair{0x20D0u, 0x20FFu},
                std::pair{0xFE00u, 0xFE0Fu}, std::pair{0xFE20u, 0xFE2Fu}, std::pair{0xE0100u, 0xE01EFu}};
            return std::any_of(ranges.begin(), ranges.end(),
                               [&](const auto& range) { return codepoint >= range.first && codepoint <= range.second; });
        };

        const auto display_width = [&](u32 codepoint) -> usize {
            if (is_combining(codepoint)) {
                return 0;
            }
            constexpr std::array ranges{
                std::pair{0x1100u, 0x115Fu},   std::pair{0x2329u, 0x232Au},  std::pair{0x2E80u, 0xA4CFu},
                std::pair{0xAC00u, 0xD7A3u},   std::pair{0xF900u, 0xFAFFu},  std::pair{0xFE10u, 0xFE19u},
                std::pair{0xFE30u, 0xFE6Fu},   std::pair{0xFF00u, 0xFF60u},  std::pair{0xFFE0u, 0xFFE6u},
                std::pair{0x1F300u, 0x1FAFFu}, std::pair{0x20000u, 0x3FFFDu}};
            return std::any_of(ranges.begin(), ranges.end(),
                               [&](const auto& range) { return codepoint >= range.first && codepoint <= range.second; })
                       ? 2
                       : 1;
        };

        const auto expand_tabs = [&](std::string_view text) {
            std::string result;
            usize column = 0;
            for_each_codepoint(text, [&](usize start, usize length, u32 codepoint) {
                if (codepoint == '\t') {
                    const usize spaces = 4 - (column % 4);
                    result.append(spaces, ' ');
                    column += spaces;
                } else {
                    result.append(text.substr(start, length));
                    column += display_width(codepoint);
                }
            });
            return result;
        };

        auto render = [&](std::string_view label, std::string_view code, SourceSpan span, const std::string& message) {
            const usize offset = span.offset < source.size() ? span.offset : source.size();
            usize line_index = 0;
            for (usize index = 1; index < lines.size(); ++index) {
                if (lines[index].start > offset) {
                    break;
                }
                line_index = index;
            }
            const Line& current = lines[line_index];
            const usize byte_column = std::min(offset - current.start, current.end - current.start);
            const std::string_view line_prefix = source.substr(current.start, byte_column);
            usize column = 1;
            for_each_codepoint(line_prefix, [&](usize, usize, u32) { ++column; });
            usize marker_column = 0;
            for_each_codepoint(line_prefix, [&](usize, usize, u32 codepoint) {
                if (codepoint == '\t') {
                    marker_column += 4 - (marker_column % 4);
                } else {
                    marker_column += display_width(codepoint);
                }
            });
            const usize first_line = line_index > 2 ? line_index - 2 : 0;
            const usize last_line = std::min(lines.size() - 1, line_index + 2);
            const usize line_number_width = std::to_string(last_line + 1).size();
            out << filename << '(' << line_index + 1 << ',' << column << "): " << label << ' ' << code << ": "
                << (message.empty() ? "diagnostic" : message) << "\n\n";
            out << "  " << std::string(line_number_width, ' ') << " │\n";
            for (usize index = first_line; index <= last_line; ++index) {
                const Line& line = lines[index];
                const std::string_view text = source.substr(line.start, line.end - line.start);
                out << "  " << std::format("{:>{}}", index + 1, line_number_width) << " │ " << expand_tabs(text) << '\n';
                if (index == line_index) {
                    out << "  " << std::string(line_number_width, ' ') << " │ " << std::string(marker_column, ' ') << "^\n";
                }
            }
            out << "  " << std::string(line_number_width, ' ') << " │\n";
        };
        for (const auto& error : diagnostics.errors) {
            render("error", diagnostic_code(static_cast<ErrorCode>(error.code().value())), error.span(),
                   error.message().empty() ? error.code().message() : error.message());
        }
        for (const auto& warning : diagnostics.warnings) {
            render("warning", "CAT2000", warning.span, warning.message);
        }
    }

    inline void render_diagnostics(std::string_view source, const Diagnostics& diagnostics, std::ostream& out) {
        render_diagnostics(source, "<source>", diagnostics, out);
    }

    template <typename T>
    using Result = std::expected<T, Error>;

} // namespace core

namespace std {
    template <>
    struct is_error_code_enum<core::ErrorCode> : true_type {};
} // namespace std
