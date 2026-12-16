#include "frontend/ast/grammar.hpp"

#include "frontend/ast/decl/function.hpp"
#include "frontend/ast/decl/class.hpp"
#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/boolean.hpp"
#include "frontend/ast/expr/binary.hpp"
#include "frontend/ast/expr/nullptr.hpp"
#include "frontend/ast/expr/integer.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "frontend/ast/expr/string.hpp"
#include "frontend/ast/expr/size.hpp"
#include "frontend/ast/expr/new.hpp"
#include "frontend/ast/expr/unary.hpp"
#include "frontend/ast/stmt/expression.hpp"
#include "frontend/ast/stmt/block.hpp"
#include "frontend/ast/stmt/return.hpp"
#include "frontend/ast/stmt/conditional.hpp"
#include "frontend/ast/stmt/for.hpp"
#include "frontend/ast/stmt/discard.hpp"
#include "frontend/ast/stmt/loop_control.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast {

grammar::Grammar make_grammar() {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar::Grammar grammar;
    grammar.add({language_rules::translation_unit(), {rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {}});
    grammar.add({language_rules::declarations(), {rule(language_rules::scoped_enum()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::scoped_enum()), rule(language_rules::declarations())}});
    grammar.add({language_rules::scoped_enum(), {token(kind::kw_enum), token(kind::kw_class), token(kind::identifier), token(kind::punc_colon), rule(language_rules::type()), token(kind::punc_lbrace), rule(language_rules::enumerators()), token(kind::punc_rbrace), token(kind::punc_semicolon)}});
    grammar.add({language_rules::enumerators(), {}});
    grammar.add({language_rules::enumerators(), {rule(language_rules::enumerator()), rule(language_rules::enumerator_tail())}});
    grammar.add({language_rules::enumerator_tail(), {}});
    grammar.add({language_rules::enumerator_tail(), {token(kind::punc_comma), rule(language_rules::enumerators())}});
    grammar.add({language_rules::enumerator(), {token(kind::identifier)}});
    grammar.add({language_rules::enumerator(), {token(kind::identifier), token(kind::punc_equal), rule(language_rules::expression())}});

    grammar.add({language_rules::declarations(), {rule(language_rules::function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::fallible_function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::foreign_function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::class_declaration()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::type_alias()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::namespace_declaration()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::module_declaration()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::fallible_function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::foreign_function()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::class_declaration()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {token(kind::kw_export), rule(language_rules::type_alias()), rule(language_rules::declarations())}});
    grammar.add({language_rules::namespace_declaration(), {token(kind::kw_namespace), token(kind::identifier), token(kind::punc_lbrace),
        rule(language_rules::declarations()), token(kind::punc_rbrace)}});
    grammar.add({language_rules::module_declaration(), {token(kind::kw_module), token(kind::identifier), token(kind::punc_lbrace),
        rule(language_rules::declarations()), token(kind::punc_rbrace)}});
    grammar.add({language_rules::qualified_name(), {token(kind::identifier), rule(language_rules::qualified_name_tail())}});
    grammar.add({language_rules::qualified_type_name(), {token(kind::identifier), rule(language_rules::qualified_name_tail())}});
    grammar.add({language_rules::qualified_name_tail(), {}});
    grammar.add({language_rules::qualified_name_tail(), {token(kind::punc_coloncolon), token(kind::identifier),
        rule(language_rules::qualified_name_tail())}});
    grammar.add({language_rules::type_alias(), {token(kind::kw_using), token(kind::identifier), token(kind::punc_equal), rule(language_rules::type()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::declarations(), {rule(language_rules::source_registration()), rule(language_rules::declarations())}});
    grammar.add({language_rules::declarations(), {rule(language_rules::file_import()), rule(language_rules::declarations())}});
    grammar.add({language_rules::source_registration(), {token(kind::kw_include), token(kind::string_literal), token(kind::punc_semicolon)}});
    grammar.add({language_rules::source_registration(), {token(kind::kw_include), token(kind::punc_lchevron), token(kind::identifier),
        token(kind::punc_rchevron), token(kind::punc_semicolon)}});
    grammar.add({language_rules::file_import(), {token(kind::kw_import), token(kind::string_literal), token(kind::punc_semicolon)}});
    grammar.add({language_rules::file_import(), {token(kind::kw_export), token(kind::kw_import), token(kind::string_literal), token(kind::punc_semicolon)}});
    grammar.add({language_rules::file_import(), {token(kind::kw_import), token(kind::punc_lchevron), token(kind::identifier),
        token(kind::punc_rchevron), token(kind::punc_semicolon)}});
    grammar.add({language_rules::file_import(), {token(kind::kw_export), token(kind::kw_import), token(kind::punc_lchevron),
        token(kind::identifier), token(kind::punc_rchevron), token(kind::punc_semicolon)}});
    grammar.add({language_rules::statement(), {rule(language_rules::block())}});
    grammar.add({language_rules::statement(), {rule(language_rules::return_statement())}});
    grammar.add({language_rules::statement(), {rule(language_rules::variable())}});
    grammar.add({language_rules::statement(), {rule(language_rules::expression_statement())}});
    grammar.add({language_rules::statement(), {rule(language_rules::raise_statement())}});
    grammar.add({language_rules::statement(), {rule(language_rules::yield_statement())}});
    grammar.add({language_rules::raise_statement(), {token(kind::kw_raise), rule(language_rules::expression()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::yield_statement(), {token(kind::kw_yield), token(kind::punc_semicolon)}});
    grammar.add({language_rules::yield_statement(), {token(kind::kw_yield), rule(language_rules::expression()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::expression_statement(), {rule(language_rules::expression()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::expression_statement(), {token(kind::punc_semicolon)}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::integer())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::boolean_literal())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::null_literal())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::string_literal())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::reference())}});
    grammar.add({language_rules::primary_expression(), {token(kind::kw_this)}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::call())}});
    grammar.add({language_rules::primary_expression(), {token(kind::punc_lparen), rule(language_rules::expression()), token(kind::punc_rparen)}});
    grammar.add({language_rules::primary_expression(), {token(kind::punc_lparen), rule(language_rules::type()),
        token(kind::punc_rparen), rule(language_rules::expression())}});
    grammar.add({language_rules::result_dispatch(), {rule(language_rules::primary_expression()), token(kind::punc_questionquestion),
        rule(language_rules::type())}});
    grammar.add({language_rules::result_dispatch(), {rule(language_rules::primary_expression()), token(kind::punc_questionquestion),
        token(kind::punc_lparen), rule(language_rules::type()), token(kind::punc_rparen)}});
    grammar.add({language_rules::result_dispatch(), {rule(language_rules::primary_expression()), token(kind::punc_questionquestion),
        token(kind::punc_lbrace), rule(language_rules::dispatch_branches()), token(kind::punc_rbrace)}});
    grammar.add({language_rules::dispatch_branches(), {rule(language_rules::dispatch_branch())}});
    grammar.add({language_rules::dispatch_branches(), {rule(language_rules::dispatch_branch()), rule(language_rules::dispatch_branches())}});
    grammar.add({language_rules::dispatch_branch(), {token(kind::kw_case), rule(language_rules::type()), token(kind::identifier),
        token(kind::punc_colon), rule(language_rules::statement())}});
    grammar.add({language_rules::dispatch_branch(), {token(kind::kw_case), rule(language_rules::type()), token(kind::punc_colon),
        rule(language_rules::statement())}});
    grammar.add({language_rules::dispatch_branch(), {token(kind::kw_default), token(kind::punc_colon), rule(language_rules::statement())}});
    grammar.add({language_rules::dispatch_branch(), {token(kind::kw_default), token(kind::identifier), token(kind::punc_colon), rule(language_rules::statement())}});

    TemplateParameterList::register_grammar(grammar);
    decl::Function::register_grammar(grammar);
    decl::Class::register_grammar(grammar);
    decl::Variable::register_grammar(grammar);
    expr::Integer::register_grammar(grammar);
    expr::Boolean::register_grammar(grammar);
    expr::Binary::register_grammar(grammar);
    expr::Nullptr::register_grammar(grammar);
    expr::String::register_grammar(grammar);
    expr::Reference::register_grammar(grammar);
    expr::Call::register_grammar(grammar);
    expr::SizeOf::register_grammar(grammar);
    expr::AlignOf::register_grammar(grammar);
    expr::New::register_grammar(grammar);
    expr::Unary::register_grammar(grammar);
    stmt::Block::register_grammar(grammar);
    stmt::Return::register_grammar(grammar);
    stmt::Conditional::register_grammar(grammar);
    stmt::For::register_grammar(grammar);
    stmt::Discard::register_grammar(grammar);
    stmt::Break::register_grammar(grammar);
    stmt::Continue::register_grammar(grammar);
    stmt::While::register_grammar(grammar);
    return grammar;
}

} // namespace frontend::ast
