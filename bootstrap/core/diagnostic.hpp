#pragma once

#include "identifier.hpp"
#include "types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <iostream>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace core {
    // @GPT : why is this not a using inside it should be SourceFile::ID and there shouldnt be a tag, although im proud you made it inline. it should just be SourceFile as the tag
    using SourceFileId = identifier<struct SourceFileIdTag>;


    enum class ErrorCode {
        UnexpectedToken = 1,
        UnexpectedEOF,
        ExpectedToken,
        InvalidIntegerLiteral,
        UnregisteredExpression,
        SemanticError,
        UnsupportedFeature,
        AmbiguousSyntax,
    };
    // @GPT : this shold use std error_code and categories and stuff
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
        case ErrorCode::AmbiguousSyntax:
            return "CAT1008";
        }
        return "CAT1099";
    }
    // @GPT : oh it does but why do you have it twice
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
            case ErrorCode::AmbiguousSyntax:
                return "Ambiguous syntax";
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
        SourceFileId file{};
    };

    enum class SourceLabelStyle { primary, secondary, explanation, insertion };

    struct SourceLabel {
        SourceSpan span;
        std::string message;
        SourceLabelStyle style = SourceLabelStyle::secondary;
    };

    struct DiagnosticSuggestion {
        std::string message;
        SourceSpan insertion_point;
        std::string insertion;
        bool machine_applicable = true;
    };

    enum class DiagnosticFormat { rich, compact, plain, json };
    enum class SyntaxHighlightStyle { keyword, type_name, literal, identifier };
    enum class DiagnosticColorDepth { none, ansi16, ansi256, truecolor };

    struct SyntaxHighlight {
        SourceSpan span;
        SyntaxHighlightStyle style;
    };

    struct DiagnosticOptions {
        DiagnosticFormat format = DiagnosticFormat::rich;
        usize terminal_width = 0;
        // @GPT : if you got color depth none why do you need a bool
        bool color = false;
        DiagnosticColorDepth color_depth = DiagnosticColorDepth::none;
        bool hyperlinks = false;
        bool unicode = true;
        std::string_view failure_message;
    };

    class Error {
      public:
        Error(ErrorCode code, SourceSpan span, std::string message = {},
              SourceLabelStyle span_style = SourceLabelStyle::primary)
            : code_(make_error_code(code)), span_(span), message_(std::move(message)), span_style_(span_style) {
            if (!code_) {
                throw std::invalid_argument("Error requires a nonzero error code");
            }
        }
        const std::error_code& code() const noexcept { return code_; }
        SourceSpan span() const noexcept { return span_; }
        SourceLabelStyle span_style() const noexcept { return span_style_; }
        const std::string& message() const noexcept { return message_; }
        const std::vector<SourceLabel>& labels() const noexcept { return labels_; }
        const std::vector<std::string>& notes() const noexcept { return notes_; }
        const std::vector<std::string>& help() const noexcept { return help_; }
        const std::vector<DiagnosticSuggestion>& suggestions() const noexcept { return suggestions_; }

        Error& add_label(SourceSpan span, std::string message, SourceLabelStyle style = SourceLabelStyle::secondary) {
            labels_.push_back(SourceLabel{span, std::move(message), style});
            return *this;
        }

        Error& add_help(std::string message) {
            help_.push_back(std::move(message));
            return *this;
        }

        Error& add_note(std::string message) {
            notes_.push_back(std::move(message));
            return *this;
        }

        Error& add_suggestion(std::string message, SourceSpan insertion_point, std::string insertion) {
            suggestions_.push_back(DiagnosticSuggestion{std::move(message), insertion_point, std::move(insertion)});
            return *this;
        }

      private:
        // @GPT : what are these naming conventions with fucking suffix _ it should be prefix _ if anything everywhere
        std::error_code code_;
        SourceSpan span_;
        std::string message_;
        SourceLabelStyle span_style_;
        std::vector<SourceLabel> labels_;
        std::vector<std::string> notes_;
        std::vector<std::string> help_;
        std::vector<DiagnosticSuggestion> suggestions_;
    };

    struct Warning {
        SourceSpan span;
        std::string message;
    };
    struct Diagnostics {
        std::vector<Error> errors;
        std::vector<Warning> warnings;
        // @GPT : info is missing / timing should be here
        bool has_errors() const noexcept { return !errors.empty(); }
        bool has_warnings() const noexcept { return !warnings.empty(); }
        bool ok() const noexcept { return errors.empty(); }
    };
    // @GPT : you should render to a string. not to an output. always to a string intermediate so you could inspect it and shit.
    inline void render_diagnostics(std::string_view source, std::string_view filename, const Diagnostics& diagnostics,
                                   std::ostream& out, DiagnosticOptions options = {},
                                   std::span<const SyntaxHighlight> highlights = {}) {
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
                if (first >= 0xC2 && first <= 0xDF && index + 1 < text.size()) {
                    codepoint = first & 0x1F;
                    length = 2;
                } else if (first >= 0xE0 && first <= 0xEF && index + 2 < text.size()) {
                    codepoint = first & 0x0F;
                    length = 3;
                } else if (first >= 0xF0 && first <= 0xF4 && index + 3 < text.size()) {
                    codepoint = first & 0x07;
                    length = 4;
                } else if (first >= 0x80) {
                    codepoint = 0xFFFD;
                    length = 1;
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
                if ((length == 3 && codepoint < 0x800) || (length == 4 && codepoint < 0x10000) ||
                    (codepoint >= 0xD800 && codepoint <= 0xDFFF) || codepoint > 0x10FFFF) {
                    valid = false;
                }
                if (!valid) {
                    codepoint = 0xFFFD;
                    length = 1;
                }
                visitor(start, length, codepoint);
                index += length;
            }
        };
        // @GPT : please stop with the lambdas they are making me sick
        const auto safe_terminal_text = [&](std::string_view text) {
            std::string safe;
            for_each_codepoint(text, [&](usize start, usize length, u32 codepoint) {
                const bool invalid_utf8 =
                    codepoint == 0xFFFD && (length != 3 || static_cast<unsigned char>(text[start]) != 0xEF);
                if (invalid_utf8) {
                    safe += "�";
                } else if (codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F)) {
                    if (codepoint <= 0xFF) {
                        safe += std::format("\\x{:02X}", codepoint);
                    } else {
                        safe += std::format("\\u{:04X}", codepoint);
                    }
                } else if ((codepoint >= 0x202A && codepoint <= 0x202E) || (codepoint >= 0x2066 && codepoint <= 0x2069) ||
                           codepoint == 0x200E || codepoint == 0x200F) {
                    safe += std::format("\\u{:04X}", codepoint);
                } else {
                    safe.append(text.substr(start, length));
                }
            });
            return safe;
        };

        const auto is_combining = [](u32 codepoint) {
            // @GPT : ??????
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
                // @GPT : ????
                std::pair{0x1100u, 0x115Fu},   std::pair{0x2329u, 0x232Au},  std::pair{0x2E80u, 0xA4CFu},
                std::pair{0xAC00u, 0xD7A3u},   std::pair{0xF900u, 0xFAFFu},  std::pair{0xFE10u, 0xFE19u},
                std::pair{0xFE30u, 0xFE6Fu},   std::pair{0xFF00u, 0xFF60u},  std::pair{0xFFE0u, 0xFFE6u},
                std::pair{0x1F300u, 0x1FAFFu}, std::pair{0x20000u, 0x3FFFDu}};
            return std::any_of(ranges.begin(), ranges.end(),
                               [&](const auto& range) { return codepoint >= range.first && codepoint <= range.second; })
                       ? 2
                       : 1;
        };

        const auto expand_tabs = [&](std::string_view text, usize column = 0) {
            std::string result;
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

        const auto measure_width = [&](std::string_view text) {
            usize width = 0;
            for_each_codepoint(text, [&](usize, usize, u32 codepoint) { width += display_width(codepoint); });
            return width;
        };

        const auto repeat = [](std::string_view symbol, usize count) {
            std::string result;
            result.reserve(symbol.size() * count);
            for (usize index = 0; index < count; ++index) {
                result.append(symbol);
            }
            return result;
        };

        const auto ansi_color = [&](std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
            if (!options.color || options.color_depth == DiagnosticColorDepth::none) {
                return std::string{};
            }
            if (options.color_depth == DiagnosticColorDepth::truecolor) {
                return std::format("\x1b[38;2;{};{};{}m", red, green, blue);
            }
            if (options.color_depth == DiagnosticColorDepth::ansi256) {
                const auto channel = [](std::uint8_t value) { return static_cast<int>(std::lround(value * 5.0 / 255.0)); };
                const int index = 16 + 36 * channel(red) + 6 * channel(green) + channel(blue);
                return std::format("\x1b[38;5;{}m", index);
            }
            constexpr std::array<std::array<int, 3>, 16> palette{{
                // @GPT : ???
                {0, 0, 0},
                {128, 0, 0},
                {0, 128, 0},
                {128, 128, 0},
                {0, 0, 128},
                {128, 0, 128},
                {0, 128, 128},
                {192, 192, 192},
                {128, 128, 128},
                {255, 0, 0},
                {0, 255, 0},
                {255, 255, 0},
                {0, 0, 255},
                {255, 0, 255},
                {0, 255, 255},
                {255, 255, 255},
            }};
            usize best_index = 0;
            u32 best_distance = std::numeric_limits<u32>::max();
            for (usize index = 0; index < palette.size(); ++index) {
                const int red_delta = static_cast<int>(red) - palette[index][0];
                const int green_delta = static_cast<int>(green) - palette[index][1];
                const int blue_delta = static_cast<int>(blue) - palette[index][2];
                const u32 distance =
                    static_cast<u32>(red_delta * red_delta + green_delta * green_delta + blue_delta * blue_delta);
                if (distance < best_distance) {
                    best_distance = distance;
                    best_index = index;
                }
            }
            const int code = best_index < 8 ? 30 + static_cast<int>(best_index) : 90 + static_cast<int>(best_index - 8);
            return std::format("\x1b[{}m", code);
        };

        const auto paint = [&](std::string_view text, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
            const std::string ansi = ansi_color(red, green, blue);
            if (ansi.empty()) {
                return std::string(text);
            }
            return ansi + std::string(text) + "\x1b[0m";
        };

        const auto syntax_color = [](SyntaxHighlightStyle style) -> std::array<std::uint8_t, 3> {
            // @GPT : its not that simple. and add this back btw. but like return and fn are different yknow? one is purple one is blue
            switch (style) {
            case SyntaxHighlightStyle::keyword:
                // @GPT : more magic numbers that arent even formatted correctly
                return {197, 163, 232};
            case SyntaxHighlightStyle::type_name:
                return {118, 201, 196};
            case SyntaxHighlightStyle::literal:
                return {228, 203, 145};
            case SyntaxHighlightStyle::identifier:
                return {216, 220, 229};
            }
            return {216, 220, 229};
        };

        const auto line_for_offset = [&](usize offset) {
            usize line_index = 0;
            for (usize index = 1; index < lines.size(); ++index) {
                if (lines[index].start > offset) {
                    break;
                }
                line_index = index;
            }
            return line_index;
        };

        const auto source_column = [&](SourceSpan span) {
            const usize offset = std::min(span.offset, source.size());
            const usize line_index = line_for_offset(offset);
            const Line& line = lines[line_index];
            const usize byte_column = std::min(offset - line.start, line.end - line.start);
            usize column = 1;
            for_each_codepoint(source.substr(line.start, byte_column), [&](usize, usize, u32) { ++column; });
            return std::pair{line_index, column};
        };

        const auto file_uri = [&](std::string_view path) {
            constexpr std::string_view hex = "0123456789ABCDEF";
            const bool unc_path = path.starts_with("\\\\") || path.starts_with("//");
            std::string uri = unc_path ? "file:" : !path.empty() && path.front() == '/' ? "file://" : "file:///";
            for (const unsigned char character : path) {
                if (character == '\\') {
                    uri += '/';
                } else if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') || character == '/' || character == ':' ||
                           character == '-' || character == '_' || character == '.' || character == '~') {
                    uri += static_cast<char>(character);
                } else {
                    uri += '%';
                    uri += hex[character >> 4];
                    uri += hex[character & 0x0F];
                }
            }
            return uri;
        };
        const auto render_file_location = [&](usize line, usize column) {
            if (options.hyperlinks) {
                out << "\x1b]8;;" << file_uri(filename) << "\x1b\\";
            }
            out << safe_terminal_text(filename);
            if (options.hyperlinks) {
                out << "\x1b]8;;\x1b\\";
            }
            out << '(' << line << ',' << column << ')';
        };

        struct VisualUnit {
            std::string glyph;
            usize width;
            std::optional<std::array<std::uint8_t, 3>> color;
            usize source_offset;
        };

        const auto build_visual_line = [&](usize line_index) {
            const Line& line = lines[line_index];
            std::vector<VisualUnit> units;
            usize column = 0;
            for_each_codepoint(
                source.substr(line.start, line.end - line.start), [&](usize byte_offset, usize length, u32 codepoint) {
                    const usize absolute_offset = line.start + byte_offset;
                    std::optional<std::array<std::uint8_t, 3>> color;
                    for (const SyntaxHighlight& highlight : highlights) {
                        if (absolute_offset >= highlight.span.offset &&
                            absolute_offset < highlight.span.offset + highlight.span.length) {
                            color = syntax_color(highlight.style);
                            break;
                        }
                    }
                    if (codepoint == '\t') {
                        const usize spaces = 4 - (column % 4);
                        units.push_back(VisualUnit{std::string(spaces, ' '), spaces, std::nullopt, absolute_offset});
                        column += spaces;
                        return;
                    }
                    const std::string glyph = safe_terminal_text(source.substr(absolute_offset, length));
                    const usize width = measure_width(glyph);
                    if (width == 0 && !units.empty()) {
                        units.back().glyph += glyph;
                    } else {
                        units.push_back(VisualUnit{glyph, width, color, absolute_offset});
                        column += width;
                    }
                });
            return units;
        };

        const auto column_for_offset = [](const std::vector<VisualUnit>& units, usize offset) {
            usize column = 0;
            for (const VisualUnit& unit : units) {
                if (unit.source_offset >= offset) {
                    break;
                }
                column += unit.width;
            }
            return column;
        };

        const auto render_visual_line = [&](const std::vector<VisualUnit>& units, usize view_start, usize view_width) {
            const usize total_width =
                std::accumulate(units.begin(), units.end(), usize{0},
                                [](usize total, const VisualUnit& unit) { return total + unit.width; });
            const bool clipped_left = view_start != 0;
            const usize omission_width = options.unicode ? 1 : 3;
            const usize width_without_left_marker = view_width - static_cast<usize>(clipped_left) * omission_width;
            const bool clipped_right = view_start + width_without_left_marker < total_width;
            const usize content_start = view_start;
            const usize content_width = view_width - static_cast<usize>(clipped_left) * omission_width -
                                        static_cast<usize>(clipped_right) * omission_width;
            std::string rendered;
            if (clipped_left) {
                rendered += options.unicode ? "…" : "...";
            }
            usize column = 0;
            usize end = content_start + content_width;
            for (const VisualUnit& unit : units) {
                const usize unit_start = column;
                const usize unit_end = column + unit.width;
                column = unit_end;
                if (unit.width == 0 || unit_end <= content_start || unit_start >= end) {
                    continue;
                }
                if (unit_start < content_start || unit_end > end) {
                    continue;
                }
                rendered += paint(unit.glyph, 255, 255, 255);
            }
            if (clipped_right) {
                rendered += options.unicode ? "…" : "...";
            }
            return rendered;
        };

        const auto escape_json = [&](std::string_view input) {
            const std::string value = safe_terminal_text(input);
            std::string escaped;
            for (const char character : value) {
                switch (character) {
                case '"':
                    escaped += "\\\"";
                    break;
                case '\\':
                    escaped += "\\\\";
                    break;
                case '\b':
                    escaped += "\\b";
                    break;
                case '\f':
                    escaped += "\\f";
                    break;
                case '\n':
                    escaped += "\\n";
                    break;
                case '\r':
                    escaped += "\\r";
                    break;
                case '\t':
                    escaped += "\\t";
                    break;
                default:
                    if (static_cast<unsigned char>(character) < 0x20) {
                        escaped +=
                            std::format("\\u{:04x}", static_cast<unsigned int>(static_cast<unsigned char>(character)));
                    } else {
                        escaped += character;
                    }
                    break;
                }
            }
            return escaped;
        };

        if (options.format == DiagnosticFormat::json) {
            out << "{\"diagnostics\":[";
            bool first = true;
            const auto write_separator = [&]() {
                if (!first) {
                    out << ',';
                }
                first = false;
            };
            for (const Error& error : diagnostics.errors) {
                write_separator();
                const auto [line, column] = source_column(error.span());
                out << "{\"severity\":\"error\",\"code\":\"" << diagnostic_code(static_cast<ErrorCode>(error.code().value()))
                    << "\",\"message\":\"" << escape_json(error.message().empty() ? error.code().message() : error.message())
                    << "\",\"file\":\"" << escape_json(filename) << "\",\"line\":" << line + 1 << ",\"column\":" << column
                    << ",\"labels\":[";
                for (usize index = 0; index < error.labels().size(); ++index) {
                    if (index != 0) {
                        out << ',';
                    }
                    const SourceLabel& label = error.labels()[index];
                    const auto [label_line, label_column] = source_column(label.span);
                    out << "{\"message\":\"" << escape_json(label.message) << "\",\"line\":" << label_line + 1
                        << ",\"column\":" << label_column << ",\"length\":" << label.span.length << '}';
                }
                out << "],\"notes\":[";
                for (usize index = 0; index < error.notes().size(); ++index) {
                    if (index != 0) {
                        out << ',';
                    }
                    out << '"' << escape_json(error.notes()[index]) << '"';
                }
                out << "],\"help\":[";
                for (usize index = 0; index < error.help().size(); ++index) {
                    if (index != 0) {
                        out << ',';
                    }
                    out << '"' << escape_json(error.help()[index]) << '"';
                }
                out << "],\"suggestions\":[";
                for (usize index = 0; index < error.suggestions().size(); ++index) {
                    if (index != 0) {
                        out << ',';
                    }
                    const DiagnosticSuggestion& suggestion = error.suggestions()[index];
                    out << "{\"message\":\"" << escape_json(suggestion.message) << "\",\"insertion\":\""
                        << escape_json(suggestion.insertion) << "\",\"offset\":" << suggestion.insertion_point.offset
                        << ",\"machineApplicable\":" << (suggestion.machine_applicable ? "true" : "false") << '}';
                }
                out << "]}";
            }
            for (const Warning& warning : diagnostics.warnings) {
                write_separator();
                const auto [line, column] = source_column(warning.span);
                out << "{\"severity\":\"warning\",\"code\":\"CAT2000\",\"message\":\"" << escape_json(warning.message)
                    << "\",\"file\":\"" << escape_json(filename) << "\",\"line\":" << line + 1 << ",\"column\":" << column
                    << '}';
            }
            out << "],\"success\":" << (diagnostics.has_errors() || !options.failure_message.empty() ? "false" : "true");
            if (!options.failure_message.empty()) {
                out << ",\"error\":\"" << escape_json(options.failure_message) << '"';
            }
            out << "}\n";
            return;
        }

        struct RenderMark {
            SourceSpan span;
            SourceLabelStyle style;
            std::string message;
        };

        const auto render_frames = [&](const std::vector<RenderMark>& marks) {
            std::vector<bool> rendered(marks.size(), false);
            const usize line_number_width = std::to_string(lines.size()).size();
            const usize gutter_width = line_number_width + 4;
            const std::string_view vertical = options.unicode ? "│" : "|";
            const std::string_view boundary = options.unicode ? "─" : "-";
            const std::string_view top_end = options.unicode ? "╮" : "+";
            const std::string_view bottom_end = options.unicode ? "╯" : "+";
            out << repeat(boundary, gutter_width) << top_end << '\n';

            std::vector<std::pair<usize, usize>> contexts;
            for (const RenderMark& mark : marks) {
                const usize mark_line = line_for_offset(std::min(mark.span.offset, source.size()));
                contexts.emplace_back(mark_line > 2 ? mark_line - 2 : 0, std::min(lines.size() - 1, mark_line + 2));
            }
            std::sort(contexts.begin(), contexts.end());
            std::vector<std::pair<usize, usize>> merged_contexts;
            for (const auto& context : contexts) {
                if (merged_contexts.empty() || context.first > merged_contexts.back().second + 1) {
                    merged_contexts.push_back(context);
                } else {
                    merged_contexts.back().second = std::max(merged_contexts.back().second, context.second);
                }
            }

            const auto render_source_row = [&](usize line_index, usize focus_index) {
                const Line& line = lines[line_index];
                const std::vector<VisualUnit> units = build_visual_line(line_index);
                const usize total_width =
                    std::accumulate(units.begin(), units.end(), usize{0},
                                    [](usize total, const VisualUnit& unit) { return total + unit.width; });
                const usize prefix_width = line_number_width + 6;
                const usize view_width =
                    options.terminal_width == 0
                        ? std::max<usize>(total_width, 1)
                        : std::max<usize>(8,
                                          options.terminal_width > prefix_width ? options.terminal_width - prefix_width : 8);
                usize view_start = 0;
                if (total_width > view_width && focus_index < marks.size()) {
                    const usize offset = std::min(marks[focus_index].span.offset, source.size());
                    const usize target = column_for_offset(units, offset);
                    view_start = target > view_width / 3 ? target - view_width / 3 : 0;
                    view_start = std::min(view_start, total_width - view_width);
                    usize column = 0;
                    for (const VisualUnit& unit : units) {
                        if (view_start > column && view_start < column + unit.width) {
                            view_start = column;
                            break;
                        }
                        column += unit.width;
                    }
                }

                const usize omission_width = options.unicode ? 1 : 3;
                const bool clipped_left = view_start != 0;
                const usize content_width = view_width - static_cast<usize>(clipped_left) * omission_width;
                const bool clipped_right = view_start + content_width < total_width;
                const usize visible_content_width = content_width - static_cast<usize>(clipped_right) * omission_width;
                out << "  " << std::format("{:>{}}", line_index + 1, line_number_width) << "  " << vertical << ' '
                    << render_visual_line(units, view_start, view_width) << '\n';

                for (usize mark_index = 0; mark_index < marks.size(); ++mark_index) {
                    if (rendered[mark_index]) {
                        continue;
                    }
                    const RenderMark& mark = marks[mark_index];
                    const usize offset = std::min(mark.span.offset, source.size());
                    if (line_for_offset(offset) != line_index) {
                        continue;
                    }
                    const usize marker_column = column_for_offset(units, offset);
                    const usize source_end = std::min(offset + mark.span.length, source.size());
                    const usize marker_width =
                        mark.span.length == 0
                            ? 1
                            : std::max(std::accumulate(units.begin(), units.end(), usize{0},
                                                       [&](usize width, const VisualUnit& unit) {
                                                           return width + (unit.source_offset >= offset &&
                                                                                   unit.source_offset < source_end
                                                                               ? unit.width
                                                                               : 0);
                                                       }),
                                       usize{1});
                    const usize span_end_column = marker_column + marker_width;
                    const usize view_end = view_start + visible_content_width;
                    const usize visible_start = std::max(marker_column, view_start);
                    const usize visible_end = mark.span.length == 0
                                                  ? (marker_column <= view_end ? marker_column + 1 : marker_column)
                                                  : std::min(span_end_column, view_end);
                    if (visible_end <= visible_start) {
                        continue;
                    }

                    const usize marker_column_in_view =
                        static_cast<usize>(clipped_left) * omission_width + visible_start - view_start;
                    const usize visible_marker_width = visible_end - visible_start;
                    const std::string marker = mark.style == SourceLabelStyle::insertion
                                                   ? "^"
                                                   : repeat(options.unicode ? "‾" : "~", visible_marker_width);
                    out << "  " << std::string(line_number_width, ' ') << "  " << vertical << ' '
                        << std::string(marker_column_in_view, ' ');
                    if (mark.style == SourceLabelStyle::primary || mark.style == SourceLabelStyle::insertion) {
                        out << paint(marker, 232, 93, 85);
                    } else {
                        out << marker;
                    }
                    out << '\n';
                    if (!mark.message.empty()) {
                        const std::string connector = options.unicode ? "╰" + repeat("─", visible_marker_width) : "\\-";
                        out << "  " << std::string(line_number_width, ' ') << "  " << vertical << ' '
                            << std::string(marker_column_in_view, ' ') << connector << ' '
                            << safe_terminal_text(mark.message) << '\n';
                    }
                    rendered[mark_index] = true;
                }
            };

            usize previous_end = 0;
            bool first_context = true;
            for (const auto& [first_line, last_line] : merged_contexts) {
                if (!first_context && first_line > previous_end) {
                    out << "  " << std::string(line_number_width + 2, ' ') << vertical << ' '
                        << (options.unicode ? "…" : "...") << '\n';
                }
                for (usize line_index = first_line; line_index <= last_line; ++line_index) {
                    usize focus_index = marks.size();
                    for (usize mark_index = 0; mark_index < marks.size(); ++mark_index) {
                        if (!rendered[mark_index] &&
                            line_for_offset(std::min(marks[mark_index].span.offset, source.size())) == line_index) {
                            focus_index = mark_index;
                            break;
                        }
                    }
                    render_source_row(line_index, focus_index);
                }
                previous_end = last_line + 1;
                first_context = false;
            }
            for (usize mark_index = 0; mark_index < marks.size(); ++mark_index) {
                if (!rendered[mark_index]) {
                    render_source_row(line_for_offset(std::min(marks[mark_index].span.offset, source.size())), mark_index);
                }
            }
            out << repeat(boundary, gutter_width) << bottom_end << '\n';
        };
        const auto render_suggestion = [&](const DiagnosticSuggestion& suggestion) {
            const usize offset = std::min(suggestion.insertion_point.offset, source.size());
            const usize line_index = line_for_offset(offset);
            const Line& line = lines[line_index];
            const usize local_offset = std::min(offset - line.start, line.end - line.start);
            const std::string_view prefix = source.substr(line.start, local_offset);
            const std::string_view suffix = source.substr(line.start + local_offset, line.end - line.start - local_offset);
            const std::string visible_prefix = expand_tabs(prefix);
            const usize insertion_column = measure_width(visible_prefix);
            const std::string visible_insertion = expand_tabs(suggestion.insertion, insertion_column);
            const std::string visible_suffix = expand_tabs(suffix, insertion_column + measure_width(visible_insertion));
            const std::string_view add = options.unicode ? "+" : "+";
            const std::string_view remove = options.unicode ? "−" : "-";
            const std::string_view vertical = options.unicode ? "│" : "|";
            const std::string_view boundary = options.unicode ? "─" : "-";
            const usize number_width = std::to_string(line_index + 1).size();
            const usize frame_width = number_width + 4;
            out << "  " << (options.unicode ? "▶" : ">") << " help " << safe_terminal_text(suggestion.message) << '\n'
                << repeat(boundary, frame_width) << (options.unicode ? "╮" : "+") << '\n'
                << "  " << std::format("{:>{}}", line_index + 1, number_width) << "  " << vertical << ' ' << remove << ' '
                << expand_tabs(source.substr(line.start, line.end - line.start)) << '\n'
                << "  " << std::format("{:>{}}", line_index + 1, number_width) << "  " << vertical << ' ' << add << ' '
                << visible_prefix << visible_insertion << visible_suffix << '\n'
                << "  " << std::string(number_width, ' ') << "  " << vertical << "   " << std::string(insertion_column, ' ')
                << repeat(options.unicode ? "‾" : "~", std::max<usize>(measure_width(visible_insertion), usize{1})) << '\n'
                << repeat(boundary, frame_width) << (options.unicode ? "╯" : "+") << '\n';
            if (suggestion.machine_applicable) {
                out << "  " << (options.unicode ? "◆" : "*") << " Machine-applicable correction\n";
            }
        };

        bool first_diagnostic = true;
        const auto start_diagnostic = [&]() {
            if (!first_diagnostic) {
                const usize separator_width =
                    options.terminal_width == 0 ? 64 : std::clamp<usize>(options.terminal_width, 24, 120);
                out << repeat(options.unicode ? "─" : "-", separator_width) << "\n\n";
            }
            first_diagnostic = false;
        };

        const auto render_error = [&](const Error& error) {
            start_diagnostic();
            const auto [line_index, column] = source_column(error.span());
            render_file_location(line_index + 1, column);
            out << ": error " << diagnostic_code(static_cast<ErrorCode>(error.code().value())) << ": "
                << safe_terminal_text(error.message().empty() ? error.code().message() : error.message()) << "\n\n";
            if (options.format == DiagnosticFormat::compact) {
                return;
            }
            std::vector<RenderMark> marks;
            marks.push_back(RenderMark{error.span(), error.span_style(), {}});
            for (const SourceLabel& label : error.labels()) {
                marks.push_back(RenderMark{label.span, label.style, label.message});
            }
            render_frames(marks);
            const std::string_view bullet = options.unicode ? "▶" : ">";
            for (const std::string& note : error.notes()) {
                out << "  " << bullet << " note  " << safe_terminal_text(note) << '\n';
            }
            for (const std::string& help : error.help()) {
                out << "  " << bullet << " help  " << safe_terminal_text(help) << '\n';
            }
            for (const DiagnosticSuggestion& suggestion : error.suggestions()) {
                render_suggestion(suggestion);
            }
        };

        const auto render_warning = [&](const Warning& warning) {
            start_diagnostic();
            const auto [line_index, column] = source_column(warning.span);
            render_file_location(line_index + 1, column);
            out << ": warning CAT2000: " << safe_terminal_text(warning.message) << "\n\n";
            if (options.format == DiagnosticFormat::compact) {
                return;
            }
            const std::vector<RenderMark> marks{RenderMark{warning.span, SourceLabelStyle::primary, {}}};
            render_frames(marks);
        };

        for (const Error& error : diagnostics.errors) {
            render_error(error);
        }
        for (const Warning& warning : diagnostics.warnings) {
            render_warning(warning);
        }
        if (diagnostics.has_errors() && options.format != DiagnosticFormat::compact) {
            const std::string_view status = options.unicode ? "◆" : "*";
            const usize error_count = diagnostics.errors.size();
            out << "\n  " << status << " Compilation failed " << error_count << ' '
                << (error_count == 1 ? "error" : "errors") << '\n';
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
