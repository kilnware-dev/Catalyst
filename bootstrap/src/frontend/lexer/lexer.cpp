#include "core/trie.hpp"
#include "frontend/lexer/lexer.hpp"
#include <algorithm>
#include <iterator>

#include <string>
#include <string_view>
#include <unordered_map>

namespace frontend {

    const std::unordered_map<std::string_view, Token::Kind> keyword_lookup = {
        {"abandon", Token::Kind::kw_abandon},
        {"alignas", Token::Kind::kw_alignas},
        {"#countof", Token::Kind::kw_countof},
        {"#alignof", Token::Kind::kw_alignof},
        {"auto", Token::Kind::kw_auto},
        {"bool", Token::Kind::kw_bool},
        {"break", Token::Kind::kw_break},
        {"case", Token::Kind::kw_case},
        {"catch", Token::Kind::kw_catch},
        {"char", Token::Kind::kw_char},
        {"class", Token::Kind::kw_class},
        {"const", Token::Kind::kw_const},
        {"concept", Token::Kind::kw_concept},
        {"continue", Token::Kind::kw_continue},
        {"decltype", Token::Kind::kw_decltype},
        {"default", Token::Kind::kw_default},
        {"delete", Token::Kind::kw_delete},
        {"discard", Token::Kind::kw_discard},
        {"do", Token::Kind::kw_do},
        {"else", Token::Kind::kw_else},
        {"enum", Token::Kind::kw_enum},
        {"export", Token::Kind::kw_export},
        {"extern", Token::Kind::kw_extern},
        {"f32", Token::Kind::kw_f32},
        {"f64", Token::Kind::kw_f64},
        {"false", Token::Kind::kw_false},
        {"float", Token::Kind::kw_float},
        {"fn", Token::Kind::kw_fn},
        {"for", Token::Kind::kw_for},
        {"friend", Token::Kind::kw_friend},
        {"goto", Token::Kind::kw_goto},
        {"i08", Token::Kind::kw_i08},
        {"i16", Token::Kind::kw_i16},
        {"i32", Token::Kind::kw_i32},
        {"i64", Token::Kind::kw_i64},
        {"i128", Token::Kind::kw_i128},
        {"if", Token::Kind::kw_if},
        {"implicit", Token::Kind::kw_implicit},
        {"include", Token::Kind::kw_include},
        {"import", Token::Kind::kw_import},
        {"mut", Token::Kind::kw_mut},
        {"module", Token::Kind::kw_module},
        {"namespace", Token::Kind::kw_namespace},
        {"new", Token::Kind::kw_new},
        {"noexcept", Token::Kind::kw_noexcept},
        {"nullptr", Token::Kind::kw_nullptr},
        {"operator", Token::Kind::kw_operator},
        {"private", Token::Kind::kw_private},
        {"protected", Token::Kind::kw_protected},
        {"public", Token::Kind::kw_public},
        {"ptrdiff", Token::Kind::kw_ptrdiff},
        {"requires", Token::Kind::kw_requires},
        {"return", Token::Kind::kw_return},
        {"raise", Token::Kind::kw_raise},
        {"yield", Token::Kind::kw_yield},
        {"#sizeof", Token::Kind::kw_sizeof},
        {"static", Token::Kind::kw_static},
        {"switch", Token::Kind::kw_switch},
        {"template", Token::Kind::kw_template},
        {"this", Token::Kind::kw_this},
        {"thread_local", Token::Kind::kw_thread_local},
        {"throw", Token::Kind::kw_throw},
        {"true", Token::Kind::kw_true},
        {"try", Token::Kind::kw_try},
        {"typeid", Token::Kind::kw_typeid},
        {"typename", Token::Kind::kw_typename},
        {"u08", Token::Kind::kw_u08},
        {"u16", Token::Kind::kw_u16},
        {"u32", Token::Kind::kw_u32},
        {"u64", Token::Kind::kw_u64},
        {"u128", Token::Kind::kw_u128},
        {"usize", Token::Kind::kw_usize},
        {"union", Token::Kind::kw_union},
        {"virtual", Token::Kind::kw_virtual},
        {"using", Token::Kind::kw_using},
        {"void", Token::Kind::kw_void},
        {"volatile", Token::Kind::kw_volatile},
        {"var", Token::Kind::kw_var},
        {"wchar", Token::Kind::kw_wchar},
        {"wwchar", Token::Kind::kw_wwchar},
        {"while", Token::Kind::kw_while},
    };

