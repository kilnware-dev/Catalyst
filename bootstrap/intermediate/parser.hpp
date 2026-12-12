#pragma once

#include "ast.hpp"
#include "core/integer_type.hpp"
#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "grammar/grammar.hpp"

#include <array>
#include <atomic>
#include <cassert>
#include <charconv>
#include <expected>
#include <format>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate {

    struct VariableDecl;
    struct ReturnStmt;
    struct BinaryExpr;
    struct MemberExpr;
    struct MemberCallExpr;
    struct UnaryExpr;
    struct AssignmentExpr;
    struct ClassDecl;
    struct TypeAliasDecl;
    struct ConceptDecl;
    struct FunctionDecl;
    struct OperatorDecl;
    struct ExternalFunctionDecl;
    struct VariableDeclGroup;
    struct CastExpr;
    struct NameExpr;
    struct SourceDirective;
    struct ExportDecl;
    struct ModuleDecl;
    struct NamespaceDecl;

    namespace detail {

        using TokenKind = decltype(frontend::Token::kind);

        inline constexpr auto eof_kind = frontend::Token::Kind::end_of_file;
        inline constexpr auto semicolon_kind = frontend::Token::Kind::punc_semicolon;

        inline std::string expected_token_name(TokenKind kind) {
            using Kind = frontend::Token::Kind;
            switch (kind) {
            case Kind::punc_semicolon:
                return "';'";
            case Kind::punc_rparen:
                return "')'";
            case Kind::punc_lparen:
                return "'('";
            case Kind::punc_rbrace:
                return "'}'";
            case Kind::punc_lbrace:
                return "'{'";
            case Kind::punc_comma:
                return "','";
            case Kind::punc_arrow:
                return "'->'";
            case Kind::identifier:
                return "an identifier";
            case Kind::string_literal:
                return "a string literal";
            case Kind::kw_fn:
                return "'fn'";
            case Kind::kw_extern:
                return "'extern'";
            default:
                return "token kind " + std::to_string(static_cast<int>(kind));
            }
        }

        class Parser {
          public:
            struct TokenDecompositionPiece {
                TokenKind kind;
                usize length;
                bool operator==(const TokenDecompositionPiece&) const = default;
            };

            struct TokenDecompositionRule {
                TokenKind source_kind;
                std::vector<TokenDecompositionPiece> pieces;
                bool operator==(const TokenDecompositionRule&) const = default;
            };

            struct TokenView {
                frontend::Token token;
                usize raw_index;
                usize fragment_index;
                bool decomposed;
            };

            struct Position {
                usize raw_index;
                usize fragment_index;
                usize fragment_count;
                bool operator==(const Position&) const = default;
            };

            struct TokenSignature {
                frontend::Token::Symbol text;
                TokenKind kind;
                usize offset;
                usize length;
                bool operator==(const TokenSignature&) const = default;
            };

            struct ClassificationCheckpoint {
                const Parser* parser_identity;
                const frontend::TokenBuffer* token_buffer_identity;
                core::SourceFileId source_file;
                Position cursor;
                std::optional<TokenSignature> current_token;
                std::vector<frontend::Token> fragments;
                std::optional<usize> last_consumed_end;
                std::vector<std::pair<frontend::Token::Symbol, TemplateParameterId>> template_parameters;
                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> template_parameter_packs;
                std::vector<frontend::Token::Symbol> namespace_path;
                std::vector<frontend::Token::Symbol> module_path;
                std::vector<TokenDecompositionRule> token_decomposition_rules;
                usize next_template_parameter_id;
                usize diagnostic_error_count;
                usize diagnostic_warning_count;
                usize interned_string_count;
                bool source_directives_allowed;

                bool operator==(const ClassificationCheckpoint& other) const {
                    const auto same_tokens = [](const std::vector<frontend::Token>& left,
                                                const std::vector<frontend::Token>& right) {
                        if (left.size() != right.size()) return false;
                        for (usize index = 0; index < left.size(); ++index) {
                            if (left[index].text != right[index].text || left[index].kind != right[index].kind ||
                                left[index].offset != right[index].offset || left[index].length != right[index].length) {
                                return false;
                            }
                        }
                        return true;
                    };
                    return parser_identity == other.parser_identity &&
                           token_buffer_identity == other.token_buffer_identity && source_file == other.source_file &&
                           cursor == other.cursor && current_token == other.current_token &&
                           same_tokens(fragments, other.fragments) &&
                           last_consumed_end == other.last_consumed_end &&
                           template_parameters == other.template_parameters &&
                           template_parameter_packs == other.template_parameter_packs &&
                           namespace_path == other.namespace_path && module_path == other.module_path &&
                           token_decomposition_rules == other.token_decomposition_rules &&
                           next_template_parameter_id == other.next_template_parameter_id &&
                           diagnostic_error_count == other.diagnostic_error_count &&
                           diagnostic_warning_count == other.diagnostic_warning_count &&
                           interned_string_count == other.interned_string_count &&
                           source_directives_allowed == other.source_directives_allowed;
                }
            };

            // Cursor-only rollback for grammar lookahead; it does not restore parser contexts,
            // diagnostics, or interner additions. Keep it around parse_type_name-only probes.
            class CursorCheckpoint {
              public:
                explicit CursorCheckpoint(Parser& parser)
                    : parser(&parser), position(parser.position()), last_consumed_end(parser.last_consumed_end),
                      fragments(parser.current_fragments),
                      decomposition_rule_count(parser.token_decomposition_rules.size()) {}
                CursorCheckpoint(const CursorCheckpoint&) = delete;
                CursorCheckpoint& operator=(const CursorCheckpoint&) = delete;
                CursorCheckpoint(CursorCheckpoint&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), position(other.position),
                      last_consumed_end(other.last_consumed_end), fragments(std::move(other.fragments)),
                      decomposition_rule_count(other.decomposition_rule_count) {}
                ~CursorCheckpoint() noexcept {
                    if (parser != nullptr) {
                        assert(parser->token_decomposition_rules.size() >= decomposition_rule_count);
                        assert(fragments.size() == position.fragment_count);
                        assert(position.fragment_index <= fragments.size());
                        while (parser->token_decomposition_rules.size() > decomposition_rule_count) {
                            parser->token_decomposition_rules.pop_back();
                        }
                        parser->current = parser->tokens.begin() + position.raw_index;
                        parser->current_fragments = std::move(fragments);
                        parser->current_fragment_index = position.fragment_index;
                        parser->last_consumed_end = last_consumed_end;
                    }
                }

              private:
                Parser* parser;
                Position position;
                std::optional<usize> last_consumed_end;
                std::vector<frontend::Token> fragments;
                usize decomposition_rule_count;
            };

            class TemplateParameterScope {
              public:
                explicit TemplateParameterScope(Parser& parser)
                    : parser(&parser), original_size(parser.template_parameters.size()) {}
                TemplateParameterScope(const TemplateParameterScope&) = delete;
                TemplateParameterScope& operator=(const TemplateParameterScope&) = delete;
                TemplateParameterScope(TemplateParameterScope&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), original_size(other.original_size) {}
                usize start_index() const { return original_size; }
                ~TemplateParameterScope() {
                    if (parser != nullptr) {
                        for (usize index = original_size; index < parser->template_parameters.size(); ++index) {
                            parser->template_parameter_packs.erase(parser->template_parameters[index].second);
                        }
                        parser->template_parameters.resize(original_size);
                    }
                }

              private:
                Parser* parser;
                usize original_size;
            };

            class TokenDecompositionScope {
              public:
                TokenDecompositionScope(Parser& parser, std::initializer_list<TokenDecompositionRule> rules)
                    : parser(&parser), original_size(parser.token_decomposition_rules.size()) {
                    parser.token_decomposition_rules.insert(parser.token_decomposition_rules.end(), rules.begin(),
                                                            rules.end());
                }
                TokenDecompositionScope(const TokenDecompositionScope&) = delete;
                TokenDecompositionScope& operator=(const TokenDecompositionScope&) = delete;
                TokenDecompositionScope(TokenDecompositionScope&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), original_size(other.original_size) {}
                ~TokenDecompositionScope() {
                    if (parser != nullptr) {
                        parser->token_decomposition_rules.resize(original_size);
                    }
                }

              private:
                Parser* parser;
                usize original_size;
            };

            class SourceDirectiveContextScope {
              public:
                SourceDirectiveContextScope(Parser& parser, bool allowed)
                    : parser(&parser), original_value(parser.source_directives_allowed) {
                    parser.source_directives_allowed = allowed;
                }
                SourceDirectiveContextScope(const SourceDirectiveContextScope&) = delete;
                SourceDirectiveContextScope& operator=(const SourceDirectiveContextScope&) = delete;
                SourceDirectiveContextScope(SourceDirectiveContextScope&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), original_value(other.original_value) {}
                ~SourceDirectiveContextScope() {
                    if (parser != nullptr) {
                        parser->source_directives_allowed = original_value;
                    }
                }

              private:
                Parser* parser;
                bool original_value;
            };

            class NamespaceScope {
              public:
                NamespaceScope(Parser& parser, std::span<const frontend::Token::Symbol> components)
                    : parser(&parser), original_size(parser.namespace_path.size()) {
                    parser.namespace_path.insert(parser.namespace_path.end(), components.begin(), components.end());
                }
                NamespaceScope(const NamespaceScope&) = delete;
                NamespaceScope& operator=(const NamespaceScope&) = delete;
                NamespaceScope(NamespaceScope&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), original_size(other.original_size) {}
                ~NamespaceScope() {
                    if (parser != nullptr) parser->namespace_path.resize(original_size);
                }

              private:
                Parser* parser;
                usize original_size;
            };

            class ModuleScope {
              public:
                ModuleScope(Parser& parser, frontend::Token::Symbol module)
                    : parser(&parser), original_size(parser.module_path.size()) {
                    parser.module_path.push_back(module);
                }
                ModuleScope(const ModuleScope&) = delete;
                ModuleScope& operator=(const ModuleScope&) = delete;
                ModuleScope(ModuleScope&& other) noexcept
                    : parser(std::exchange(other.parser, nullptr)), original_size(other.original_size) {}
                ~ModuleScope() {
                    if (parser != nullptr) parser->module_path.resize(original_size);
                }

              private:
                Parser* parser;
                usize original_size;
            };

            explicit Parser(const frontend::TokenBuffer& tokens, core::Diagnostics& diagnostics,
                            core::SourceFileId source_file = {}, SyntaxContextSnapshot context = {})
                : tokens(tokens), diagnostics(diagnostics), template_parameters(std::move(context.template_parameters)),
                  template_parameter_packs(std::move(context.template_parameter_packs)),
                  namespace_path(std::move(context.namespace_path)), module_path(std::move(context.module_path)),
                  next_template_parameter_id(context.next_template_parameter_id), current(tokens.begin()),
                  end(tokens.end()), source_file(source_file),
                  source_directives_allowed(context.source_directives_allowed) {}

            bool eof() const {
                const auto token = peek_view(0);
                return !token || token->token.kind == eof_kind;
            }

            bool source_directives_are_allowed() const noexcept { return source_directives_allowed; }
            SourceDirectiveContextScope source_directives(bool allowed) {
                return SourceDirectiveContextScope(*this, allowed);
            }
            NamespaceScope namespace_scope(std::span<const frontend::Token::Symbol> components) {
                return NamespaceScope(*this, components);
            }
            ModuleScope module_scope(frontend::Token::Symbol module) { return ModuleScope(*this, module); }
            frontend::Token::Symbol qualify_module(std::string_view name) const {
                if (module_path.empty()) return tokens.intern(name);
                std::string qualified(tokens.string_interner().find(module_path.back()));
                qualified += "::";
                qualified += name;
                return tokens.intern(qualified);
            }
            frontend::Token::Symbol qualify_symbol(frontend::Token::Symbol local) const {
                std::string qualified;
                for (const frontend::Token::Symbol component : namespace_path) {
                    if (!qualified.empty()) qualified += "::";
                    qualified += tokens.string_interner().find(component);
                }
                if (!qualified.empty()) qualified += "::";
                qualified += tokens.string_interner().find(local);
                return tokens.intern(qualified);
            }
            frontend::Token::Symbol qualify_name(std::string_view name) const {
                std::string qualified;
                for (const frontend::Token::Symbol component : namespace_path) {
                    if (!qualified.empty()) qualified += "::";
                    qualified += tokens.string_interner().find(component);
                }
                if (!qualified.empty()) qualified += "::";
                qualified += name;
                return tokens.intern(qualified);
            }
            frontend::Token::Symbol intern_name(std::string_view name) const { return tokens.intern(name); }

            frontend::Token peek() const {
                const auto token = peek_view(0);
                if (!token || token->token.kind == eof_kind) {
                    throw std::runtime_error("Unexpected EOF");
                }
                return token->token;
            }

            frontend::Token peek(usize lookahead) const {
                const auto token = peek_view(lookahead);
                if (!token || token->token.kind == eof_kind) {
                    throw std::runtime_error("Unexpected EOF");
                }
                return token->token;
            }

            core::Result<frontend::Token> consume() {
                auto view = peek_view(0);
                if (!view || view->token.kind == eof_kind) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedEOF, current_span()));
                }
                if (view->decomposed) {
                    if (current_fragments.empty()) {
                        current_fragments = decompose(*current);
                        current_fragment_index = 0;
                    }
                    frontend::Token token = current_fragments[current_fragment_index++];
                    last_consumed_end = token.offset + token.length;
                    if (current_fragment_index == current_fragments.size()) {
                        ++current;
                        current_fragments.clear();
                        current_fragment_index = 0;
                    }
                    return token;
                }
                frontend::Token token = *current++;
                last_consumed_end = token.offset + token.length;
                return token;
            }

            bool check(TokenKind kind) const { return peek_kind() == kind; }

            bool match(TokenKind kind) {
                if (!check(kind)) {
                    return false;
                }
                auto token = consume();
                if (!token) {
                    return false;
                }
                return true;
            }

            core::Result<frontend::Token> expect(TokenKind kind) {
                if (!check(kind)) {
                    const bool at_end = eof();
                    const bool insertion = at_end || is_likely_missing_token(kind);
                    const core::SourceSpan location = current_span();
                    const usize insertion_offset = last_consumed_end.value_or(location.offset);
                    return std::unexpected(core::Error(
                        at_end ? core::ErrorCode::UnexpectedEOF : core::ErrorCode::ExpectedToken,
                        insertion ? core::SourceSpan{insertion_offset, 0} : location,
                        std::format("Expected {}{}", expected_token_name(kind), at_end ? " before end of file" : ""),
                        insertion ? core::SourceLabelStyle::insertion : core::SourceLabelStyle::primary));
                }
                return consume();
            }

            core::Result<void> terminate() {
                auto result = expect(semicolon_kind);
                if (!result) {
                    return std::unexpected(result.error());
                }
                return {};
            }

            std::string_view text(const frontend::Token& token) const { return tokens.string_interner().find(token.text); }
            const frontend::TokenBuffer& token_buffer() const { return tokens; }

            Position position() const {
                return Position{static_cast<usize>(current - tokens.begin()), current_fragment_index,
                                current_fragments.size()};
            }
            ClassificationCheckpoint classification_checkpoint() const {
                const auto token = peek_view(0);
                const std::optional<TokenSignature> signature =
                    token ? std::optional<TokenSignature>(TokenSignature{token->token.text, token->token.kind,
                                                                         token->token.offset, token->token.length})
                          : std::nullopt;
                return ClassificationCheckpoint{this,
                                                &tokens,
                                                source_file,
                                                position(),
                                                signature,
                                                current_fragments,
                                                last_consumed_end,
                                                template_parameters,
                                                template_parameter_packs,
                                                namespace_path,
                                                module_path,
                                                token_decomposition_rules,
                                                next_template_parameter_id,
                                                diagnostics.errors.size(),
                                                diagnostics.warnings.size(),
                                                tokens.string_interner().size(),
                                                source_directives_allowed};
            }

            SyntaxContextSnapshot syntax_context_snapshot() const {
                return SyntaxContextSnapshot{template_parameters, template_parameter_packs, namespace_path,
                                             module_path, next_template_parameter_id, source_directives_allowed};
            }

            core::Result<void> consume_raw_tokens_until(usize end_raw_index) {
                if (end_raw_index > tokens.size()) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, current_span(),
                                                       "Syntax range exceeds the token buffer"));
                }
                while (position().raw_index < end_raw_index) {
                    auto consumed = consume();
                    if (!consumed) return std::unexpected(consumed.error());
                }
                return {};
            }
            CursorCheckpoint cursor_checkpoint() { return CursorCheckpoint(*this); }
            std::optional<TokenKind> peek_kind(usize lookahead = 0) const {
                const auto token = peek_view(lookahead);
                if (!token || token->token.kind == eof_kind) {
                    return std::nullopt;
                }
                return token->token.kind;
            }
            std::optional<TokenView> peek_view(usize lookahead = 0) const {
                const usize raw_index = static_cast<usize>(current - tokens.begin());
                if (!current_fragments.empty()) {
                    const usize remaining = current_fragments.size() - current_fragment_index;
                    if (lookahead < remaining) {
                        const usize fragment = current_fragment_index + lookahead;
                        return TokenView{current_fragments[fragment], raw_index, fragment, true};
                    }
                    lookahead -= remaining;
                    auto token = current + 1;
                    usize index = raw_index + 1;
                    for (; token != end && token->kind != eof_kind; ++token, ++index) {
                        if (const TokenDecompositionRule* rule = find_decomposition(*token)) {
                            if (lookahead < rule->pieces.size()) {
                                return TokenView{decomposed_token(*token, *rule, lookahead), index, lookahead, true};
                            }
                            lookahead -= rule->pieces.size();
                        } else {
                            if (lookahead == 0) {
                                return TokenView{*token, index, 0, false};
                            }
                            --lookahead;
                        }
                    }
                    return std::nullopt;
                }

                auto token = current;
                usize index = raw_index;
                for (; token != end && token->kind != eof_kind; ++token, ++index) {
                    if (const TokenDecompositionRule* rule = find_decomposition(*token)) {
                        if (lookahead < rule->pieces.size()) {
                            return TokenView{decomposed_token(*token, *rule, lookahead), index, lookahead, true};
                        }
                        lookahead -= rule->pieces.size();
                    } else {
                        if (lookahead == 0) {
                            return TokenView{*token, index, 0, false};
                        }
                        --lookahead;
                    }
                }
                return std::nullopt;
            }
            core::SourceSpan span(const frontend::Token& token) const { return {token.offset, token.length, source_file}; }
            core::SourceSpan current_span() const {
                const auto token = peek_view(0);
                if (token && token->token.kind != eof_kind) {
                    return {token->token.offset, token->token.length, source_file};
                }
                if (current != end) {
                    return {current->offset, 0, source_file};
                }
                return last_consumed_end ? core::SourceSpan{*last_consumed_end, 0, source_file}
                                         : core::SourceSpan{0, 0, source_file};
            }
            core::SourceSpan span_from(usize offset) const {
                if (!last_consumed_end) {
                    return {offset, 0, source_file};
                }
                return {offset, *last_consumed_end >= offset ? *last_consumed_end - offset : 0, source_file};
            }
            void synchronize() {
                while (!eof()) {
                    if (match(semicolon_kind) || check(frontend::Token::Kind::punc_rbrace)) {
                        return;
                    }
                    using Kind = frontend::Token::Kind;
                    const std::optional<Kind> kind = peek_kind();
                    if (!kind) {
                        return;
                    }
                    switch (*kind) {
                    case Kind::kw_fn:
                    case Kind::kw_return:
                    case Kind::kw_if:
                    case Kind::kw_for:
                    case Kind::kw_while:
                    case Kind::kw_break:
                    case Kind::kw_continue:
                        return;
                    default:
                        break;
                    }
                    if (check(Kind::kw_else)) {
                        return;
                    }
                    auto token = consume();
                    if (!token) {
                        return;
                    }
                }
            }
            void report(core::Error error) { diagnostics.errors.push_back(std::move(error)); }
            TemplateParameterScope template_parameter_scope() { return TemplateParameterScope(*this); }
            TokenDecompositionScope token_decomposition_scope(std::initializer_list<TokenDecompositionRule> rules) {
                return TokenDecompositionScope(*this, rules);
            }
            TokenDecompositionScope template_angle_token_scope() {
                using Kind = frontend::Token::Kind;
                return token_decomposition_scope({
                    {Kind::punc_rchevron_rchevron, {{Kind::punc_rchevron, 1}, {Kind::punc_rchevron, 1}}},
                    {Kind::punc_rchevron_equal, {{Kind::punc_rchevron, 1}, {Kind::punc_equal, 1}}},
                    {Kind::punc_rchevron_rchevron_equal,
                     {{Kind::punc_rchevron, 1}, {Kind::punc_rchevron, 1}, {Kind::punc_equal, 1}}},
                });
            }
            bool has_template_parameter_in_current_scope(frontend::Token::Symbol name, usize scope_start) const {
                for (usize index = scope_start; index < template_parameters.size(); ++index) {
                    if (template_parameters[index].first == name) {
                        return true;
                    }
                }
                return false;
            }
            TemplateParameterId declare_template_parameter(frontend::Token::Symbol name, bool is_pack = false) {
                const TemplateParameterId id{next_template_parameter_id++};
                template_parameters.emplace_back(name, id);
                if (is_pack) {
                    template_parameter_packs.insert(id);
                }
                return id;
            }
            bool is_template_parameter_pack(TemplateParameterId id) const { return template_parameter_packs.contains(id); }
            std::optional<TemplateParameterId> find_template_parameter(frontend::Token::Symbol name) const {
                for (auto parameter = template_parameters.rbegin(); parameter != template_parameters.rend(); ++parameter) {
                    if (parameter->first == name) {
                        return parameter->second;
                    }
                }
                return std::nullopt;
            }
            std::vector<std::pair<frontend::Token::Symbol, TemplateParameterId>> visible_template_parameters() const {
                return template_parameters;
            }

          private:
            bool is_likely_missing_token(TokenKind expected) const {
                using Kind = frontend::Token::Kind;
                const std::optional<Kind> actual = peek_kind();
                if (!actual) {
                    return true;
                }
                switch (expected) {
                case Kind::punc_semicolon:
                    return true;
                case Kind::punc_rparen:
                    return *actual == Kind::punc_arrow || *actual == Kind::punc_lbrace || *actual == Kind::punc_semicolon ||
                           *actual == Kind::punc_rbrace;
                case Kind::punc_rbracket:
                    return *actual == Kind::punc_equal || *actual == Kind::punc_comma || *actual == Kind::punc_semicolon ||
                           *actual == Kind::punc_rparen || *actual == Kind::punc_rbrace;
                case Kind::punc_rbrace:
                    return *actual == Kind::kw_else || *actual == Kind::kw_fn || *actual == Kind::kw_class ||
                           *actual == Kind::kw_concept || *actual == Kind::kw_extern || *actual == Kind::punc_semicolon;
                case Kind::punc_rchevron:
                    return *actual == Kind::punc_arrow || *actual == Kind::punc_star || *actual == Kind::punc_ampersand ||
                           *actual == Kind::punc_comma || *actual == Kind::punc_rparen || *actual == Kind::punc_semicolon ||
                           *actual == Kind::punc_lbrace || *actual == Kind::kw_fn || *actual == Kind::kw_class ||
                           *actual == Kind::kw_concept;
                default:
                    return false;
                }
            }

            using Iterator = decltype(std::declval<const frontend::TokenBuffer&>().begin());

            const frontend::TokenBuffer& tokens;
            core::Diagnostics& diagnostics;
            std::vector<std::pair<frontend::Token::Symbol, TemplateParameterId>> template_parameters;
            std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> template_parameter_packs;
            std::vector<frontend::Token::Symbol> namespace_path;
            std::vector<frontend::Token::Symbol> module_path;
            std::vector<TokenDecompositionRule> token_decomposition_rules;
            u32 next_template_parameter_id = 1;

            Iterator current;
            Iterator end;
            core::SourceFileId source_file;
            std::vector<frontend::Token> current_fragments;
            usize current_fragment_index = 0;
            std::optional<usize> last_consumed_end;
            bool source_directives_allowed = false;

            const TokenDecompositionRule* find_decomposition(const frontend::Token& token) const {
                for (auto rule = token_decomposition_rules.rbegin(); rule != token_decomposition_rules.rend(); ++rule) {
                    if (rule->source_kind != token.kind) {
                        continue;
                    }
                    usize total_length = 0;
                    for (const TokenDecompositionPiece& piece : rule->pieces) {
                        total_length += piece.length;
                    }
                    if (!rule->pieces.empty() && total_length == token.length) {
                        return &*rule;
                    }
                }
                return nullptr;
            }

            static frontend::Token decomposed_token(const frontend::Token& token, const TokenDecompositionRule& rule,
                                                    usize index) {
                usize offset = token.offset;
                for (usize piece_index = 0; piece_index < index; ++piece_index) {
                    offset += rule.pieces[piece_index].length;
                }
                const TokenDecompositionPiece& piece = rule.pieces[index];
                return frontend::Token{.text = token.text, .kind = piece.kind, .offset = offset, .length = piece.length};
            }

            std::vector<frontend::Token> decompose(const frontend::Token& token) const {
                const TokenDecompositionRule* rule = find_decomposition(token);
                if (!rule) {
                    return {token};
                }
                std::vector<frontend::Token> result;
                result.reserve(rule->pieces.size());
                for (usize index = 0; index < rule->pieces.size(); ++index) {
                    result.push_back(decomposed_token(token, *rule, index));
                }
                return result;
            }
        };

        template <typename AST>
        core::Result<Expr::ID> parse_expression(Parser&, AST&);
        template <typename AST>
        core::Result<Expr::ID> parse_assignment_expression(Parser&, AST&);
        template <typename AST>
        core::Result<Expr::ID> parse_binary_expression(Parser&, AST&, int);
        template <typename AST>
        core::Result<Expr::ID> parse_variable_decl(Parser&, AST&);
        template <typename AST>
        core::Result<Expr::ID> parse_member_access(Parser&, AST&, Expr::ID);
        template <typename AST>
        core::Result<Expr::ID> parse_conditional_expression(Parser&, AST&, Expr::ID);
        template <typename AST>
        core::Result<Expr::ID> parse_statement(Parser&, AST&);
        template <typename AST>
        bool is_declared_class_type(const AST&, const frontend::TokenBuffer&, std::string_view);
        inline bool is_declared_type_alias(const frontend::TokenBuffer& tokens, std::string_view name) {
            for (usize index = 0; index + 2 < tokens.size(); ++index) {
                if (tokens[index].kind == frontend::Token::Kind::kw_using &&
                    tokens[index + 1].kind == frontend::Token::Kind::identifier &&
                    tokens[index + 2].kind == frontend::Token::Kind::punc_equal &&
                    tokens.string_interner().find(tokens[index + 1].text) == name) {
                    return true;
                }
            }
            return false;
        }
        inline std::optional<usize> skip_type_template_arguments(Parser& parser, usize offset) {
            auto token_decomposition = parser.template_angle_token_scope();
            if (parser.peek_kind(offset) != frontend::Token::Kind::punc_lchevron) {
                return offset;
            }
            usize depth = 0;
            for (; parser.peek_kind(offset); ++offset) {
                const auto kind = parser.peek_kind(offset);
                if (*kind == frontend::Token::Kind::punc_lchevron) {
                    ++depth;
                } else if (*kind == frontend::Token::Kind::punc_rchevron) {
                    if (depth == 0) {
                        return std::nullopt;
                    }
                    --depth;
                    if (depth == 0) {
                        return offset + 1;
                    }
                }
            }
            return std::nullopt;
        }
        core::Result<TypeSyntax> parse_type_name(Parser&);
        template <typename... Exprs>
        struct Dispatch;

        template <typename Rule, typename AST, typename State, typename Value>
        core::Result<void> evaluate(const Rule&, Parser&, AST&, State&, Value&);
        template <typename AST, typename State>
        core::Result<void> evaluate(grammar::CompoundBlock, Parser&, AST&, State&, std::vector<Expr::ID>&);
        template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, typename AST,
                  typename State>
        core::Result<void> evaluate(grammar::DelimitedList<Rule, Separator, Terminator>, Parser&, AST&, State&,
                                    std::vector<Expr::ID>&);

        template <frontend::Token::Kind Kind, typename AST, typename State, typename Value>
        core::Result<void> evaluate(grammar::Token<Kind>, Parser& parser, AST&, State&, Value& value) {
            auto token = parser.expect(Kind);
            if (!token) {
                return std::unexpected(token.error());
            }
            if constexpr (std::is_same_v<Value, frontend::Token::Symbol>) {
                value = token->text;
            } else if constexpr (std::is_integral_v<Value>) {
                const std::string_view text = parser.text(*token);
                const bool hexadecimal = text.starts_with("0x") || text.starts_with("0X");
                const bool binary = text.starts_with("0b") || text.starts_with("0B");
                const bool floating = hexadecimal ? text.find_first_of(".pP") != std::string_view::npos
                                                  : text.find_first_of(".eE") != std::string_view::npos;
                if (floating) {
                    return std::unexpected(core::Error(
                        core::ErrorCode::UnsupportedFeature, parser.span(*token),
                        "Floating-point literals are recognized but not yet supported by this bootstrap compiler"));
                }

                unsigned base = 10;
                if (hexadecimal) {
                    base = 16;
                } else if (binary) {
                    base = 2;
                } else if (text.size() > 1 && text.front() == '0') {
                    base = 8;
                }

                const usize digit_start = hexadecimal || binary ? 2 : 0;
                const auto digit_value = [](char character) -> unsigned {
                    if (character >= '0' && character <= '9') {
                        return static_cast<unsigned>(character - '0');
                    }
                    if (character >= 'a' && character <= 'f') {
                        return static_cast<unsigned>(character - 'a') + 10;
                    }
                    if (character >= 'A' && character <= 'F') {
                        return static_cast<unsigned>(character - 'A') + 10;
                    }
                    return std::numeric_limits<unsigned>::max();
                };
                for (usize index = digit_start; index < text.size(); ++index) {
                    if (text[index] == '\'') {
                        if (index == digit_start || index + 1 >= text.size() || digit_value(text[index - 1]) >= base ||
                            digit_value(text[index + 1]) >= base) {
                            return std::unexpected(core::Error(core::ErrorCode::InvalidIntegerLiteral, parser.span(*token)));
                        }
                    } else if (digit_value(text[index]) >= base) {
                        return std::unexpected(core::Error(core::ErrorCode::InvalidIntegerLiteral, parser.span(*token)));
                    }
                }

                std::string digits = std::string();
                digits.reserve(text.size());
                for (const char character : text) {
                    if (character != '\'') {
                        digits.push_back(character);
                    }
                }
                if (hexadecimal || binary) {
                    digits.erase(0, 2);
                }

                auto [end, error] =
                    std::from_chars(digits.data(), digits.data() + digits.size(), value, static_cast<int>(base));
                if (error != std::errc{} || end != digits.data() + digits.size()) {
                    return std::unexpected(core::Error(core::ErrorCode::InvalidIntegerLiteral, parser.span(*token)));
                }
            }
            return {};
        }

        template <typename AST, typename State>
        core::Result<void> evaluate(grammar::Expression, Parser& parser, AST& ast, State&, Expr::ID& value) {
            auto result = parse_expression(parser, ast);
            if (!result) {
                return std::unexpected(result.error());
            }
            value = *result;
            return {};
        }

        template <typename AST, typename State>
        core::Result<void> evaluate(grammar::TypeName, Parser& parser, AST&, State&, TypeSyntax& value) {
            auto parsed = parse_type_name(parser);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            value = std::move(*parsed);
            return {};
        }

        template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, typename AST,
                  typename State>
        core::Result<void> evaluate(grammar::DelimitedList<Rule, Separator, Terminator> list, Parser& parser, AST& ast,
                                    State& state, std::vector<Expr::ID>& values) {
            while (!parser.eof() && !parser.check(Terminator)) {
                Expr::ID value{};
                auto result = evaluate(list.rule, parser, ast, state, value);
                if (!result) {
                    return std::unexpected(result.error());
                }
                values.push_back(value);
                if (!parser.match(Separator)) {
                    break;
                }
            }
            return {};
        }

        inline core::Result<TypeSyntax> parse_type_name(Parser& parser) {
            TypeSyntax type;
            bool is_const = false;
            bool is_mutable = false;
            while (parser.check(frontend::Token::Kind::kw_const) || parser.check(frontend::Token::Kind::kw_mut)) {
                const bool qualifier_is_const = parser.match(frontend::Token::Kind::kw_const);
                if (!qualifier_is_const) {
                    parser.match(frontend::Token::Kind::kw_mut);
                }
                if (qualifier_is_const ? (is_const || is_mutable) : (is_mutable || is_const)) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "A type cannot have repeated or conflicting mutability qualifiers"));
                }
                is_const = qualifier_is_const;
                is_mutable = !qualifier_is_const;
            }
            auto kind = parser.peek_kind();
            bool is_type = false;
            if (kind) {
                for (auto candidate : grammar::type_name_kinds) {
                    is_type = is_type || *kind == candidate;
                }
            }
            if (!is_type) {
                return std::unexpected(
                    core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected a type name"));
            }
            auto token = parser.consume();
            if (!token) {
                return std::unexpected(token.error());
            }
            std::string spelling(parser.text(*token));
            bool explicitly_qualified = false;
            while (parser.match(frontend::Token::Kind::punc_coloncolon)) {
                auto component = parser.expect(frontend::Token::Kind::identifier);
                if (!component) return std::unexpected(component.error());
                spelling += "::";
                spelling += parser.text(*component);
                explicitly_qualified = true;
            }
            const core::BuiltinType builtin = core::find_builtin_type(spelling);
            const frontend::Token::Symbol type_symbol = explicitly_qualified
                                                            ? parser.intern_name(spelling)
                                                            : parser.qualify_symbol(token->text);
            type = builtin == core::BuiltinType::none ? TypeSyntax(spelling, type_symbol) : TypeSyntax(builtin);
            if (!explicitly_qualified) {
                if (const auto parameter = parser.find_template_parameter(token->text)) {
                type.template_parameter = *parameter;
                }
            }
            const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(type.name);
            if (parser.match(frontend::Token::Kind::punc_lchevron)) {
                auto token_decomposition = parser.template_angle_token_scope();
                type.has_template_argument_list = true;
                if (!parser.match(frontend::Token::Kind::punc_rchevron)) {
                    do {
                        auto argument = parse_type_name(parser);
                        if (!argument) {
                            return std::unexpected(argument.error());
                        }
                        if (parser.check(frontend::Token::Kind::punc_ellipsis)) {
                            auto pack_expansion = parser.expect(frontend::Token::Kind::punc_ellipsis);
                            if (!pack_expansion) {
                                return std::unexpected(pack_expansion.error());
                            }
                            if (!argument->template_parameter ||
                                !parser.is_template_parameter_pack(*argument->template_parameter) ||
                                argument->pointer_depth != 0 || !argument->type_arguments.empty() ||
                                !argument->array_extents.empty() || argument->qualifiers != TypeQualifiers{} ||
                                argument->binding_constness != BindingConstness::mutable_binding ||
                                !argument->alias_spelling.empty() || !argument->alias_arguments.empty() ||
                                !argument->alias_provenance.empty()) {
                                return std::unexpected(
                                    core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*pack_expansion),
                                                "Only standalone type parameter packs can be expanded in type arguments"));
                            }
                            argument->template_pack_expansion = true;
                        }
                        type.type_arguments.push_back(std::move(*argument));
                    } while (parser.match(frontend::Token::Kind::punc_comma));
                    auto close = parser.expect(frontend::Token::Kind::punc_rchevron);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                }
                if (intrinsic) {
                    type.intrinsic_type = intrinsic->id;
                }
            }
            if (intrinsic) {
                type.intrinsic_type = intrinsic->id;
                if (type.type_arguments.empty()) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "An intrinsic type requires its type arguments"));
                }
                if (type.type_arguments.size() != intrinsic->argument_count) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "Wrong number of type arguments for intrinsic type " + type.name));
                }
            }
            while (parser.match(frontend::Token::Kind::punc_star)) {
                ++type.pointer_depth;
            }
            if (parser.match(frontend::Token::Kind::punc_ampersand)) {
                type.reference_kind = ReferenceKind::ordinary;
            } else if (parser.match(frontend::Token::Kind::punc_dollar)) {
                type.reference_kind = ReferenceKind::temporary;
            }
            if (type.reference_kind != ReferenceKind::none && type.builtin == core::BuiltinType::void_type &&
                type.pointer_depth == 0) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                   "A reference type cannot designate void"));
            }
            type.qualifiers.object_constness = is_const || (!is_mutable &&
                (type.pointer_depth > 0 || type.reference_kind != ReferenceKind::none))
                                                   ? ObjectConstness::const_object
                                                   : ObjectConstness::mutable_object;
            type.qualifiers.access = is_mutable ? AccessQualification::mutable_access : AccessQualification::read_only;
            if (intrinsic && type.intrinsic_type &&
                !valid_intrinsic_type_application(*intrinsic, type.type_arguments.size(), type.qualifiers,
                                                  type.pointer_depth, type.array_extents)) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                   "Invalid qualifiers or declarator for intrinsic type " + type.name));
            }
            return type;
        }

        inline core::Result<TemplateParameterDecl> parse_type_template_parameter(Parser& parser, usize scope_start,
                                                                                 bool allow_pack) {
            using Kind = frontend::Token::Kind;
            if (!parser.match(Kind::kw_typename)) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                   "Value template parameters are not supported yet"));
            }
            const bool is_pack = parser.match(Kind::punc_ellipsis);
            if (is_pack && !allow_pack) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                   "Template parameter packs are not supported in this declaration"));
            }
            auto name = parser.expect(Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            if (parser.has_template_parameter_in_current_scope(name->text, scope_start)) {
                return std::unexpected(
                    core::Error(core::ErrorCode::SemanticError, parser.span(*name), "Duplicate template parameter name"));
            }
            std::optional<TypeSyntax> default_type;
            if (parser.match(Kind::punc_equal)) {
                if (is_pack) {
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                       "Type parameter packs cannot have defaults"));
                }
                auto parsed_default = parse_type_name(parser);
                if (!parsed_default) {
                    return std::unexpected(parsed_default.error());
                }
                default_type = std::move(*parsed_default);
            }
            const TemplateParameterId id = parser.declare_template_parameter(name->text, is_pack);
            return TemplateParameterDecl{id, name->text, parser.span(*name), std::move(default_type), is_pack};
        }

        template <typename AST>
        core::Result<std::pair<frontend::Token::Symbol, std::vector<TypeSyntax>>> parse_inline_concept(
            Parser& parser, AST& ast, core::SourceSpan start);

        template <typename AST>
        inline core::Result<ConstraintExpression> parse_constraint_expression(Parser& parser, AST& ast);

        template <typename AST>
        inline core::Result<ConstraintExpression> parse_constraint_primary(Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            if (parser.match(Kind::punc_lparen)) {
                auto expression = parse_constraint_expression(parser, ast);
                if (!expression) {
                    return std::unexpected(expression.error());
                }
                auto close = parser.expect(Kind::punc_rparen);
                if (!close) {
                    return std::unexpected(close.error());
                }
                expression->span.length = close->offset + close->length - expression->span.offset;
                return expression;
            }

            if (parser.check(Kind::kw_concept)) {
                const core::SourceSpan start = parser.current_span();
                parser.consume();
                auto inline_concept = parse_inline_concept(parser, ast, start);
                if (!inline_concept) return std::unexpected(inline_concept.error());
                ConstraintExpression expression;
                expression.concept_name.push_back(inline_concept->first);
                expression.type_arguments = std::move(inline_concept->second);
                expression.span = parser.span_from(start.offset);
                return expression;
            }

            ConstraintExpression expression;
            auto first_name = parser.expect(Kind::identifier);
            if (!first_name) {
                return std::unexpected(first_name.error());
            }
            expression.span = parser.span(*first_name);
            std::string concept_name(parser.text(*first_name));
            bool explicitly_qualified = false;
            while (parser.match(Kind::punc_coloncolon)) {
                auto component = parser.expect(Kind::identifier);
                if (!component) {
                    return std::unexpected(component.error());
                }
                concept_name += "::";
                concept_name += parser.text(*component);
                explicitly_qualified = true;
                expression.span.length = component->offset + component->length - expression.span.offset;
            }
            expression.concept_name.push_back(explicitly_qualified ? parser.intern_name(concept_name)
                                                                   : parser.qualify_symbol(first_name->text));
            if (parser.match(Kind::punc_lchevron)) {
                if (!parser.match(Kind::punc_rchevron)) {
                    do {
                        auto argument = parse_type_name(parser);
                        if (!argument) {
                            return std::unexpected(argument.error());
                        }
                        expression.type_arguments.push_back(std::move(*argument));
                    } while (parser.match(Kind::punc_comma));
                    auto close = parser.expect(Kind::punc_rchevron);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                    expression.span.length = close->offset + close->length - expression.span.offset;
                } else {
                    expression.span = parser.span_from(expression.span.offset);
                }
            }
            return expression;
        }

        template <typename AST>
        inline core::Result<ConstraintExpression> parse_constraint_conjunction(Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            auto left = parse_constraint_primary(parser, ast);
            if (!left) {
                return std::unexpected(left.error());
            }
            while (parser.match(Kind::punc_ampersandampersand)) {
                auto right = parse_constraint_primary(parser, ast);
                if (!right) {
                    return std::unexpected(right.error());
                }
                ConstraintExpression combined;
                combined.kind = ConstraintExpression::Kind::conjunction;
                combined.span = {left->span.offset, right->span.offset + right->span.length - left->span.offset};
                combined.left = std::make_shared<ConstraintExpression>(std::move(*left));
                combined.right = std::make_shared<ConstraintExpression>(std::move(*right));
                left = std::move(combined);
            }
            return left;
        }

        template <typename AST>
        inline core::Result<ConstraintExpression> parse_constraint_expression(Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            auto left = parse_constraint_conjunction(parser, ast);
            if (!left) {
                return std::unexpected(left.error());
            }
            while (parser.match(Kind::punc_pipepipe)) {
                auto right = parse_constraint_conjunction(parser, ast);
                if (!right) {
                    return std::unexpected(right.error());
                }
                ConstraintExpression combined;
                combined.kind = ConstraintExpression::Kind::disjunction;
                combined.span = {left->span.offset, right->span.offset + right->span.length - left->span.offset};
                combined.left = std::make_shared<ConstraintExpression>(std::move(*left));
                combined.right = std::make_shared<ConstraintExpression>(std::move(*right));
                left = std::move(combined);
            }
            return left;
        }

        template <auto Member, typename Rule, typename AST, typename State>
        core::Result<void> evaluate(grammar::Capture<Member, Rule> capture, Parser& parser, AST& ast, State& state,
                                    std::monostate&) {
            return evaluate(capture.rule, parser, ast, state, state.*Member);
        }

        template <std::size_t Index, typename... Rules, typename AST, typename State>
        core::Result<void> evaluate_sequence(const grammar::Sequence<Rules...>& sequence, Parser& parser, AST& ast,
                                             State& state) {
            if constexpr (Index == sizeof...(Rules)) {
                return {};
            } else {
                std::monostate ignored;
                auto result = evaluate(std::get<Index>(sequence.rules), parser, ast, state, ignored);
                if (!result) {
                    return std::unexpected(result.error());
                }
                return evaluate_sequence<Index + 1>(sequence, parser, ast, state);
            }
        }

        template <typename... Rules, typename AST, typename State>
        core::Result<void> evaluate(grammar::Sequence<Rules...> sequence, Parser& parser, AST& ast, State& state,
                                    std::monostate&) {
            return evaluate_sequence<0>(sequence, parser, ast, state);
        }

        template <typename Rule, typename AST, typename State, typename Value>
        core::Result<void> evaluate(const Rule&, Parser&, AST&, State&, Value&) {
            static_assert(sizeof(Rule) == 0, "Unsupported grammar rule or capture type");
            std::unreachable();
        }

        template <typename Node, typename AST>
        core::Result<Expr::ID> parse_node(Parser& parser, AST& ast) {
            if constexpr (requires { Node::parse(parser, ast); }) {
                return Node::parse(parser, ast);
            } else {
                Node node{};
                std::monostate ignored;
                auto result = evaluate(Node::grammar, parser, ast, node, ignored);
                if (!result) {
                    return std::unexpected(result.error());
                }
                return ast.template emplace<Node>(std::move(node));
            }
        }

        inline constexpr usize token_kind_count = static_cast<usize>(frontend::Token::Kind::punc_ellipsis) + 1;

        struct TrieNode {
            std::array<int, token_kind_count> edges{};
            int handler = -1;
            TrieNode() { edges.fill(-1); }
        };

        template <typename... Exprs>
        struct Dispatch {
            using AST = AbstractSyntaxTree<Exprs...>;
            using Handler = core::Result<Expr::ID> (*)(Parser&, AST&);
            using PrefixMatcher = bool (*)(Parser&);

            struct ParseDecision {
                Handler handler = nullptr;
                Parser::ClassificationCheckpoint checkpoint;
            };

            struct Registry {
                std::vector<TrieNode> nodes{TrieNode{}};
                std::vector<Handler> handlers;
                std::vector<std::pair<PrefixMatcher, Handler>> special_handlers;

                int child(int node, frontend::Token::Kind kind) {
                    auto& edge = nodes[static_cast<usize>(node)].edges[static_cast<usize>(kind)];
                    if (edge < 0) {
                        const int next = static_cast<int>(nodes.size());
                        edge = next;
                        nodes.emplace_back();
                        return next;
                    }
                    return edge;
                }

                template <frontend::Token::Kind Kind>
                bool insert(grammar::Token<Kind>, int& node) {
                    if constexpr (Kind == frontend::Token::Kind::none) {
                        return false;
                    } else {
                        node = child(node, Kind);
                        return true;
                    }
                }
                bool insert(grammar::Expression, int&) { return false; }
                bool insert(grammar::CompoundBlock, int&) { return false; }
                bool insert(grammar::TypeName, int& node) {
                    const int parent = node;
                    const int next = static_cast<int>(nodes.size());
                    nodes.emplace_back();
                    for (auto kind : grammar::type_name_kinds) {
                        // Identifier type names are resolved against declarations in the enclosing scope.
                        if (kind != frontend::Token::Kind::identifier) {
                            nodes[static_cast<usize>(parent)].edges[static_cast<usize>(kind)] = next;
                        }
                    }
                    node = next;
                    return false;
                }
                template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator>
                bool insert(grammar::DelimitedList<Rule, Separator, Terminator>, int&) {
                    return false;
                }
                template <auto Member, typename Rule>
                bool insert(grammar::Capture<Member, Rule> capture, int& node) {
                    return insert(capture.rule, node);
                }
                template <std::size_t Index, typename... Rules>
                bool insert_sequence(const grammar::Sequence<Rules...>& sequence, int& node) {
                    if constexpr (Index == sizeof...(Rules)) {
                        return true;
                    } else if (!insert(std::get<Index>(sequence.rules), node)) {
                        return false;
                    } else {
                        return insert_sequence<Index + 1>(sequence, node);
                    }
                }
                template <typename... Rules>
                bool insert(grammar::Sequence<Rules...> sequence, int& node) {
                    return insert_sequence<0>(sequence, node);
                }

                template <typename Node>
                void add() {
                    if constexpr (requires(Parser& parser) { Node::matches_special_prefix(parser); }) {
                        special_handlers.emplace_back(&Node::matches_special_prefix, &parse_node<Node, AST>);
                    }
                    if constexpr (requires { Node::grammar; }) {
                        if (is_disabled_grammar(Node::grammar)) {
                            return;
                        }
                    }
                    const int handler_index = static_cast<int>(handlers.size());
                    handlers.push_back(&parse_node<Node, AST>);
                    int node = 0;
                    insert(Node::grammar, node);
                    if (nodes[static_cast<usize>(node)].handler >= 0) {
                        throw std::logic_error("Ambiguous identical grammar productions");
                    }
                    nodes[static_cast<usize>(node)].handler = handler_index;
                }

                template <frontend::Token::Kind Kind>
                static constexpr bool is_disabled_grammar(grammar::Token<Kind>) {
                    return Kind == frontend::Token::Kind::none;
                }
                template <typename Rule>
                static constexpr bool is_disabled_grammar(const Rule&) {
                    return false;
                }

                Registry() { (add<Exprs>(), ...); }
            };

            static const Registry& registry() {
                static const Registry value;
                return value;
            }

            static core::Result<ParseDecision> classify(Parser& parser) {
                const auto& grammar = registry();
                std::optional<Handler> selected_special;
                for (const auto& [matches_prefix, handler] : grammar.special_handlers) {
                    const Parser::ClassificationCheckpoint before = parser.classification_checkpoint();
                    const bool matches = matches_prefix(parser);
                    if (!(before == parser.classification_checkpoint())) {
                        throw std::logic_error("A syntax prefix matcher changed parser state");
                    }
                    if (matches) {
                        if (selected_special) {
                            return std::unexpected(core::Error(core::ErrorCode::AmbiguousSyntax,
                                                               parser.current_span(),
                                                               "More than one parser matches this syntax prefix"));
                        }
                        selected_special = handler;
                    }
                }
                if (selected_special) {
                    return ParseDecision{*selected_special, parser.classification_checkpoint()};
                }

                int node = 0;
                int selected = grammar.nodes[0].handler;
                for (usize offset = 0;; ++offset) {
                    auto kind = parser.peek_kind(offset);
                    if (!kind) {
                        break;
                    }
                    const int next = grammar.nodes[static_cast<usize>(node)].edges[static_cast<usize>(*kind)];
                    if (next < 0) {
                        break;
                    }
                    node = next;
                    const int handler = grammar.nodes[static_cast<usize>(node)].handler;
                    if (handler >= 0) {
                        selected = handler;
                    }
                }
                if (selected < 0) {
                    return std::unexpected(core::Error(core::ErrorCode::UnregisteredExpression, parser.current_span()));
                }

                return ParseDecision{grammar.handlers[static_cast<usize>(selected)], parser.classification_checkpoint()};
            }

            static core::Result<Expr::ID> parse_selected(const ParseDecision& decision, Parser& parser, AST& ast) {
                if (decision.handler == nullptr || !(decision.checkpoint == parser.classification_checkpoint())) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "Parser state changed after syntax classification"));
                }

                const Parser::Position before = parser.position();
                auto id = decision.handler(parser, ast);

                if (!id) {
                    return std::unexpected(id.error());
                }
                if (parser.position() == before) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Parser made no progress"));
                }

                return id;
            }
        };

        template <typename AST, typename State>
        core::Result<void> evaluate(grammar::CompoundBlock, Parser& parser, AST& ast, State&, std::vector<Expr::ID>& body) {
            auto source_directives = parser.source_directives(false);
            auto open = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open) {
                return std::unexpected(open.error());
            }

            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                const Parser::Position before = parser.position();
                auto parsed = parse_statement(parser, ast);
                if (!parsed) {
                    parser.report(std::move(parsed.error()));
                    const Parser::Position before_synchronize = parser.position();
                    parser.synchronize();
                    if (parser.position() == before_synchronize && parser.position() == before && !parser.eof() &&
                        !parser.check(frontend::Token::Kind::punc_rbrace)) {
                        auto consumed = parser.consume();
                        if (!consumed) {
                            parser.report(std::move(consumed.error()));
                        }
                    }
                    continue;
                }
                body.push_back(*parsed);
            }

            auto close = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close) {
                return std::unexpected(close.error());
            }
            return {};
        }

        inline int binary_precedence(frontend::Token::Kind kind) {
            using Kind = frontend::Token::Kind;
            switch (kind) {
            case Kind::punc_equal:
            case Kind::punc_plusequal:
            case Kind::punc_minusequal:
            case Kind::punc_starequal:
            case Kind::punc_slashequal:
            case Kind::punc_percentequal:
            case Kind::punc_ampersandequal:
            case Kind::punc_pipeequal:
            case Kind::punc_caretequal:
            case Kind::punc_lchevron_lchevron_equal:
            case Kind::punc_rchevron_rchevron_equal:
                return 0;
            case Kind::punc_pipepipe:
                return 2;
            case Kind::punc_ampersandampersand:
                return 3;
            case Kind::punc_pipe:
                return 4;
            case Kind::punc_caret:
                return 5;
            case Kind::punc_ampersand:
                return 6;
            case Kind::punc_equalequal:
            case Kind::punc_exclamationequal:
                return 7;
            case Kind::punc_lchevron:
            case Kind::punc_rchevron:
            case Kind::punc_lchevron_equal:
            case Kind::punc_rchevron_equal:
                return 8;
            case Kind::punc_spaceship:
                return 9;
            case Kind::punc_lchevron_lchevron:
            case Kind::punc_rchevron_rchevron:
                return 10;
            case Kind::punc_plus:
            case Kind::punc_minus:
                return 11;
            case Kind::punc_star:
            case Kind::punc_slash:
            case Kind::punc_percent:
                return 12;
            default:
                return -1;
            }
        }

        template <typename AST>
        core::Result<Expr::ID> parse_result_dispatch_suffix(Parser& parser, AST& ast, Expr::ID operand) {
            auto operator_token = parser.expect(frontend::Token::Kind::punc_questionquestion);
            if (!operator_token) return std::unexpected(operator_token.error());

            ResultDispatchExpr dispatch;
            dispatch.operand = operand;
            bool compound = parser.check(frontend::Token::Kind::punc_lbrace);
            if (parser.check(frontend::Token::Kind::punc_lparen)) {
                auto open = parser.expect(frontend::Token::Kind::punc_lparen);
                if (!open) return std::unexpected(open.error());
                auto type = parse_type_name(parser);
                if (!type) return std::unexpected(type.error());
                auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                if (!close) return std::unexpected(close.error());
                if (parser.check(frontend::Token::Kind::punc_lbrace)) {
                    dispatch.explicit_result_type = std::move(*type);
                    compound = true;
                } else {
                    dispatch.abbreviated_type = std::move(*type);
                }
            } else if (!compound) {
                auto type = parse_type_name(parser);
                if (!type) return std::unexpected(type.error());
                dispatch.abbreviated_type = std::move(*type);
            }

            if (compound) {
                auto open = parser.expect(frontend::Token::Kind::punc_lbrace);
                if (!open) return std::unexpected(open.error());
                while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                    ResultDispatchExpr::Branch branch;
                    if (parser.match(frontend::Token::Kind::kw_default)) {
                        // A default branch has no alternative payload binding.
                    } else {
                        auto case_keyword = parser.expect(frontend::Token::Kind::kw_case);
                        if (!case_keyword) return std::unexpected(case_keyword.error());
                        auto type = parse_type_name(parser);
                        if (!type) return std::unexpected(type.error());
                        branch.alternative = std::move(*type);
                        if (parser.check(frontend::Token::Kind::identifier)) {
                            auto binding = parser.consume();
                            if (!binding) return std::unexpected(binding.error());
                            branch.binding = binding->text;
                        }
                    }
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) return std::unexpected(colon.error());
                    auto statement = parse_statement(parser, ast);
                    if (!statement) return std::unexpected(statement.error());
                    branch.statement = *statement;
                    dispatch.branches.push_back(std::move(branch));
                }
                auto close = parser.expect(frontend::Token::Kind::punc_rbrace);
                if (!close) return std::unexpected(close.error());
            }

            return ast.template emplace<ResultDispatchExpr>(std::move(dispatch));
        }

        template <typename AST>
        core::Result<Expr::ID> parse_binary_expression(Parser& parser, AST& ast, int minimum_precedence) {
            core::Result<Expr::ID> left =
                std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span()));
            const bool requests_mutable_access = parser.match(frontend::Token::Kind::punc_at);
            const auto next_kind = parser.peek_kind();
            bool cast_expression = false;
            if (next_kind == frontend::Token::Kind::punc_lparen) {
                auto token_decomposition = parser.template_angle_token_scope();
                usize type_offset = 1;
                while (parser.peek_kind(type_offset) == frontend::Token::Kind::kw_const ||
                       parser.peek_kind(type_offset) == frontend::Token::Kind::kw_mut) {
                    ++type_offset;
                }
                const auto type_kind = parser.peek_kind(type_offset);
                bool known_type = false;
                if (type_kind) {
                    for (const frontend::Token::Kind candidate : grammar::type_name_kinds) {
                        if (*type_kind == candidate && *type_kind != frontend::Token::Kind::kw_const &&
                            *type_kind != frontend::Token::Kind::kw_mut && *type_kind != frontend::Token::Kind::identifier) {
                            known_type = true;
                            break;
                        }
                    }
                    if (*type_kind == frontend::Token::Kind::identifier) {
                        const std::string_view type_name = parser.text(parser.peek(type_offset));
                        for (const auto& declaration : ast.template pool<ClassDecl>()) {
                            if (parser.token_buffer().string_interner().find(declaration.name) == type_name) {
                                known_type = true;
                                break;
                            }
                        }
                        known_type = known_type || detail::is_declared_type_alias(parser.token_buffer(), type_name);
                        known_type = known_type || parser.find_template_parameter(parser.peek(type_offset).text).has_value();
                    }
                }
                if (known_type) {
                    ++type_offset;
                    if (const auto after_arguments = detail::skip_type_template_arguments(parser, type_offset)) {
                        type_offset = *after_arguments;
                    } else {
                        known_type = false;
                    }
                }
                if (known_type) {
                    while (parser.peek_kind(type_offset) == frontend::Token::Kind::punc_star) {
                        ++type_offset;
                    }
                    if (parser.peek_kind(type_offset) == frontend::Token::Kind::punc_rparen) {
                        ++type_offset;
                        const auto operand_kind = parser.peek_kind(type_offset);
                        cast_expression = operand_kind && *operand_kind != frontend::Token::Kind::punc_semicolon &&
                                          *operand_kind != frontend::Token::Kind::punc_comma &&
                                          *operand_kind != frontend::Token::Kind::punc_colon &&
                                          *operand_kind != frontend::Token::Kind::punc_rparen &&
                                          *operand_kind != frontend::Token::Kind::punc_rbracket;
                    }
                }
            }
            if (cast_expression) {
                auto open = parser.expect(frontend::Token::Kind::punc_lparen);
                if (!open) {
                    return std::unexpected(open.error());
                }
                auto target_type = parse_type_name(parser);
                if (!target_type) {
                    return std::unexpected(target_type.error());
                }
                auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                if (!close) {
                    return std::unexpected(close.error());
                }
                auto operand = parse_binary_expression(parser, ast, 13);
                if (!operand) {
                    return std::unexpected(operand.error());
                }
                left = ast.template emplace<CastExpr>(CastExpr{std::move(*target_type), *operand});
            } else if (next_kind &&
                       (*next_kind == frontend::Token::Kind::punc_plus || *next_kind == frontend::Token::Kind::punc_minus ||
                        *next_kind == frontend::Token::Kind::punc_plusplus ||
                        *next_kind == frontend::Token::Kind::punc_minusminus ||
                        *next_kind == frontend::Token::Kind::punc_star ||
                        *next_kind == frontend::Token::Kind::punc_ampersand ||
                        *next_kind == frontend::Token::Kind::punc_dollar ||
                        *next_kind == frontend::Token::Kind::punc_exclamation ||
                        *next_kind == frontend::Token::Kind::punc_tilde)) {
                auto operation = parser.consume();
                if (!operation) {
                    return std::unexpected(operation.error());
                }
                auto operand = parse_binary_expression(parser, ast, 13);
                if (!operand) {
                    return std::unexpected(operand.error());
                }
                left = ast.template emplace<UnaryExpr>(UnaryExpr{operation->kind, *operand});
            } else if (next_kind == frontend::Token::Kind::kw_public ||
                       next_kind == frontend::Token::Kind::kw_protected ||
                       next_kind == frontend::Token::Kind::kw_private) {
                MemberAccess access = MemberAccess::public_access;
                if (next_kind == frontend::Token::Kind::kw_protected) access = MemberAccess::protected_access;
                if (next_kind == frontend::Token::Kind::kw_private) access = MemberAccess::private_access;
                auto access_keyword = parser.consume();
                if (!access_keyword) return std::unexpected(access_keyword.error());
                auto qualified = parse_binary_expression(parser, ast, 13);
                if (!qualified) return std::unexpected(qualified.error());
                if (ast.template is<MemberExpr>(*qualified)) {
                    ast.template get<MemberExpr>(*qualified).access = access;
                } else if (ast.template is<MemberCallExpr>(*qualified)) {
                    ast.template get<MemberCallExpr>(*qualified).access = access;
                } else {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "An access qualifier must precede a member access"));
                }
                left = *qualified;
            } else if (parser.match(frontend::Token::Kind::punc_lparen)) {
                left = parse_expression(parser, ast);
                if (!left) {
                    return std::unexpected(left.error());
                }
                auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                if (!close) {
                    return std::unexpected(close.error());
                }
            } else if (next_kind == frontend::Token::Kind::kw_this) {
                auto name = parser.expect(frontend::Token::Kind::kw_this);
                if (!name) {
                    return std::unexpected(name.error());
                }
                left = ast.template emplace<NameExpr>(NameExpr{name->text, parser.span(*name)});
            } else if (next_kind == frontend::Token::Kind::kw_sizeof ||
                       next_kind == frontend::Token::Kind::kw_alignof) {
                const bool alignment = *next_kind == frontend::Token::Kind::kw_alignof;
                auto keyword = parser.consume();
                if (!keyword) return std::unexpected(keyword.error());
                auto open = parser.expect(frontend::Token::Kind::punc_lparen);
                if (!open) return std::unexpected(open.error());
                auto type = parse_type_name(parser);
                if (!type) return std::unexpected(type.error());
                auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                if (!close) return std::unexpected(close.error());
                left = ast.template emplace<TypeTraitExpr>(
                    TypeTraitExpr{alignment ? TypeTraitExpr::Kind::alignment : TypeTraitExpr::Kind::size,
                                  std::move(*type)});
            } else if (next_kind && [&] {
                           for (const auto candidate : grammar::type_name_kinds) {
                               if (candidate == *next_kind) {
                                   const auto token = parser.peek();
                                   return core::find_integer_type(core::find_builtin_type(parser.text(token))).has_value();
                               }
                           }
                           return false;
                       }()) {
                auto type_token = parser.consume();
                if (!type_token) return std::unexpected(type_token.error());
                const core::BuiltinType builtin = core::find_builtin_type(parser.text(*type_token));
                if (!parser.match(frontend::Token::Kind::punc_coloncolon)) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*type_token),
                                                       "An integer type in an expression must qualify 'min' or 'max'"));
                }
                auto member = parser.expect(frontend::Token::Kind::identifier);
                if (!member) return std::unexpected(member.error());
                const std::string_view member_name = parser.text(*member);
                if (member_name != "min" && member_name != "max") {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*member),
                                                       "Expected integer primitive meta value 'min' or 'max'"));
                }
                left = ast.template emplace<IntegerMetaValueExpr>(IntegerMetaValueExpr{builtin, member_name == "max"});
            } else {
                left = [&]<typename... Ts>(std::tuple<Ts...>*) {
                    using ExpressionDispatch = Dispatch<Ts...>;
                    auto decision = ExpressionDispatch::classify(parser);
                    if (!decision) {
                        return core::Result<Expr::ID>(std::unexpected(decision.error()));
                    }
                    return ExpressionDispatch::parse_selected(*decision, parser, ast);
                }(static_cast<typename AST::Types*>(nullptr));
                if (!left) {
                    return std::unexpected(left.error());
                }
            }

            left = parse_member_access(parser, ast, *left, requests_mutable_access);
            if (!left) {
                return std::unexpected(left.error());
            }

            while (parser.check(frontend::Token::Kind::punc_plusplus) ||
                   parser.check(frontend::Token::Kind::punc_minusminus)) {
                auto operation = parser.consume();
                if (!operation) {
                    return std::unexpected(operation.error());
                }
                left = ast.template emplace<UnaryExpr>(UnaryExpr{operation->kind, *left, true});
            }

            while (!parser.eof()) {
                const auto kind = parser.peek_kind();
                if (!kind) {
                    break;
                }
                if (*kind == frontend::Token::Kind::punc_questionquestion) {
                    auto dispatched = parse_result_dispatch_suffix(parser, ast, *left);
                    if (!dispatched) return std::unexpected(dispatched.error());
                    left = *dispatched;
                    continue;
                }
                if (*kind == frontend::Token::Kind::punc_question && minimum_precedence <= 1) {
                    left = parse_conditional_expression(parser, ast, *left);
                    if (!left) {
                        return std::unexpected(left.error());
                    }
                    continue;
                }
                const int precedence = binary_precedence(*kind);
                if (precedence < minimum_precedence) {
                    break;
                }
                auto operation = parser.consume();
                if (!operation) {
                    return std::unexpected(operation.error());
                }
                const bool assignment = precedence == 0;
                auto right = parse_binary_expression(parser, ast, assignment ? 0 : precedence + 1);
                if (!right) {
                    return std::unexpected(right.error());
                }
                if (assignment) {
                    left = ast.template emplace<AssignmentExpr>(AssignmentExpr{*left, operation->kind, *right});
                } else {
                    left = ast.template emplace<BinaryExpr>(BinaryExpr{*left, operation->kind, *right});
                }
            }
            return left;
        }

        template <typename AST>
        core::Result<Expr::ID> parse_expression(Parser& parser, AST& ast) {
            const usize start = parser.current_span().offset;
            auto left = parse_assignment_expression(parser, ast);
            if (!left) {
                return std::unexpected(left.error());
            }
            while (parser.match(frontend::Token::Kind::punc_comma)) {
                auto right = parse_assignment_expression(parser, ast);
                if (!right) {
                    return std::unexpected(right.error());
                }
                left = ast.template emplace<BinaryExpr>(BinaryExpr{*left, frontend::Token::Kind::punc_comma, *right});
            }
            left->span = parser.span_from(start);
            return left;
        }

        template <typename AST>
        core::Result<Expr::ID> parse_assignment_expression(Parser& parser, AST& ast) {
            return parse_binary_expression(parser, ast, 0);
        }

    } // namespace detail

    template <typename AST>
    struct ParseResult {
        AST ast;
        core::Diagnostics diagnostics;
        explicit operator bool() const noexcept { return diagnostics.ok(); }
    };

    template <typename... Exprs>
    void parse_into(const frontend::TokenBuffer& tokens, AbstractSyntaxTree<Exprs...>& ast, core::Diagnostics& diagnostics,
                    core::SourceFileId source_file = {}) {
        detail::Parser parser(tokens, diagnostics, source_file);
        auto source_directives = parser.source_directives(true);

        while (!parser.eof()) {
            const core::SourceSpan start_span = parser.current_span();
            auto before = parser.position();
            using TopLevelDispatch = detail::Dispatch<Exprs...>;
            auto decision = TopLevelDispatch::classify(parser);
            auto parsed = decision ? TopLevelDispatch::parse_selected(*decision, parser, ast)
                                   : core::Result<Expr::ID>(std::unexpected(decision.error()));
            if (!parsed) {
                parser.report(std::move(parsed.error()));
                parser.synchronize();
            } else {
                bool top_level_declaration = false;
                (
                    [&] {
                        if constexpr (std::is_same_v<Exprs, VariableDecl> || std::is_same_v<Exprs, VariableDeclGroup> ||
                                      std::is_same_v<Exprs, ClassDecl> || std::is_same_v<Exprs, TypeAliasDecl> ||
                                      std::is_same_v<Exprs, ConceptDecl> || std::is_same_v<Exprs, FunctionDecl> ||
                                      std::is_same_v<Exprs, OperatorDecl> || std::is_same_v<Exprs, ExternalFunctionDecl> ||
                                      std::is_same_v<Exprs, SourceDirective> || std::is_same_v<Exprs, ExportDecl> ||
                                      std::is_same_v<Exprs, ModuleDecl> || std::is_same_v<Exprs, NamespaceDecl>) {
                            top_level_declaration = top_level_declaration || ast.template is<Exprs>(*parsed);
                        }
                    }(),
                    ...);
                if (!top_level_declaration) {
                    const core::SourceSpan span = parsed->span.length > 0 ? parsed->span : start_span;
                    parser.report(
                        core::Error(core::ErrorCode::UnexpectedToken, span, "Expected a declaration at file scope"));
                } else {
                    ast.top_level_declarations.push_back(*parsed);
                }
            }
            if (!parser.eof() && parser.position() == before) {
                auto consumed = parser.consume();
                if (!consumed) {
                    parser.report(std::move(consumed.error()));
                }
            }
        }
    }

    template <typename... Exprs>
    ParseResult<AbstractSyntaxTree<Exprs...>> parse(const frontend::TokenBuffer& tokens,
                                                    core::SourceFileId source_file = {}) {
        ParseResult<AbstractSyntaxTree<Exprs...>> result;
        parse_into(tokens, result.ast, result.diagnostics, source_file);
        return result;
    }

} // namespace intermediate
