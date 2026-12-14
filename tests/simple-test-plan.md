# Plan: 25 small Cinnabar tests

Each case should use a separate program and an explicit suite entry. Confirm exact syntax and diagnostic identifiers against the current specification before writing each case. Add tests as the relevant implementation becomes testable. Reference: Cinnabar specification sections 03 (basics), 04 (expressions), and 05 (declarations and statements). The specification currently leaves some operator details open; cases depending on those details require a specification decision first.

1. Return integer literal zero from `main`; run, exit 0. (05, Return Statements)
2. Return integer literal 42 from `main`; run, exit 42. (05, Return Statements)
3. Return a parenthesized literal; run, exit 42. (04, Expression Grammar; 05, Return Statements)
4. Declare a typed integer local, initialize it, and return it; run, exit its value. (05, Declarators; Return Statements)
5. Declare an inferred local with `var`, then return it; run, exit its value. (05, Declarators)
6. Declare two locals and return the second; run, exit its value. (05, Declarators)
7. Declare a local in a nested block and use it within that block; run, exit its value. (05, Statement Grammar; Scope Exit)
8. Call a no-argument function returning a literal; run, exit that value. (04, Function Calls)
9. Pass one integer argument through a function and return it; run, exit that argument. (04, Function Calls)
10. Pass two distinct arguments and return the first; run, exit the first. (04, Function Calls)
11. Pass two distinct arguments and return the second; run, exit the second. (04, Function Calls)
12. Nest calls to identity functions; run, exit the supplied value. (04, Function Calls)
13. Call the same function twice in separate initializers; return the second result. (04, Function Calls; 05, Declarators)
14. Declare and call a function defined later in the file; compile and run once declaration visibility is confirmed. (03, visibility; 05, Declarators)
15. Use a type alias for an integer local; run, exit its value. (05, Type Declarations)
16. Use a type alias for a function parameter; run, return the argument. (05, Type Declarations; 04, Function Calls)
17. Return a local declared in the surrounding block from an inner block; run, exit its value. (05, Scope Exit)
18. Reject an unknown variable in a return expression; check its diagnostic. (03, name lookup; 05, Return Statements)
19. Reject a call to an unknown function; check its diagnostic. (03, name lookup; 04, Function Calls)
20. Reject a call with too few arguments; check its diagnostic. (04, Function Calls)
21. Reject a call with too many arguments; check its diagnostic. (04, Function Calls)
22. Reject an incompatible argument type; check its diagnostic. (04, Function Calls; Conversions)
23. Reject an incompatible return value; check its diagnostic. (05, Return Statements)
24. Reject use of a block-local name outside its scope; check its diagnostic. (03, name lookup; 05, Statement Grammar)
25. Reject malformed syntax such as a missing closing parenthesis; check its diagnostic. (04, Expression Grammar)

The existing `hello_world` is a separate compatibility case: C linkage is currently outside the specified core. Negative cases need stable diagnostic identifiers; do not make an arbitrary compiler error pass. For cases involving scope, initialization, entry points, or conversions, verify the current specification before treating the plan as a normative test oracle.
