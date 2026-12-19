#pragma once

#include "frontend/grammar/production.hpp"

namespace frontend::grammar {

struct language_rules {
    static Rule::ID logical_or_expression() { return Rule::ID{95}; }
    static Rule::ID logical_and_expression() { return Rule::ID{96}; }
    static Rule::ID bitwise_or_expression() { return Rule::ID{97}; }
    static Rule::ID bitwise_xor_expression() { return Rule::ID{98}; }
    static Rule::ID bitwise_and_expression() { return Rule::ID{99}; }
    static Rule::ID shift_expression() { return Rule::ID{100}; }

    static Rule::ID named_concept() { return Rule::ID{89}; }
    static Rule::ID entity_requirements() { return Rule::ID{90}; }
    static Rule::ID guarded_function() { return Rule::ID{91}; }
    static Rule::ID guard_disjunction() { return Rule::ID{92}; }
    static Rule::ID guard_conjunction() { return Rule::ID{93}; }
    static Rule::ID guard_primary() { return Rule::ID{94}; }
    static Rule::ID scoped_enum() { return Rule::ID{85}; }
    static Rule::ID enumerators() { return Rule::ID{86}; }
    static Rule::ID enumerator() { return Rule::ID{87}; }
    static Rule::ID enumerator_tail() { return Rule::ID{88}; }
    static Rule::ID translation_unit() { return Rule::ID{1}; }
    static Rule::ID declarations() { return Rule::ID{2}; }
    static Rule::ID function() { return Rule::ID{3}; }
    static Rule::ID parameters() { return Rule::ID{4}; }
    static Rule::ID parameter_tail() { return Rule::ID{5}; }
    static Rule::ID parameter() { return Rule::ID{6}; }
    static Rule::ID return_type() { return Rule::ID{7}; }
    static Rule::ID type() { return Rule::ID{8}; }
    static Rule::ID block() { return Rule::ID{9}; }
    static Rule::ID statements() { return Rule::ID{10}; }
    static Rule::ID statement() { return Rule::ID{11}; }
    static Rule::ID return_statement() { return Rule::ID{12}; }
    static Rule::ID expression() { return Rule::ID{13}; }
    static Rule::ID integer() { return Rule::ID{14}; }
    static Rule::ID reference() { return Rule::ID{15}; }
    static Rule::ID call() { return Rule::ID{16}; }
    static Rule::ID arguments() { return Rule::ID{17}; }
    static Rule::ID argument_tail() { return Rule::ID{18}; }
    static Rule::ID variable() { return Rule::ID{19}; }
    static Rule::ID source_registration() { return Rule::ID{20}; }
    static Rule::ID file_import() { return Rule::ID{21}; }
    static Rule::ID template_head() { return Rule::ID{22}; }
    static Rule::ID template_parameters() { return Rule::ID{23}; }
    static Rule::ID template_parameter() { return Rule::ID{24}; }
    static Rule::ID class_declaration() { return Rule::ID{25}; }
    static Rule::ID class_fields() { return Rule::ID{26}; }
    static Rule::ID class_field() { return Rule::ID{27}; }
    static Rule::ID type_alias() { return Rule::ID{28}; }
    static Rule::ID foreign_function() { return Rule::ID{29}; }
    static Rule::ID foreign_return_type() { return Rule::ID{30}; }
    static Rule::ID string_literal() { return Rule::ID{31}; }
    static Rule::ID expression_statement() { return Rule::ID{32}; }
    static Rule::ID qualified_name() { return Rule::ID{33}; }
    static Rule::ID qualified_name_tail() { return Rule::ID{34}; }
    static Rule::ID namespace_declaration() { return Rule::ID{35}; }
    static Rule::ID module_declaration() { return Rule::ID{36}; }
    static Rule::ID requires_clause() { return Rule::ID{37}; }
    static Rule::ID concept_requirements() { return Rule::ID{38}; }
    static Rule::ID type_atom() { return Rule::ID{39}; }
    static Rule::ID pointer_tail() { return Rule::ID{40}; }
    static Rule::ID return_type_tail() { return Rule::ID{41}; }
    static Rule::ID qualified_type_name() { return Rule::ID{42}; }
    static Rule::ID conditional_statement() { return Rule::ID{43}; }
    static Rule::ID else_clause() { return Rule::ID{44}; }
    static Rule::ID boolean_literal() { return Rule::ID{45}; }
    static Rule::ID constructor_function() { return Rule::ID{46}; }
    static Rule::ID constructor_initializers() { return Rule::ID{47}; }
    static Rule::ID constructor_initializer_tail() { return Rule::ID{48}; }
    static Rule::ID fallible_function() { return Rule::ID{49}; }
    static Rule::ID function_failure() { return Rule::ID{50}; }
    static Rule::ID failure_type_tail() { return Rule::ID{51}; }
    static Rule::ID equality_expression() { return Rule::ID{52}; }
    static Rule::ID null_literal() { return Rule::ID{53}; }
    static Rule::ID primary_expression() { return Rule::ID{54}; }
    static Rule::ID operator_function() { return Rule::ID{55}; }
    static Rule::ID member_call() { return Rule::ID{56}; }
    static Rule::ID prefix_expression() { return Rule::ID{57}; }
    static Rule::ID result_dispatch() { return Rule::ID{58}; }
    static Rule::ID dispatch_branches() { return Rule::ID{59}; }
    static Rule::ID dispatch_branch() { return Rule::ID{60}; }
    static Rule::ID discard_statement() { return Rule::ID{61}; }
    static Rule::ID raise_statement() { return Rule::ID{62}; }
    static Rule::ID yield_statement() { return Rule::ID{63}; }
    static Rule::ID template_type() { return Rule::ID{64}; }
    static Rule::ID type_arguments() { return Rule::ID{65}; }
    static Rule::ID type_argument_tail() { return Rule::ID{66}; }
    static Rule::ID destructor_function() { return Rule::ID{67}; }
    static Rule::ID deleted_function() { return Rule::ID{68}; }
    static Rule::ID member_access() { return Rule::ID{69}; }
    static Rule::ID subscript_expression() { return Rule::ID{70}; }
    static Rule::ID for_statement() { return Rule::ID{71}; }
    static Rule::ID for_initializer() { return Rule::ID{72}; }
    static Rule::ID relational_expression() { return Rule::ID{73}; }
    static Rule::ID additive_expression() { return Rule::ID{74}; }
    static Rule::ID assignment_expression() { return Rule::ID{75}; }
    static Rule::ID multiplicative_expression() { return Rule::ID{76}; }
    static Rule::ID while_statement() { return Rule::ID{77}; }
    static Rule::ID class_terminator() { return Rule::ID{78}; }
    static Rule::ID break_statement() { return Rule::ID{79}; }
    static Rule::ID continue_statement() { return Rule::ID{80}; }
    static Rule::ID function_type() { return Rule::ID{83}; }
    static Rule::ID function_type_parameters() { return Rule::ID{84}; }
    static Rule::ID marked_argument() { return Rule::ID{82}; }
    static Rule::ID function_result_type() { return Rule::ID{81}; }
};

inline Symbol token(Token::Kind kind) { return {SymbolKind::Token, kind, {}}; }
inline Symbol token(Token::Kind kind, Token::Kind split_from) { return {SymbolKind::Token, kind, {}, split_from}; }
inline Symbol rule(Rule::ID id) { return {SymbolKind::Rule, {}, id}; }

} // namespace frontend::grammar
