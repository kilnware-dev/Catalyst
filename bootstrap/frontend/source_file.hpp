#pragma once

#include "core/diagnostic.hpp"
#include "lexer.hpp"

#include <filesystem>
#include <limits>
#include <memory>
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

        const std::vector<SourceFile>& all() const noexcept { return files; }
        StringInterner& string_interner() noexcept { return *interner; }
        usize size() const noexcept { return files.size(); }

      private:
        std::shared_ptr<StringInterner> interner = std::make_shared<StringInterner>();
        std::vector<SourceFile> files;
        std::unordered_map<std::filesystem::path, core::SourceFileId> files_by_path;
    };

} // namespace frontend
