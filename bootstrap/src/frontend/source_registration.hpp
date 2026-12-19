#pragma once

#include "frontend/source.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace frontend {

bool decode_source_path(const SourceFile& file, usize token_index, std::string& path);
bool file_import_string(const SourceFile& file, usize keyword, usize& literal, bool& exported, bool import);
std::vector<std::filesystem::path> source_path_candidates(const SourceFile& containing, std::string_view spelling,
                                                         std::span<const std::filesystem::path> source_paths);
std::filesystem::path existing_source_path(const SourceFile& containing, std::string_view spelling,
                                           std::span<const std::filesystem::path> source_paths);
void add_missing_source_error(core::Diagnostics& diagnostics, const SourceFile& file, const Token& token, std::string_view path,
                              std::string_view operation);
std::vector<SourceFile::ID> visible_source_files_at(const SourceFileTable& sources, SourceFile::ID source, usize offset);

std::vector<SourceFile::ID> module_source_files(const SourceFileTable& sources, std::string_view name);
// Resolve editor links using the very same module identity and library scope
// as normal import validation; unresolved or ambiguous names have no link.
std::optional<SourceFile::EditorLocation> directive_destination(const SourceFileTable& sources,
    const SourceFile& file, const SourceFile::Directive& directive);
SourceFile::EditorLocation module_declaration_location(const SourceFile& file,
    const SourceFile::ModuleDefinition& module);
void validate_module_imports(const SourceFileTable& sources, core::Diagnostics& diagnostics);

void register_source_closure(SourceFileTable& sources, SourceFile::ID entry, std::span<const std::filesystem::path> source_paths,
                             core::Diagnostics& diagnostics);

} // namespace frontend
