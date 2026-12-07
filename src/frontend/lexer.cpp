#include "core/trie.hpp"
#include "token.hpp"

#include <cctype>
#include <string_view>
#include <unordered_map>

namespace frontend {

    const std::unordered_map<std::string_view, Token::Kind> keyword_lookup = {
        {"alignas", Token::Kind::kw_alignas},
        {"alignof", Token::Kind::kw_alignof},
        {"auto", Token::Kind::kw_auto},
        {"bool", Token::Kind::kw_bool},
        {"break", Token::Kind::kw_break},
        {"case", Token::Kind::kw_case},
        {"catch", Token::Kind::kw_catch},
        {"char", Token::Kind::kw_char},
        {"class", Token::Kind::kw_class},
        {"const", Token::Kind::kw_const},
        {"continue", Token::Kind::kw_continue},
        {"decltype", Token::Kind::kw_decltype},
        {"default", Token::Kind::kw_default},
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
        {"if", Token::Kind::kw_if},
        {"mut", Token::Kind::kw_mut},
        {"namespace", Token::Kind::kw_namespace},
        {"new", Token::Kind::kw_new},
        {"noexcept", Token::Kind::kw_noexcept},
        {"nullptr", Token::Kind::kw_nullptr},
        {"private", Token::Kind::kw_private},
        {"protected", Token::Kind::kw_protected},
        {"public", Token::Kind::kw_public},
        {"ptrdiff", Token::Kind::kw_ptrdiff},
        {"return", Token::Kind::kw_return},
        {"sizeof", Token::Kind::kw_sizeof},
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
        {"usize", Token::Kind::kw_usize},
        {"union", Token::Kind::kw_union},
        {"using", Token::Kind::kw_using},
        {"void", Token::Kind::kw_void},
        {"volatile", Token::Kind::kw_volatile},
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
        {"->", Token::Kind::punc_arrow},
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
        explicit Lexer(std::string_view source, StringInterner& interner)
            : source(source), position(0), interner(interner) {}
        Token next_token();

      private:
        std::string_view source;
        usize position;
        StringInterner& interner;
        char peek() const;
        char advance();
        bool is_at_end() const;
        void skip_whitespace();

        Token lex_identifier_or_keyword();
        Token lex_number_literal();
        Token lex_string_literal();
        Token lex_punctuator();

        static bool can_start_identifier(uchar c);
        static bool can_start_number(uchar c);
        static bool can_start_punctuator(uchar c);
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
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r' && character != '\v' &&
                character != '\f') {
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
            if (!std::isalnum(character) && character != '_') {
                break;
            }
            advance();
        }

        const std::string_view spelling = source.substr(start, position - start);
        const std::unordered_map<std::string_view, Token::Kind>::const_iterator keyword = keyword_lookup.find(spelling);
        const StringInterner::Symbol symbol = interner.intern(spelling);
        const Token::Kind kind = keyword == keyword_lookup.end() ? Token::Kind::identifier : keyword->second;
        return kind == Token::Kind::identifier ? Token::make_identifier(symbol) : Token::make_keyword(kind, symbol);
    }

    Token Lexer::lex_number_literal() {
        const usize start = position;
        while (!is_at_end() && std::isdigit(static_cast<uchar>(peek()))) {
            advance();
        }
        if (!is_at_end() && peek() == '.' && position + 1 < source.size() &&
            std::isdigit(static_cast<uchar>(source[position + 1]))) {
            advance();
            while (!is_at_end() && std::isdigit(static_cast<uchar>(peek()))) {
                advance();
            }
        }

        const std::string_view spelling = source.substr(start, position - start);
        return Token::make_number_literal(interner.intern(spelling));
    }

    Token Lexer::lex_string_literal() {
        const usize start = position;
        advance();
        while (!is_at_end()) {
            const char character = advance();
            if (character == '"') {
                const std::string_view spelling = source.substr(start, position - start);
                return Token::make_string_literal(interner.intern(spelling));
            }
            if (character == '\\' && !is_at_end()) {
                advance();
            }
        }

        const std::string_view spelling = source.substr(start, position - start);
        return Token::make_illegal(interner.intern(spelling));
    }

    Token Lexer::lex_punctuator() {
        const Trie<Token::Kind>::Match match = punctuator_lookup.lookup_longest(source.substr(position));
        if (!match.matched) {
            const uchar illegal_character = static_cast<uchar>(advance());
            const char character_text = static_cast<char>(illegal_character);
            return Token::make_illegal(interner.intern(std::string_view(&character_text, 1)));
        }

        const usize start = position;
        position += match.length;
        const std::string_view spelling = source.substr(start, match.length);
        return Token::make_punctuator(match.value, interner.intern(spelling));
    }

    bool Lexer::can_start_identifier(uchar c) { return std::isalpha(c) || c == '_'; }

    bool Lexer::can_start_number(uchar c) { return std::isdigit(c); }

    bool Lexer::can_start_punctuator(uchar c) { return punctuator_lookup.starts_with(c); }

    Token Lexer::next_token() {
        skip_whitespace();
        const usize start = position;
        if (is_at_end()) {
            auto token = Token::make_end_of_file();
            token.offset = start;
            return token;
        }
        const uchar current = static_cast<uchar>(peek());

        if (can_start_identifier(current)) {
            auto token = lex_identifier_or_keyword();
            token.offset = start; token.length = position - start; return token;
        } else if (can_start_number(current)) {
            auto token = lex_number_literal();
            token.offset = start; token.length = position - start; return token;
        } else if (current == '"') {
            auto token = lex_string_literal();
            token.offset = start; token.length = position - start; return token;
        } else if (can_start_punctuator(current)) {
            auto token = lex_punctuator();
            token.offset = start; token.length = position - start; return token;
        }
        const uchar illegal_character = static_cast<uchar>(advance());
        const char character_text = static_cast<char>(illegal_character);
        auto token = Token::make_illegal(interner.intern(std::string_view(&character_text, 1)));
        token.offset = start; token.length = position - start; return token;
    }

    TokenBuffer lex(std::string_view source) {
        TokenBuffer tokens;
        Lexer lexer(source, tokens.string_interner());

        while (true) {
            Token token = lexer.next_token();
            const bool reached_end = token.kind == Token::Kind::end_of_file;
            tokens.push_back(std::move(token));
            if (reached_end) {
                return tokens;
            }
        }
    }
} // namespace frontend
