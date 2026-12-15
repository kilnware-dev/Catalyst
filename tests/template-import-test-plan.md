# Template and source visibility regression tests

These are focused compiler regression tests for behaviors defined by the Cinnabar specification. Each case covers a distinct property; they avoid repeating the basic function-call and local-variable cases in `simple/`.

1. `template_transitive_specialization`: deduce `i32` and `i64` specializations through a chain of function templates, including a template call discovered while lowering another specialization. (06, Template Arguments and Specializations)
2. `template_multiple_parameters`: deduce two distinct type parameters from separate function arguments. (06, Template Arguments and Specializations)
3. `template_conflicting_deduction`: reject conflicting deductions for one type parameter. (06, Template Arguments and Specializations)
4. `template_recursive_specialization`: compile a specialization that recursively requests itself and verify the instantiation worklist terminates. (06, Template Arguments and Specializations)
5. `import_after_include`: register a file with `include`, expose its exported function with `import`, and call it. (03, Source Files, Modules, and Imports)
6. `include_does_not_make_declarations_visible`: register a file without importing it, then reject use of its declaration. (03, Source Files, Modules, and Imports)
7. `import_reexports_registered_source`: include the API through a facade, then make it visible through the facade's exported import. (03, Source Files, Modules, and Imports)
8. `import_exposes_only_exports`: import a registered file and reject its non-exported declaration. (03, Source Files, Modules, and Imports)
9. `import_visible_before_directive`: confirm that imports are visible throughout the importing source file, including declarations before the directive. (03, Source Files, Modules, and Imports)

The expected diagnostics use Catalyst's current structured diagnostic codes. These tests are regression checks for the implementation, not a declaration that the compiler supports every template or module feature in the specification.
