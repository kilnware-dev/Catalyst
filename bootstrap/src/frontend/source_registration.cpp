#include "frontend/source_registration.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <set>
#include <functional>

namespace frontend {

bool decode_source_path(const SourceFile& file, usize token_index, std::string& path) {
    const std::string_view spelling = file.tokens.identifier_table().find(file.tokens[token_index].text);
    const usize opening = spelling.find('"');
    if (opening == std::string_view::npos || spelling.size() <= opening + 1 || spelling.back() != '"') {
        return false;
    }

    for (usize index = opening + 1; index + 1 < spelling.size(); ++index) {
        char character = spelling[index];
        if (character == '\\') {
            if (++index + 1 >= spelling.size()) {
                return false;
            }
            switch (spelling[index]) {
            case '\\': character = '\\'; break;
            case '"': character = '"'; break;
            case 'n': character = '\n'; break;
            case 'r': character = '\r'; break;
            case 't': character = '\t'; break;
            default: return false;
            }
        }
        path.push_back(character);
    }
    return !path.empty();
}

bool file_import_string(const SourceFile& file, usize keyword, usize& literal, bool& exported, bool import) {
    const auto& tokens = file.tokens;
    exported = false;
    literal = keyword + 1;
    if (import && tokens[keyword].kind == Token::Kind::kw_export) {
        if (literal >= tokens.size() || tokens[literal].kind != Token::Kind::kw_import) {
            return false;
        }
        exported = true;
        ++literal;
    }
    return literal + 1 < tokens.size() && tokens[literal].kind == Token::Kind::string_literal &&
           tokens[literal + 1].kind == Token::Kind::punc_semicolon;
}

std::vector<std::filesystem::path> source_path_candidates(const SourceFile& containing, std::string_view spelling,
                                                          std::span<const std::filesystem::path> source_paths) {
    const std::filesystem::path requested{std::u8string(
        reinterpret_cast<const char8_t*>(spelling.data()), spelling.size())};
    if (requested.is_absolute()) {
        return {requested};
    }

    std::vector<std::filesystem::path> result;
    result.push_back(containing.canonical_path.parent_path() / requested);
    for (const std::filesystem::path& directory : source_paths) result.push_back(directory / requested);
    return result;
}

std::filesystem::path existing_source_path(const SourceFile& containing, std::string_view spelling,
                                           std::span<const std::filesystem::path> source_paths) {
    for (const std::filesystem::path& candidate : source_path_candidates(containing, spelling, source_paths)) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(candidate, error) || error) {
            continue;
        }
        const auto canonical = std::filesystem::weakly_canonical(candidate, error);
        if (!error) {
            return canonical;
        }
    }
    return {};
}

// Resolve against the request snapshot rather than bypassing editor overlays.
static std::filesystem::path registered_source_path(const SourceFileTable& sources, const SourceFile& containing,
                                                      std::string_view spelling,
                                                      std::span<const std::filesystem::path> source_paths) {
    for (const auto& candidate : source_path_candidates(containing, spelling, source_paths)) {
        std::error_code error;
        auto absolute = std::filesystem::absolute(candidate, error);
        if (error) continue;
        auto canonical = std::filesystem::weakly_canonical(absolute, error);
        if (!error && sources.source_exists(canonical)) return canonical;
    }
    return {};
}

void add_missing_source_error(core::Diagnostics& diagnostics, const SourceFile& file, const Token& token, std::string_view path,
                              std::string_view operation) {
    core::Error error(core::ErrorCode::SemanticError, SourceSpan{token.offset, token.length, file.id},
                      std::string(operation) + " file was not found: " + std::string(path));
    error.add_note("paths are searched relative to this source file, then through the configured source paths");
    diagnostics.errors.push_back(std::move(error));
}

