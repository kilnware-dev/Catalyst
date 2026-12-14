#include "core/diagnostic.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <iomanip>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core {
    namespace {
        using RgbColor = std::array<std::uint8_t, 3>;
        using CodepointRange = std::pair<u32, u32>;

        // Hand-maintained subsets from Unicode 17.0 UnicodeData.txt (Mn/Me) and EastAsianWidth.txt (W/F).
        // Ambiguous-width characters default to one column; grapheme and emoji sequences depend on terminal behavior.
        inline constexpr std::array<CodepointRange, 15> combining_codepoint_ranges{{
            {0x0300u, 0x036Fu},
            {0x0483u, 0x0489u},
            {0x0591u, 0x05BDu},
            {0x05BFu, 0x05BFu},
            {0x05C1u, 0x05C2u},
            {0x0610u, 0x061Au},
            {0x064Bu, 0x065Fu},
            {0x0670u, 0x0670u},
            {0x06D6u, 0x06EDu},
            {0x1AB0u, 0x1AFFu},
            {0x1DC0u, 0x1DFFu},
            {0x20D0u, 0x20FFu},
            {0xFE00u, 0xFE0Fu},
            {0xFE20u, 0xFE2Fu},
            {0xE0100u, 0xE01EFu},
        }};

        inline constexpr std::array<CodepointRange, 11> wide_codepoint_ranges{{
            {0x1100u, 0x115Fu},
            {0x2329u, 0x232Au},
            {0x2E80u, 0xA4CFu},
            {0xAC00u, 0xD7A3u},
            {0xF900u, 0xFAFFu},
            {0xFE10u, 0xFE19u},
            {0xFE30u, 0xFE6Fu},
            {0xFF00u, 0xFF60u},
            {0xFFE0u, 0xFFE6u},
            {0x1F300u, 0x1FAFFu},
            {0x20000u, 0x3FFFDu},
        }};

        inline constexpr RgbColor keyword_color{197, 163, 232};
        inline constexpr RgbColor function_keyword_color{86, 156, 214};
        inline constexpr RgbColor type_name_color{118, 201, 196};
        inline constexpr RgbColor literal_color{228, 203, 145};
        inline constexpr RgbColor identifier_color{216, 220, 229};

        inline constexpr std::array<std::array<int, 3>, 16> ansi16_rgb_palette{{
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

        struct Codepoint {
            u32 value;
            usize length;
            bool valid;
        };

        Codepoint decode_codepoint(std::string_view text, usize offset) {
            const auto first = static_cast<unsigned char>(text[offset]);
            if (first < 0x80) {
                return Codepoint{first, 1, true};
            }

            usize length = 0;
            u32 value = 0;
            if (first >= 0xC2 && first <= 0xDF) {
                length = 2;
                value = first & 0x1F;
            } else if (first >= 0xE0 && first <= 0xEF) {
                length = 3;
                value = first & 0x0F;
            } else if (first >= 0xF0 && first <= 0xF4) {
                length = 4;
                value = first & 0x07;
            } else {
                return Codepoint{0xFFFD, 1, false};
            }
            if (offset + length > text.size()) {
                return Codepoint{0xFFFD, 1, false};
            }
            for (usize continuation = 1; continuation < length; ++continuation) {
                const auto byte = static_cast<unsigned char>(text[offset + continuation]);
                if ((byte & 0xC0) != 0x80) {
                    return Codepoint{0xFFFD, 1, false};
                }
                value = (value << 6) | (byte & 0x3F);
            }
            if ((length == 2 && value < 0x80) || (length == 3 && value < 0x800) || (length == 4 && value < 0x10000) ||
                (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF) {
                return Codepoint{0xFFFD, 1, false};
            }
            return Codepoint{value, length, true};
        }

        template <usize Count>
        bool contains_codepoint(const std::array<CodepointRange, Count>& ranges, u32 codepoint) {
            for (const CodepointRange range : ranges) {
                if (codepoint >= range.first && codepoint <= range.second) {
                    return true;
                }
            }
            return false;
        }

        usize display_width(u32 codepoint) {
            if (contains_codepoint(combining_codepoint_ranges, codepoint)) {
                return 0;
            }
            return contains_codepoint(wide_codepoint_ranges, codepoint) ? 2 : 1;
        }

        RgbColor syntax_color(SyntaxHighlightStyle style) {
            switch (style) {
            case SyntaxHighlightStyle::keyword:
            case SyntaxHighlightStyle::return_keyword:
                return keyword_color;
            case SyntaxHighlightStyle::function_keyword:
                return function_keyword_color;
            case SyntaxHighlightStyle::type_name:
                return type_name_color;
            case SyntaxHighlightStyle::literal:
                return literal_color;
            case SyntaxHighlightStyle::identifier:
                return identifier_color;
            }
            return identifier_color;
        }

        int quantize_color_channel(std::uint8_t value) { return static_cast<int>(std::lround(value * 5.0 / 255.0)); }

        std::string safe_terminal_text(std::string_view text) {
            std::string safe;
            for (usize index = 0; index < text.size();) {
                const Codepoint codepoint = decode_codepoint(text, index);
                if (!codepoint.valid) {
                    safe += "�";
                } else if (codepoint.value < 0x20 || (codepoint.value >= 0x7F && codepoint.value <= 0x9F)) {
                    if (codepoint.value <= 0xFF) {
                        safe += std::format("\\x{:02X}", codepoint.value);
                    } else {
                        safe += std::format("\\u{:04X}", codepoint.value);
                    }
                } else if ((codepoint.value >= 0x202A && codepoint.value <= 0x202E) || (codepoint.value >= 0x2066 && codepoint.value <= 0x2069) ||
                           codepoint.value == 0x200E || codepoint.value == 0x200F) {
                    safe += std::format("\\u{:04X}", codepoint.value);
                } else {
                    safe.append(text.substr(index, codepoint.length));
                }
                index += codepoint.length;
            }
            return safe;
        }

        std::string json_string(std::string_view value) {
            const std::string safe = safe_terminal_text(value);
            std::string escaped{"\""};
            for (const char character : safe) {
                switch (character) {
                case '"':
                    escaped += "\\\"";
                    break;
                case '\\':
                    escaped += "\\\\";
                    break;
                default:
                    escaped += character;
                    break;
                }
            }
            escaped += '"';
            return escaped;
        }

        std::pair<usize, usize> source_position(std::string_view source, SourceSpan span) {
            const usize offset = std::min(span.offset, source.size());
            usize line = 1;
            usize column = 1;
            for (usize index = 0; index < offset;) {
                const auto byte = static_cast<unsigned char>(source[index]);
                if (byte == '\n') {
                    ++line;
                    column = 1;
                    ++index;
                } else if (byte == '\r' && index + 1 < source.size() && source[index + 1] == '\n') {
                    ++index;
                } else {
                    if ((byte & 0xC0) != 0x80) {
                        ++column;
                    }
                    ++index;
                }
            }
            return {line, column};
        }

        class DiagnosticJsonDocument {
          public:
            DiagnosticJsonDocument(std::span<const DiagnosticSource> sources, const Diagnostics& diagnostics, std::string_view failure_message)
                : sources(sources.begin(), sources.end()), diagnostics(diagnostics), failure_message(failure_message) {
                if (this->sources.empty()) {
                    this->sources.push_back(DiagnosticSource{{}, {}, ""});
                }
            }

            std::string render() const {
                std::vector<Entry> entries;
                for (usize source_index = 0; source_index < sources.size(); ++source_index) {
                    for (const Error& error : diagnostics.errors) {
                        if (primary_source_index(error.span()) == source_index) {
                            entries.push_back(Entry{&error, nullptr, nullptr, source_index});
                        }
                    }
                    for (const Warning& warning : diagnostics.warnings) {
                        if (primary_source_index(warning.span) == source_index) {
                            entries.push_back(Entry{nullptr, &warning, nullptr, source_index});
                        }
                    }
                    for (const Information& information : diagnostics.information) {
                        if (primary_source_index(information.span) == source_index) {
                            entries.push_back(Entry{nullptr, nullptr, &information, source_index});
                        }
                    }
                }

                std::ostringstream output;
                output << "{\"diagnostics\":[";
                for (usize index = 0; index < entries.size(); ++index) {
                    if (index != 0) {
                        output << ',';
                    }
                    write_entry(output, entries[index]);
                }
                output << "],\"success\":" << (diagnostics.has_errors() || !failure_message.empty() ? "false" : "true");
                if (!failure_message.empty()) {
                    output << ",\"error\":" << json_string(failure_message);
                }
                output << "}\n";
                return output.str();
            }

          private:
            struct Entry {
                const Error* error;
                const Warning* warning;
                const Information* information;
                usize source_index;
            };

            std::optional<usize> find_source(identifier<frontend::SourceFile> id) const {
                if (!id) {
                    return std::nullopt;
                }
                for (usize index = 0; index < sources.size(); ++index) {
                    if (sources[index].id == id) {
                        return index;
                    }
                }
                return std::nullopt;
            }

            usize primary_source_index(SourceSpan span) const { return find_source(span.file).value_or(0); }

            void write_entry(std::ostream& output, const Entry& entry) const {
                const DiagnosticSource& primary_source = sources[entry.source_index];
                if (entry.error != nullptr) {
                    const Error& error = *entry.error;
                    const auto [line, column] = source_position(primary_source.contents, error.span());
                    output << "{\"severity\":\"error\",\"code\":" << json_string(diagnostic_code(static_cast<ErrorCode>(error.code().value())))
                           << ",\"message\":" << json_string(error.message().empty() ? error.code().message() : error.message())
                           << ",\"file\":" << json_string(primary_source.filename) << ",\"line\":" << line << ",\"column\":" << column
                           << ",\"labels\":[";
                    for (usize index = 0; index < error.labels().size(); ++index) {
                        if (index != 0) {
                            output << ',';
                        }
                        const SourceLabel& label = error.labels()[index];
                        // Label JSON has no file field; retain coordinates relative to the primary diagnostic source.
                        const auto [label_line, label_column] = source_position(primary_source.contents, label.span);
                        output << "{\"message\":" << json_string(label.message) << ",\"line\":" << label_line << ",\"column\":" << label_column
                               << ",\"length\":" << label.span.length << '}';
                    }
                    output << "],\"notes\":[";
                    for (usize index = 0; index < error.notes().size(); ++index) {
                        if (index != 0) {
                            output << ',';
                        }
                        output << json_string(error.notes()[index]);
                    }
                    output << "],\"help\":[";
                    for (usize index = 0; index < error.help().size(); ++index) {
                        if (index != 0) {
                            output << ',';
                        }
                        output << json_string(error.help()[index]);
                    }
                    output << "],\"suggestions\":[";
                    for (usize index = 0; index < error.suggestions().size(); ++index) {
                        if (index != 0) {
                            output << ',';
                        }
                        const DiagnosticSuggestion& suggestion = error.suggestions()[index];
                        output << "{\"message\":" << json_string(suggestion.message) << ",\"insertion\":" << json_string(suggestion.insertion)
                               << ",\"offset\":" << suggestion.insertion_point.offset
                               << ",\"machineApplicable\":" << (suggestion.machine_applicable ? "true" : "false") << '}';
                    }
                    output << "]}";
                    return;
                }
                if (entry.warning != nullptr) {
                    const Warning& warning = *entry.warning;
                    const auto [line, column] = source_position(primary_source.contents, warning.span);
                    output << "{\"severity\":\"warning\",\"code\":\"CAT2000\",\"message\":" << json_string(warning.message)
                           << ",\"file\":" << json_string(primary_source.filename) << ",\"line\":" << line << ",\"column\":" << column << '}';
                    return;
                }
                const Information& information = *entry.information;
                const auto [line, column] = source_position(primary_source.contents, information.span);
                output << "{\"severity\":\"info\",\"code\":\"CAT3000\",\"message\":" << json_string(information.message)
                       << ",\"file\":" << json_string(primary_source.filename) << ",\"line\":" << line << ",\"column\":" << column << '}';
            }

            std::vector<DiagnosticSource> sources;
            const Diagnostics& diagnostics;
            std::string_view failure_message;
        };

        struct Line {
            usize start;
            usize end;
        };

        struct VisualUnit {
            std::string glyph;
            usize width;
            std::optional<RgbColor> color;
            usize source_offset;
        };

        struct RenderMark {
            SourceSpan span;
            SourceLabelStyle style;
            std::string message;
        };

        class DiagnosticRenderer {
          public:
            DiagnosticRenderer(std::string_view source, std::string_view filename, const Diagnostics& diagnostics, DiagnosticOptions options,
                               std::span<const SyntaxHighlight> highlights)
                : source(source), filename(filename), diagnostics(diagnostics), options(options), highlights(highlights) {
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
            }

            std::string render() {
                for (const Error& error : diagnostics.errors) {
                    render_error(error);
                }
                for (const Warning& warning : diagnostics.warnings) {
                    render_warning(warning);
                }
                for (const Information& information : diagnostics.information) {
                    render_information(information);
                }
                if (diagnostics.has_errors() && options.format != DiagnosticFormat::compact) {
                    const std::string_view status = options.unicode ? "◆" : "*";
                    const usize error_count = diagnostics.errors.size();
                    output << "\n  " << status << " Compilation failed " << error_count << ' ' << (error_count == 1 ? "error" : "errors") << '\n';
                }
                return output.str();
            }

          private:
            std::string expand_tabs(std::string_view text, usize column = 0) const {
                std::string expanded;
                for (usize index = 0; index < text.size();) {
                    const Codepoint codepoint = decode_codepoint(text, index);
                    if (codepoint.value == '\t') {
                        const usize spaces = 4 - (column % 4);
                        expanded.append(spaces, ' ');
                        column += spaces;
                    } else {
                        expanded.append(text.substr(index, codepoint.length));
                        column += display_width(codepoint.value);
                    }
                    index += codepoint.length;
                }
                return expanded;
            }

            usize measure_width(std::string_view text) const {
                usize width = 0;
                for (usize index = 0; index < text.size();) {
                    const Codepoint codepoint = decode_codepoint(text, index);
                    width += display_width(codepoint.value);
                    index += codepoint.length;
                }
                return width;
            }

            static std::string repeat(std::string_view symbol, usize count) {
                std::string repeated;
                repeated.reserve(symbol.size() * count);
                for (usize index = 0; index < count; ++index) {
                    repeated.append(symbol);
                }
                return repeated;
            }

            std::string ansi_color(RgbColor color) const {
                if (options.color_depth == DiagnosticColorDepth::none) {
                    return {};
                }
                if (options.color_depth == DiagnosticColorDepth::truecolor) {
                    return std::format("\x1b[38;2;{};{};{}m", color[0], color[1], color[2]);
                }
                if (options.color_depth == DiagnosticColorDepth::ansi256) {
                    const int index =
                        16 + 36 * quantize_color_channel(color[0]) + 6 * quantize_color_channel(color[1]) + quantize_color_channel(color[2]);
                    return std::format("\x1b[38;5;{}m", index);
                }
                usize best_index = 0;
                u32 best_distance = std::numeric_limits<u32>::max();
                for (usize index = 0; index < ansi16_rgb_palette.size(); ++index) {
                    const int red_delta = static_cast<int>(color[0]) - ansi16_rgb_palette[index][0];
                    const int green_delta = static_cast<int>(color[1]) - ansi16_rgb_palette[index][1];
                    const int blue_delta = static_cast<int>(color[2]) - ansi16_rgb_palette[index][2];
                    const u32 distance = static_cast<u32>(red_delta * red_delta + green_delta * green_delta + blue_delta * blue_delta);
                    if (distance < best_distance) {
                        best_distance = distance;
                        best_index = index;
                    }
                }
                const int code = best_index < 8 ? 30 + static_cast<int>(best_index) : 90 + static_cast<int>(best_index - 8);
                return std::format("\x1b[{}m", code);
            }

            std::string paint(std::string_view text, RgbColor color) const {
                const std::string ansi = ansi_color(color);
                if (ansi.empty()) {
                    return std::string(text);
                }
                return ansi + std::string(text) + "\x1b[0m";
            }

            usize line_for_offset(usize offset) const {
                usize line_index = 0;
                for (usize index = 1; index < lines.size(); ++index) {
                    if (lines[index].start > offset) {
                        break;
                    }
                    line_index = index;
                }
                return line_index;
            }

            std::pair<usize, usize> source_column(SourceSpan span) const {
                const usize offset = std::min(span.offset, source.size());
                const usize line_index = line_for_offset(offset);
                const Line& line = lines[line_index];
                const usize byte_column = std::min(offset - line.start, line.end - line.start);
                usize column = 1;
                for (usize index = 0; index < byte_column;) {
                    const Codepoint codepoint = decode_codepoint(source.substr(line.start, byte_column), index);
                    ++column;
                    index += codepoint.length;
                }
                return {line_index, column};
            }

            std::string file_uri(std::string_view path) const {
                constexpr std::string_view hex = "0123456789ABCDEF";
                const bool unc_path = path.starts_with("\\\\") || path.starts_with("//");
                std::string uri = unc_path ? "file:" : !path.empty() && path.front() == '/' ? "file://" : "file:///";
                for (const unsigned char character : path) {
                    if (character == '\\') {
                        uri += '/';
                    } else if ((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                               (character >= '0' && character <= '9') || character == '/' || character == ':' || character == '-' ||
                               character == '_' || character == '.' || character == '~') {
                        uri += static_cast<char>(character);
                    } else {
                        uri += '%';
                        uri += hex[character >> 4];
                        uri += hex[character & 0x0F];
                    }
                }
                return uri;
            }

            void render_file_location(usize line, usize column) {
                if (options.hyperlinks) {
                    output << "\x1b]8;;" << file_uri(filename) << "\x1b\\";
                }
                output << safe_terminal_text(filename);
                if (options.hyperlinks) {
                    output << "\x1b]8;;\x1b\\";
                }
                output << '(' << line << ',' << column << ')';
            }

            std::vector<VisualUnit> build_visual_line(usize line_index) const {
                const Line& line = lines[line_index];
                std::vector<VisualUnit> units;
                usize column = 0;
                const std::string_view line_text = source.substr(line.start, line.end - line.start);
                for (usize index = 0; index < line_text.size();) {
                    const Codepoint codepoint = decode_codepoint(line_text, index);
                    const usize absolute_offset = line.start + index;
                    std::optional<RgbColor> color;
                    for (const SyntaxHighlight& highlight : highlights) {
                        if (absolute_offset >= highlight.span.offset && absolute_offset < highlight.span.offset + highlight.span.length) {
                            if (highlight.style == SyntaxHighlightStyle::function_keyword ||
                                highlight.style == SyntaxHighlightStyle::return_keyword) {
                                color = syntax_color(highlight.style);
                            }
                            break;
                        }
                    }
                    if (codepoint.value == '\t') {
                        const usize spaces = 4 - (column % 4);
                        units.push_back(VisualUnit{std::string(spaces, ' '), spaces, color, absolute_offset});
                        column += spaces;
                        index += codepoint.length;
                        continue;
                    }
                    const std::string glyph = safe_terminal_text(line_text.substr(index, codepoint.length));
                    const usize width = measure_width(glyph);
                    if (width == 0 && !units.empty()) {
                        units.back().glyph += glyph;
                    } else {
                        units.push_back(VisualUnit{glyph, width, color, absolute_offset});
                        column += width;
                    }
                    index += codepoint.length;
                }
                return units;
            }

            static usize column_for_offset(const std::vector<VisualUnit>& units, usize offset) {
                usize column = 0;
                for (const VisualUnit& unit : units) {
                    if (unit.source_offset >= offset) {
                        break;
                    }
                    column += unit.width;
                }
                return column;
            }

            std::string render_visual_line(const std::vector<VisualUnit>& units, usize view_start, usize view_width) const {
                usize total_width = 0;
                for (const VisualUnit& unit : units) {
                    total_width += unit.width;
                }
                const bool clipped_left = view_start != 0;
                const usize omission_width = options.unicode ? 1 : 3;
                const usize width_without_left_marker = view_width - static_cast<usize>(clipped_left) * omission_width;
                const bool clipped_right = view_start + width_without_left_marker < total_width;
                const usize content_start = view_start;
                const usize content_width =
                    view_width - static_cast<usize>(clipped_left) * omission_width - static_cast<usize>(clipped_right) * omission_width;
                std::string rendered;
                if (clipped_left) {
                    rendered += options.unicode ? "…" : "...";
                }
                usize column = 0;
                const usize end = content_start + content_width;
                for (const VisualUnit& unit : units) {
                    const usize unit_start = column;
                    const usize unit_end = column + unit.width;
                    column = unit_end;
                    if (unit.width == 0 || unit_end <= content_start || unit_start >= end || unit_start < content_start || unit_end > end) {
                        continue;
                    }
                    rendered += paint(unit.glyph, unit.color.value_or(RgbColor{255, 255, 255}));
                }
                if (clipped_right) {
                    rendered += options.unicode ? "…" : "...";
                }
                return rendered;
            }

            void render_source_row(const std::vector<RenderMark>& marks, std::vector<bool>& rendered, usize line_number_width,
                                   std::string_view vertical, usize line_index, usize focus_index) {
                const Line& line = lines[line_index];
                const std::vector<VisualUnit> units = build_visual_line(line_index);
                usize total_width = 0;
                for (const VisualUnit& unit : units) {
                    total_width += unit.width;
                }
                const usize prefix_width = line_number_width + 6;
                const usize view_width = options.terminal_width == 0
                                             ? std::max<usize>(total_width, 1)
                                             : std::max<usize>(8, options.terminal_width > prefix_width ? options.terminal_width - prefix_width : 8);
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
                output << "  " << std::format("{:>{}}", line_index + 1, line_number_width) << "  " << vertical << ' '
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
                    usize marker_width = 0;
                    if (mark.span.length != 0) {
                        for (const VisualUnit& unit : units) {
                            if (unit.source_offset >= offset && unit.source_offset < source_end) {
                                marker_width += unit.width;
                            }
                        }
                    }
                    marker_width = std::max(marker_width, usize{1});
                    const usize span_end_column = marker_column + marker_width;
                    const usize view_end = view_start + visible_content_width;
                    const usize visible_start = std::max(marker_column, view_start);
                    const usize visible_end =
                        mark.span.length == 0 ? (marker_column <= view_end ? marker_column + 1 : marker_column) : std::min(span_end_column, view_end);
                    if (visible_end <= visible_start) {
                        continue;
                    }

                    const usize marker_column_in_view = static_cast<usize>(clipped_left) * omission_width + visible_start - view_start;
                    const usize visible_marker_width = visible_end - visible_start;
                    const std::string marker =
                        mark.style == SourceLabelStyle::insertion ? "^" : repeat(options.unicode ? "‾" : "~", visible_marker_width);
                    output << "  " << std::string(line_number_width, ' ') << "  " << vertical << ' ' << std::string(marker_column_in_view, ' ');
                    if (mark.style == SourceLabelStyle::primary || mark.style == SourceLabelStyle::insertion) {
                        output << paint(marker, {232, 93, 85});
                    } else {
                        output << marker;
                    }
                    output << '\n';
                    if (!mark.message.empty()) {
                        const std::string connector = options.unicode ? "╰" + repeat("─", visible_marker_width) : "\\-";
                        output << "  " << std::string(line_number_width, ' ') << "  " << vertical << ' ' << std::string(marker_column_in_view, ' ')
                               << connector << ' ' << safe_terminal_text(mark.message) << '\n';
                    }
                    rendered[mark_index] = true;
                }
            }

            void render_frames(const std::vector<RenderMark>& marks) {
                std::vector<bool> rendered(marks.size(), false);
                const usize line_number_width = std::to_string(lines.size()).size();
                const usize gutter_width = line_number_width + 4;
                const std::string_view vertical = options.unicode ? "│" : "|";
                const std::string_view boundary = options.unicode ? "─" : "-";
                const std::string_view top_end = options.unicode ? "╮" : "+";
                const std::string_view bottom_end = options.unicode ? "╯" : "+";
                output << repeat(boundary, gutter_width) << top_end << '\n';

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

                usize previous_end = 0;
                bool first_context = true;
                for (const auto& [first_line, last_line] : merged_contexts) {
                    if (!first_context && first_line > previous_end) {
                        output << "  " << std::string(line_number_width + 2, ' ') << vertical << ' ' << (options.unicode ? "…" : "...") << '\n';
                    }
                    for (usize line_index = first_line; line_index <= last_line; ++line_index) {
                        usize focus_index = marks.size();
                        for (usize mark_index = 0; mark_index < marks.size(); ++mark_index) {
                            if (!rendered[mark_index] && line_for_offset(std::min(marks[mark_index].span.offset, source.size())) == line_index) {
                                focus_index = mark_index;
                                break;
                            }
                        }
                        render_source_row(marks, rendered, line_number_width, vertical, line_index, focus_index);
                    }
                    previous_end = last_line + 1;
                    first_context = false;
                }
                for (usize mark_index = 0; mark_index < marks.size(); ++mark_index) {
                    if (!rendered[mark_index]) {
                        render_source_row(marks, rendered, line_number_width, vertical,
                                          line_for_offset(std::min(marks[mark_index].span.offset, source.size())), mark_index);
                    }
                }
                output << repeat(boundary, gutter_width) << bottom_end << '\n';
            }

            void render_suggestion(const DiagnosticSuggestion& suggestion) {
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
                const std::string_view add = "+";
                const std::string_view remove = options.unicode ? "−" : "-";
                const std::string_view vertical = options.unicode ? "│" : "|";
                const std::string_view boundary = options.unicode ? "─" : "-";
                const usize number_width = std::to_string(line_index + 1).size();
                const usize frame_width = number_width + 4;
                output << "  " << (options.unicode ? "▶" : ">") << " help " << safe_terminal_text(suggestion.message) << '\n'
                       << repeat(boundary, frame_width) << (options.unicode ? "╮" : "+") << '\n'
                       << "  " << std::format("{:>{}}", line_index + 1, number_width) << "  " << vertical << ' ' << remove << ' '
                       << expand_tabs(source.substr(line.start, line.end - line.start)) << '\n'
                       << "  " << std::format("{:>{}}", line_index + 1, number_width) << "  " << vertical << ' ' << add << ' ' << visible_prefix
                       << visible_insertion << visible_suffix << '\n'
                       << "  " << std::string(number_width, ' ') << "  " << vertical << "   " << std::string(insertion_column, ' ')
                       << repeat(options.unicode ? "‾" : "~", std::max<usize>(measure_width(visible_insertion), usize{1})) << '\n'
                       << repeat(boundary, frame_width) << (options.unicode ? "╯" : "+") << '\n';
                if (suggestion.machine_applicable) {
                    output << "  " << (options.unicode ? "◆" : "*") << " Machine-applicable correction\n";
                }
            }

            void start_diagnostic() {
                if (!first_diagnostic) {
                    const usize separator_width = options.terminal_width == 0 ? 64 : std::clamp<usize>(options.terminal_width, 24, 120);
                    output << repeat(options.unicode ? "─" : "-", separator_width) << "\n\n";
                }
                first_diagnostic = false;
            }

            void render_error(const Error& error) {
                start_diagnostic();
                const auto [line_index, column] = source_column(error.span());
                render_file_location(line_index + 1, column);
                output << ": error " << diagnostic_code(static_cast<ErrorCode>(error.code().value())) << ": "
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
                    output << "  " << bullet << " note  " << safe_terminal_text(note) << '\n';
                }
                for (const std::string& help : error.help()) {
                    output << "  " << bullet << " help  " << safe_terminal_text(help) << '\n';
                }
                for (const DiagnosticSuggestion& suggestion : error.suggestions()) {
                    render_suggestion(suggestion);
                }
            }

            void render_warning(const Warning& warning) {
                start_diagnostic();
                const auto [line_index, column] = source_column(warning.span);
                render_file_location(line_index + 1, column);
                output << ": warning CAT2000: " << safe_terminal_text(warning.message) << "\n\n";
                if (options.format != DiagnosticFormat::compact) {
                    render_frames({RenderMark{warning.span, SourceLabelStyle::primary, {}}});
                }
            }

            void render_information(const Information& information) {
                start_diagnostic();
                const auto [line_index, column] = source_column(information.span);
                render_file_location(line_index + 1, column);
                output << ": info CAT3000: " << safe_terminal_text(information.message) << "\n\n";
                if (options.format != DiagnosticFormat::compact) {
                    render_frames({RenderMark{information.span, SourceLabelStyle::primary, {}}});
                }
            }

            std::string_view source;
            std::string_view filename;
            const Diagnostics& diagnostics;
            DiagnosticOptions options;
            std::span<const SyntaxHighlight> highlights;
            std::vector<Line> lines;
            std::ostringstream output;
            bool first_diagnostic = true;
        };
    } // namespace

    std::string render_diagnostics_json(std::span<const DiagnosticSource> sources, const Diagnostics& diagnostics, std::string_view failure_message) {
        return DiagnosticJsonDocument(sources, diagnostics, failure_message).render();
    }

    std::string render_diagnostics(std::string_view source, std::string_view filename, const Diagnostics& diagnostics, DiagnosticOptions options,
                                   std::span<const SyntaxHighlight> highlights) {
        if (options.format == DiagnosticFormat::json) {
            const std::array sources{DiagnosticSource{{}, source, std::string(filename)}};
            return render_diagnostics_json(sources, diagnostics, options.failure_message);
        }
        return DiagnosticRenderer(source, filename, diagnostics, options, highlights).render();
    }

    std::string render_diagnostics(std::string_view source, const Diagnostics& diagnostics, DiagnosticOptions options) {
        return render_diagnostics(source, "<source>", diagnostics, options);
    }
} // namespace core