    constexpr Trie<Token::Kind> punctuator_lookup = {
        {"++", Token::Kind::punc_plusplus},
        {"--", Token::Kind::punc_minusminus},
        {"==", Token::Kind::punc_equalequal},
        {"!=", Token::Kind::punc_exclamationequal},
        {"<=", Token::Kind::punc_lchevron_equal},
        {">=", Token::Kind::punc_rchevron_equal},
        {"&&", Token::Kind::punc_ampersandampersand},
        {"||", Token::Kind::punc_pipepipe},
        {"+=", Token::Kind::punc_plusequal},
        {"-=", Token::Kind::punc_minusequal},
        {"*=", Token::Kind::punc_starequal},
        {"/=", Token::Kind::punc_slashequal},
        {"%=", Token::Kind::punc_percentequal},
        {"&=", Token::Kind::punc_ampersandequal},
        {"|=", Token::Kind::punc_pipeequal},
        {"^=", Token::Kind::punc_caretequal},
        {"<<", Token::Kind::punc_lchevron_lchevron},
        {">>", Token::Kind::punc_rchevron_rchevron},
        {"<<=", Token::Kind::punc_lchevron_lchevron_equal},
        {">>=", Token::Kind::punc_rchevron_rchevron_equal},
        {"<=>", Token::Kind::punc_spaceship},
        {"??", Token::Kind::punc_questionquestion},
        {".*", Token::Kind::punc_dotstar},
        {"@", Token::Kind::punc_at},
        {"$", Token::Kind::punc_dollar},
        {"->", Token::Kind::punc_arrow},
        {"->*", Token::Kind::punc_arrowstar},
        {"<-", Token::Kind::punc_left_arrow},
        {"::", Token::Kind::punc_coloncolon},
        {"...", Token::Kind::punc_ellipsis},
        {"+", Token::Kind::punc_plus},
        {"-", Token::Kind::punc_minus},
        {"*", Token::Kind::punc_star},
        {"/", Token::Kind::punc_slash},
        {"%", Token::Kind::punc_percent},
        {"&", Token::Kind::punc_ampersand},
        {"|", Token::Kind::punc_pipe},
        {"^", Token::Kind::punc_caret},
        {"~", Token::Kind::punc_tilde},
        {"!", Token::Kind::punc_exclamation},
        {"<", Token::Kind::punc_lchevron},
        {">", Token::Kind::punc_rchevron},
        {"=", Token::Kind::punc_equal},
        {".", Token::Kind::punc_dot},
        {",", Token::Kind::punc_comma},
        {";", Token::Kind::punc_semicolon},
        {":", Token::Kind::punc_colon},
        {"?", Token::Kind::punc_question},
        {"[", Token::Kind::punc_lbracket},
        {"]", Token::Kind::punc_rbracket},
        {"{", Token::Kind::punc_lbrace},
        {"}", Token::Kind::punc_rbrace},
        {"(", Token::Kind::punc_lparen},
        {")", Token::Kind::punc_rparen},
    };

    class Lexer {
      public:
        explicit Lexer(std::string_view source, IdentifierTable& interner, std::vector<Token>* comments, usize start = 0) : source(source), position(start), interner(interner), comments(comments) {}
        Token next_token();

      private:
        std::string_view source;
        usize position;
        IdentifierTable& interner;
        std::vector<Token>* comments;
        void comment(usize start) {
            if (comments) comments->push_back(Token{.offset = start, .length = position - start});
        }
        char peek() const;
        char advance();
        bool is_at_end() const;
        void skip_whitespace();

