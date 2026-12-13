#include "frontend/string_literal.hpp"

#include <string>

namespace frontend {
    namespace {

        void append_utf8(std::vector<u08>& bytes, u32 code_point) {
            if (code_point <= 0x7f) {
                bytes.push_back(static_cast<u08>(code_point));
            } else if (code_point <= 0x7ff) {
                bytes.push_back(static_cast<u08>(0xc0 | (code_point >> 6)));
                bytes.push_back(static_cast<u08>(0x80 | (code_point & 0x3f)));
            } else if (code_point <= 0xffff) {
                bytes.push_back(static_cast<u08>(0xe0 | (code_point >> 12)));
                bytes.push_back(static_cast<u08>(0x80 | ((code_point >> 6) & 0x3f)));
                bytes.push_back(static_cast<u08>(0x80 | (code_point & 0x3f)));
            } else {
                bytes.push_back(static_cast<u08>(0xf0 | (code_point >> 18)));
                bytes.push_back(static_cast<u08>(0x80 | ((code_point >> 12) & 0x3f)));
                bytes.push_back(static_cast<u08>(0x80 | ((code_point >> 6) & 0x3f)));
                bytes.push_back(static_cast<u08>(0x80 | (code_point & 0x3f)));
            }
        }

        std::optional<u32> hex_digit(char character) {
            if (character >= '0' && character <= '9') {
                return static_cast<u32>(character - '0');
            }
            if (character >= 'a' && character <= 'f') {
                return static_cast<u32>(character - 'a') + 10;
            }
            if (character >= 'A' && character <= 'F') {
                return static_cast<u32>(character - 'A') + 10;
            }
            return std::nullopt;
        }

    } // namespace

    std::optional<std::vector<u08>> decode_string_literal(std::string_view spelling) {
        const usize quote = spelling.find('"');
        if (quote == std::string_view::npos || spelling.size() <= quote + 1) {
            return std::nullopt;
        }
        std::vector<u08> bytes;
        const bool raw = quote > 0 && spelling[quote - 1] == 'R';
        if (raw) {
            const usize open = spelling.find('(', quote + 1);
            if (open == std::string_view::npos) {
                return std::nullopt;
            }
            const std::string_view delimiter = spelling.substr(quote + 1, open - quote - 1);
            const std::string closing = std::string(")") + std::string(delimiter) + '"';
            const usize close = spelling.rfind(closing);
            if (close == std::string_view::npos || close < open || close + closing.size() != spelling.size()) {
                return std::nullopt;
            }
            for (const unsigned char byte : spelling.substr(open + 1, close - open - 1)) {
                bytes.push_back(byte);
            }
        } else if (spelling.substr(quote, 3) == "\"\"\"") {
            usize begin = quote + 3;
            const usize end = spelling.size() >= 3 ? spelling.size() - 3 : begin;
            if (end < begin || spelling.substr(end) != "\"\"\"") {
                return std::nullopt;
            }
            if (begin < end && spelling[begin] == '\\' && begin + 1 < end && (spelling[begin + 1] == '\n' || spelling[begin + 1] == '\r')) {
                ++begin;
                const char first = spelling[begin++];
                if (first == '\r' && begin < end && spelling[begin] == '\n') {
                    ++begin;
                }
            }
            for (const unsigned char byte : spelling.substr(begin, end - begin)) {
                bytes.push_back(byte);
            }
        } else {
            if (spelling.back() != '"') {
                return std::nullopt;
            }
            const usize end = spelling.size() - 1;
            for (usize index = quote + 1; index < end; ++index) {
                unsigned char byte = static_cast<unsigned char>(spelling[index]);
                if (byte != '\\') {
                    bytes.push_back(byte);
                    continue;
                }
                if (++index >= end) {
                    return std::nullopt;
                }
                const char escaped = spelling[index];
                switch (escaped) {
                case '\'': bytes.push_back('\''); break;
                case '"': bytes.push_back('"'); break;
                case '?': bytes.push_back('?'); break;
                case '\\': bytes.push_back('\\'); break;
                case 'a': bytes.push_back('\a'); break;
                case 'b': bytes.push_back('\b'); break;
                case 'f': bytes.push_back('\f'); break;
                case 'n': bytes.push_back('\n'); break;
                case 'r': bytes.push_back('\r'); break;
                case 't': bytes.push_back('\t'); break;
                case 'v': bytes.push_back('\v'); break;
                case 'x': {
                    u32 value = 0;
                    bool found_digit = false;
                    while (index + 1 < end) {
                        const auto digit = hex_digit(spelling[index + 1]);
                        if (!digit) break;
                        found_digit = true;
                        value = (value * 16 + *digit) & 0xff;
                        ++index;
                    }
                    if (!found_digit) return std::nullopt;
                    bytes.push_back(static_cast<u08>(value));
                    break;
                }
                case 'u':
                case 'U': {
                    const usize digits = escaped == 'u' ? 4 : 8;
                    if (index + digits >= end) return std::nullopt;
                    u32 code_point = 0;
                    for (usize digit_index = 0; digit_index < digits; ++digit_index) {
                        const auto digit = hex_digit(spelling[++index]);
                        if (!digit) return std::nullopt;
                        code_point = code_point * 16 + *digit;
                    }
                    if (code_point > 0x10ffff || (code_point >= 0xd800 && code_point <= 0xdfff)) return std::nullopt;
                    append_utf8(bytes, code_point);
                    break;
                }
                default:
                    if (escaped < '0' || escaped > '7') return std::nullopt;
                    {
                        u32 value = static_cast<u32>(escaped - '0');
                        for (usize digit_index = 1; digit_index < 3 && index + 1 < end && spelling[index + 1] >= '0' &&
                                                               spelling[index + 1] <= '7'; ++digit_index) {
                            value = value * 8 + static_cast<u32>(spelling[++index] - '0');
                        }
                        bytes.push_back(static_cast<u08>(value & 0xff));
                    }
                    break;
                }
            }
        }
        bytes.push_back(0);
        return bytes;
    }

} // namespace frontend
