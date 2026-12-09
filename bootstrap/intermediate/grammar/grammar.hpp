#pragma once

#include "frontend/token.hpp"

#include <array>
#include <tuple>

namespace intermediate::grammar {

    template <frontend::Token::Kind Kind>
    struct Token {
        static constexpr auto kind = Kind;
    };
    struct Expression {};
    struct TypeName {};
    struct CompoundBlock {};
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
