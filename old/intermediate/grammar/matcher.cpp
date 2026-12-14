#include "intermediate/grammar/matcher.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/grammar/declaration_rules.hpp"
#include "intermediate/grammar/expression_rules.hpp"
#include "intermediate/grammar/source_directive_plan.hpp"
#include "intermediate/grammar/statement_rules.hpp"

namespace intermediate::grammar {

    template MatchResult PlanMatcher::match_registered<CinnabarAST>(unsigned char role, const TokenCursor& start, GrammarContextId grammar_context,
                                                                    LookupContextId lookup_context);

    template MatchResult PlanMatcher::match<decltype(constraint_disjunction)>(const decltype(constraint_disjunction)&, const TokenCursor&,
                                                                              GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(requires_clause)>(const decltype(requires_clause)&, const TokenCursor&, GrammarContextId,
                                                                       LookupContextId);
    template MatchResult PlanMatcher::match<decltype(named_concept_predicate)>(const decltype(named_concept_predicate)&, const TokenCursor&,
                                                                               GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(inline_concept_requirements)>(const decltype(inline_concept_requirements)&, const TokenCursor&,
                                                                                   GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(constrained_template_prefix)>(const decltype(constrained_template_prefix)&, const TokenCursor&,
                                                                                   GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(source_directive_rule)>(const decltype(source_directive_rule)&, const TokenCursor&,
                                                                             GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(template_head_rule)>(const decltype(template_head_rule)&, const TokenCursor&, GrammarContextId,
                                                                          LookupContextId);
    template MatchResult PlanMatcher::match<decltype(type_alias_declaration_rule)>(const decltype(type_alias_declaration_rule)&, const TokenCursor&,
                                                                                   GrammarContextId, LookupContextId);
    template MatchResult PlanMatcher::match<decltype(concept_declaration_rule)>(const decltype(concept_declaration_rule)&, const TokenCursor&,
                                                                                GrammarContextId, LookupContextId);

} // namespace intermediate::grammar