namespace {
struct ModuleLookup {
    const SourceFileTable& sources;
    std::vector<SourceFile::ID> files;
    std::set<std::pair<std::string,std::string>> modules;
    bool add(SourceFile::ID id) {
        if(std::find(files.begin(),files.end(),id)!=files.end())return false;
        files.push_back(id);return true;
    }
    void file(SourceFile::ID id) {
        if(!add(id))return;
        const auto& src=sources.get(id);
        for(const auto& edge:src.imports)if(edge.exported)file(edge.target);
        for(const auto& edge:src.module_imports)if(edge.exported)module(edge.name,src.library_owner);
    }
    void module(std::string_view name,const std::string& owner={}) {
        if(!modules.emplace(owner,name).second)return;
        if(!owner.empty()){
            auto scope=sources.library_scopes.find(owner);if(scope==sources.library_scopes.end())return;
            auto found=scope->second.find(std::string(name));if(found==scope->second.end()||found->second.size()!=1)return;
            for(auto id:found->second.front())file(id);return;
        }
        const auto found=sources.library_modules.find(std::string(name));
        const SourceFile::ModuleDefinition* definition=nullptr;
        usize count=found==sources.library_modules.end()?0:found->second.size();
        for(const auto& src:sources.all())for(const auto& candidate:src->modules)
            if(candidate.name==name){definition=&candidate;++count;}
        if(count!=1)return;
        if(definition) {
            for(const auto& edge:definition->imports)file(edge.target);
            for(const auto& edge:definition->modules)module(edge.name);
        }else for(auto id:found->second.front())file(id);
    }
};
usize module_count(const SourceFileTable& sources,std::string_view name,const std::string& owner) {
    if(!owner.empty()){
        auto scope=sources.library_scopes.find(owner);if(scope==sources.library_scopes.end())return 0;
        auto found=scope->second.find(std::string(name));return found==scope->second.end()?0:found->second.size();
    }
    auto found=sources.library_modules.find(std::string(name));
    usize count=found==sources.library_modules.end()?0:found->second.size();
    for(const auto& src:sources.all())for(const auto& module:src->modules)if(module.name==name)++count;
    return count;
}
}
std::vector<SourceFile::ID> module_source_files(const SourceFileTable& sources,std::string_view name) {
    ModuleLookup lookup{sources};lookup.module(name);return std::move(lookup.files);
}
std::vector<SourceFile::ID> visible_source_files_at(const SourceFileTable& sources, SourceFile::ID source_id, usize offset) {
    if(!sources.contains(source_id))return {};
    ModuleLookup lookup{sources};
    lookup.add(source_id);
    const auto& file=sources.get(source_id);
    for(const auto& edge:file.imports)if(edge.offset<=offset)lookup.file(edge.target);
    for(const auto& edge:file.module_imports)if(edge.offset<=offset)lookup.module(edge.name,file.library_owner);
    return std::move(lookup.files);
}
SourceFile::EditorLocation module_declaration_location(const SourceFile& file,
    const SourceFile::ModuleDefinition& module) {
    auto token = std::lower_bound(file.tokens.begin(), file.tokens.end(), module.offset,
        [](const Token& token, usize offset) { return token.offset < offset; });
    if (token == file.tokens.end() || token->kind != Token::Kind::kw_module ||
        ++token == file.tokens.end() || token->kind != Token::Kind::identifier) return {};
    return {file.navigation_path(), token->offset, token->length};
}

std::optional<SourceFile::EditorLocation> directive_destination(const SourceFileTable& sources,
    const SourceFile& file, const SourceFile::Directive& directive) {
    using Kind = SourceFile::Directive::Kind;
    if (directive.kind == Kind::file) {
        if (!directive.destination.path.empty()) return directive.destination;
        return {};
    }
    if (directive.kind == Kind::library) {
        auto found = sources.library_navigation_paths.find(directive.name);
        if (found != sources.library_navigation_paths.end()) return SourceFile::EditorLocation {found->second};
        return {};
    }
    if (module_count(sources, directive.name, file.library_owner) != 1) return {};
    const auto* locations = &sources.library_module_locations;
    if (file.library_owner.empty()) {
        for (const auto& source : sources.all()) {
            for (const auto& module : source->modules) {
                if (module.name == directive.name) {
                    auto location = module_declaration_location(*source, module);
                    if (!location.path.empty()) return location;
                    return {};
                }
            }
        }
    } else {
        const auto scope = sources.library_scope_locations.find(file.library_owner);
        if (scope == sources.library_scope_locations.end()) return {};
        locations = &scope->second;
    }
    const auto found = locations->find(directive.name);
    if (found != locations->end() && found->second.size() == 1 && !found->second.front().path.empty())
        return found->second.front();
    return {};
}

