#pragma once

#include "core/diagnostic.hpp"
#include "lexer.hpp"

#include <filesystem>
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
        core::SourceFileId id;
        std::filesystem::path canonical_path;
        std::string contents;
        TokenBuffer tokens;
        std::vector<core::SyntaxHighlight> highlights;
    };

    class SourceFileTable {
      public:
        // The interner owner must outlive this table and all token buffers it stores.
        explicit SourceFileTable(StringInterner& interner) : interner(interner) {}
        SourceFileTable(const SourceFileTable&) = delete;
        SourceFileTable& operator=(const SourceFileTable&) = delete;
        SourceFileTable(SourceFileTable&&) = delete;
        SourceFileTable& operator=(SourceFileTable&&) = delete;

        core::SourceFileId add(const std::filesystem::path& path, std::string contents) {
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

            const core::SourceFileId id{static_cast<u32>(files.size() + 1)};
            TokenBuffer tokens = lex(contents, interner);
            files.push_back(SourceFile{id, canonical, std::move(contents), std::move(tokens), {}});
            files_by_path.emplace(canonical, id);
            return id;
        }

        SourceFile& get(core::SourceFileId id) {
            if (!id || id.index() >= files.size()) {
                throw std::out_of_range("Invalid source file identifier");
            }
            return files[id.index()];
        }

        const SourceFile& get(core::SourceFileId id) const {
            if (!id || id.index() >= files.size()) {
                throw std::out_of_range("Invalid source file identifier");
            }
            return files[id.index()];
        }

        std::vector<SourceFile>& all() noexcept { return files; }
        const std::vector<SourceFile>& all() const noexcept { return files; }
        std::optional<core::SourceFileId> find(const std::filesystem::path& canonical_path) const {
            const auto found = files_by_path.find(canonical_path);
            return found == files_by_path.end() ? std::nullopt : std::optional<core::SourceFileId>(found->second);
        }
        StringInterner& string_interner() noexcept { return interner; }
        usize size() const noexcept { return files.size(); }

      private:
        StringInterner& interner;
        std::vector<SourceFile> files;
        std::unordered_map<std::filesystem::path, core::SourceFileId> files_by_path;
    };

    inline std::string source_path_to_utf8(const std::filesystem::path& path) {
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    inline void render_source_diagnostics(const SourceFileTable& files, const core::Diagnostics& diagnostics,
                                          std::ostream& out, core::DiagnosticOptions options = {}) {
        if (files.all().empty()) {
            core::render_diagnostics({}, {}, diagnostics, out, options);
            return;
        }

        const core::SourceFileId fallback_file = files.all().front().id;
        std::vector<std::string> json_items;
        bool rendered_text = false;
        for (const SourceFile& file : files.all()) {
            core::Diagnostics local;
            for (const core::Error& error : diagnostics.errors) {
                const core::SourceFileId error_file = error.span().file ? error.span().file : fallback_file;
                if (error_file == file.id) {
                    local.errors.push_back(error);
                }
            }
            for (const core::Warning& warning : diagnostics.warnings) {
                const core::SourceFileId warning_file = warning.span.file ? warning.span.file : fallback_file;
                if (warning_file == file.id) {
                    local.warnings.push_back(warning);
                }
            }
            if (!local.has_errors() && !local.has_warnings()) {
                continue;
            }

            core::DiagnosticOptions local_options = options;
            local_options.failure_message = {};
            std::ostringstream rendered;
            core::render_diagnostics(file.contents, source_path_to_utf8(file.canonical_path), local, rendered, local_options,
                                     file.highlights);
            if (options.format == core::DiagnosticFormat::json) {
                constexpr std::string_view prefix = "{\"diagnostics\":[";
                const std::string text = rendered.str();
                const usize begin = text.find(prefix);
                const usize end = text.rfind("],\"success\":");
                if (begin != std::string::npos && end != std::string::npos && end >= begin + prefix.size()) {
                    json_items.push_back(text.substr(begin + prefix.size(), end - begin - prefix.size()));
                }
            } else {
                if (rendered_text) {
                    out << '\n';
                }
                out << rendered.str();
                rendered_text = true;
            }
        }

        if (options.format != core::DiagnosticFormat::json) {
            if (!rendered_text && !options.failure_message.empty()) {
                const SourceFile& file = files.all().front();
                core::render_diagnostics(file.contents, source_path_to_utf8(file.canonical_path), diagnostics, out, options,
                                         file.highlights);
            }
            return;
        }

        out << "{\"diagnostics\":[";
        bool first = true;
        for (const std::string& items : json_items) {
            if (items.empty()) {
                continue;
            }
            if (!first) {
                out << ',';
            }
            out << items;
            first = false;
        }
        out << "],\"success\":" << (diagnostics.has_errors() || !options.failure_message.empty() ? "false" : "true");
        if (!options.failure_message.empty()) {
            std::string escaped;
            for (const char character : options.failure_message) {
                switch (character) {
                case '"':
                    escaped += "\\\"";
                    break;
                case '\\':
                    escaped += "\\\\";
                    break;
                case '\n':
                    escaped += "\\n";
                    break;
                case '\r':
                    escaped += "\\r";
                    break;
                case '\t':
                    escaped += "\\t";
                    break;
                default:
                    escaped.push_back(character);
                    break;
                }
            }
            out << ",\"error\":\"" << escaped << '"';
        }
        out << "}\n";
    }

} // namespace frontend
