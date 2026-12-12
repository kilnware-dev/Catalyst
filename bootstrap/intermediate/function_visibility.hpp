#pragma once

#include "declaration_identity.hpp"
#include "intermediate/cinnabar_ast.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace intermediate {

    struct ResolvedFileImport {
        core::SourceFileId importer;
        core::SourceFileId imported;
        core::SourceSpan span;
        bool reexported = false;
        std::optional<frontend::Token::Symbol> module;
    };

    struct UnresolvedModuleImport {
        core::SourceFileId importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        bool reexported = false;
        std::optional<frontend::Token::Symbol> module;
    };

    struct FunctionDeclarationOccurrence {
        SourceDeclId id;
        Expr::ID syntax;
        FunctionDeclId function_id;
        core::SourceSpan name_span;
        frontend::Token::Symbol name;
        std::optional<frontend::Token::Symbol> owner_class;
        bool directly_exported = false;
    };

    class FunctionDeclarationCatalog {
      public:
        explicit FunctionDeclarationCatalog(const CinnabarAST& ast) { collect(ast); }
        FunctionDeclarationCatalog() = default;

        std::span<const FunctionDeclarationOccurrence> occurrences() const noexcept { return occurrences_; }

        const FunctionDeclarationOccurrence* find(SourceDeclId id) const noexcept {
            if (!id || id.index() >= occurrences_.size()) {
                return nullptr;
            }
            return &occurrences_[id.index()];
        }

        std::optional<SourceDeclId> source_id(Expr::ID syntax) const {
            const auto found = by_syntax_.find(key(syntax));
            return found == by_syntax_.end() ? std::nullopt : std::optional<SourceDeclId>(found->second);
        }

        std::optional<SourceDeclId> source_id(FunctionDeclId declaration) const {
            const auto found = by_function_id_.find(declaration);
            return found == by_function_id_.end() ? std::nullopt : std::optional<SourceDeclId>(found->second);
        }

      private:
        struct SyntaxKey {
            Expr::Kind kind;
            Expr::Index index;
            bool operator==(const SyntaxKey&) const = default;
        };

        struct SyntaxKeyHash {
            usize operator()(const SyntaxKey& value) const noexcept {
                return (Expr::Kind::Hash{}(value.kind) << 1) ^ Expr::Index::Hash{}(value.index);
            }
        };

        struct PendingOccurrence {
            usize pool_index = 0;
            core::SourceSpan name_span;
            frontend::Token::Symbol name;
            std::optional<frontend::Token::Symbol> owner_class;
            bool directly_exported = false;
        };

        static SyntaxKey key(Expr::ID syntax) { return SyntaxKey{syntax.kind, syntax.index}; }

        static usize file_order(core::SourceFileId file) { return file ? file.index() : 0; }

        void collect(const CinnabarAST& ast) {
            const auto& functions = ast.pool<FunctionDecl>();
            std::vector<PendingOccurrence> pending;
            pending.reserve(functions.size());
            for (usize index = 0; index < functions.size(); ++index) {
                const FunctionDecl& function = functions[index];
                pending.push_back(PendingOccurrence{index, function.name_span, function.name, function.owner_class,
                                                    function.is_exported});
            }
            std::sort(pending.begin(), pending.end(), [](const PendingOccurrence& left, const PendingOccurrence& right) {
                if (file_order(left.name_span.file) != file_order(right.name_span.file)) {
                    return file_order(left.name_span.file) < file_order(right.name_span.file);
                }
                if (left.name_span.offset != right.name_span.offset) {
                    return left.name_span.offset < right.name_span.offset;
                }
                return left.pool_index < right.pool_index;
            });

            occurrences_.reserve(pending.size());
            for (const PendingOccurrence& source : pending) {
                if (occurrences_.size() >= std::numeric_limits<u32>::max()) {
                    throw std::overflow_error("Source declaration catalog exhausted");
                }
                const u32 value = static_cast<u32>(occurrences_.size() + 1);
                const SourceDeclId id{value};
                const FunctionDeclId function_id{static_cast<u32>(source.pool_index + 1)};
                const Expr::ID syntax{CinnabarAST::kind<FunctionDecl>(),
                                      Expr::Index{static_cast<u32>(function_id.index() + 1)},
                                      source.name_span};
                occurrences_.push_back(FunctionDeclarationOccurrence{id, syntax, function_id, source.name_span,
                                                                      source.name, source.owner_class,
                                                                      source.directly_exported});
                by_syntax_.emplace(key(syntax), id);
                by_function_id_.emplace(function_id, id);
            }

            for (const ExportDecl& exported : ast.pool<ExportDecl>()) {
                if (!ast.is<FunctionDecl>(exported.declaration)) {
                    continue;
                }
                const auto found = by_syntax_.find(key(exported.declaration));
                if (found != by_syntax_.end()) {
                    occurrences_[found->second.index()].directly_exported = true;
                }
            }
        }

        std::vector<FunctionDeclarationOccurrence> occurrences_;
        std::unordered_map<SyntaxKey, SourceDeclId, SyntaxKeyHash> by_syntax_;
        std::unordered_map<FunctionDeclId, SourceDeclId, FunctionDeclId::Hash> by_function_id_;
    };

    class FunctionVisibilityIndex {
      public:
        using ExportSet = std::unordered_set<SourceDeclId, SourceDeclId::Hash>;
        using FileExports = std::unordered_map<usize, ExportSet>;
        using ModuleExports = std::unordered_map<frontend::Token::Symbol, ExportSet,
                                                 frontend::Token::Symbol::Hash>;

        FunctionVisibilityIndex() = default;
        FunctionVisibilityIndex(FunctionDeclarationCatalog declarations, std::vector<ResolvedFileImport> file_imports,
                                std::vector<UnresolvedModuleImport> module_imports, FileExports exported_by_file,
                                ModuleExports exported_by_module)
            : declarations_(std::move(declarations)), file_imports_(std::move(file_imports)),
              module_imports_(std::move(module_imports)), exported_by_file_(std::move(exported_by_file)),
              exported_by_module_(std::move(exported_by_module)) {}

        std::optional<SourceDeclId> source_id(FunctionDeclId declaration) const {
            return declarations_.source_id(declaration);
        }

        bool visible(SourceDeclId declaration, LookupPoint point) const {
            if (!point.file) {
                return true;
            }
            const FunctionDeclarationOccurrence* occurrence = declarations_.find(declaration);
            if (occurrence == nullptr) {
                return false;
            }
            if (occurrence->name_span.file == point.file) {
                return true;
            }
            for (const ResolvedFileImport& import : file_imports_) {
                if (import.importer != point.file || import.module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = exported_by_file_.find(import.imported.index());
                if (exported != exported_by_file_.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            for (const UnresolvedModuleImport& import : module_imports_) {
                if (import.importer != point.file || import.module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = exported_by_module_.find(import.name);
                if (exported != exported_by_module_.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            return false;
        }

        bool any_visible(std::span<const SourceDeclId> declarations, LookupPoint point) const {
            return std::any_of(declarations.begin(), declarations.end(),
                               [&](SourceDeclId declaration) { return visible(declaration, point); });
        }

        const FunctionDeclarationCatalog& declarations() const noexcept { return declarations_; }
        const std::vector<ResolvedFileImport>& file_imports() const noexcept { return file_imports_; }
        const std::vector<UnresolvedModuleImport>& module_imports() const noexcept { return module_imports_; }

      private:
        FunctionDeclarationCatalog declarations_;
        std::vector<ResolvedFileImport> file_imports_;
        std::vector<UnresolvedModuleImport> module_imports_;
        FileExports exported_by_file_;
        ModuleExports exported_by_module_;
    };

} // namespace intermediate
