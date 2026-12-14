#pragma once

#include "cinnabar_ast.hpp"
#include "declaration_visibility.hpp"
#include "frontend/source_file.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace intermediate {

    struct RegisteredLibrary {
        frontend::SourceFile::ID importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        std::optional<frontend::Token::Symbol> module;
    };

    class SourceGraphBuilder;

    class SourceGraph {
      public:
        SourceGraph(const SourceGraph& other) = delete;
        SourceGraph& operator=(const SourceGraph& other) = delete;
        SourceGraph(SourceGraph&& other) = default;
        SourceGraph& operator=(SourceGraph&& other) = default;

        const std::vector<frontend::SourceFile::ID>& registered_sources() const noexcept { return registered_sources_; }
        const std::vector<ResolvedFileImport>& file_imports() const noexcept { return declaration_visibility_.file_imports(); }
        const std::vector<RegisteredLibrary>& libraries() const noexcept { return libraries_; }
        const std::vector<UnresolvedModuleImport>& module_imports() const noexcept { return declaration_visibility_.module_imports(); }
        const DeclarationVisibilityIndex& declaration_visibility() const noexcept { return declaration_visibility_; }

      private:
        friend class SourceGraphBuilder;

        SourceGraph(std::vector<frontend::SourceFile::ID> registered_sources, std::vector<RegisteredLibrary> libraries,
                    DeclarationVisibilityIndex declaration_visibility)
            : registered_sources_(std::move(registered_sources)), libraries_(std::move(libraries)),
              declaration_visibility_(std::move(declaration_visibility)) {}

        // IDs and symbols in this value are scoped to the compilation whose AST,
        // source table, and token interner remain alive in the compile pipeline.
        std::vector<frontend::SourceFile::ID> registered_sources_;
        std::vector<RegisteredLibrary> libraries_;
        DeclarationVisibilityIndex declaration_visibility_;
    };

    class SourceGraphBuilder {
      public:
        SourceGraphBuilder(frontend::SourceFileTable& files, CinnabarAST& ast, core::Diagnostics& diagnostics,
                           std::vector<std::filesystem::path> source_paths = {})
            : files(files), ast(ast), diagnostics(diagnostics), source_paths(std::move(source_paths)) {}

        SourceGraph build(const std::filesystem::path& entry) {
            if (const auto id = load_file(entry, {})) {
                discover_registered_sources(*id);
            }

            std::vector<frontend::SourceFile::ID> parse_order;
            std::unordered_set<u32> visited;
            std::function<void(frontend::SourceFile::ID)> visit = [&](frontend::SourceFile::ID id) {
                if (!visited.insert(static_cast<u32>(id.index())).second) {
                    return;
                }
                const auto dependencies = included_sources.find(id.index());
                if (dependencies != included_sources.end()) {
                    for (const frontend::SourceFile::ID dependency : dependencies->second) {
                        visit(dependency);
                    }
                }
                parse_order.push_back(id);
            };
            for (const frontend::SourceFile::ID id : pending) {
                visit(id);
            }

            for (const frontend::SourceFile::ID id : parse_order) {
                parse_file(id);
                register_file_directives(id);
            }

            resolve_imports();
            declarations = DeclarationCatalog(ast);
            compute_exported_declarations();
            resolve_deferred_statements();
            validate_class_visibility();

            return SourceGraph(std::move(pending), std::move(registered_libraries), std::move(declaration_visibility_view));
        }

      private:
        frontend::SourceFileTable& files;
        CinnabarAST& ast;
        core::Diagnostics& diagnostics;
        std::vector<std::filesystem::path> source_paths;
        std::vector<frontend::SourceFile::ID> pending;
        std::unordered_set<u32> queued_files;
        std::unordered_set<u32> parsed_files;
        std::unordered_set<u32> discovered_files;
        std::unordered_map<usize, std::vector<frontend::SourceFile::ID>> included_sources;
        std::vector<ResolvedFileImport> imports;
        std::vector<RegisteredLibrary> registered_libraries;
        std::vector<UnresolvedModuleImport> unresolved_module_imports;
        std::unordered_set<u32> module_directives;
        std::unordered_set<u32> reexported_directives;
        DeclarationCatalog declarations;
        DeclarationVisibilityIndex declaration_visibility_view;
        DeclarationVisibilityIndex::FileExports exported_by_file;
        DeclarationVisibilityIndex::ModuleExports exported_by_module;

        static std::string decode_path_literal(std::string_view spelling) {
            const usize quote = spelling.find('"');
            if (quote == std::string_view::npos) {
                return {};
            }
            if (quote > 0 && spelling[quote - 1] == 'R') {
                const usize open = spelling.find('(', quote + 1);
                if (open == std::string_view::npos) {
                    return {};
                }
                const std::string_view delimiter = spelling.substr(quote + 1, open - quote - 1);
                const std::string closing = std::string(")") + std::string(delimiter) + "\"";
                const usize close = spelling.rfind(closing);
                return close == std::string_view::npos || close < open ? std::string{} : std::string(spelling.substr(open + 1, close - open - 1));
            }
            if (spelling.substr(quote, 3) == "\"\"\"") {
                return spelling.size() < quote + 6 ? std::string{} : std::string(spelling.substr(quote + 3, spelling.size() - quote - 6));
            }

            const usize end = spelling.size() > quote + 1 && spelling.back() == '"' ? spelling.size() - 1 : spelling.size();
            std::string result;
            const auto append_code_point = [&](u32 value) {
                if (value <= 0x7f) {
                    result.push_back(static_cast<char>(value));
                } else if (value <= 0x7ff) {
                    result.push_back(static_cast<char>(0xc0 | (value >> 6)));
                    result.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                } else if (value <= 0xffff) {
                    result.push_back(static_cast<char>(0xe0 | (value >> 12)));
                    result.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                } else {
                    result.push_back(static_cast<char>(0xf0 | (value >> 18)));
                    result.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
                    result.push_back(static_cast<char>(0x80 | (value & 0x3f)));
                }
            };
            for (usize index = quote + 1; index < end; ++index) {
                char character = spelling[index];
                if (character != '\\' || index + 1 >= end) {
                    result.push_back(character);
                    continue;
                }
                character = spelling[++index];
                switch (character) {
                case 'a':
                    result.push_back('\a');
                    break;
                case 'b':
                    result.push_back('\b');
                    break;
                case 'f':
                    result.push_back('\f');
                    break;
                case 'n':
                    result.push_back('\n');
                    break;
                case 'r':
                    result.push_back('\r');
                    break;
                case 't':
                    result.push_back('\t');
                    break;
                case 'v':
                    result.push_back('\v');
                    break;
                case '\\':
                case '\'':
                case '"':
                case '?':
                    result.push_back(character);
                    break;
                case 'x': {
                    usize value = 0;
                    usize digits = 0;
                    while (index + 1 < end) {
                        const char digit = spelling[index + 1];
                        unsigned nibble = 0;
                        if (digit >= '0' && digit <= '9') {
                            nibble = static_cast<unsigned>(digit - '0');
                        } else if (digit >= 'a' && digit <= 'f') {
                            nibble = static_cast<unsigned>(digit - 'a') + 10;
                        } else if (digit >= 'A' && digit <= 'F') {
                            nibble = static_cast<unsigned>(digit - 'A') + 10;
                        } else {
                            break;
                        }
                        value = (value << 4) | nibble;
                        ++index;
                        ++digits;
                    }
                    if (digits != 0 && value <= 0xff) {
                        result.push_back(static_cast<char>(value));
                    }
                    break;
                }
                case 'u':
                case 'U': {
                    const usize digit_count = character == 'u' ? 4 : 8;
                    u32 value = 0;
                    bool valid = index + digit_count < end;
                    for (usize digit_index = 0; valid && digit_index < digit_count; ++digit_index) {
                        const char digit = spelling[index + digit_index + 1];
                        u32 nibble = 0;
                        if (digit >= '0' && digit <= '9') {
                            nibble = static_cast<u32>(digit - '0');
                        } else if (digit >= 'a' && digit <= 'f') {
                            nibble = static_cast<u32>(digit - 'a') + 10;
                        } else if (digit >= 'A' && digit <= 'F') {
                            nibble = static_cast<u32>(digit - 'A') + 10;
                        } else {
                            valid = false;
                        }
                        value = (value << 4) | nibble;
                    }
                    if (valid) {
                        index += digit_count;
                        append_code_point(value);
                    }
                    break;
                }
                default:
                    if (character >= '0' && character <= '7') {
                        unsigned value = static_cast<unsigned>(character - '0');
                        for (usize count = 1; count < 3 && index + 1 < end && spelling[index + 1] >= '0' && spelling[index + 1] <= '7'; ++count) {
                            value = value * 8 + static_cast<unsigned>(spelling[++index] - '0');
                        }
                        result.push_back(static_cast<char>(value & 0xff));
                    } else {
                        result.push_back(character);
                    }
                    break;
                }
            }
            return result;
        }

        std::optional<std::filesystem::path> resolve_quoted_path(frontend::SourceFile::ID containing_file, frontend::Token::Symbol symbol,
                                                                 core::SourceSpan span) {
            const std::string spelling(files.string_interner().find(symbol));
            const std::string decoded = decode_path_literal(spelling);
            if (decoded.empty()) {
                add_error(span, "Source path is empty or is not a valid string literal");
                return std::nullopt;
            }
            const std::filesystem::path requested = std::filesystem::u8path(decoded);
            std::vector<std::filesystem::path> candidates;
            if (requested.is_absolute()) {
                candidates.push_back(requested);
            } else {
                candidates.push_back(files.get(containing_file).canonical_path.parent_path() / requested);
                for (const std::filesystem::path& source_path : source_paths) {
                    candidates.push_back(source_path / requested);
                }
            }

            for (const std::filesystem::path& candidate : candidates) {
                std::error_code error;
                if (!std::filesystem::is_regular_file(candidate, error) || error) {
                    continue;
                }
                const std::filesystem::path canonical = std::filesystem::canonical(candidate, error);
                if (!error) {
                    return canonical;
                }
            }
            add_error(span, std::format("Could not resolve source file '{}'", decoded));
            return std::nullopt;
        }

        std::optional<frontend::SourceFile::ID> load_file(const std::filesystem::path& path, core::SourceSpan span) {
            std::error_code error;
            const std::filesystem::path canonical = std::filesystem::canonical(path, error);
            if (error) {
                add_error(span, std::format("Could not resolve source file '{}': {}", path.string(), error.message()));
                return std::nullopt;
            }
            if (const auto existing = files.find(canonical)) {
                return existing;
            }

            std::ifstream input(canonical, std::ios::binary);
            if (!input) {
                add_error(span, std::format("Could not open source file '{}'", canonical.string()));
                return std::nullopt;
            }
            std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            try {
                const frontend::SourceFile::ID id = files.add(canonical, std::move(contents));
                return id;
            } catch (const std::exception& exception) {
                add_error(span, std::format("Could not load source file '{}': {}", canonical.string(), exception.what()));
                return std::nullopt;
            }
        }

        void parse_file(frontend::SourceFile::ID id) {
            if (!parsed_files.insert(id.index()).second) {
                return;
            }
            frontend::SourceFile& file = files.get(id);
            parse_cinnabar_into(file.tokens, ast, diagnostics, id);
        }

        void enqueue(frontend::SourceFile::ID id) {
            if (queued_files.insert(static_cast<u32>(id.index())).second) {
                pending.push_back(id);
            }
        }

        void discover_registered_sources(frontend::SourceFile::ID id) {
            const u32 key = static_cast<u32>(id.index());
            if (!discovered_files.insert(key).second) {
                return;
            }
            enqueue(id);
            // Parse the file before discovering dependencies so registration
            // uses the same complete source-directive grammar as AST parsing.
            // This also prevents `include` tokens inside function bodies from
            // being treated as top-level registration directives.
            parse_file(id);
            std::vector<std::pair<std::filesystem::path, core::SourceSpan>> dependencies;
            for (const SourceDirective& directive : ast.pool<SourceDirective>()) {
                if (directive.span.file != id || directive.kind != SourceDirective::Kind::include_file) {
                    continue;
                }
                if (const auto path = resolve_quoted_path(id, directive.operand, directive.span)) {
                    dependencies.emplace_back(*path, directive.span);
                }
            }
            for (const auto& [path, span] : dependencies) {
                if (const auto dependency = load_file(path, span)) {
                    included_sources[id.index()].push_back(*dependency);
                    discover_registered_sources(*dependency);
                }
            }
        }

        void register_file_directives(frontend::SourceFile::ID id) {
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                if (module.span.file != id) {
                    continue;
                }
                for (const Expr::ID directive : module.directives) {
                    module_directives.insert(static_cast<u32>(directive.index.index() + 1));
                }
            }
            for (const ExportDecl& exported : ast.pool<ExportDecl>()) {
                if (exported.span.file == id && ast.is<SourceDirective>(exported.declaration)) {
                    reexported_directives.insert(static_cast<u32>(exported.declaration.index.index() + 1));
                }
            }

            const auto& directives = ast.pool<SourceDirective>();
            for (usize index = 0; index < directives.size(); ++index) {
                const SourceDirective& directive = directives[index];
                if (directive.span.file != id) {
                    continue;
                }
                if (directive.kind == SourceDirective::Kind::include_file) {
                    // The registration closure was discovered from lexed include
                    // directives before parsing so included declarations are known
                    // while parsing their users.
                } else if (directive.kind == SourceDirective::Kind::include_library) {
                    registered_libraries.push_back(RegisteredLibrary{id, directive.operand, directive.span,
                                                                     module_directives.contains(static_cast<u32>(index + 1))
                                                                         ? module_for_directive(id, static_cast<u32>(index + 1))
                                                                         : std::nullopt});
                }
            }
        }

        std::optional<frontend::Token::Symbol> module_for_directive(frontend::SourceFile::ID file, u32 directive_index) const {
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                if (module.span.file != file) {
                    continue;
                }
                if (std::any_of(module.directives.begin(), module.directives.end(),
                                [&](Expr::ID id) { return id.index.index() + 1 == directive_index; })) {
                    return module.name;
                }
            }
            return std::nullopt;
        }

        void resolve_imports() {
            const auto& directives = ast.pool<SourceDirective>();
            for (usize index = 0; index < directives.size(); ++index) {
                const SourceDirective& directive = directives[index];
                if (directive.kind == SourceDirective::Kind::import_file) {
                    const auto path = resolve_quoted_path(directive.span.file, directive.operand, directive.span);
                    if (!path) {
                        continue;
                    }
                    const auto target = files.find(*path);
                    if (!target) {
                        add_error(directive.span, "Imported source file is not part of this target's completed registration closure");
                        continue;
                    }
                    const bool in_module = module_directives.contains(static_cast<u32>(index + 1));
                    imports.push_back(
                        ResolvedFileImport{directive.span.file, *target, directive.span,
                                           reexported_directives.contains(static_cast<u32>(index + 1)) ? ImportMode::reexport : ImportMode::direct,
                                           in_module ? module_for_directive(directive.span.file, static_cast<u32>(index + 1)) : std::nullopt});
                } else if (directive.kind == SourceDirective::Kind::import_module) {
                    const bool in_module = module_directives.contains(static_cast<u32>(index + 1));
                    unresolved_module_imports.push_back(UnresolvedModuleImport{
                        directive.span.file, directive.operand, directive.span,
                        reexported_directives.contains(static_cast<u32>(index + 1)) ? ImportMode::reexport : ImportMode::direct,
                        in_module ? module_for_directive(directive.span.file, static_cast<u32>(index + 1)) : std::nullopt});
                }
            }
            std::unordered_set<std::string> declared_modules;
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                declared_modules.insert(std::string(files.string_interner().find(module.name)));
            }
            for (const UnresolvedModuleImport& imported : unresolved_module_imports) {
                if (!imported.enclosing_module && !declared_modules.contains(std::string(files.string_interner().find(imported.name)))) {
                    add_error(imported.span, "Imported module is not declared by a registered source in this target");
                }
            }
        }

        void compute_exported_declarations() {
            exported_by_file.clear();
            exported_by_module.clear();
            for (const SourceDecl& declaration : declarations.occurrences()) {
                if (declaration.directly_exported) {
                    exported_by_file[declaration.name_span.file.index()].insert(declaration.id);
                }
            }

            bool changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (import.mode != ImportMode::reexport || import.enclosing_module) {
                        continue;
                    }
                    const auto from = exported_by_file.find(import.imported.index());
                    if (from == exported_by_file.end()) {
                        continue;
                    }
                    // Copy before inserting the importer key: operator[] may rehash this map.
                    const DeclarationVisibilityIndex::ExportSet source_exports = from->second;
                    auto& to = exported_by_file[import.importer.index()];
                    for (const SourceDecl::ID declaration : source_exports) {
                        changed = to.insert(declaration).second || changed;
                    }
                }
            }

            // A module interface is the union of the interfaces explicitly imported
            // in its body. Iterate to a fixed point so module cycles are harmless.
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                exported_by_module.try_emplace(module.name);
            }
            changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (!import.enclosing_module) {
                        continue;
                    }
                    const auto from = exported_by_file.find(import.imported.index());
                    if (from == exported_by_file.end()) {
                        continue;
                    }
                    const DeclarationVisibilityIndex::ExportSet source_exports = from->second;
                    auto& to = exported_by_module[*import.enclosing_module];
                    for (const SourceDecl::ID declaration : source_exports) {
                        changed = to.insert(declaration).second || changed;
                    }
                }
                for (const UnresolvedModuleImport& import : unresolved_module_imports) {
                    if (!import.enclosing_module) {
                        continue;
                    }
                    const auto from = exported_by_module.find(import.name);
                    if (from == exported_by_module.end()) {
                        continue;
                    }
                    const DeclarationVisibilityIndex::ExportSet source_exports = from->second;
                    auto& to = exported_by_module[*import.enclosing_module];
                    for (const SourceDecl::ID declaration : source_exports) {
                        changed = to.insert(declaration).second || changed;
                    }
                }
            }

            declaration_visibility_view =
                DeclarationVisibilityIndex(ast, declarations, imports, unresolved_module_imports, exported_by_file, exported_by_module);
        }

        bool is_visible_type_name(const DeferredStatement& deferred) {
            const auto& interner = files.string_interner();
            if (!deferred.explicitly_qualified_type &&
                std::any_of(deferred.context.template_parameters.begin(), deferred.context.template_parameters.end(),
                            [&](const auto& parameter) { return interner.find(parameter.first) == deferred.candidate_type_name; })) {
                return true;
            }

            std::string qualified_name;
            if (deferred.explicitly_qualified_type) {
                qualified_name = deferred.candidate_type_name;
            } else {
                for (const frontend::Token::Symbol component : deferred.context.namespace_path) {
                    if (!qualified_name.empty()) {
                        qualified_name += "::";
                    }
                    qualified_name += interner.find(component);
                }
                if (!qualified_name.empty()) {
                    qualified_name += "::";
                }
                qualified_name += deferred.candidate_type_name;
            }

            const frontend::Token::Symbol type_name = files.string_interner().intern(qualified_name);
            const DeclarationKey key = DeclarationKey::named(type_name);
            const LookupPoint point{deferred.span.file, deferred.span.offset};
            const ClassLookup class_result = declaration_visibility_view.class_lookup(ast, type_name, point);
            return class_result.has_visible_declaration() || class_result.has_opaque_identity() ||
                   !declaration_visibility_view.visible_candidates(key, DeclarationKind::type_alias, point).empty();
        }

        void resolve_deferred_statements() {
            const usize count = ast.pool<DeferredStatement>().size();
            for (usize index = 0; index < count; ++index) {
                const DeferredStatement deferred = ast.pool<DeferredStatement>()[index];
                frontend::SourceFile& source = files.get(deferred.span.file);
                if (deferred.first_token > deferred.end_token || deferred.end_token > source.tokens.size()) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnexpectedToken, deferred.span,
                                                    "Deferred statement has an invalid source token range");
                    continue;
                }

                frontend::TokenBuffer tokens = source.tokens.slice(deferred.first_token, deferred.end_token);
                detail::Parser parser(tokens, diagnostics, deferred.span.file, deferred.context);
                core::Result<Expr::ID> selected =
                    std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, deferred.span, "Could not resolve statement syntax"));
                if (is_visible_type_name(deferred)) {
                    selected = detail::parse_variable_decl(parser, ast);
                } else {
                    selected = detail::parse_expression(parser, ast);
                    if (selected) {
                        auto terminator = parser.expect(frontend::Token::Kind::punc_semicolon);
                        if (!terminator) {
                            selected = std::unexpected(terminator.error());
                        }
                    }
                }
                if (!selected) {
                    parser.report(std::move(selected.error()));
                    continue;
                }
                if (!parser.eof()) {
                    parser.report(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                              "The selected statement parser did not consume the full statement"));
                    continue;
                }

                const Expr::ID deferred_id{CinnabarAST::kind<DeferredStatement>(), Expr::Index{static_cast<u32>(index + 1)}, deferred.span};
                ast.resolve(deferred_id, *selected);
            }
        }

        void validate_class_visibility() {
            const auto validate_type = [&](auto&& self, const TypeSyntax& type, core::SourceSpan use, bool requires_definition,
                                           std::optional<SourceDecl::ID> exposing_declaration) -> void {
                if (type.builtin == core::BuiltinType::none && !type.template_parameter) {
                    const DeclarationKey key = DeclarationKey::named(type.symbol);
                    const std::span<const SourceDecl::ID> named = declarations.named(key);
                    const bool declares_class_or_alias = std::any_of(named.begin(), named.end(), [&](SourceDecl::ID id) {
                        const SourceDecl* occurrence = declarations.find(id);
                        return occurrence != nullptr &&
                               (occurrence->kind == DeclarationKind::class_type || occurrence->kind == DeclarationKind::type_alias);
                    });
                    const ClassLookup class_result =
                        declaration_visibility_view.class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset}, exposing_declaration);
                    const auto visible_aliases =
                        declaration_visibility_view.visible_candidates(key, DeclarationKind::type_alias, LookupPoint{use.file, use.offset});
                    const bool opaque_type_visible = class_result.exposes_opaque_type(type);
                    const bool class_template = std::any_of(named.begin(), named.end(), [&](SourceDecl::ID id) {
                        const SourceDecl* occurrence = declarations.find(id);
                        if (occurrence == nullptr || occurrence->kind != DeclarationKind::class_type) {
                            return false;
                        }
                        const ClassDecl& declaration = ast.get<ClassDecl>(occurrence->syntax);
                        return !declaration.template_parameters.empty() || static_cast<bool>(declaration.specialization_origin);
                    });
                    if (!declares_class_or_alias) {
                        add_error(use, "Unknown type: " + type.name);
                    } else if (!class_result.has_visible_declaration() && !opaque_type_visible && visible_aliases.empty()) {
                        if (class_template) {
                            add_error(use, "Opaque class-template types are not supported without a visible template definition");
                        } else {
                            add_error(use, "Type declaration is not visible here: " + type.name + "; export it and import its source or module");
                        }
                    } else if (requires_definition && visible_aliases.empty() &&
                               (class_result.has_visible_declaration() || class_result.has_opaque_identity()) && class_result.definition == nullptr) {
                        add_error(use, "A complete class definition is not visible here");
                    }
                }
                for (const TypeSyntax& argument : type.type_arguments) {
                    self(self, argument,
                         argument.name_span.length != 0 ? argument.name_span :
                                                          (argument.span.length != 0 ? argument.span : use),
                         false, exposing_declaration);
                }
            };

            for (const SourceDecl& occurrence : declarations.occurrences()) {
                for (const DeclaredTypeUse& type_use : occurrence.type_uses) {
                    validate_type(validate_type, type_use.type, type_use.span, type_use.requires_definition, occurrence.id);
                }
            }
            for (const CastExpr& expression : ast.pool<CastExpr>()) {
                validate_type(validate_type, expression.target_type,
                              expression.target_type.name_span.length != 0 ? expression.target_type.name_span :
                                                                            (expression.target_type.span.length != 0
                                                                                 ? expression.target_type.span
                                                                                 : expression.operand.span),
                              false, std::nullopt);
            }
        }

        void add_error(core::SourceSpan span, std::string message) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, std::move(message));
        }
    };

} // namespace intermediate