void validate_module_imports(const SourceFileTable& sources,core::Diagnostics& diagnostics) {
    for(const auto& src:sources.all()) {
        auto check=[&](const SourceFile::ModuleImport& edge){
            const auto count=module_count(sources,edge.name,src->library_owner);
            if(count!=1)diagnostics.errors.emplace_back(core::ErrorCode::SemanticError,
                SourceSpan{edge.offset,0,src->id},count?"ambiguous module: "+edge.name:"unregistered module: "+edge.name);
        };
        for(const auto& edge:src->module_imports)check(edge);
        for(const auto& definition:src->modules)for(const auto& edge:definition.modules)check(edge);
    }
}

void register_source_closure(SourceFileTable& sources, SourceFile::ID entry, std::span<const std::filesystem::path> source_paths,
                             core::Diagnostics& diagnostics) {
    if (!sources.contains(entry)) {
        return;
    }

    using Kind = SourceFile::Directive::Kind;
    const auto record = [&](SourceFile& file, Kind kind, usize first, usize last,
                            std::string name = {}, SourceFile::EditorLocation destination = {}) {
        if (!sources.collect_semantic) return;
        const auto offset = file.tokens[first].offset;
        const auto& end = file.tokens[last];
        file.directives.push_back({kind, offset, end.offset + end.length - offset,
                                   std::move(name), std::move(destination)});
    };
    // Registration is an idempotent graph walk: adding a file already in the
    // table does not enqueue a second copy, so include cycles terminate.
    for (usize file_index = 0; file_index < sources.size(); ++file_index) {
        const SourceFile::ID file_id{static_cast<u32>(file_index + 1)};
        SourceFile& file = sources.get(file_id);
        file.directives.clear();
        for (usize index = 0; index < file.tokens.size(); ++index) {
            if (file.tokens[index].kind != Token::Kind::kw_include) {
                continue;
            }

            const usize literal_index = index + 1;
            if (literal_index + 1 < file.tokens.size() && file.tokens[literal_index].kind == Token::Kind::string_literal &&
                file.tokens[literal_index + 1].kind == Token::Kind::punc_semicolon) {
                std::string path;
                if (!decode_source_path(file, literal_index, path)) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError,
                        SourceSpan{file.tokens[literal_index].offset, file.tokens[literal_index].length, file.id},
                        "include path is not a supported ordinary string literal");
                    continue;
                }
                const std::filesystem::path resolved = registered_source_path(sources, file, path, source_paths);
                if (resolved.empty()) {
                    add_missing_source_error(diagnostics, file, file.tokens[literal_index], path, "included");
                    continue;
                }
                if(resolved.extension()!=".cb"&&!sources.has_foreign_frontend(resolved)){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{file.tokens[literal_index].offset,file.tokens[literal_index].length,file.id},"no frontend configured for "+resolved.extension().string()+" files");continue;}
                try {
                    const auto included = sources.load(resolved);
                    record(file, Kind::file, index, literal_index + 1, {},
                           {sources.get(included).canonical_path});
                } catch (const std::filesystem::filesystem_error&) {
                    add_missing_source_error(diagnostics, file, file.tokens[literal_index], path, "included");
                }
                index = literal_index + 1;
                continue;
            }

            if (literal_index + 3 < file.tokens.size() && file.tokens[literal_index].kind == Token::Kind::punc_lchevron &&
                file.tokens[literal_index + 1].kind == Token::Kind::identifier && file.tokens[literal_index + 2].kind == Token::Kind::punc_rchevron &&
                file.tokens[literal_index + 3].kind == Token::Kind::punc_semicolon) {
                const std::string name{sources.identifier_table().find(file.tokens[literal_index + 1].text)};
                sources.add_library_dependency(name);
                record(file, Kind::library, index, literal_index + 3, name);
                index = literal_index + 3;
            }
        }
    }

    // File imports are checked only after the registration closure is complete.
    for (usize file_index = 0; file_index < sources.size(); ++file_index) {
        const SourceFile::ID file_id{static_cast<u32>(file_index + 1)};
        SourceFile& file = sources.get(file_id);
        // Re-running discovery after adding a source provider is idempotent.
        file.imports.clear();file.module_imports.clear();file.modules.clear();
        std::vector<std::pair<usize,usize>> module_stack;
        usize depth=0;
        for (usize index = 0; index < file.tokens.size(); ++index) {
            if(file.tokens[index].kind==Token::Kind::kw_module && index+2<file.tokens.size() &&
               file.tokens[index+1].kind==Token::Kind::identifier && file.tokens[index+2].kind==Token::Kind::punc_lbrace) {
                std::string name{sources.identifier_table().find(file.tokens[index+1].text)};
                if(!module_stack.empty()) {
                    auto& parent=file.modules[module_stack.back().first];
                    name=parent.name+"::"+name;
                    parent.modules.push_back({name,file.tokens[index].offset,true});
                }
                file.modules.push_back({name,file.tokens[index].offset});
                module_stack.emplace_back(file.modules.size()-1,++depth);
                index+=2;continue;
            }
            if(file.tokens[index].kind==Token::Kind::punc_lbrace){++depth;continue;}
            if(file.tokens[index].kind==Token::Kind::punc_rbrace){
                if(!module_stack.empty()&&module_stack.back().second==depth)module_stack.pop_back();
                if(depth) --depth;
                continue;
            }
            auto* active=module_stack.empty()?nullptr:&file.modules[module_stack.back().first];
            const bool starts_import = file.tokens[index].kind == Token::Kind::kw_import || file.tokens[index].kind == Token::Kind::kw_export;
            if (!starts_import) {
                continue;
            }
            usize literal_index{};
            bool exported{};
            if (!file_import_string(file, index, literal_index, exported, true)) {
                usize import_index = index;
                if (file.tokens[index].kind == Token::Kind::kw_export && index + 1 < file.tokens.size() &&
                    file.tokens[index + 1].kind == Token::Kind::kw_import) {
                    import_index = index + 1;
                }
                if (import_index + 3 < file.tokens.size() && file.tokens[import_index].kind == Token::Kind::kw_import &&
                    file.tokens[import_index + 1].kind == Token::Kind::punc_lchevron &&
                    file.tokens[import_index + 2].kind == Token::Kind::identifier) {
                    usize end=import_index+3;
                    std::string name{sources.identifier_table().find(file.tokens[import_index+2].text)};
                    while(end+1<file.tokens.size()&&file.tokens[end].kind==Token::Kind::punc_coloncolon&&file.tokens[end+1].kind==Token::Kind::identifier){
                        name+="::";name+=sources.identifier_table().find(file.tokens[end+1].text);end+=2;
                    }
                    if(end+1<file.tokens.size()&&file.tokens[end].kind==Token::Kind::punc_rchevron&&file.tokens[end+1].kind==Token::Kind::punc_semicolon){
                        auto& imports=active?active->modules:file.module_imports;
                        record(file, Kind::module, index, end + 1, name);
                        imports.push_back({std::move(name),file.tokens[index].offset,import_index!=index});
                        index=end+1;
                    }
                }
                continue;
            }

            std::string path;
            if (!decode_source_path(file, literal_index, path)) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError,
                    SourceSpan{file.tokens[literal_index].offset, file.tokens[literal_index].length, file.id},
                    "import path is not a supported ordinary string literal");
                continue;
            }
            const std::filesystem::path resolved = registered_source_path(sources, file, path, source_paths);
            const auto imported = resolved.empty() ? std::optional<SourceFile::ID>{} : sources.find(resolved);
            if (!imported) {
                add_missing_source_error(diagnostics, file, file.tokens[literal_index], path, "imported");
                continue;
            }
            if(sources.get(*imported).foreign_source){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{file.tokens[literal_index].offset,file.tokens[literal_index].length,file.id},"foreign source provides no Cinnabar declarations; use an extern C binding");continue;}
            auto& imports=active?active->imports:file.imports;
            imports.push_back(SourceFile::Import{*imported, file.tokens[index].offset, exported});
            record(file, Kind::file, index, literal_index + 1, {}, {sources.get(*imported).canonical_path});
            index = literal_index + 1;
        }
    }
}

} // namespace frontend
