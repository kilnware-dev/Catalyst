#pragma once

#include "cinnabar_ast.hpp"
#include "frontend/source_file.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace intermediate {

    struct ResolvedFileImport {
        core::SourceFileId importer;
        core::SourceFileId imported;
        core::SourceSpan span;
        bool reexported = false;
        std::optional<frontend::Token::Symbol> module;
    };

    struct RegisteredLibrary {
        core::SourceFileId importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        std::optional<frontend::Token::Symbol> module;
    };

    struct UnresolvedModuleImport {
        core::SourceFileId importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        bool reexported = false;
        std::optional<frontend::Token::Symbol> module;
    };

    class SourceGraphBuilder {
      public:
        SourceGraphBuilder(frontend::SourceFileTable& files, CinnabarAST& ast, core::Diagnostics& diagnostics,
                           std::vector<std::filesystem::path> source_paths = {})
            : files(files), ast(ast), diagnostics(diagnostics), source_paths(std::move(source_paths)) {}

        void build(const std::filesystem::path& entry) {
            if (const auto id = load_file(entry, {})) {
                discover_registered_sources(*id);
            }

            std::vector<core::SourceFileId> parse_order;
            std::unordered_set<u32> visited;
            std::function<void(core::SourceFileId)> visit = [&](core::SourceFileId id) {
                if (!visited.insert(static_cast<u32>(id.index())).second) return;
                const auto dependencies = included_sources.find(id.index());
                if (dependencies != included_sources.end()) {
                    for (const core::SourceFileId dependency : dependencies->second) visit(dependency);
                }
                parse_order.push_back(id);
            };
            for (const core::SourceFileId id : pending) visit(id);

            for (const core::SourceFileId id : parse_order) {
                parse_file(id);
                register_file_directives(id);
            }

            resolve_imports();
            compute_exported_functions();
            compute_exported_classes();
            validate_class_visibility();
        }

        const std::vector<core::SourceFileId>& registered_sources() const noexcept { return pending; }
        const std::vector<ResolvedFileImport>& file_imports() const noexcept { return imports; }
        const std::vector<RegisteredLibrary>& libraries() const noexcept { return registered_libraries; }
        const std::vector<UnresolvedModuleImport>& module_imports() const noexcept { return unresolved_module_imports; }
        bool function_visible(core::SourceFileId source, usize use_offset,
                              std::span<const FunctionDecl* const> entity_declarations) const {
            if (!source) {
                return true;
            }
            for (const FunctionDecl* declaration : entity_declarations) {
                if (declaration->name_span.file == source) {
                    return true;
                }
            }
            for (const ResolvedFileImport& import : imports) {
                if (import.importer != source || import.module || import.span.offset > use_offset) {
                    continue;
                }
                const auto exported = exported_functions_by_file.find(import.imported.index());
                if (exported == exported_functions_by_file.end()) {
                    continue;
                }
                for (const FunctionDecl* declaration : entity_declarations) {
                    const usize index = function_pool_index(declaration);
                    if (index != std::numeric_limits<usize>::max() &&
                        exported->second.contains(static_cast<u32>(index + 1))) {
                        return true;
                    }
                }
            }
            for (const UnresolvedModuleImport& import : unresolved_module_imports) {
                if (import.importer != source || import.module || import.span.offset > use_offset) {
                    continue;
                }
                const std::string module_name(files.string_interner().find(import.name));
                const auto exported = exported_functions_by_module.find(module_name);
                if (exported == exported_functions_by_module.end()) {
                    continue;
                }
                for (const FunctionDecl* declaration : entity_declarations) {
                    const usize index = function_pool_index(declaration);
                    if (index != std::numeric_limits<usize>::max() &&
                        exported->second.contains(static_cast<u32>(index + 1))) {
                        return true;
                    }
                }
            }
            return false;
        }

      private:
        frontend::SourceFileTable& files;
        CinnabarAST& ast;
        core::Diagnostics& diagnostics;
        std::vector<std::filesystem::path> source_paths;
        std::vector<core::SourceFileId> pending;
        std::unordered_set<u32> queued_files;
        std::unordered_set<u32> parsed_files;
        std::unordered_set<u32> discovered_files;
        std::unordered_map<usize, std::vector<core::SourceFileId>> included_sources;
        std::vector<ResolvedFileImport> imports;
        std::vector<RegisteredLibrary> registered_libraries;
        std::vector<UnresolvedModuleImport> unresolved_module_imports;
        std::unordered_set<u32> module_directives;
        std::unordered_set<u32> reexported_directives;
        std::unordered_map<usize, std::unordered_set<u32>> exported_functions_by_file;
        std::unordered_map<std::string, std::unordered_set<u32>> exported_functions_by_module;
        std::unordered_map<usize, std::unordered_set<u32>> exported_classes_by_file;
        std::unordered_map<std::string, std::unordered_set<u32>> exported_classes_by_module;

        usize function_pool_index(const FunctionDecl* function) const {
            const auto& declarations = ast.pool<FunctionDecl>();
            const auto found = std::find_if(declarations.begin(), declarations.end(),
                                            [&](const FunctionDecl& declaration) { return &declaration == function; });
            return found == declarations.end() ? std::numeric_limits<usize>::max()
                                               : static_cast<usize>(found - declarations.begin());
        }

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
                return close == std::string_view::npos || close < open
                           ? std::string{}
                           : std::string(spelling.substr(open + 1, close - open - 1));
            }
            if (spelling.substr(quote, 3) == "\"\"\"") {
                return spelling.size() < quote + 6 ? std::string{}
                                                   : std::string(spelling.substr(quote + 3, spelling.size() - quote - 6));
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
                        for (usize count = 1;
                             count < 3 && index + 1 < end && spelling[index + 1] >= '0' && spelling[index + 1] <= '7';
                             ++count) {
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

        std::optional<std::filesystem::path> resolve_quoted_path(core::SourceFileId containing_file,
                                                                 frontend::Token::Symbol symbol, core::SourceSpan span) {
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

        std::optional<core::SourceFileId> load_file(const std::filesystem::path& path, core::SourceSpan span) {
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
                const core::SourceFileId id = files.add(canonical, std::move(contents));
                return id;
            } catch (const std::exception& exception) {
                add_error(span, std::format("Could not load source file '{}': {}", canonical.string(), exception.what()));
                return std::nullopt;
            }
        }

        void parse_file(core::SourceFileId id) {
            if (!parsed_files.insert(id.index()).second) {
                return;
            }
            frontend::SourceFile& file = files.get(id);
            parse_cinnabar_into(file.tokens, ast, diagnostics, id);
        }

        void enqueue(core::SourceFileId id) {
            if (queued_files.insert(static_cast<u32>(id.index())).second) {
                pending.push_back(id);
            }
        }

        void discover_registered_sources(core::SourceFileId id) {
            const u32 key = static_cast<u32>(id.index());
            if (!discovered_files.insert(key).second) return;
            enqueue(id);
            // Loading a dependency can reallocate SourceFileTable::files, so keep
            // a token-buffer copy while recursively discovering more sources.
            const frontend::TokenBuffer tokens = files.get(id).tokens;
            for (usize index = 0; index + 1 < tokens.size(); ++index) {
                if (tokens[index].kind != frontend::Token::Kind::kw_include ||
                    tokens[index + 1].kind != frontend::Token::Kind::string_literal) {
                    continue;
                }
                const core::SourceSpan span{tokens[index].offset, tokens[index + 1].offset + tokens[index + 1].length -
                                                                        tokens[index].offset,
                                            id};
                if (const auto path = resolve_quoted_path(id, tokens[index + 1].text, span)) {
                    if (const auto dependency = load_file(*path, span)) {
                        included_sources[id.index()].push_back(*dependency);
                        discover_registered_sources(*dependency);
                    }
                }
            }
        }

        void register_file_directives(core::SourceFileId id) {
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
                    registered_libraries.push_back(
                        RegisteredLibrary{id, directive.operand, directive.span,
                                          module_directives.contains(static_cast<u32>(index + 1))
                                              ? module_for_directive(id, static_cast<u32>(index + 1))
                                              : std::nullopt});
                }
            }
        }

        std::optional<frontend::Token::Symbol> module_for_directive(core::SourceFileId file, u32 directive_index) const {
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
                        add_error(directive.span,
                                  "Imported source file is not part of this target's completed registration closure");
                        continue;
                    }
                    const bool in_module = module_directives.contains(static_cast<u32>(index + 1));
                    imports.push_back(ResolvedFileImport{
                        directive.span.file, *target, directive.span,
                        reexported_directives.contains(static_cast<u32>(index + 1)),
                        in_module ? module_for_directive(directive.span.file, static_cast<u32>(index + 1)) : std::nullopt});
                } else if (directive.kind == SourceDirective::Kind::import_module) {
                    const bool in_module = module_directives.contains(static_cast<u32>(index + 1));
                    unresolved_module_imports.push_back(UnresolvedModuleImport{
                        directive.span.file, directive.operand, directive.span,
                        reexported_directives.contains(static_cast<u32>(index + 1)),
                        in_module ? module_for_directive(directive.span.file, static_cast<u32>(index + 1)) : std::nullopt});
                }
            }
            std::unordered_set<std::string> declared_modules;
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                declared_modules.insert(std::string(files.string_interner().find(module.name)));
            }
            for (const UnresolvedModuleImport& imported : unresolved_module_imports) {
                if (!imported.module &&
                    !declared_modules.contains(std::string(files.string_interner().find(imported.name)))) {
                    add_error(imported.span, "Imported module is not declared by a registered source in this target");
                }
            }
        }

        void compute_exported_functions() {
            exported_functions_by_file.clear();
            const auto& functions = ast.pool<FunctionDecl>();
            for (usize index = 0; index < functions.size(); ++index) {
                const FunctionDecl& function = functions[index];
                if (function.is_exported) {
                    exported_functions_by_file[function.name_span.file.index()].insert(static_cast<u32>(index + 1));
                }
            }
            for (const ExportDecl& exported : ast.pool<ExportDecl>()) {
                if (!ast.is<FunctionDecl>(exported.declaration)) {
                    continue;
                }
                const FunctionDecl& function = ast.get<FunctionDecl>(exported.declaration);
                exported_functions_by_file[function.name_span.file.index()].insert(
                    static_cast<u32>(exported.declaration.index.index() + 1));
            }

            bool changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (!import.reexported || import.module) {
                        continue;
                    }
                    const auto from = exported_functions_by_file.find(import.imported.index());
                    if (from == exported_functions_by_file.end()) {
                        continue;
                    }
                    auto& to = exported_functions_by_file[import.importer.index()];
                    for (const u32 declaration : from->second) {
                        changed = to.insert(declaration).second || changed;
                    }
                }
            }

            // A module interface is the union of the interfaces explicitly imported
            // in its body. Iterate to a fixed point so module cycles are harmless.
            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                exported_functions_by_module.try_emplace(std::string(files.string_interner().find(module.name)));
            }
            changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (!import.module) continue;
                    const auto from = exported_functions_by_file.find(import.imported.index());
                    if (from == exported_functions_by_file.end()) continue;
                    auto& to = exported_functions_by_module[std::string(files.string_interner().find(*import.module))];
                    for (const u32 declaration : from->second) changed = to.insert(declaration).second || changed;
                }
                for (const UnresolvedModuleImport& import : unresolved_module_imports) {
                    if (!import.module) continue;
                    const auto from = exported_functions_by_module.find(std::string(files.string_interner().find(import.name)));
                    if (from == exported_functions_by_module.end()) continue;
                    auto& to = exported_functions_by_module[std::string(files.string_interner().find(*import.module))];
                    for (const u32 declaration : from->second) changed = to.insert(declaration).second || changed;
                }
            }
        }

        void compute_exported_classes() {
            exported_classes_by_file.clear();
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                if (declaration.is_exported) {
                    exported_classes_by_file[declaration.name_span.file.index()].insert(
                        static_cast<u32>(declaration.symbol.index() + 1));
                }
            }
            for (const ExportDecl& exported : ast.pool<ExportDecl>()) {
                if (!ast.is<ClassDecl>(exported.declaration)) continue;
                const ClassDecl& declaration = ast.get<ClassDecl>(exported.declaration);
                exported_classes_by_file[declaration.name_span.file.index()].insert(
                    static_cast<u32>(declaration.symbol.index() + 1));
            }

            bool changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (!import.reexported || import.module) continue;
                    const auto from = exported_classes_by_file.find(import.imported.index());
                    if (from == exported_classes_by_file.end()) continue;
                    auto& to = exported_classes_by_file[import.importer.index()];
                    for (const u32 symbol : from->second) changed = to.insert(symbol).second || changed;
                }
            }

            for (const ModuleDecl& module : ast.pool<ModuleDecl>()) {
                exported_classes_by_module.try_emplace(std::string(files.string_interner().find(module.name)));
            }
            changed = true;
            while (changed) {
                changed = false;
                for (const ResolvedFileImport& import : imports) {
                    if (!import.module) continue;
                    const auto from = exported_classes_by_file.find(import.imported.index());
                    if (from == exported_classes_by_file.end()) continue;
                    auto& to = exported_classes_by_module[std::string(files.string_interner().find(*import.module))];
                    for (const u32 symbol : from->second) changed = to.insert(symbol).second || changed;
                }
                for (const UnresolvedModuleImport& import : unresolved_module_imports) {
                    if (!import.module) continue;
                    const auto from = exported_classes_by_module.find(std::string(files.string_interner().find(import.name)));
                    if (from == exported_classes_by_module.end()) continue;
                    auto& to = exported_classes_by_module[std::string(files.string_interner().find(*import.module))];
                    for (const u32 symbol : from->second) changed = to.insert(symbol).second || changed;
                }
            }
        }

        bool class_visible(core::SourceFileId source, usize use_offset, const ClassDecl& declaration) const {
            if (declaration.name_span.file == source) return true;
            const u32 symbol = static_cast<u32>(declaration.symbol.index() + 1);
            const auto exported = exported_classes_by_file.find(declaration.name_span.file.index());
            if (exported == exported_classes_by_file.end() || !exported->second.contains(symbol)) return false;

            for (const ResolvedFileImport& import : imports) {
                if (import.importer == source && !import.module && import.imported == declaration.name_span.file &&
                    import.span.offset <= use_offset) return true;
            }
            for (const UnresolvedModuleImport& import : unresolved_module_imports) {
                if (import.importer != source || import.module || import.span.offset > use_offset) continue;
                const auto module = exported_classes_by_module.find(std::string(files.string_interner().find(import.name)));
                if (module != exported_classes_by_module.end() && module->second.contains(symbol)) return true;
            }
            return false;
        }

        void validate_class_visibility() {
            const auto validate_type = [&](auto&& self, const TypeSyntax& type, core::SourceSpan use) -> void {
                if (type.builtin == core::BuiltinType::none && !type.template_parameter) {
                    for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                        if (declaration.symbol == type.symbol && !class_visible(use.file, use.offset, declaration)) {
                            add_error(use, "Class type is not visible here; export it and import its source or module");
                            break;
                        }
                    }
                }
                for (const TypeSyntax& argument : type.type_arguments) self(self, argument, use);
            };

            for (const FunctionDecl& function : ast.pool<FunctionDecl>()) {
                validate_type(validate_type, function.return_type, function.name_span);
                for (const FunctionParameter& parameter : function.parameters) {
                    validate_type(validate_type, parameter.type, parameter.span);
                }
            }
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                for (const BaseClassDecl& base : declaration.base_classes) {
                    validate_type(validate_type, base.type, base.span);
                }
                for (const DataMemberDecl& member : declaration.data_members) {
                    validate_type(validate_type, member.type, member.span);
                }
            }
            for (const TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
                validate_type(validate_type, declaration.target, declaration.name_span);
            }
            for (const VariableDecl& declaration : ast.pool<VariableDecl>()) {
                if (!declaration.is_inferred) validate_type(validate_type, declaration.type, declaration.name_span);
            }
            for (const CastExpr& expression : ast.pool<CastExpr>()) {
                validate_type(validate_type, expression.target_type, expression.operand.span);
            }
        }

        void add_error(core::SourceSpan span, std::string message) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, std::move(message));
        }
    };

} // namespace intermediate
