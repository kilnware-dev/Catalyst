# Catalyst compiler status against the Cinnabar specification

Source of truth: [`Cinnabar/docs/spec`](../../Cinnabar/docs/spec). This status describes the bootstrap compiler in `bootstrap/`; it is not a claim of conformance. Update it with each feature checkpoint.

## Implemented in the bootstrap compiler

- Cross-platform LLVM object/executable backend and system-linker invocation.
- Lexing of identifiers, keywords, punctuation, C++ comments, integer bases and separators, character/string token forms, raw strings, and multiline strings.
- Top-level free function declarations/definitions, C linkage declarations, parameters, calls, and omitted return type as `void`.
- Integer and Boolean expressions, arithmetic/bitwise/comparison operations for the supported integer subset, conditional expressions, short-circuit logical operations, assignment, address-of, indirection, integer/pointer increment, and class-field access.
- Class forward declarations and definitions containing data fields, access labels, and nested by-value field layouts.
- Typed local variables, restricted `var` inference, default zero initialization for supported local scalar types, and member-field reads/writes.
- `if`, `while`, `do`, `for`, `switch`, `break`, `continue`, `return`, and `discard` for the supported AST/value subset.
- Semantic diagnostics for supported declarations, control-flow conditions, duplicate definitions/cases, invalid jumps, and several type/access errors.

## Partially implemented

- **Lexical literals:** the lexer recognizes character, floating-point, prefixed, raw, and multiline forms; the parser/backend do not implement every corresponding type and value rule. Narrow string decoding supports the common escapes, octal/hex escapes, universal escapes, raw strings, and multiline strings. Encoding and prefixed code-unit semantics remain incomplete.
- **Expressions:** implemented precedence covers only a subset. The comma operator currently uses provisional C++ sequence semantics (evaluate and discard the left operand, then yield the right); call arguments remain assignment expressions separated by commas. C-style cast parsing and lowering currently support explicit casts between `void*` and object pointers with matching qualification, pointer conversions to or from `usize`, and same-type pointer differences for complete object types; other numeric casts and pointer/integer mappings, `sizeof`, `alignof`, `typeid`, `noexcept`, deletion, result dispatch, relocation, and construction expressions are not implemented. Built-in `<=>`, scope resolution, and pointer-to-member expressions are also incomplete. Free `<=>` overloads are supported. Some syntax is defined while its operation semantics remain open in the spec.
- **Classes:** data layout and field access work. Class methods, explicit object parameters, constructors, initializer lists, constructor failure, destructors, and member-call mutability are not implemented.
- **Types and conversions:** primitive integer, Boolean, character/pointer, `void`, and class types are only partially supported. `wchar` and `wwchar` have their specified 16-bit and 32-bit storage, zero initialization, and function ABI types; character literal encodings and prefixed string semantics remain open. `f32`/`f64` declarations, zero initialization, storage layout, and function ABI types are supported; floating literals and arithmetic are not. Unqualified object pointers now implicitly convert to `void*` in basic calls, initialization, assignment, and returns. Explicit pointer casts between `void*` and object pointers work when qualification is unchanged; misalignment behavior remains unspecified by the spec. The implementation-defined pointer/integer mapping supports `usize` only: it uses the target’s pointer-width unsigned representation, and `usize` is sufficiently wide to round-trip every pointer. Other integer types, qualification conversions, and user-defined conversions remain incomplete.
- **Control flow:** basic switch dispatch and fallthrough work for compound switch bodies. Case labels support the current checked integer constant-expression subset: integer/Boolean literals, unary `+`, `-`, `~`, `!`, arithmetic, shifts, bitwise, comparisons, logical operators with short-circuit evaluation, and `?:`. Evaluation uses checked signed 64-bit intermediates; values must fit the switch type, so larger unsigned constant values are not yet supported. Return analysis recognizes an exhaustive switch when it has a `default` and each label’s final statement is a direct `return`. Enum cases, switch bodies in every grammatical form, and full object cleanup on control transfer remain incomplete.
- **Arrays:** explicitly typed local declarations support positive fixed bounds evaluated by the same checked integer constant-expression subset as switch labels. Multidimensional local arrays of the currently supported scalar and pointer element types receive default initialization; indexing supports reads and writes. This is a deliberately narrow implementation of the published array-bound provision: array declarator syntax is still marked open in the spec. Parameters, fields, globals, class elements, array initializers, and full array decay/conversion semantics are not implemented.
- **Calls:** arguments are lowered in source order. Member calls and `@` mutability checks are not implemented.
- **Operator overloads:** free unary and binary overload declarations and calls in operator notation are implemented for the current supported subset, including logical operators and `<=>`. Resolution currently supports exact type matches and representable integer literals; member operator declarations, compound-assignment overloads, conversion ranking, and full candidate ranking are not implemented.

## Not implemented yet

- Union, tagged-union, and enumeration declarations and their specified object/selection behavior.
- Namespaces, qualified names, globals, static data members, array parameters/fields/globals, and full declarator forms.
- References and temporary references, object identity, destruction responsibility transfer, physical relocation, abandonment, and lifetime/access enforcement.
- `new` expressions, `raise`, `yield`, result-dispatch expressions, constructor failure propagation/handling, and scope-exit destruction.
- Class/member operator declarations, full overload candidate ranking, conversion functions, and implicit user-defined conversion sequences.
- Full default construction and class construction, member/base construction order, cleanup on failure, and destructor rules.
- Floating-point expression semantics and complete integer conversion/result-type rules.

## Decisions and open spec items

- User decision recorded in this work: a numeric literal alone cannot determine an inferred `var` type; `var result = 42;` is ill-formed. The compiler diagnoses this. The spec’s representation and value-selection rules for number literals remain open.
- The spec itself leaves character encodings/code-unit selection, storage-duration categories, general constructor selection, constructor failure inference/handling, and several lifetime/materialization rules open.
- The spec marks pointer/reference/array declarator syntax, namespace declarations/qualified names, conversion-function syntax, numeric conversion rankings/tie-breakers, and portions of union/enum syntax as open. The compiler currently uses a limited fixed-array local declarator form as an implementation choice guided by the published bound provision; broader declarator behavior still needs a spec decision.
- The spec uses “constant expression” for case labels and array bounds but does not define its grammar or evaluation rules. The bootstrap compiler uses a checked integer subset for both switch labels and local array bounds as a provisional implementation choice. Shifts require a nonnegative left operand and a count below 64; overflow, negative right-shift operands, and invalid counts are rejected. Floating, enum, named constant, and wider-than-signed-64-bit constant evaluation remain undefined or unsupported.
- The spec gives comma precedence but leaves operation semantics open. The bootstrap compiler provisionally follows the built-in C++ comma rule and permits a free `op ,` overload with the existing exact-match overload mechanism.

## Current checkpoint

The compiler builds on the configured Linux/LLVM environment. Recent checkpoints add fixed-size local arrays and multidimensional indexing using checked integer constant bounds, checked constant-expression shifts, exhaustive-switch return handling for a narrow direct-return form, and provisional comma-expression sequencing. Earlier pushed work adds `if`/loop/switch lowering, `discard`, scalar storage and ABI types, pointer conversions/differences, Boolean/pointer unary operations, short-circuit logic, signed integer arithmetic behavior, free unary/binary operator overload lowering, and the explicit ill-formed numeric-literal inference diagnostic. Unsupported unary operations on class values now produce diagnostics instead of reaching invalid LLVM operations. This checkpoint does not implement the full specification.
