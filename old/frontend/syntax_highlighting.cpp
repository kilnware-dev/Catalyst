#include "frontend/syntax_highlighting.hpp"

#include <optional>

namespace frontend {
    std::vector<core::SyntaxHighlight> syntax_highlights(const TokenBuffer& tokens, identifier<SourceFile> source_file) {
        std::vector<core::SyntaxHighlight> highlights;
        for (const Token& token : tokens) {
            std::optional<core::SyntaxHighlightStyle> style;
            if (token.kind == Token::Kind::number_literal || token.kind == Token::Kind::string_literal ||
                token.kind == Token::Kind::character_literal || token.kind == Token::Kind::kw_true || token.kind == Token::Kind::kw_false ||
                token.kind == Token::Kind::kw_nullptr) {
                style = core::SyntaxHighlightStyle::literal;
            } else if (token.kind == Token::Kind::kw_fn) {
                style = core::SyntaxHighlightStyle::function_keyword;
            } else if (token.kind == Token::Kind::kw_return) {
                style = core::SyntaxHighlightStyle::return_keyword;
            } else if (token.kind >= Token::Kind::kw_alignas && token.kind <= Token::Kind::kw_while) {
                style = core::SyntaxHighlightStyle::keyword;
                switch (token.kind) {
                case Token::Kind::kw_bool:
                case Token::Kind::kw_char:
                case Token::Kind::kw_f32:
                case Token::Kind::kw_f64:
                case Token::Kind::kw_float:
                case Token::Kind::kw_i08:
                case Token::Kind::kw_i16:
                case Token::Kind::kw_i32:
                case Token::Kind::kw_i64:
                case Token::Kind::kw_i128:
                case Token::Kind::kw_u08:
                case Token::Kind::kw_u16:
                case Token::Kind::kw_u32:
                case Token::Kind::kw_u64:
                case Token::Kind::kw_u128:
                case Token::Kind::kw_usize:
                case Token::Kind::kw_void:
                case Token::Kind::kw_wchar:
                case Token::Kind::kw_wwchar:
                    style = core::SyntaxHighlightStyle::type_name;
                    break;
                default:
                    break;
                }
            } else if (token.kind == Token::Kind::identifier) {
                style = core::SyntaxHighlightStyle::identifier;
            }
            if (style) {
                highlights.push_back(core::SyntaxHighlight{core::SourceSpan{token.offset, token.length, source_file}, *style});
            }
        }
        return highlights;
    }
} // namespace frontend