        Token lex_identifier_or_keyword();
        Token lex_number_literal();
        Token lex_string_literal();
        Token lex_character_literal();
        Token lex_punctuator();

        static bool can_start_identifier(uchar c);
        static bool can_start_number(uchar c);
        static bool can_start_punctuator(uchar c);
        static bool is_ascii_alpha(uchar c);
        static bool is_ascii_digit(uchar c);
        static bool is_ascii_alphanumeric(uchar c);
        bool consume_escape_sequence();
        bool starts_string_literal() const;
        bool starts_character_literal() const;
    };

    char Lexer::peek() const { return is_at_end() ? '\0' : source[position]; }

    char Lexer::advance() {
        if (is_at_end()) {
            return '\0';
        }
        return source[position++];
    }

    bool Lexer::is_at_end() const { return position >= source.size(); }

    void Lexer::skip_whitespace() {
        while (!is_at_end()) {
            const uchar character = static_cast<uchar>(peek());
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r' && character != '\v' && character != '\f') {
                return;
            }
            advance();
        }
    }

    Token Lexer::lex_identifier_or_keyword() {
        const usize start = position;
        advance();
        while (!is_at_end()) {
            const uchar character = static_cast<uchar>(peek());
            if (!is_ascii_alphanumeric(character) && character != '_') {
                break;
            }
            advance();
        }

        const std::string_view spelling = source.substr(start, position - start);
        const std::unordered_map<std::string_view, Token::Kind>::const_iterator keyword = keyword_lookup.find(spelling);
        return keyword == keyword_lookup.end() ? Token::make_identifier(interner.intern(spelling))
                                               : Token::make_keyword(keyword->second);
    }

    Token Lexer::lex_number_literal() {
        const usize start = position;
        bool invalid = false;

        auto is_digit_for_base = [](uchar character, unsigned base) {
            if (character >= '0' && character <= '9') {
                return static_cast<unsigned>(character - '0') < base;
            }
            if (character >= 'a' && character <= 'f') {
                return base > 10 && static_cast<unsigned>(character - 'a') + 10 < base;
            }
            if (character >= 'A' && character <= 'F') {
                return base > 10 && static_cast<unsigned>(character - 'A') + 10 < base;
            }
            return false;
        };

        auto consume_digits = [&](unsigned base) {
            bool consumed = false;
            while (!is_at_end() && is_digit_for_base(static_cast<uchar>(peek()), base)) {
                advance();
                consumed = true;
                if (!is_at_end() && peek() == '\'') {
                    if (position + 1 < source.size() && is_digit_for_base(static_cast<uchar>(source[position + 1]), base)) {
                        advance();
                        advance();
                    } else {
                        advance();
                        invalid = true;
                        break;
                    }
                }
            }
            return consumed;
        };

        auto consume_exponent = [&](char lower, char upper) {
            if (is_at_end() || (peek() != lower && peek() != upper)) {
                return false;
            }
            advance();
            if (!is_at_end() && (peek() == '+' || peek() == '-')) {
                advance();
            }
            if (!consume_digits(10)) {
                invalid = true;
            }
            return true;
        };

        bool is_floating = false;

        if (peek() == '.' && position + 1 < source.size() && is_ascii_digit(static_cast<uchar>(source[position + 1]))) {
            is_floating = true;
            advance();
            consume_digits(10);
            consume_exponent('e', 'E');
        } else if (peek() == '0' && position + 1 < source.size() && (source[position + 1] == 'x' || source[position + 1] == 'X')) {
            advance();
            advance();
            const bool before_point = consume_digits(16);
            bool has_point = false;
            bool after_point = false;
            if (!is_at_end() && peek() == '.') {
                has_point = true;
                advance();
                after_point = consume_digits(16);
            }
            if (!before_point && !after_point) {
                invalid = true;
            }
            if (consume_exponent('p', 'P')) {
                is_floating = true;
            } else if (has_point) {
                invalid = true;
            }
        } else if (peek() == '0' && position + 1 < source.size() && (source[position + 1] == 'b' || source[position + 1] == 'B')) {
            advance();
            advance();
            if (!consume_digits(2)) {
                invalid = true;
            }
            if (!is_at_end() && is_ascii_digit(static_cast<uchar>(peek()))) {
                invalid = true;
                advance();
            }
        } else {
            const usize integer_start = position;
            consume_digits(10);
            bool has_point = false;
            if (!is_at_end() && peek() == '.') {
                has_point = true;
                is_floating = true;
                advance();
                consume_digits(10);
            }
            if (consume_exponent('e', 'E')) {
                is_floating = true;
            }
            if (!has_point && !is_floating && source[start] == '0' && position > integer_start + 1) {
                for (usize index = integer_start + 1; index < position; ++index) {
                    const char character = source[index];
                    if (character != '\'' && (character < '0' || character > '7')) {
                        invalid = true;
                    }
                }
            }
        }

        const std::string_view spelling = source.substr(start, position - start);
        const IdentifierTable::Symbol symbol = interner.intern(spelling);
        if (invalid) {
            return Token::make_illegal(symbol);
        }
        return Token::make_number_literal(symbol);
    }

    Token Lexer::lex_string_literal() {
        const usize start = position;
        const std::string_view rest = source.substr(position);
        bool raw = false;
        usize raw_prefix_length = 0;
        if (rest.starts_with("u8R\"")) {
            raw = true;
            raw_prefix_length = 4;
        } else if (rest.starts_with("uR\"") || rest.starts_with("UR\"") || rest.starts_with("LR\"")) {
            raw = true;
            raw_prefix_length = 3;
        } else if (rest.starts_with("R\"")) {
            raw = true;
            raw_prefix_length = 2;
        }

        if (raw) {
            position += raw_prefix_length;
            const usize delimiter_start = position;
            bool invalid = false;
            while (!is_at_end() && peek() != '(') {
                const uchar character = static_cast<uchar>(peek());
                if (character <= 0x20 || character == 0x7f || character == '(' || character == ')' || character == '\\' ||
                    position - delimiter_start == 16) {
                    invalid = true;
                }
                advance();
            }
            if (is_at_end()) {
                invalid = true;
            } else {
                const std::string delimiter = std::string(source.substr(delimiter_start, position - delimiter_start));
                advance();
                const std::string closing = std::string(")") + delimiter + "\"";
                const usize closing_position = source.find(closing, position);
                if (closing_position == std::string_view::npos) {
                    position = source.size();
                    invalid = true;
                } else {
                    position = closing_position + closing.size();
                }
            }
            const IdentifierTable::Symbol symbol = interner.intern(source.substr(start, position - start));
            if (invalid) {
                return Token::make_illegal(symbol);
            }
            return Token::make_string_literal(symbol);
        }

        if (rest.starts_with("\"\"\"")) {
            position += 3;
            if (!is_at_end() && peek() == '\\' && position + 1 < source.size() && (source[position + 1] == '\n' || source[position + 1] == '\r')) {
                advance();
                const char first_line_terminator = advance();
                if (first_line_terminator == '\r' && !is_at_end() && peek() == '\n') {
                    advance();
                }
            }
            const usize closing_position = source.find("\"\"\"", position);
            if (closing_position == std::string_view::npos) {
                position = source.size();
                return Token::make_illegal(interner.intern(source.substr(start, position - start)));
            }
            position = closing_position + 3;
            return Token::make_string_literal(interner.intern(source.substr(start, position - start)));
        }

        usize prefix_length = 0;
        if (rest.starts_with("u8\"")) {
            prefix_length = 2;
        } else if (rest.starts_with("u\"") || rest.starts_with("U\"") || rest.starts_with("L\"")) {
            prefix_length = 1;
        }
        position += prefix_length + 1;
        bool invalid = false;
        bool terminated = false;
        while (!is_at_end()) {
            if (peek() == '\\') {
                if (!consume_escape_sequence()) {
                    invalid = true;
                }
                continue;
            }
            const char character = advance();
            if (character == '"') {
                terminated = true;
                break;
            }
            if (character == '\n' || character == '\r') {
                invalid = true;
            }
        }

        const IdentifierTable::Symbol symbol = interner.intern(source.substr(start, position - start));
        if (invalid || !terminated) {
            return Token::make_illegal(symbol);
        }
        return Token::make_string_literal(symbol);
    }

    Token Lexer::lex_character_literal() {
        const usize start = position;
        const std::string_view rest = source.substr(position);
        usize prefix_length = 0;
        if (rest.starts_with("u8'")) {
            prefix_length = 2;
        } else if (rest.starts_with("u'") || rest.starts_with("U'") || rest.starts_with("L'")) {
            prefix_length = 1;
        }
        position += prefix_length + 1;
        usize character_count = 0;
        bool invalid = false;
        bool terminated = false;
        while (!is_at_end()) {
            if (peek() == '\\') {
                if (!consume_escape_sequence()) {
                    invalid = true;
                }
                ++character_count;
                continue;
            }
            const char character = advance();
            if (character == '\'') {
                terminated = true;
                break;
            }
            if (character == '\n' || character == '\r') {
                invalid = true;
                break;
            }
            ++character_count;
        }

        const IdentifierTable::Symbol symbol = interner.intern(source.substr(start, position - start));
        if (invalid || !terminated || character_count != 1) {
            return Token::make_illegal(symbol);
        }
        return Token::make_character_literal(symbol);
    }

    Token Lexer::lex_punctuator() {
        const Trie<Token::Kind>::Match match = punctuator_lookup.lookup_longest(source.substr(position));
        if (!match.matched) {
            const uchar illegal_character = static_cast<uchar>(advance());
            const char character_text = static_cast<char>(illegal_character);
            return Token::make_illegal(interner.intern(std::string_view(&character_text, 1)));
        }

        position += match.length;
        return Token::make_punctuator(match.value);
    }

    bool Lexer::is_ascii_alpha(uchar c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

    bool Lexer::is_ascii_digit(uchar c) { return c >= '0' && c <= '9'; }

    bool Lexer::is_ascii_alphanumeric(uchar c) { return is_ascii_alpha(c) || is_ascii_digit(c); }

    bool Lexer::consume_escape_sequence() {
        if (is_at_end() || advance() != '\\' || is_at_end()) {
            return false;
        }

        const char escaped = advance();
        if (escaped == '\'' || escaped == '"' || escaped == '?' || escaped == '\\' || escaped == 'a' || escaped == 'b' || escaped == 'f' ||
            escaped == 'n' || escaped == 'r' || escaped == 't' || escaped == 'v') {
            return true;
        }

        if (escaped >= '0' && escaped <= '7') {
            for (usize digit_count = 1; digit_count < 3 && !is_at_end() && peek() >= '0' && peek() <= '7'; ++digit_count) {
                advance();
            }
            return true;
        }

        if (escaped == 'x') {
            if (is_at_end() ||
                (!is_ascii_digit(static_cast<uchar>(peek())) && !(peek() >= 'a' && peek() <= 'f') && !(peek() >= 'A' && peek() <= 'F'))) {
                return false;
            }
            while (!is_at_end()) {
                const uchar character = static_cast<uchar>(peek());
                if (!is_ascii_digit(character) && !(character >= 'a' && character <= 'f') && !(character >= 'A' && character <= 'F')) {
                    break;
                }
                advance();
            }
            return true;
        }

        usize required_digits = 0;
        if (escaped == 'u') {
            required_digits = 4;
        } else if (escaped == 'U') {
            required_digits = 8;
        } else {
            return false;
        }

        u32 code_point = 0;
        for (usize index = 0; index < required_digits; ++index) {
            if (is_at_end()) {
                return false;
            }
            const uchar character = static_cast<uchar>(advance());
            u32 digit = 0;
            if (character >= '0' && character <= '9') {
                digit = static_cast<u32>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                digit = static_cast<u32>(character - 'a') + 10;
            } else if (character >= 'A' && character <= 'F') {
                digit = static_cast<u32>(character - 'A') + 10;
            } else {
                return false;
            }
            code_point = code_point * 16 + digit;
        }

        return code_point <= 0x10ffff && !(code_point >= 0xd800 && code_point <= 0xdfff);
    }

    bool Lexer::can_start_identifier(uchar c) { return is_ascii_alpha(c) || c == '_'; }

    bool Lexer::can_start_number(uchar c) { return is_ascii_digit(c); }

    bool Lexer::can_start_punctuator(uchar c) { return punctuator_lookup.starts_with(c); }

    bool Lexer::starts_string_literal() const {
        const std::string_view rest = source.substr(position);
        return rest.starts_with("\"") || rest.starts_with("u8\"") || rest.starts_with("u\"") || rest.starts_with("U\"") || rest.starts_with("L\"") ||
               rest.starts_with("R\"") || rest.starts_with("u8R\"") || rest.starts_with("uR\"") || rest.starts_with("UR\"") ||
               rest.starts_with("LR\"");
    }

    bool Lexer::starts_character_literal() const {
        const std::string_view rest = source.substr(position);
        return rest.starts_with("'") || rest.starts_with("u8'") || rest.starts_with("u'") || rest.starts_with("U'") || rest.starts_with("L'");
    }

    Token Lexer::next_token() {
        while (true) {
            skip_whitespace();
            if (is_at_end()) {
                break;
            }
            if (source.substr(position).starts_with("//")) {
                const auto start = position;
                while (!is_at_end() && peek() != '\n' && peek() != '\r') {
                    advance();
                }
                comment(start);
                continue;
            }
            if (source.substr(position).starts_with("/*")) {
                const usize comment_start = position;
                const usize closing_position = source.find("*/", position + 2);
                if (closing_position == std::string_view::npos) {
                    position = source.size();
                    comment(comment_start);
                    Token token = Token::make_illegal(interner.intern(source.substr(comment_start)));
                    token.offset = comment_start;
                    token.length = position - comment_start;
                    return token;
                }
                position = closing_position + 2;
                comment(comment_start);
                continue;
            }
            break;
        }
        const usize start = position;
        if (is_at_end()) {
            Token token = Token::make_end_of_file();
            token.offset = start;
            return token;
        }
        const uchar current = static_cast<uchar>(peek());

        Token token = Token::make_end_of_file();
        if (starts_string_literal()) {
            token = lex_string_literal();
        } else if (starts_character_literal()) {
            token = lex_character_literal();
        } else if (can_start_number(current) ||
                   (current == '.' && position + 1 < source.size() && is_ascii_digit(static_cast<uchar>(source[position + 1])))) {
            token = lex_number_literal();
        } else if (current == '#' && position + 1 < source.size() &&
                   can_start_identifier(static_cast<uchar>(source[position + 1]))) {
            token = lex_identifier_or_keyword();
            if (token.kind != Token::Kind::kw_sizeof && token.kind != Token::Kind::kw_alignof && token.kind != Token::Kind::kw_countof)
                token = Token::make_illegal(interner.intern(source.substr(start, position - start)));
        } else if (can_start_identifier(current)) {
            token = lex_identifier_or_keyword();
        } else if (can_start_punctuator(current)) {
            token = lex_punctuator();
        } else {
            const uchar illegal_character = static_cast<uchar>(advance());
            const char character_text = static_cast<char>(illegal_character);
            token = Token::make_illegal(interner.intern(std::string_view(&character_text, 1)));
        }

        token.offset = start;
        token.length = position - start;
        return token;
    }

    TokenBuffer lex(std::string_view source, IdentifierTable& interner, std::vector<Token>* comments) {
        TokenBuffer tokens(interner);
        Lexer lexer(source, tokens.identifier_table(), comments);

        while (true) {
            Token token = lexer.next_token();
            const bool reached_end = token.kind == Token::Kind::end_of_file;
            tokens.push_back(std::move(token));
            if (reached_end) {
                return tokens;
            }
        }
    }
    TokenBuffer LexicalCache::copy_tokens(IdentifierTable& destination) const {
        TokenBuffer result(destination);
        for (auto token : previous_tokens) {
            if (token.text) token.text = destination.intern(identifiers.find(token.text));
            result.push_back(token);
        }
        return result;
    }

    void LexicalCache::update(std::string_view source) {
        scanned = 0;
        if (!previous_tokens.empty() && source == previous) return;
        usize prefix = 0, suffix = 0;
        while (prefix < source.size() && prefix < previous.size() && source[prefix] == previous[prefix]) ++prefix;
        while (suffix < source.size() - prefix && suffix < previous.size() - prefix &&
               source[source.size() - 1 - suffix] == previous[previous.size() - 1 - suffix]) ++suffix;

        // Restart before the affected token/comment and one contiguous lexical
        // run. This accounts for token fusion (including raw literal prefixes).
        usize restart = 0;
        std::vector<Token> boundaries;
        boundaries.reserve(previous_tokens.size() + previous_comments.size());
        std::merge(previous_tokens.begin(), previous_tokens.end(), previous_comments.begin(), previous_comments.end(),
            std::back_inserter(boundaries), [](const Token& a, const Token& b) { return a.offset < b.offset; });
        auto at = std::lower_bound(boundaries.begin(), boundaries.end(), prefix,
            [](const Token& t, usize pos) { return t.offset < pos; });
        if (at != boundaries.begin()) {
            --at;
            restart = at->offset;
            while (at != boundaries.begin()) {
                auto before = std::prev(at);
                if (before->offset + before->length < restart) break;
                at = before; restart = at->offset;
            }
        }
        // Avoid retaining unbounded spellings across an editing session.
        if (identifiers.storage_bytes() > 32 * 1024 * 1024) {
            identifiers = IdentifierTable {};
            previous_tokens.clear(); previous_comments.clear();
            restart = 0; suffix = 0;
        }
        std::vector<Token> next, comments;
        for (auto t : previous_tokens) if (t.offset < restart && t.offset + t.length <= restart) next.push_back(t);
        for (auto t : previous_comments) if (t.offset < restart && t.offset + t.length <= restart) comments.push_back(t);
        Lexer lexer(source, identifiers, &comments, restart);
        const usize old_suffix = previous.size() - suffix, new_suffix = source.size() - suffix;
        while (true) {
            auto token = lexer.next_token();
            ++scanned;
            next.push_back(token);
            if (token.kind == Token::Kind::end_of_file) break;
            if (suffix && token.offset >= new_suffix) {
                const usize old_offset = old_suffix + (token.offset - new_suffix);
                auto old = std::lower_bound(previous_tokens.begin(), previous_tokens.end(), old_offset,
                    [](const Token& t, usize pos) { return t.offset < pos; });
                if (old != previous_tokens.end() && old->offset == old_offset && old->kind == token.kind &&
                    old->length == token.length && old->text == token.text) {
                    for (auto it = std::next(old); it != previous_tokens.end(); ++it) {
                        auto reused = *it; reused.offset = new_suffix + (reused.offset - old_suffix);
                        next.push_back(reused);
                    }
                    for (auto reused : previous_comments) if (reused.offset >= old->offset + old->length) {
                        reused.offset = new_suffix + (reused.offset - old_suffix); comments.push_back(reused);
                    }
                    break;
                }
            }
        }
        previous.assign(source);
        previous_tokens = std::move(next); previous_comments = std::move(comments);
    }
} // namespace frontend

