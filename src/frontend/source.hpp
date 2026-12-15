#pragma once

#include "core/diagnostic.hpp"
#include "frontend/lexer/lexer.hpp"

#include <deque>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace frontend {

    struct SourceFile {
        using ID = identifier<SourceFile>;

        struct Import {
            ID target;
            usize offset{};
            bool exported{};
        };

        struct ModuleImport {
            std::string name;
            usize offset{};
        };

        ID id;
        std::filesystem::path canonical_path;
        std::string contents;
        TokenBuffer tokens;
        std::vector<core::SyntaxHighlight> highlights;
        std::vector<Import> imports;
        std::vector<ModuleImport> module_imports;
    };

    class SourceFileTable {
      public:
        // The interner owner must outlive this table and all token buffers it stores.
        explicit SourceFileTable(IdentifierTable& interner) : interner(interner) {}
        SourceFileTable(const SourceFileTable&) = delete;
        SourceFileTable& operator=(const SourceFileTable&) = delete;
        SourceFileTable(SourceFileTable&&) = delete;
        SourceFileTable& operator=(SourceFileTable&&) = delete;

        SourceFile::ID add(const std::filesystem::path& path, std::string contents) {
            std::error_code error;
            const std::filesystem::path absolute = std::filesystem::absolute(path, error);
            if (error) {
                throw std::filesystem::filesystem_error("Could not make a source path absolute", path, error);
            }
            const std::filesystem::path canonical = std::filesystem::weakly_canonical(absolute, error);
            if (error) {
                throw std::filesystem::filesystem_error("Could not canonicalize a source path", absolute, error);
            }

            if (const auto found = files_by_path.find(canonical); found != files_by_path.end()) {
                SourceFile& existing = get(found->second);
                if (existing.contents != contents) {
                    throw std::logic_error("A canonical source path cannot identify different source contents");
                }
                return found->second;
            }
            if (files.size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("Source file table exhausted");
            }

            const SourceFile::ID id{static_cast<u32>(files.size() + 1)};
            TokenBuffer tokens = lex(contents, interner);
            files.push_back(std::make_unique<SourceFile>(SourceFile{id, canonical, std::move(contents), std::move(tokens), {}, {}, {}}));
            files_by_path.emplace(canonical, id);
            return id;
        }

        SourceFile::ID load(const std::filesystem::path& path) {
            std::error_code error;
            const std::filesystem::path absolute = std::filesystem::absolute(path, error);
            if (error) {
                throw std::filesystem::filesystem_error("Could not make a source path absolute", path, error);
            }
            const std::filesystem::path canonical = std::filesystem::weakly_canonical(absolute, error);
            if (error) {
                throw std::filesystem::filesystem_error("Could not canonicalize a source path", absolute, error);
            }
            if (const auto found = files_by_path.find(canonical); found != files_by_path.end()) {
                return found->second;
            }

            std::ifstream input(canonical, std::ios::binary);
            if (!input) {
                throw std::filesystem::filesystem_error("Could not open source file", canonical,
                    std::make_error_code(std::errc::no_such_file_or_directory));
            }
            std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
            return add(canonical, std::move(contents));
        }

        SourceFile& get(SourceFile::ID id) {
            if (!id || id.index() >= files.size()) {
                throw std::out_of_range("Invalid source file identifier");
            }
            return *files[id.index()];
        }

        const SourceFile& get(SourceFile::ID id) const {
            if (!id || id.index() >= files.size()) {
                throw std::out_of_range("Invalid source file identifier");
            }
            return *files[id.index()];
        }

        const std::deque<std::unique_ptr<SourceFile>>& all() const noexcept { return files; }
        const std::vector<std::string>& library_dependencies() const noexcept { return libraries; }
        void add_library_dependency(std::string name) {
            if (std::find(libraries.begin(), libraries.end(), name) == libraries.end()) {
                libraries.push_back(std::move(name));
            }
        }
        std::optional<SourceFile::ID> find(const std::filesystem::path& canonical_path) const {
            const auto found = files_by_path.find(canonical_path);
            return found == files_by_path.end() ? std::nullopt : std::optional<SourceFile::ID>(found->second);
        }
        bool contains(SourceFile::ID id) const { return id && id.index() < files.size(); }
        IdentifierTable& identifier_table() noexcept { return interner; }
        usize size() const noexcept { return files.size(); }

      private:
        IdentifierTable& interner;
        std::deque<std::unique_ptr<SourceFile>> files;
        std::unordered_map<std::filesystem::path, SourceFile::ID> files_by_path;
        std::vector<std::string> libraries;
    };

    inline std::string source_path_to_utf8(const std::filesystem::path& path) {
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    inline std::string render_source_diagnostics(const SourceFileTable& files, const core::Diagnostics& diagnostics,
                                                 core::DiagnosticOptions options = {}) {
        if (options.format == core::DiagnosticFormat::json) {
            std::vector<core::DiagnosticSource> sources;
            sources.reserve(files.size());
            for (const auto& file_entry : files.all()) {
                const SourceFile& file = *file_entry;
                sources.push_back(core::DiagnosticSource{file.id, file.contents, source_path_to_utf8(file.canonical_path)});
            }
            return core::render_diagnostics_json(sources, diagnostics, options.failure_message);
        }

        if (files.all().empty()) {
            return core::render_diagnostics({}, {}, diagnostics, options);
        }

        std::ostringstream output;
        const SourceFile::ID fallback_file = files.all().front()->id;
        bool rendered_text = false;
        for (const auto& file_entry : files.all()) {
            const SourceFile& file = *file_entry;
            core::Diagnostics local;
            for (const core::Error& error : diagnostics.errors) {
                const bool has_known_owner = files.contains(error.span().file);
                if ((!error.span().file || !has_known_owner) ? file.id == fallback_file : error.span().file == file.id) {
                    local.errors.push_back(error);
                }
            }
            for (const core::Warning& warning : diagnostics.warnings) {
                const bool has_known_owner = files.contains(warning.span.file);
                if ((!warning.span.file || !has_known_owner) ? file.id == fallback_file : warning.span.file == file.id) {
                    local.warnings.push_back(warning);
                }
            }
            for (const core::Information& information : diagnostics.information) {
                const bool has_known_owner = files.contains(information.span.file);
                if ((!information.span.file || !has_known_owner) ? file.id == fallback_file : information.span.file == file.id) {
                    local.information.push_back(information);
                }
            }
            if (!local.has_errors() && !local.has_warnings() && !local.has_information()) {
                continue;
            }

            if (rendered_text) {
                output << '\n';
            }
            output << core::render_diagnostics(file.contents, source_path_to_utf8(file.canonical_path), local, options, file.highlights);
            rendered_text = true;
        }
        if (!rendered_text && !options.failure_message.empty()) {
            const SourceFile& file = *files.all().front();
            output << core::render_diagnostics(file.contents, source_path_to_utf8(file.canonical_path), diagnostics, options, file.highlights);
        }
        return output.str();
    }

} // namespace frontend

