#pragma once

#include "intermediate/grammar/grammar.hpp"

namespace intermediate::grammar {

    inline constexpr auto primitive_type_keyword =
        alternative(token<frontend::Token::Kind::kw_void>(), token<frontend::Token::Kind::kw_bool>(), token<frontend::Token::Kind::kw_i08>(),
                    token<frontend::Token::Kind::kw_i16>(), token<frontend::Token::Kind::kw_i32>(), token<frontend::Token::Kind::kw_i64>(),
                    token<frontend::Token::Kind::kw_i128>(), token<frontend::Token::Kind::kw_ptrdiff>(), token<frontend::Token::Kind::kw_u08>(),
                    token<frontend::Token::Kind::kw_u16>(), token<frontend::Token::Kind::kw_u32>(), token<frontend::Token::Kind::kw_u64>(),
                    token<frontend::Token::Kind::kw_u128>(), token<frontend::Token::Kind::kw_usize>(), token<frontend::Token::Kind::kw_f32>(),
                    token<frontend::Token::Kind::kw_f64>(), token<frontend::Token::Kind::kw_char>(), token<frontend::Token::Kind::kw_wchar>(),
                    token<frontend::Token::Kind::kw_wwchar>());

    inline constexpr auto template_argument_rule = alternative(
        capture<"type-template-argument">(type()), capture<"value-template-argument">(assignment_expression()),
        capture<"template-pack-expansion">(sequence(token<frontend::Token::Kind::identifier>(), token<frontend::Token::Kind::punc_ellipsis>())));

    inline constexpr auto template_argument_list_rule = with_context<TemplateAngleContextTag>(
        sequence(token<frontend::Token::Kind::punc_lchevron>(),
                 optional(capture<"template-arguments">(
                     delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rchevron>(template_argument_rule))),
                 token<frontend::Token::Kind::punc_rchevron>()));

    inline constexpr auto type_name_component_rule = capture<"type-name-component">(
        sequence(token<frontend::Token::Kind::identifier>(), optional(capture<"type-name-template-arguments">(template_argument_list()))));

    inline constexpr auto type_name_rule =
        capture<"type-name">(sequence(optional(token<frontend::Token::Kind::punc_coloncolon>()), type_name_component(),
                                      repeat(sequence(token<frontend::Token::Kind::punc_coloncolon>(), type_name_component()))));

    inline constexpr auto pack_index_rule =
        capture<"type-pack-index">(sequence(token<frontend::Token::Kind::identifier>(), token<frontend::Token::Kind::punc_lbracket>(), expression(),
                                            token<frontend::Token::Kind::punc_rbracket>()));

    inline constexpr auto type_atom_rule =
        capture<"type-atom">(alternative(capture<"primitive-type">(primitive_type_keyword), type_name(), pack_index()));

    inline constexpr auto established_type_rule =
        capture<"established-type">(sequence(type_atom_rule, repeat(capture<"pointer-type-suffix">(token<frontend::Token::Kind::punc_star>())),
                                             optional(capture<"reference-type-suffix">(alternative(token<frontend::Token::Kind::punc_ampersand>(),
                                                                                                   token<frontend::Token::Kind::punc_dollar>())))));

    inline constexpr auto type_rule = capture<"type">(alternative(
        established_type_rule,
        sequence(capture<"type-qualifier">(alternative(token<frontend::Token::Kind::kw_const>(), token<frontend::Token::Kind::kw_mut>())), type())));

    template <>
    struct GrammarDefinition<TypeNameComponentTag> {
        static constexpr auto rule() { return type_name_component_rule; }
    };

    template <>
    struct GrammarDefinition<TemplateArgumentListTag> {
        static constexpr auto rule() { return template_argument_list_rule; }
    };

    template <>
    struct GrammarDefinition<TypeNameTag> {
        static constexpr auto rule() { return type_name_rule; }
    };

    template <>
    struct GrammarDefinition<PackIndexTag> {
        static constexpr auto rule() { return pack_index_rule; }
    };

    template <>
    struct GrammarDefinition<TypeTag> {
        static constexpr auto rule() { return type_rule; }
    };

} // namespace intermediate::grammar
