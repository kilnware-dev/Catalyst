#pragma once

#include "frontend/token.hpp"

#include <array>
#include <tuple>
#include <type_traits>

namespace intermediate::grammar {

    enum class Role : unsigned char { declaration = 1, statement = 2, expression = 4 };

    inline constexpr unsigned char declaration_role = static_cast<unsigned char>(Role::declaration);
    inline constexpr unsigned char statement_role = static_cast<unsigned char>(Role::statement);
    inline constexpr unsigned char expression_role = static_cast<unsigned char>(Role::expression);
    inline constexpr unsigned char declaration_statement_roles = declaration_role | statement_role;

    template <typename Rule, unsigned char Roles>
    struct Categorized {
        Rule rule;
        static constexpr unsigned char roles = Roles;
    };

    template <typename Rule>
    constexpr auto declaration(Rule rule) {
        return Categorized<Rule, declaration_role>{rule};
    }
    template <typename Rule>
    constexpr auto statement(Rule rule) {
        return Categorized<Rule, statement_role>{rule};
    }
    template <typename Rule>
    constexpr auto expression(Rule rule) {
        return Categorized<Rule, expression_role>{rule};
    }
    template <typename Rule>
    constexpr auto declaration_statement(Rule rule) {
        return Categorized<Rule, declaration_statement_roles>{rule};
    }

    template <typename Rule>
    struct Optional {
        Rule rule;
    };
    template <typename Rule>
    constexpr auto optional(Rule rule) {
        return Optional<Rule>{rule};
    }

    template <typename Rule>
    struct Repeat {
        Rule rule;
    };
    template <typename Rule>
    constexpr auto repeat(Rule rule) {
        return Repeat<Rule>{rule};
    }

    template <typename... Rules>
    struct Alternative {
        std::tuple<Rules...> rules;
    };
    template <typename... Rules>
    constexpr auto alternative(Rules... rules) {
        return Alternative<Rules...>{std::tuple<Rules...>{rules...}};
    }

    template <typename Rule>
    struct RoleMask {
        static constexpr unsigned char value = 0;
    };
    template <typename Rule, unsigned char Roles>
    struct RoleMask<Categorized<Rule, Roles>> {
        static constexpr unsigned char value = Roles;
    };
    template <typename Rule>
    inline constexpr unsigned char role_mask_v = RoleMask<std::remove_cvref_t<Rule>>::value;

    template <frontend::Token::Kind Kind>
    struct Token {
        static constexpr auto kind = Kind;
    };
    struct ExpressionTag {};
    struct TypeNameTag {};
    struct CompoundBlockTag {};
    template <typename Tag>
    struct Nonterminal {};
    using Expression = Nonterminal<ExpressionTag>;
    using TypeName = Nonterminal<TypeNameTag>;
    using CompoundBlock = Nonterminal<CompoundBlockTag>;
    template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator>
    struct DelimitedList {
        Rule rule;
    };
    template <auto Member, typename Rule>
    struct Capture {
        using RuleType = Rule;
        static constexpr auto member = Member;
        Rule rule;
    };
    template <typename... Rules>
    struct Sequence {
        std::tuple<Rules...> rules;
    };

    template <frontend::Token::Kind Kind>
    constexpr auto token() {
        return Token<Kind>{};
    }
    constexpr auto expression() { return Expression{}; }
    constexpr auto type_name() { return TypeName{}; }
    constexpr auto compound_block() { return CompoundBlock{}; }
    template <frontend::Token::Kind Separator, frontend::Token::Kind Terminator, typename Rule>
    constexpr auto delimited_list(Rule rule) {
        return DelimitedList<Rule, Separator, Terminator>{rule};
    }
    template <auto Member, typename Rule>
    constexpr auto capture(Rule rule) {
        return Capture<Member, Rule>{rule};
    }
    template <typename... Rules>
    constexpr auto sequence(Rules... rules) {
        return Sequence<Rules...>{std::tuple<Rules...>{rules...}};
    }

    inline constexpr auto type_name_kinds =
        std::array{frontend::Token::Kind::kw_const, frontend::Token::Kind::kw_mut,     frontend::Token::Kind::identifier,
                   frontend::Token::Kind::kw_bool,  frontend::Token::Kind::kw_char,    frontend::Token::Kind::kw_f32,
                   frontend::Token::Kind::kw_f64,   frontend::Token::Kind::kw_float,   frontend::Token::Kind::kw_i08,
                   frontend::Token::Kind::kw_i16,   frontend::Token::Kind::kw_i32,     frontend::Token::Kind::kw_i64,
                   frontend::Token::Kind::kw_i128,  frontend::Token::Kind::kw_ptrdiff, frontend::Token::Kind::kw_u08,
                   frontend::Token::Kind::kw_u16,   frontend::Token::Kind::kw_u32,     frontend::Token::Kind::kw_u64,
                   frontend::Token::Kind::kw_u128,  frontend::Token::Kind::kw_usize,   frontend::Token::Kind::kw_void,
                   frontend::Token::Kind::kw_wchar, frontend::Token::Kind::kw_wwchar};

} // namespace intermediate::grammar
