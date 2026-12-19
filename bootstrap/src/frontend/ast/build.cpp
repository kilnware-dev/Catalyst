#include "frontend/ast/builder.hpp"
#include "frontend/grammar/language.hpp"
#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/conversion.hpp"
#include "frontend/ast/expr/boolean.hpp"
#include "frontend/ast/expr/nullptr.hpp"
#include "frontend/ast/expr/integer.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "frontend/ast/expr/result_dispatch.hpp"
#include "frontend/ast/expr/string.hpp"
#include "frontend/ast/expr/size.hpp"
#include "frontend/ast/expr/new.hpp"
#include "frontend/ast/expr/unary.hpp"
#include "frontend/ast/stmt/block.hpp"
#include "frontend/ast/stmt/declaration.hpp"
#include "frontend/ast/stmt/return.hpp"
#include "frontend/ast/stmt/for.hpp"
#include "frontend/ast/stmt/discard.hpp"
#include "frontend/ast/stmt/loop_control.hpp"
#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/decl/class.hpp"
#include "frontend/token_name.hpp"
#include "frontend/source_registration.hpp"

#include <functional>
#include <algorithm>
#include <limits>
#include <string>
#include <stdexcept>

namespace frontend::ast {

    struct planned_type {
        Token::Kind kind{Token::Kind::none};
        IdentifierTable::Symbol name;
        SourceSpan span;
        u32 pointer_depth{};
        Token::Kind reference_kind{Token::Kind::none};
        Token::Kind qualifier{Token::Kind::none};
        IdentifierTable::Symbol qualifier_source;
        std::vector<planned_type> template_arguments;
        bool inline_class{};
        bool function_type{};
        std::string function_abi;
        std::string lookup_scope;
    };

    struct planned_template_parameter {
        TemplateParameterList::Parameter::Kind kind{TemplateParameterList::Parameter::Kind::Type};
        IdentifierTable::Symbol name;
        planned_type value_type;
        planned_type default_type;
        bool has_default{};
        bool pack{};
        SourceSpan span;
    };

    struct planned_parameter {
        IdentifierTable::Symbol name;
        planned_type type;
    };

    struct planned_constructor_initializer {
        IdentifierTable::Symbol member;
        forest_node::ID expression;
        SourceSpan span;
    };

    struct planned_field {
        IdentifierTable::Symbol name;
        planned_type type;
        SourceSpan span;
    };

    struct planned_statement {
        enum class Kind : u08 { Return, Raise, Block, Variable, Expression, Conditional, For, Discard, Break, Continue, While };
        Kind kind;
        SourceSpan span;
        forest_node::ID expression;
        forest_node::ID syntax;
        Token::Kind type{Token::Kind::none};
        planned_type declared_type;
        IdentifierTable::Symbol name;
        std::vector<forest_node::ID> arguments;
        bool has_constructor_initializer{};
        bool abandon{};
        std::vector<planned_statement> children;
        forest_node::ID condition;
        forest_node::ID increment;
        std::vector<planned_statement> alternate_children;
    };

    struct planned_requirement {
        planned_type owner_type;
        IdentifierTable::Symbol name;
        std::vector<planned_type> parameters;
        std::vector<planned_type> results;
        std::vector<planned_type> failures;
        bool has_receiver{};
        bool receiver_mutable{};
        SourceSpan span;
    };

    struct planned_function {
        SourceSpan span;
        SourceSpan body_span;
        decl::Class::ID owner_class;
        decl::Function::Kind kind{decl::Function::Kind::Ordinary};
        IdentifierTable::Symbol name;
        std::string namespace_prefix;
        bool exported{};
        bool external{};
        bool native_extern{};
        std::string function_abi;
        bool discardable{};
        bool deleted{};
        bool private_member{};
        std::vector<planned_requirement> requirements;
        std::vector<planned_type> concept_references;
        std::vector<planned_type> result_types;
        std::vector<planned_type> failure_types;
        std::vector<planned_template_parameter> template_parameters;
        std::vector<planned_template_parameter> type_parameters;
        std::vector<planned_parameter> parameters;
        std::vector<planned_constructor_initializer> constructor_initializers;
        std::vector<planned_statement> statements;
        bool has_receiver{};
        bool receiver_mutable{};
        bool receiver_deduced{};
    };

    struct planned_class {
        SourceSpan span;
        IdentifierTable::Symbol name;
        bool exported{};
        std::vector<planned_template_parameter> template_parameters;
        std::vector<planned_field> fields;
        std::vector<usize> method_indices;
        bool incomplete{};
        Token::Kind enum_base{Token::Kind::none};
        std::vector<std::pair<IdentifierTable::Symbol, std::string>> enumerators;
    };

    struct planned_alias {
        IdentifierTable::Symbol name;
        planned_type target;
        SourceSpan span;
        bool exported{};
        std::vector<planned_type> alternatives;
    };

    core::Result<void> ast_builder::index_environment(const grammar::Grammar& grammar, const parse_forest& forest,
                                                       forest_node::ID root, SourceFile::ID file) {
        const auto& tokens = sources.get(file).tokens;
        auto match = [&](forest_node::ID id) { return select_match(grammar, forest, id); };
        auto spelling = [&](forest_node::ID id) {
            std::string name;
            const auto& node = forest.get(id);
            for (auto i = forest.position(node.begin).token_index; i < forest.position(node.end).token_index; ++i)
                name += tokens[i].kind == Token::Kind::punc_coloncolon ? "::" : std::string(sources.identifier_table().find(tokens[i].text));
            return name;
        };
        auto failure = [&]() { return std::unexpected(core::Error{core::ErrorCode::SemanticError, SourceSpan{0,0,file}, "cannot index declaration environment"}); };
        auto unit = match(root);
        if (!unit) return failure();
        std::vector<std::pair<forest_node::ID,std::string>> stack{{unit->captures.at(0).node, ""}};
        using R = grammar::language_rules;
        std::function<core::Result<void>(forest_node::ID, std::string, bool)> index_class;
        index_class = [&](forest_node::ID id, std::string prefix, bool exported) -> core::Result<void> {
            auto parsed = match(id);
            if (!parsed) return failure();
            const bool templated = parsed->captures.size() == 7;
            auto name = spelling(parsed->captures.at(templated ? 2 : 1).node);
            if (!prefix.empty()) name = prefix + name;
            EnvironmentEntry entry;
            entry.name = name;
            entry.exported = exported;
            entry.type_declaration = true;
            entry.span = SourceSpan{tokens[forest.position(forest.get(id).begin).token_index].offset,0,file};
            environment.push_back(std::move(entry));
            if (parsed->captures.size() == 3) return {};
            auto fields_id = parsed->captures.at(templated ? 4 : 3).node;
            for (;;) {
                auto fields = match(fields_id);
                if (!fields) return failure();
                if (fields->captures.empty()) break;
                auto field = match(fields->captures.at(0).node);
                if (!field) return failure();
                if (field->captures.size() == 1 && field->captures.front().kind == grammar::SymbolKind::Rule &&
                    forest.get(field->captures.front().node).rule == R::class_declaration()) {
                    auto result = index_class(field->captures.front().node, name + "::", exported);
                    if (!result) return result;
                }
                fields_id = fields->captures.at(1).node;
            }
            return {};
        };
        while (!stack.empty()) {
            auto [id,prefix] = stack.back(); stack.pop_back();
            auto seq = match(id);
            if (!seq) return failure();
            if (seq->captures.empty()) continue;
            bool exported = seq->captures.front().kind == grammar::SymbolKind::Token;
            auto node = seq->captures.at(exported ? 1 : 0).node;
            stack.emplace_back(seq->captures.at(exported ? 2 : 1).node,prefix);
            auto rule = forest.get(node).rule;
            if (rule != R::namespace_declaration() && rule != R::module_declaration() && rule != R::named_concept() &&
                rule != R::class_declaration() && rule != R::type_alias() && rule != R::scoped_enum() &&
                rule != R::function() && rule != R::fallible_function() && rule != R::foreign_function()) continue;
            auto parsed = match(node);
            if (!parsed) return failure();
            auto token_name_at = [&](usize capture) { return std::string(sources.identifier_table().find(tokens[forest.position(parsed->captures.at(capture).token_begin).token_index].text)); };
            if (rule == R::namespace_declaration() || rule == R::module_declaration()) {
                if (rule == R::namespace_declaration()) {
                    prefix += spelling(parsed->captures.at(1).node) + "::";
                    for (usize end = prefix.find("::"); end != std::string::npos; end = prefix.find("::", end + 2)) {
                        EnvironmentEntry ns;
                        ns.name = prefix.substr(0, end);
                        ns.namespace_declaration = true;
                        ns.span = SourceSpan{tokens[forest.position(forest.get(node).begin).token_index].offset,0,file};
                        environment.push_back(std::move(ns));
                    }
                }
                stack.emplace_back(parsed->captures.at(3).node,prefix);
                continue;
            }
            if (rule == R::class_declaration()) {
                auto result = index_class(node, prefix, exported);
                if (!result) return result;
                continue;
            }
            EnvironmentEntry entry;
            entry.exported = exported;
            entry.span = SourceSpan{tokens[forest.position(forest.get(node).begin).token_index].offset,0,file};
            entry.concept_declaration = rule == R::named_concept();
            entry.type_declaration = rule == R::class_declaration() || rule == R::type_alias() || rule == R::scoped_enum();
            if (rule == R::function() || rule == R::fallible_function()) {
                auto name = spelling(parsed->captures.at(parsed->captures.front().kind == grammar::SymbolKind::Rule ? 2 : 1).node);
                entry.name = name.find("::") == std::string::npos ? prefix + name : name;
            } else {
                usize capture = rule == R::scoped_enum() ? 2 : rule == R::foreign_function() ? parsed->captures.size() == 8 ? 2 : 3 :
                    rule == R::class_declaration() && parsed->captures.size() == 7 ? 2 : 1;
                entry.name = prefix + token_name_at(capture);
            }
            if (entry.concept_declaration && parsed->captures.size() == 6) {
                entry.name = prefix + token_name_at(2);
            } else if (entry.concept_declaration) {
                auto requirements = parsed->captures.at(3).node;
                for (;;) {
                    auto req = match(requirements);
                    if (!req) return failure();
                    if (req->captures.empty()) break;
                    entry.requirements.push_back(spelling(req->captures.at(0).node));
                    requirements = req->captures.at(2).node;
                }
            }
            environment.push_back(std::move(entry));
        }
        return {};
    }

    core::Result<std::vector<Declaration::ID>> ast_builder::build(const grammar::Grammar& grammar, const parse_forest& forest, forest_node::ID root,
                                                                  SourceFile::ID source_id) {
        const SourceFile& source = sources.get(source_id);
        const TokenBuffer& tokens = source.tokens;

        const auto span_of = [&](forest_node::ID node_id) {
            const forest_node& node = forest.get(node_id);
            const auto begin = forest.position(node.begin);
            const auto end = forest.position(node.end);
            const usize first = begin.token_index < tokens.size() ? tokens[begin.token_index].offset + begin.byte_offset : source.contents.size();
            const usize last = end.token_index < tokens.size() ? tokens[end.token_index].offset + end.byte_offset : source.contents.size();
            return SourceSpan{first, last >= first ? last - first : 0, source_id};
        };

        using SK = core::SemanticKind;
        const auto mark_token = [&](usize index, SK kind, bool declaration = false) {
            if (!sources.collect_semantic || index >= tokens.size()) return;
            const auto& token = tokens[index];
            if (token.kind == Token::Kind::identifier)
                sources.get(source_id).semantic.insert_or_assign(token.offset,
                    core::SemanticHighlight{token.offset, token.length, kind, declaration});
        };
        const auto mark_capture = [&](const capture& cap, SK kind, bool declaration = false) {
            if (!sources.collect_semantic) return;
            if (cap.kind == grammar::SymbolKind::Token) {
                mark_token(forest.position(cap.token_begin).token_index, kind, declaration);
                return;
            }
            const auto& node = forest.get(cap.node);
            const auto begin = forest.position(node.begin).token_index;
            const auto end = forest.position(node.end).token_index;
            for (usize index = begin; index < end; ++index)
                mark_token(index, index + 1 == end ? kind : SK::namespace_name, declaration && index + 1 == end);
        };
        const auto selected = [&](forest_node::ID node_id) -> core::Result<Match> {
            auto match = select_match(grammar, forest, node_id);
            if (!match) {
                const auto code =
                    match.error().kind == selection_error_kind::ambiguous ? core::ErrorCode::AmbiguousSyntax : core::ErrorCode::SemanticError;
                return std::unexpected(core::Error{code, span_of(match.error().node), "cannot select this syntax"});
            }
            return *match;
        };

        const auto unsupported = [&](forest_node::ID node_id, const char* message) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span_of(node_id), message});
        };

        const auto qualified_symbol = [&](forest_node::ID node_id) {
            const forest_node& node = forest.get(node_id);
            const usize begin = forest.position(node.begin).token_index;
            const usize end = forest.position(node.end).token_index;
            std::string spelling;
            for (usize index = begin; index < end && index < tokens.size(); ++index) {
                if (tokens[index].kind == Token::Kind::identifier) {
                    spelling.append(sources.identifier_table().find(tokens[index].text));
                } else if (tokens[index].kind == Token::Kind::punc_coloncolon) {
                    spelling += "::";
                } else {
                    std::string name{frontend::token_name(tokens[index].kind)};
                    if (name.starts_with("kw_")) {
                        name.erase(0, 3);
                    }
                    spelling += name;
                }
            }
            return sources.identifier_table().intern(spelling);
        };

        const auto qualify_symbol = [&](IdentifierTable::Symbol name, const std::string& prefix) {
            const std::string_view spelling = sources.identifier_table().find(name);
            if (prefix.empty() || spelling.find("::") != std::string_view::npos) {
                return name;
            }
            return sources.identifier_table().intern(prefix + std::string(spelling));
        };

        const auto established_scope = [&](std::string_view name) {
            if (name.find("::") == std::string_view::npos) return true;
            const auto scope = name.substr(0, name.rfind("::"));
            // Primitive type-associated functions are supported by the bootstrap.
            for (const auto& entry : environment)
                if (entry.name == scope && (entry.namespace_declaration || entry.type_declaration)) return true;
            for (const auto builtin : {"i08", "i16", "i32", "i64", "i128", "u08", "u16", "u32", "u64", "u128", "usize", "ptrdiff", "char", "bool", "f32", "f64"})
                if (scope == builtin) return true;
            return false;
        };

        std::function<core::Result<planned_type>(forest_node::ID)> token_type;
        token_type = [&](forest_node::ID node_id) -> core::Result<planned_type> {
            auto type = selected(node_id);
            if (!type) {
                return std::unexpected(type.error());
            }
            if (type->captures.front().kind == grammar::SymbolKind::Token) {
                const auto qualifier = tokens[forest.position(type->captures.front().token_begin).token_index].kind;
                if (qualifier == Token::Kind::kw_mut || qualifier == Token::Kind::kw_const || qualifier == Token::Kind::kw_auto) {
                    auto inner = token_type(type->captures.back().node);
                    if (!inner) return inner;
                    if (inner->qualifier != Token::Kind::none)
                        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span_of(node_id), "duplicate type qualifier"});
                    inner->qualifier = qualifier;
                    if (type->captures.size() == 5) {
                        const auto& source = tokens[forest.position(type->captures.at(2).token_begin).token_index];
                        inner->qualifier_source = source.kind == Token::Kind::kw_this
                            ? sources.identifier_table().intern("this") : source.text;
                    }
                    if (qualifier == Token::Kind::kw_auto && inner->reference_kind != Token::Kind::punc_ampersand)
                        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span_of(node_id), "auto mutability requires an ordinary reference"});
                    return inner;
                }
            }
            const auto parse_signature = [&](forest_node::ID id) -> core::Result<planned_type> {
                auto signature = selected(id);
                if (!signature) return std::unexpected(signature.error());
                planned_type result{};
                result.function_type = true;
                result.span = span_of(id);
                const bool foreign = signature->captures.size() == 8;
                if (foreign) {
                    result.function_abi = sources.identifier_table().find(tokens[forest.position(signature->captures.at(1).token_begin).token_index].text);
                    if (result.function_abi != "\"C\"" && result.function_abi != "\"system\"")
                        return unsupported(id, "unknown function ABI");
                }
                auto returned = token_type(signature->captures.back().node);
                if (!returned) return std::unexpected(returned.error());
                result.template_arguments.push_back(*returned);
                auto params = selected(signature->captures.at(foreign ? 4 : 2).node);
                if (!params) return std::unexpected(params.error());
                if (!params->captures.empty()) {
                    auto list = selected(params->captures.front().node);
                    if (!list) return std::unexpected(list.error());
                    auto first = token_type(list->captures.front().node);
                    if (!first) return std::unexpected(first.error());
                    result.template_arguments.push_back(*first);
                    auto tail_id = list->captures.at(1).node;
                    for (;;) {
                        auto tail = selected(tail_id);
                        if (!tail) return std::unexpected(tail.error());
                        if (tail->captures.empty()) break;
                        auto next = token_type(tail->captures.at(1).node);
                        if (!next) return std::unexpected(next.error());
                        result.template_arguments.push_back(*next);
                        tail_id = tail->captures.at(2).node;
                    }
                }
                return result;
            };
            if (type->captures.size() == 1 && type->captures.front().kind == grammar::SymbolKind::Rule &&
                forest.get(type->captures.front().node).rule == grammar::language_rules::function_type()) {
                return parse_signature(type->captures.front().node);
            }
            if (type->captures.size() != 2 || type->captures.front().kind != grammar::SymbolKind::Rule) {
                return unsupported(node_id, "type syntax is not supported yet");
            }
            auto atom = selected(type->captures.front().node);
            const bool function_atom = atom && atom->captures.size() == 3 && atom->captures.at(1).kind == grammar::SymbolKind::Rule &&
                forest.get(atom->captures.at(1).node).rule == grammar::language_rules::function_type();
            const bool inline_class = atom && atom->captures.size() == 2 &&
                atom->captures.front().kind == grammar::SymbolKind::Token &&
                tokens[forest.position(atom->captures.front().token_begin).token_index].kind == Token::Kind::kw_class;
            if (!atom || (atom->captures.size() != 1 && !inline_class && !function_atom)) {
                return unsupported(node_id, "type name is not supported yet");
            }
            planned_type result{};
            const capture& atom_capture = atom->captures.front();
            if (function_atom) {
                auto signature = parse_signature(atom->captures.at(1).node);
                if (!signature) return std::unexpected(signature.error());
                result = std::move(*signature);
            } else if (inline_class) {
                result.kind = Token::Kind::identifier;
                result.inline_class = true;
                result.name = tokens[forest.position(atom->captures.at(1).token_begin).token_index].text;
                mark_capture(atom->captures.at(1), SK::class_name, true);
            } else if (atom_capture.kind == grammar::SymbolKind::Rule) {
                result.kind = Token::Kind::identifier;
                if (forest.get(atom_capture.node).rule == grammar::language_rules::template_type()) {
                    auto template_type = selected(atom_capture.node);
                    if (!template_type) {
                        return std::unexpected(template_type.error());
                    }
                    result.name = qualified_symbol(template_type->captures.at(0).node);
                    mark_capture(template_type->captures.at(0), SK::type);
                    if (template_type->captures.size() != 3) {
                    forest_node::ID argument_tail = template_type->captures.at(2).node;
                    auto arguments = selected(argument_tail);
                    if (!arguments) {
                        return std::unexpected(arguments.error());
                    }
                    auto first_argument = token_type(arguments->captures.at(0).node);
                    if (!first_argument) {
                        return std::unexpected(first_argument.error());
                    }
                    result.template_arguments.push_back(*first_argument);
                    argument_tail = arguments->captures.at(1).node;
                    for (;;) {
                        auto tail = selected(argument_tail);
                        if (!tail) {
                            return std::unexpected(tail.error());
                        }
                        if (tail->captures.empty()) {
                            break;
                        }
                        auto argument = token_type(tail->captures.at(1).node);
                        if (!argument) {
                            return std::unexpected(argument.error());
                        }
                        result.template_arguments.push_back(*argument);
                        argument_tail = tail->captures.at(2).node;
                    }
                    }
                } else {
                    result.name = qualified_symbol(atom_capture.node);
                    mark_capture(atom_capture, SK::type);
                }
            } else {
                const usize index = forest.position(atom_capture.token_begin).token_index;
                result.kind = tokens[index].kind;
                result.name = tokens[index].text;
            }
            result.span = span_of(node_id);
            forest_node::ID tail_id = type->captures.at(1).node;
            for (;;) {
                auto tail = selected(tail_id);
                if (!tail) {
                    return std::unexpected(tail.error());
                }
                if (tail->captures.empty()) {
                    break;
                }
                const auto suffix = tokens[forest.position(tail->captures.at(0).token_begin).token_index].kind;
                result.reference_kind = suffix == Token::Kind::punc_dollar || suffix == Token::Kind::punc_ampersand
                    ? suffix : Token::Kind::none;
                ++result.pointer_depth;
                tail_id = tail->captures.at(1).node;
            }
            return result;
        };

        const auto is_type_parameter = [](IdentifierTable::Symbol name, const std::vector<planned_template_parameter>& parameters) {
            return std::any_of(parameters.begin(), parameters.end(), [&](const planned_template_parameter& parameter) {
                return parameter.kind == TemplateParameterList::Parameter::Kind::Type && parameter.name == name;
            });
        };

        std::function<Type::ID(const planned_type&, const std::vector<planned_template_parameter>&)> materialize_type;
        materialize_type = [&](const planned_type& type,
                               const std::vector<planned_template_parameter>& parameters) -> Type::ID {
            if (type.kind != Token::Kind::identifier && type.kind != Token::Kind::none && type.pointer_depth == 0 && type.qualifier == Token::Kind::none) {
                return context.types.builtin_id(type.kind);
            }

            TypeSyntax syntax{};
            syntax.kind = is_type_parameter(type.name, parameters) ? TypeSyntax::Kind::TemplateParameter : TypeSyntax::Kind::Named;
            if (type.function_type) syntax.kind = TypeSyntax::Kind::Function;
            if (syntax.kind == TypeSyntax::Kind::TemplateParameter) sources.mark(type.span, type.name, SK::type_parameter);
            syntax.function_abi = type.function_abi;
            syntax.lookup_scope = type.lookup_scope;
            syntax.name = type.name;
            syntax.span = type.span;
            syntax.builtin = type.kind;
            syntax.pointer_depth = type.pointer_depth;
            syntax.reference_kind = type.reference_kind;
            syntax.qualifier = type.qualifier;
            syntax.qualifier_source = type.qualifier_source;
            for (const planned_type& argument : type.template_arguments) {
                syntax.template_arguments.push_back(materialize_type(argument, parameters));
            }

            return context.types.add_dependent({context.type_syntax.add(syntax)});
        };

        std::function<planned_type(planned_type, const std::string&, const std::vector<planned_template_parameter>&)> qualify_type;
        qualify_type = [&](planned_type type, const std::string& prefix,
                           const std::vector<planned_template_parameter>& parameters) {
            if (type.kind == Token::Kind::identifier && !prefix.empty() &&
                !is_type_parameter(type.name, parameters)) {
                if (sources.identifier_table().find(type.name).find("::") != std::string_view::npos) {
                    // Already qualified: do not prepend the enclosing class or namespace.
                } else if (!parameters.empty()) {
                    type.lookup_scope = prefix;
                } else {
                    const std::string spelling(sources.identifier_table().find(type.name));
                    std::string scope = prefix;
                    for (;;) {
                        const auto candidate = scope + spelling;
                        if (std::any_of(environment.begin(), environment.end(), [&](const auto& entry) {
                            if (entry.name != candidate || !entry.type_declaration) return false;
                            if (entry.span.file == type.span.file) return true;
                            if (!entry.exported) return false;
                            auto files = frontend::visible_source_files_at(sources, type.span.file, type.span.offset);
                            return std::find(files.begin(), files.end(), entry.span.file) != files.end();
                        })) { type.name = sources.identifier_table().intern(candidate); break; }
                        if (scope.empty()) {
                            if (spelling.find("::") == std::string::npos) type.name = sources.identifier_table().intern(prefix + spelling);
                            break;
                        }
                        scope.resize(scope.size() - 2);
                        auto parent = scope.rfind("::");
                        scope.resize(parent == std::string::npos ? 0 : parent + 2);
                    }
                }
            }
            for (planned_type& argument : type.template_arguments) {
                argument = qualify_type(argument, prefix, parameters);
            }
            return type;
        };

        std::function<core::Result<std::vector<planned_template_parameter>>(forest_node::ID)> parse_template_parameters;
        parse_template_parameters = [&](forest_node::ID head_id) -> core::Result<std::vector<planned_template_parameter>> {
            auto head = selected(head_id);
            if (!head) {
                return std::unexpected(head.error());
            }
            if (head->captures.size() < 4) {
                return unsupported(head_id, "invalid template head");
            }
            const forest_node::ID list_id = head->captures.at(2).node;
            std::vector<planned_template_parameter> parameters;
            std::function<core::Result<void>(forest_node::ID)> append_list;
            append_list = [&](forest_node::ID node_id) -> core::Result<void> {
                auto list = selected(node_id);
                if (!list) {
                    return std::unexpected(list.error());
                }
                const forest_node::ID parameter_id = list->captures.at(0).node;
                auto parameter = selected(parameter_id);
                if (!parameter) {
                    return std::unexpected(parameter.error());
                }
                planned_template_parameter result;
                result.span = span_of(parameter_id);
                if (parameter->captures.at(0).kind == grammar::SymbolKind::Token) {
                    result.kind = TemplateParameterList::Parameter::Kind::Type;
                    result.pack = parameter->captures.size() == 3;
                    const usize name_index = forest.position(parameter->captures.at(result.pack ? 2 : parameter->captures.size() == 1 ? 0 : 1).token_begin).token_index;
                    result.name = tokens[name_index].text;
                    mark_token(name_index, result.kind == TemplateParameterList::Parameter::Kind::Type ? SK::type_parameter : SK::parameter, true);
                    if (parameter->captures.size() == 4) {
                        auto default_type = token_type(parameter->captures.at(3).node);
                        if (!default_type) {
                            return std::unexpected(default_type.error());
                        }
                        result.default_type = *default_type;
                        result.has_default = true;
                    }
                } else {
                    result.kind = TemplateParameterList::Parameter::Kind::Value;
                    auto type = token_type(parameter->captures.at(0).node);
                    if (!type) {
                        return std::unexpected(type.error());
                    }
                    result.value_type = *type;
                    const usize name_index = forest.position(parameter->captures.at(1).token_begin).token_index;
                    result.name = tokens[name_index].text;
                    mark_token(name_index, result.kind == TemplateParameterList::Parameter::Kind::Type ? SK::type_parameter : SK::parameter, true);
                    if (result.value_type.kind == Token::Kind::identifier && !is_type_parameter(result.value_type.name, parameters)) {
                        return unsupported(parameter->captures.at(0).node, "value parameter type must name an earlier type parameter or built-in type");
                    }
                }
                if (result.pack && list->captures.size() == 3) return unsupported(parameter_id, "only trailing type parameter packs are supported");
                parameters.push_back(result);
                if (list->captures.size() == 3) {
                    return append_list(list->captures.at(2).node);
                }
                return {};
            };
            if (auto result = append_list(list_id); !result) {
                return std::unexpected(result.error());
            }
            return parameters;
        };

        std::function<core::Result<std::vector<planned_statement>>(forest_node::ID)> plan_block;
        std::function<core::Result<void>(forest_node::ID)> validate_expression;
        validate_expression = [&](forest_node::ID node_id) -> core::Result<void> {
            auto match = selected(node_id);
            if (!match) {
                return std::unexpected(match.error());
            }

            const auto expression_rule = forest.get(node_id).rule;
            if (expression_rule == grammar::language_rules::expression()) {
                if (match->captures.size() == 1) {
                    return validate_expression(match->captures.front().node);
                }
                if (match->captures.size() == 2) {
                    return validate_expression(match->captures.at(1).node);
                }
                if (match->captures.size() == 3) {
                    return validate_expression(match->captures[1].node);
                }
                return unsupported(node_id, "expression is not supported yet");
            }
            if (expression_rule == grammar::language_rules::logical_or_expression() ||
                expression_rule == grammar::language_rules::logical_and_expression() ||
                expression_rule == grammar::language_rules::bitwise_or_expression() ||
                expression_rule == grammar::language_rules::bitwise_xor_expression() ||
                expression_rule == grammar::language_rules::bitwise_and_expression() ||
                expression_rule == grammar::language_rules::shift_expression() ||
                expression_rule == grammar::language_rules::assignment_expression() ||
                expression_rule == grammar::language_rules::relational_expression() ||
                expression_rule == grammar::language_rules::additive_expression() ||
                expression_rule == grammar::language_rules::multiplicative_expression()) {
                for (const capture& child : match->captures) {
                    if (child.kind == grammar::SymbolKind::Rule) {
                        if (auto result = validate_expression(child.node); !result) {
                            return result;
                        }
                    }
                }
                return {};
            }
            if (expression_rule == grammar::language_rules::primary_expression()) {
                if (match->captures.size() == 1) {
                    if (match->captures.front().kind == grammar::SymbolKind::Rule) {
                        return validate_expression(match->captures.front().node);
                    }
                    return {};
                }

                if (match->captures.front().kind == grammar::SymbolKind::Token) {
                    const usize head_index = forest.position(match->captures.front().token_begin).token_index;
                    const Token::Kind head = tokens[head_index].kind;
                    if (head == Token::Kind::kw_new) {
                        auto constructed_type = token_type(match->captures.at(1).node);
                        if (!constructed_type) {
                            return std::unexpected(constructed_type.error());
                        }
                        if (auto result = validate_expression(match->captures.at(3).node); !result) {
                            return result;
                        }
                        return validate_expression(match->captures.at(7).node);
                    }
                    if (head == Token::Kind::kw_countof) return {};
                    if (head == Token::Kind::kw_sizeof || head == Token::Kind::kw_alignof) {
                        auto operand = token_type(match->captures.at(2).node);
                        if (!operand) {
                            return std::unexpected(operand.error());
                        }
                        return {};
                    }

                    if (head == Token::Kind::punc_lparen && match->captures.size() == 3) {
                        return validate_expression(match->captures.at(1).node);
                    }

                    if (head == Token::Kind::punc_lparen && match->captures.size() == 4) {
                        auto operand = token_type(match->captures.at(1).node);
                        if (!operand) {
                            return std::unexpected(operand.error());
                        }
                        return validate_expression(match->captures.at(3).node);
                    }
                }

                for (const capture& child : match->captures) {
                    if (child.kind == grammar::SymbolKind::Rule) {
                        return validate_expression(child.node);
                    }
                }
                return unsupported(node_id, "expression form is not supported yet");
            }
            if (expression_rule == grammar::language_rules::prefix_expression() || expression_rule == grammar::language_rules::marked_argument()) {
                return validate_expression(match->captures.at(1).node);
            }
            if (expression_rule == grammar::language_rules::result_dispatch()) {
                if (auto operand = validate_expression(match->captures.at(0).node); !operand) {
                    return operand;
                }
                if (match->captures.size() == 3 || (match->captures.size() == 5 &&
                    tokens[forest.position(match->captures.at(2).token_begin).token_index].kind == Token::Kind::punc_lparen)) {
                    auto target = token_type(match->captures.at(match->captures.size() == 3 ? 2 : 3).node);
                    if (!target) {
                        return std::unexpected(target.error());
                    }
                    return {};
                }

                forest_node::ID list_id = match->captures.at(3).node;
                for (;;) {
                    auto list = selected(list_id);
                    if (!list) {
                        return std::unexpected(list.error());
                    }
                    auto branch = selected(list->captures.at(0).node);
                    if (!branch) {
                        return std::unexpected(branch.error());
                    }
                    const bool is_default = tokens[forest.position(branch->captures.front().token_begin).token_index].kind == Token::Kind::kw_default;
                    if (!is_default) {
                        auto type = token_type(branch->captures.at(1).node);
                        if (!type) return std::unexpected(type.error());
                    }
                    auto statement = selected(branch->captures.back().node);
                    if (!statement) {
                        return std::unexpected(statement.error());
                    }
                    const forest_node::ID item = statement->captures.at(0).node;
                    const auto rule = forest.get(item).rule;
                    if (rule == grammar::language_rules::block()) {
                        auto block = plan_block(item);
                        if (!block) return std::unexpected(block.error());
                        if (list->captures.size() != 2) break;
                        list_id = list->captures.at(1).node;
                        continue;
                    }
                    if (rule != grammar::language_rules::raise_statement() &&
                        rule != grammar::language_rules::yield_statement() &&
                        rule != grammar::language_rules::return_statement()) {
                        return unsupported(item, "this result dispatch branch statement is not supported yet");
                    }
                    auto action = selected(item);
                    if (!action) {
                        return std::unexpected(action.error());
                    }
                    if (action->captures.size() == 3) {
                        if (auto expression = validate_expression(action->captures.at(1).node); !expression) {
                            return expression;
                        }
                    }
                    if (list->captures.size() != 2) {
                        break;
                    }
                    list_id = list->captures.at(1).node;
                }
                return {};
            }
            if (expression_rule == grammar::language_rules::integer() || expression_rule == grammar::language_rules::reference() ||
                expression_rule == grammar::language_rules::boolean_literal() ||
                expression_rule == grammar::language_rules::null_literal()) {
                return {};
            }
            if (expression_rule == grammar::language_rules::equality_expression()) {
                if (match->captures.size() == 1) {
                    return validate_expression(match->captures.front().node);
                }
                if (auto result = validate_expression(match->captures.at(0).node); !result) {
                    return result;
                }
                return validate_expression(match->captures.at(2).node);
            }
            if (expression_rule == grammar::language_rules::string_literal()) {
                return {};
            }
            if (expression_rule == grammar::language_rules::member_access()) {
                if (match->captures.front().kind == grammar::SymbolKind::Rule) {
                    return validate_expression(match->captures.front().node);
                }
                return {};
            }
            if (expression_rule == grammar::language_rules::subscript_expression()) {
                if (auto result = validate_expression(match->captures.front().node); !result) {
                    return result;
                }
                return validate_expression(match->captures.at(2).node);
            }
            if (expression_rule == grammar::language_rules::call()) {
                if (match->captures.size() == 6) {
                    if (auto result = validate_expression(match->captures.at(1).node); !result) return result;
                    return validate_expression(match->captures.at(4).node);
                }
                if (forest.get(match->captures.front().node).rule == grammar::language_rules::call())
                    if (auto result = validate_expression(match->captures.front().node); !result) return result;
                return validate_expression(match->captures.at(2).node);
            }
            if (expression_rule == grammar::language_rules::member_call()) {
                const bool mutable_call = match->captures.size() == 7;
                const usize receiver_capture = mutable_call ? 1 : 0;
                const usize arguments_capture = mutable_call ? 5 : 4;
                const capture& receiver = match->captures.at(receiver_capture);
                if (receiver.kind == grammar::SymbolKind::Rule) {
                    if (auto result = validate_expression(receiver.node); !result) {
                        return result;
                    }
                }
                return validate_expression(match->captures.at(arguments_capture).node);
            }
            if (expression_rule == grammar::language_rules::arguments()) {
                if (match->captures.empty()) {
                    return {};
                }
                if (auto result = validate_expression(match->captures.at(0).node); !result) {
                    return result;
                }
                return validate_expression(match->captures.at(1).node);
            }
            if (expression_rule == grammar::language_rules::argument_tail()) {
                if (match->captures.empty()) {
                    return {};
                }
                if (auto result = validate_expression(match->captures.at(1).node); !result) {
                    return result;
                }
                return validate_expression(match->captures.at(2).node);
            }
            return unsupported(node_id, "expression is not supported yet");
        };

        std::string active_namespace_prefix;
        std::string active_type_scope;
        std::vector<planned_template_parameter> active_type_parameters;
        std::function<Statement::ID(SourceSpan, const std::vector<planned_statement>&)> build_block;
        std::function<Expression::ID(forest_node::ID)> build_expression;
        const auto build_arguments = [&](forest_node::ID list_id) {
            std::vector<Expression::ID> arguments;
            auto list = selected(list_id);
            if (!list) throw std::logic_error("validated argument list became invalid");
            if (list->captures.empty()) return arguments;
            arguments.push_back(build_expression(list->captures.at(0).node));
            auto tail_id = list->captures.at(1).node;
            for (;;) {
                auto tail = selected(tail_id);
                if (!tail) throw std::logic_error("validated argument tail became invalid");
                if (tail->captures.empty()) break;
                arguments.push_back(build_expression(tail->captures.at(1).node));
                tail_id = tail->captures.at(2).node;
            }
            return arguments;
        };
        build_expression = [&](forest_node::ID node_id) -> Expression::ID {
            auto match = selected(node_id);
            if (!match) {
                throw std::logic_error("validated expression became ambiguous");
            }
            const auto expression_rule = forest.get(node_id).rule;
            if (expression_rule == grammar::language_rules::expression()) {
                if (match->captures.size() == 1) {
                    return build_expression(match->captures.front().node);
                }
                if (match->captures.size() == 2) {
                    return build_expression(match->captures.at(1).node);
                }
                return build_expression(match->captures.at(1).node);
            }
            if (expression_rule == grammar::language_rules::equality_expression()) {
                if (match->captures.size() == 1) {
                    return build_expression(match->captures.front().node);
                }
                const Expression::ID left = build_expression(match->captures.at(0).node);
                const Expression::ID right = build_expression(match->captures.at(2).node);
                const usize operation_index = forest.position(match->captures.at(1).token_begin).token_index;
                return context.expressions.emplace<expr::Binary>(span_of(node_id),
                    expr::Binary{left, right, tokens[operation_index].kind});
            }
            if (expression_rule == grammar::language_rules::logical_or_expression() ||
                expression_rule == grammar::language_rules::logical_and_expression() ||
                expression_rule == grammar::language_rules::bitwise_or_expression() ||
                expression_rule == grammar::language_rules::bitwise_xor_expression() ||
                expression_rule == grammar::language_rules::bitwise_and_expression() ||
                expression_rule == grammar::language_rules::shift_expression() ||
                expression_rule == grammar::language_rules::assignment_expression() ||
                expression_rule == grammar::language_rules::relational_expression() ||
                expression_rule == grammar::language_rules::additive_expression() ||
                expression_rule == grammar::language_rules::multiplicative_expression()) {
                if (match->captures.size() == 1) {
                    return build_expression(match->captures.front().node);
                }
                const Expression::ID left = build_expression(match->captures.at(0).node);
                const Expression::ID right = build_expression(match->captures.at(2).node);
                const usize operation_index = forest.position(match->captures.at(1).token_begin).token_index;
                return context.expressions.emplace<expr::Binary>(span_of(node_id),
                    expr::Binary{left, right, tokens[operation_index].kind});
            }
            if (expression_rule == grammar::language_rules::primary_expression()) {
                if (match->captures.size() == 1) {
                    const capture& child = match->captures.front();
                    if (child.kind == grammar::SymbolKind::Rule) {
                        return build_expression(child.node);
                    }

                    const usize token_index = forest.position(child.token_begin).token_index;
                    if (tokens[token_index].kind == Token::Kind::kw_this) {
                        return context.expressions.emplace<expr::Reference>(span_of(node_id),
                            expr::Reference{sources.identifier_table().intern("this")});
                    }

                    throw std::logic_error("unsupported token expression passed AST validation");
                }

                const usize head_index = forest.position(match->captures.front().token_begin).token_index;
                const Token::Kind head = tokens[head_index].kind;
                if (head == Token::Kind::kw_new) {
                    auto constructed_type = token_type(match->captures.at(1).node);
                    if (!constructed_type) {
                        throw std::logic_error("validated construction has invalid type syntax");
                    }

                    auto arguments = build_arguments(match->captures.at(3).node);
                    const Type::ID type = materialize_type(active_type_parameters.empty() ? *constructed_type : qualify_type(*constructed_type, active_type_scope, active_type_parameters), active_type_parameters);
                    const Expression::ID storage = build_expression(match->captures.at(7).node);
                    return context.expressions.emplace<expr::New>(span_of(node_id),
                        expr::New{type, std::move(arguments), storage});
                }
                if (head == Token::Kind::kw_countof) {
                    const auto name = tokens[forest.position(match->captures.at(2).token_begin).token_index].text;
                    return context.expressions.emplace<expr::CountOf>(span_of(node_id), expr::CountOf{name});
                }
                if (head == Token::Kind::kw_sizeof || head == Token::Kind::kw_alignof) {
                    auto operand = token_type(match->captures.at(2).node);
                    if (!operand) {
                        throw std::logic_error("validated type query has invalid type syntax");
                    }

                    const Type::ID operand_type = materialize_type(active_type_parameters.empty() ? *operand : qualify_type(*operand, active_type_scope, active_type_parameters), active_type_parameters);
                    if (head == Token::Kind::kw_sizeof) {
                        return context.expressions.emplace<expr::SizeOf>(span_of(node_id), expr::SizeOf{operand_type});
                    }
                    return context.expressions.emplace<expr::AlignOf>(span_of(node_id), expr::AlignOf{operand_type});
                }

                if (head == Token::Kind::punc_lparen && match->captures.size() == 3) {
                    return build_expression(match->captures.at(1).node);
                }

                if (head == Token::Kind::punc_lparen && match->captures.size() == 4) {
                    auto target = token_type(match->captures.at(1).node);
                    if (!target) {
                        throw std::logic_error("validated cast has invalid target type syntax");
                    }

                    const Type::ID target_type = materialize_type(active_type_parameters.empty() ? *target : qualify_type(*target, active_type_scope, active_type_parameters), active_type_parameters);
                    const Expression::ID operand = build_expression(match->captures.at(3).node);
                    return context.expressions.emplace<expr::Conversion>(span_of(node_id),
                        expr::Conversion{target_type, operand, expr::ConversionKind::Explicit});
                }

                throw std::logic_error("unsupported primary expression passed AST validation");
            }
            if (expression_rule == grammar::language_rules::prefix_expression() || expression_rule == grammar::language_rules::marked_argument()) {
                const usize operation_index = forest.position(match->captures.at(0).token_begin).token_index;
                const Expression::ID operand = build_expression(match->captures.at(1).node);
                return context.expressions.emplace<expr::Unary>(span_of(node_id),
                    expr::Unary{tokens[operation_index].kind, operand});
            }
            if (expression_rule == grammar::language_rules::result_dispatch()) {
                const Expression::ID operand = build_expression(match->captures.at(0).node);
                if (match->captures.size() == 3 || (match->captures.size() == 5 &&
                    tokens[forest.position(match->captures.at(2).token_begin).token_index].kind == Token::Kind::punc_lparen)) {
                    auto target = token_type(match->captures.at(match->captures.size() == 3 ? 2 : 3).node);
                    if (!target) {
                        throw std::logic_error("validated result dispatch has an invalid target type");
                    }
                    target = qualify_type(*target, active_type_scope, active_type_parameters);
                    return context.expressions.emplace<expr::ResultDispatch>(span_of(node_id),
                        expr::ResultDispatch{expr::ResultDispatch::Alternative, operand,
                            materialize_type(active_type_parameters.empty() ? *target : qualify_type(*target, active_type_scope, active_type_parameters), active_type_parameters), {}});
                }

                expr::ResultDispatch dispatch{};
                dispatch.kind = expr::ResultDispatch::Branches;
                dispatch.operand = operand;
                forest_node::ID list_id = match->captures.at(3).node;
                for (;;) {
                    auto list = selected(list_id);
                    if (!list) {
                        throw std::logic_error("validated result dispatch branch list became invalid");
                    }

                    forest_node::ID branch_node = list->captures.at(0).node;
                    auto branch = selected(branch_node);
                    if (!branch) {
                        throw std::logic_error("validated result dispatch branch became invalid");
                    }
                    const bool is_default = tokens[forest.position(branch->captures.front().token_begin).token_index].kind == Token::Kind::kw_default;
                    const bool binds_name = branch->captures.size() == (is_default ? 4 : 5);
                    auto statement = selected(branch->captures.back().node);
                    if (!statement) throw std::logic_error("validated result dispatch branch statement became invalid");
                    expr::ResultDispatch::Branch result_branch{};
                    if (!is_default) {
                        auto branch_type = token_type(branch->captures.at(1).node);
                        if (!branch_type) throw std::logic_error("validated result dispatch branch has an invalid type");
                        result_branch.type = materialize_type(qualify_type(*branch_type, active_type_scope, active_type_parameters), active_type_parameters);
                    }
                    result_branch.span = span_of(branch_node);
                    if (binds_name) {
                        const usize name_index = forest.position(branch->captures.at(is_default ? 1 : 2).token_begin).token_index;
                        mark_token(name_index, SK::variable, true);
                        result_branch.name = tokens[name_index].text;
                    }
                    const forest_node::ID statement_node = statement->captures.front().node;
                    const auto statement_rule = forest.get(statement_node).rule;
                    auto action = selected(statement_node);
                    if (!action) {
                        throw std::logic_error("validated result dispatch action became invalid");
                    }
                    if (statement_rule == grammar::language_rules::yield_statement()) {
                        result_branch.action = expr::ResultDispatch::Yield;
                        if (action->captures.size() == 3) {
                            result_branch.expression = build_expression(action->captures.at(1).node);
                        }
                    } else if (statement_rule == grammar::language_rules::raise_statement()) {
                        result_branch.action = expr::ResultDispatch::Raise;
                        result_branch.expression = build_expression(action->captures.at(1).node);
                    } else if (statement_rule == grammar::language_rules::return_statement()) {
                        result_branch.action = expr::ResultDispatch::Return;
                        if (action->captures.size() == 3) result_branch.expression = build_expression(action->captures.at(1).node);
                    } else if (statement_rule == grammar::language_rules::block()) {
                        auto block = plan_block(statement_node);
                        if (!block) throw std::logic_error("validated dispatch block became invalid");
                        result_branch.action = expr::ResultDispatch::Compound;
                        result_branch.statement = build_block(span_of(statement_node), *block);
                    } else {
                        throw std::logic_error("result dispatch branch must yield, raise or return");
                    }
                    dispatch.branches.push_back(std::move(result_branch));

                    if (list->captures.size() != 2) {
                        break;
                    }
                    list_id = list->captures.at(1).node;
                }
                return context.expressions.emplace<expr::ResultDispatch>(span_of(node_id), std::move(dispatch));
            }
            if (expression_rule == grammar::language_rules::integer()) {
                return context.expressions.emplace<expr::Integer>(span_of(node_id), expr::Integer{tokens[forest.position(match->captures.at(0).token_begin).token_index].text});
            }
            if (expression_rule == grammar::language_rules::boolean_literal()) {
                const usize token_index = forest.position(match->captures.at(0).token_begin).token_index;
                return context.expressions.emplace<expr::Boolean>(span_of(node_id),
                    expr::Boolean{tokens[token_index].kind == Token::Kind::kw_true});
            }
            if (expression_rule == grammar::language_rules::null_literal()) {
                return context.expressions.emplace<expr::Nullptr>(span_of(node_id), expr::Nullptr{});
            }
            if (expression_rule == grammar::language_rules::string_literal()) {
                const usize token_index = forest.position(match->captures.at(0).token_begin).token_index;
                return context.expressions.emplace<expr::String>(span_of(node_id), expr::String{tokens[token_index].text});
            }
            if (expression_rule == grammar::language_rules::reference()) {
                const auto name = qualified_symbol(node_id);
                mark_capture(match->captures.at(0), SK::variable);
                return context.expressions.emplace<expr::Reference>(span_of(node_id), expr::Reference{name});
            }
            if (expression_rule == grammar::language_rules::member_access()) {
                Expression::ID object{};
                if (match->captures.front().kind == grammar::SymbolKind::Rule) {
                    object = build_expression(match->captures.front().node);
                } else {
                    object = context.expressions.emplace<expr::Reference>(
                        span_of(node_id), expr::Reference{sources.identifier_table().intern("this")});
                }
                const usize member_index = forest.position(match->captures.back().token_begin).token_index;
                mark_token(member_index, SK::property);
                const Expression::ID member = context.expressions.emplace<expr::MemberAccess>(span_of(node_id),
                    expr::MemberAccess{object, tokens[member_index].text});
                return member;
            }
            if (expression_rule == grammar::language_rules::subscript_expression()) {
                const Expression::ID object = build_expression(match->captures.front().node);
                const Expression::ID index = build_expression(match->captures.at(2).node);
                return context.expressions.emplace<expr::Subscript>(span_of(node_id), expr::Subscript{object, index});
            }
            if (expression_rule == grammar::language_rules::arguments() || expression_rule == grammar::language_rules::argument_tail()) {
                return {};
            }
            if (expression_rule == grammar::language_rules::call()) {
                if (match->captures.size() == 6 || forest.get(match->captures.front().node).rule == grammar::language_rules::call()) {
                    expr::Call call{};
                    const bool parenthesized = match->captures.size() == 6;
                    call.callee_expression = build_expression(match->captures.at(parenthesized ? 1 : 0).node);
                    call.arguments = build_arguments(match->captures.at(parenthesized ? 4 : 2).node);
                    return context.expressions.emplace<expr::Call>(span_of(node_id), std::move(call));
                }
                auto arguments = build_arguments(match->captures.at(2).node);
                IdentifierTable::Symbol call_name = qualified_symbol(match->captures.at(0).node);
                mark_capture(match->captures.at(0), SK::function);
                for (const planned_template_parameter& parameter : active_type_parameters) {
                    if (parameter.kind == TemplateParameterList::Parameter::Kind::Type && parameter.name == call_name) {
                        return context.expressions.emplace<expr::Call>(span_of(node_id),
                            expr::Call{call_name, {}, std::move(arguments)});
                    }
                }
                return context.expressions.emplace<expr::Call>(span_of(node_id),
                    expr::Call{qualify_symbol(call_name, active_namespace_prefix), {},
                               std::move(arguments), {}, false, {}, call_name});
            }
            if (expression_rule == grammar::language_rules::member_call()) {
                const bool mutable_call = match->captures.size() == 7;
                const usize receiver_capture = mutable_call ? 1 : 0;
                const usize name_capture = mutable_call ? 3 : 2;
                const usize arguments_capture = mutable_call ? 5 : 4;
                const capture& receiver_capture_value = match->captures.at(receiver_capture);
                Expression::ID receiver{};
                if (receiver_capture_value.kind == grammar::SymbolKind::Rule) {
                    receiver = build_expression(receiver_capture_value.node);
                } else {
                    receiver = context.expressions.emplace<expr::Reference>(span_of(node_id),
                        expr::Reference{sources.identifier_table().intern("this")});
                }
                auto arguments = build_arguments(match->captures.at(arguments_capture).node);
                const usize name_index = forest.position(match->captures.at(name_capture).token_begin).token_index;
                mark_token(name_index, SK::method);
                return context.expressions.emplace<expr::Call>(span_of(node_id),
                    expr::Call{tokens[name_index].text, {}, std::move(arguments), receiver, mutable_call});
            }
            throw std::logic_error("unsupported expression passed AST validation");
        };

        plan_block = [&](forest_node::ID block_id) -> core::Result<std::vector<planned_statement>> {
            if (forest.get(block_id).rule == grammar::language_rules::expression_statement()) {
                auto empty = selected(block_id);
                if (!empty) return std::unexpected(empty.error());
                if (empty->captures.size() == 1) return std::vector<planned_statement>{};
                return unsupported(block_id, "expected a compound or empty statement");
            }
            auto block = selected(block_id);
            if (!block) {
                return std::unexpected(block.error());
            }
            forest_node::ID sequence_id = block->captures.at(1).node;
            std::vector<planned_statement> result;
            for (;;) {
                auto sequence = selected(sequence_id);
                if (!sequence) {
                    return std::unexpected(sequence.error());
                }
                if (sequence->captures.empty()) {
                    break;
                }
                auto statement = selected(sequence->captures.at(0).node);
                if (!statement) {
                    return std::unexpected(statement.error());
                }
                const forest_node::ID item = statement->captures.at(0).node;
                const auto item_rule = forest.get(item).rule;
                planned_statement planned{};
                planned.span = span_of(item);
                planned.syntax = item;
                if (item_rule == grammar::language_rules::return_statement() || item_rule == grammar::language_rules::raise_statement()) {
                    auto returned = selected(item);
                    if (!returned) {
                        return std::unexpected(returned.error());
                    }
                    planned.kind = item_rule == grammar::language_rules::raise_statement() ? planned_statement::Kind::Raise : planned_statement::Kind::Return;
                    if (returned->captures.size() == 3) {
                        if (auto valid = validate_expression(returned->captures.at(1).node); !valid) {
                            return std::unexpected(valid.error());
                        }
                        planned.expression = returned->captures.at(1).node;
                    }
                } else if (item_rule == grammar::language_rules::discard_statement()) {
                    auto discarded = selected(item);
                    if (!discarded) {
                        return std::unexpected(discarded.error());
                    }
                    planned.kind = planned_statement::Kind::Discard;
                    planned.abandon = tokens[forest.position(discarded->captures.front().token_begin).token_index].kind == Token::Kind::kw_abandon;
                    planned.expression = discarded->captures.at(1).node;
                    if (auto valid = validate_expression(planned.expression); !valid) {
                        return std::unexpected(valid.error());
                    }
                } else if (item_rule == grammar::language_rules::break_statement()) {
                    planned.kind = planned_statement::Kind::Break;
                } else if (item_rule == grammar::language_rules::continue_statement()) {
                    planned.kind = planned_statement::Kind::Continue;
                } else if (item_rule == grammar::language_rules::while_statement()) {
                    auto loop = selected(item);
                    if (!loop) {
                        return std::unexpected(loop.error());
                    }
                    planned.kind = planned_statement::Kind::While;
                    planned.condition = loop->captures.at(2).node;
                    if (auto valid = validate_expression(planned.condition); !valid) {
                        return std::unexpected(valid.error());
                    }
                    auto body = plan_block(loop->captures.at(4).node);
                    if (!body) {
                        return std::unexpected(body.error());
                    }
                    planned.children = std::move(*body);
                } else if (item_rule == grammar::language_rules::block()) {
                    planned.kind = planned_statement::Kind::Block;
                    auto nested = plan_block(item);
                    if (!nested) {
                        return std::unexpected(nested.error());
                    }
                    planned.children = std::move(*nested);
                } else if (item_rule == grammar::language_rules::conditional_statement()) {
                    auto conditional = selected(item);
                    if (!conditional) {
                        return std::unexpected(conditional.error());
                    }
                    planned.kind = planned_statement::Kind::Conditional;
                    planned.condition = conditional->captures.at(2).node;
                    if (auto valid = validate_expression(planned.condition); !valid) {
                        return std::unexpected(valid.error());
                    }

                    const auto plan_conditional_branch = [&](forest_node::ID branch_node)
                        -> core::Result<std::vector<planned_statement>> {
                        auto branch = selected(branch_node);
                        if (!branch) {
                            return std::unexpected(branch.error());
                        }
                        const forest_node::ID branch_item = branch->captures.at(0).node;
                        if (forest.get(branch_item).rule != grammar::language_rules::block() &&
                            forest.get(branch_item).rule != grammar::language_rules::expression_statement()) {
                            return unsupported(branch_item, "conditional branch must be a compound statement");
                        }
                        return plan_block(branch_item);
                    };

                    auto then_branch = plan_conditional_branch(conditional->captures.at(4).node);
                    if (!then_branch) {
                        return std::unexpected(then_branch.error());
                    }
                    planned.children = std::move(*then_branch);

                    auto else_clause = selected(conditional->captures.at(5).node);
                    if (!else_clause) {
                        return std::unexpected(else_clause.error());
                    }
                    if (!else_clause->captures.empty()) {
                        auto else_branch = plan_conditional_branch(else_clause->captures.at(1).node);
                        if (!else_branch) {
                            return std::unexpected(else_branch.error());
                        }
                        planned.alternate_children = std::move(*else_branch);
                    }
                } else if (item_rule == grammar::language_rules::for_statement()) {
                    auto loop = selected(item);
                    if (!loop) {
                        return std::unexpected(loop.error());
                    }
                    auto initializer = selected(loop->captures.at(2).node);
                    if (!initializer) {
                        return std::unexpected(initializer.error());
                    }
                    planned.kind = planned_statement::Kind::For;
                    if (initializer->captures.size() == 1) {
                        planned.expression = initializer->captures.at(0).node;
                    } else {
                        auto loop_type = token_type(initializer->captures.at(0).node);
                        if (!loop_type) return std::unexpected(loop_type.error());
                        planned.declared_type = *loop_type;
                        planned.name = tokens[forest.position(initializer->captures.at(1).token_begin).token_index].text;
                        mark_capture(initializer->captures.at(1), SK::variable, true);
                        planned.expression = initializer->captures.at(3).node;
                    }
                    planned.condition = loop->captures.at(4).node;
                    planned.increment = loop->captures.at(6).node;
                    if (auto valid = validate_expression(planned.expression); !valid) {
                        return std::unexpected(valid.error());
                    }
                    if (auto valid = validate_expression(planned.condition); !valid) {
                        return std::unexpected(valid.error());
                    }
                    if (auto valid = validate_expression(planned.increment); !valid) {
                        return std::unexpected(valid.error());
                    }
                    auto body = plan_block(loop->captures.at(8).node);
                    if (!body) {
                        return std::unexpected(body.error());
                    }
                    planned.children = std::move(*body);
                } else if (item_rule == grammar::language_rules::expression_statement()) {
                    auto expression_statement = selected(item);
                    if (!expression_statement) {
                        return std::unexpected(expression_statement.error());
                    }
                    if (expression_statement->captures.size() == 1) {
                        planned.kind = planned_statement::Kind::Block;
                    } else {
                        planned.kind = planned_statement::Kind::Expression;
                        planned.expression = expression_statement->captures.at(0).node;
                        if (auto valid = validate_expression(planned.expression); !valid) {
                            return std::unexpected(valid.error());
                        }
                    }
                } else if (item_rule == grammar::language_rules::variable()) {
                    auto variable = selected(item);
                    if (!variable) {
                        return std::unexpected(variable.error());
                    }
                    planned.kind = planned_statement::Kind::Variable;
                    if (variable->captures.at(0).kind == grammar::SymbolKind::Token) {
                        planned.name = tokens[forest.position(variable->captures.at(1).token_begin).token_index].text;
                        mark_capture(variable->captures.at(1), SK::variable, true);
                        if (auto valid = validate_expression(variable->captures.at(3).node); !valid) {
                            return std::unexpected(valid.error());
                        }
                        planned.expression = variable->captures.at(3).node;
                    } else {
                        auto parsed_type = token_type(variable->captures.at(0).node);
                        if (!parsed_type) {
                            return std::unexpected(parsed_type.error());
                        }
                        planned.type = Token::Kind::identifier;
                        planned.declared_type = *parsed_type;
                        planned.name = tokens[forest.position(variable->captures.at(1).token_begin).token_index].text;
                        mark_capture(variable->captures.at(1), SK::variable, true);
                        if (variable->captures.size() == 6) {
                            planned.has_constructor_initializer = true;
                            auto arguments = selected(variable->captures.at(3).node);
                            if (!arguments) {
                                return std::unexpected(arguments.error());
                            }
                            if (!arguments->captures.empty()) {
                                planned.arguments.push_back(arguments->captures.at(0).node);
                                if (auto valid = validate_expression(arguments->captures.at(0).node); !valid) {
                                    return std::unexpected(valid.error());
                                }
                                forest_node::ID tail_id = arguments->captures.at(1).node;
                                for (;;) {
                                    auto tail = selected(tail_id);
                                    if (!tail) {
                                        return std::unexpected(tail.error());
                                    }
                                    if (tail->captures.empty()) {
                                        break;
                                    }
                                    planned.arguments.push_back(tail->captures.at(1).node);
                                    if (auto valid = validate_expression(tail->captures.at(1).node); !valid) {
                                        return std::unexpected(valid.error());
                                    }
                                    tail_id = tail->captures.at(2).node;
                                }
                            }
                        } else if (variable->captures.size() >= 5) {
                            if (auto valid = validate_expression(variable->captures.at(3).node); !valid) {
                                return std::unexpected(valid.error());
                            }
                            planned.expression = variable->captures.at(3).node;
                        }
                    }
                } else {
                    return unsupported(item, "statement is not supported yet");
                }
                result.push_back(std::move(planned));
                sequence_id = sequence->captures.at(1).node;
            }
            return result;
        };

        if (forest.get(root).rule != grammar::language_rules::translation_unit()) {
            return unsupported(root, "expected a translation unit");
        }
        auto unit = selected(root);
        if (!unit) {
            return std::unexpected(unit.error());
        }

        std::vector<planned_function> functions;
        std::vector<planned_class> classes;
        std::vector<planned_alias> aliases;
        std::vector<planned_function> concepts;
        const auto parse_requirements = [&](forest_node::ID requirement_id, const std::string& namespace_prefix,
            const std::vector<planned_template_parameter>& type_parameters, std::vector<planned_requirement>& requirements) -> core::Result<void> {
            for (;;) {
                auto requirement = selected(requirement_id);
                if (!requirement) return std::unexpected(requirement.error());
                if (requirement->captures.empty()) break;
                planned_requirement req;
                req.span = span_of(requirement_id);
                const std::string name{sources.identifier_table().find(qualified_symbol(requirement->captures.at(1).node))};
                const auto separator = name.rfind("::");
                if (separator == std::string::npos || !is_type_parameter(sources.identifier_table().intern(name.substr(0, separator)), type_parameters)) {
                    req.name = qualify_symbol(sources.identifier_table().intern(name), namespace_prefix);
                } else {
                    req.owner_type.kind = Token::Kind::identifier;
                    req.owner_type.name = sources.identifier_table().intern(name.substr(0, separator));
                    req.owner_type.span = req.span;
                    req.name = sources.identifier_table().intern(name.substr(separator + 2));
                }
                auto params = selected(requirement->captures.at(3).node);
                if (!params) return std::unexpected(params.error());
                if (!params->captures.empty()) {
                    auto item = params->captures.at(0).node;
                    auto tail_id = params->captures.at(1).node;
                    bool first = true;
                    for (;;) {
                        auto param = selected(item);
                        if (!param) return std::unexpected(param.error());
                        if (param->captures.front().kind == grammar::SymbolKind::Token) {
                            const auto kind = tokens[forest.position(param->captures.front().token_begin).token_index].kind;
                            if (!first || kind == Token::Kind::kw_auto)
                                return unsupported(item, "concept receiver must be first and use this or mut this");
                            if (!req.owner_type.name) return unsupported(item, "free operation cannot have a receiver");
                            req.has_receiver = true;
                            req.receiver_mutable = kind == Token::Kind::kw_mut;
                        } else {
                            auto type = token_type(param->captures.front().node);
                            if (!type) return std::unexpected(type.error());
                            req.parameters.push_back(qualify_type(*type, namespace_prefix, type_parameters));
                        }
                        first = false;
                        auto tail = selected(tail_id);
                        if (!tail) return std::unexpected(tail.error());
                        if (tail->captures.empty()) break;
                        item = tail->captures.at(1).node;
                        tail_id = tail->captures.at(2).node;
                    }
                }
                auto parse_types = [&](forest_node::ID id, std::vector<planned_type>& out) -> core::Result<void> {
                    auto types = selected(id);
                    if (!types) return std::unexpected(types.error());
                    if (types->captures.empty()) return {};
                    const usize first = types->captures.size() == 4 ? 2 : 1;
                    auto type = token_type(types->captures.at(first).node);
                    if (!type) return std::unexpected(type.error());
                    out.push_back(qualify_type(*type, namespace_prefix, type_parameters));
                    auto tail_id = types->captures.at(first + 1).node;
                    for (;;) {
                        auto tail = selected(tail_id);
                        if (!tail) return std::unexpected(tail.error());
                        if (tail->captures.empty()) break;
                        auto next = token_type(tail->captures.at(1).node);
                        if (!next) return std::unexpected(next.error());
                        out.push_back(qualify_type(*next, namespace_prefix, type_parameters));
                        tail_id = tail->captures.at(2).node;
                    }
                    return {};
                };
                if (auto result = parse_types(requirement->captures.at(5).node, req.results); !result)
                    return std::unexpected(result.error());
                if (requirement->captures.size() == 9) {
                    if (auto result = parse_types(requirement->captures.at(6).node, req.failures); !result)
                        return std::unexpected(result.error());
                }
                requirements.push_back(std::move(req));
                requirement_id = requirement->captures.back().node;
            }
            return {};
        };
        const auto parse_function = [&](forest_node::ID function_node, const std::string& namespace_prefix,
                                        bool exported, bool external, decl::Class::ID owner_class,
                                        const std::vector<planned_template_parameter>& enclosing_parameters)
            -> core::Result<planned_function> {
            auto function = selected(function_node);
            if (!function) {
                return std::unexpected(function.error());
            }

            planned_function plan;
            plan.span = span_of(function_node);
            plan.owner_class = owner_class;
            plan.exported = exported;
            plan.external = external;
            plan.namespace_prefix = namespace_prefix;
            plan.type_parameters = enclosing_parameters;

            const auto function_rule = forest.get(function_node).rule;
            const bool constructor = function_rule == grammar::language_rules::constructor_function();
            const bool fallible = function_rule == grammar::language_rules::fallible_function();
            const bool destructor = function_rule == grammar::language_rules::destructor_function();
            const bool deleted = function_rule == grammar::language_rules::deleted_function();
            plan.deleted = deleted;
            if (constructor) {
                plan.kind = decl::Function::Kind::Constructor;
            } else if (destructor) {
                plan.kind = decl::Function::Kind::Destructor;
            } else if (function_rule == grammar::language_rules::operator_function()) {
                plan.kind = decl::Function::Kind::Operator;
            }

            const bool native_extern = external && function->captures.size() == 8;
            if (external && !native_extern) {
                const usize abi_index = forest.position(function->captures.at(1).token_begin).token_index;
                plan.function_abi = sources.identifier_table().find(tokens[abi_index].text);
                if (plan.function_abi != "\"C\"" && plan.function_abi != "\"system\"")
                    return unsupported(function_node, "unknown foreign-function ABI");
                plan.external = function->captures.back().kind == grammar::SymbolKind::Token;
            }

            plan.native_extern = native_extern;
            if (native_extern) plan.external = function->captures.back().kind == grammar::SymbolKind::Token;
            const usize abi_shift = native_extern ? 1 : 0;
            const bool templated = !external && !constructor && !fallible && !destructor &&
                                   function_rule != grammar::language_rules::operator_function() &&
                                   !function->captures.empty() &&
                                   function->captures.front().kind == grammar::SymbolKind::Rule &&
                                   forest.get(function->captures.front().node).rule == grammar::language_rules::template_head();
            const bool subscript = function_rule == grammar::language_rules::operator_function() &&
                tokens[forest.position(function->captures.at(2).token_begin).token_index].kind == Token::Kind::punc_lbracket;
            if (function_rule == grammar::language_rules::operator_function() && !subscript)
                return unsupported(function_node, "only subscript operator definitions are supported");
            const bool declares_failures = (subscript && function->captures.size() == 10) || function_rule == grammar::language_rules::function() && !external && !fallible &&
                ((!templated && function->captures.size() == 8) || (templated && function->captures.size() == 9));
            const usize name_capture = external ? 3 - abi_shift : (constructor ? 1 : (fallible ? 1 : (destructor ? 2 : (templated ? 2 : 1))));
            const usize parameters_capture = subscript ? 5 : external ? 5 - abi_shift : (constructor ? 3 : (fallible ? 3 : (destructor ? 4 : (templated ? 4 : 3))));
            const usize result_capture = subscript ? 7 : external ? 7 - abi_shift : (fallible ? 5 : (templated ? 6 : 5));
            const usize body_capture = subscript ? (declares_failures ? 9 : 8) : constructor ? 7 : (fallible ? 6 : (destructor ? 6 :
                (templated ? (declares_failures ? 8 : 7) : (declares_failures ? 7 : 6))));
            if (!subscript) mark_capture(function->captures.at(name_capture), constructor ? SK::class_name : owner_class ? SK::method : SK::function, true);
            if (subscript) {
                plan.name = qualify_symbol(sources.identifier_table().intern("operator[]"), namespace_prefix);
            } else if (external) {
                const usize name_index = forest.position(function->captures.at(name_capture).token_begin).token_index;
                plan.name = qualify_symbol(tokens[name_index].text, namespace_prefix);
            } else if (destructor) {
                const usize name_index = forest.position(function->captures.at(name_capture).token_begin).token_index;
                plan.name = qualify_symbol(sources.identifier_table().intern(
                    "~" + std::string(sources.identifier_table().find(tokens[name_index].text))), namespace_prefix);
            } else {
                plan.name = qualify_symbol(qualified_symbol(function->captures.at(name_capture).node), namespace_prefix);
                if (!owner_class && !established_scope(sources.identifier_table().find(plan.name)))
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, plan.span, "qualified function scope is not declared"});
            }

            if (templated) {
                auto template_parameters = parse_template_parameters(function->captures.at(0).node);
                if (!template_parameters) {
                    return std::unexpected(template_parameters.error());
                }

                plan.template_parameters = std::move(*template_parameters);
                plan.type_parameters.insert(plan.type_parameters.end(), plan.template_parameters.begin(),
                                            plan.template_parameters.end());
            }

            if (templated) {
                auto head = selected(function->captures.front().node);
                if (!head) return std::unexpected(head.error());
                if (head->captures.size() == 5) {
                    auto clause = selected(head->captures.at(4).node);
                    if (!clause) return std::unexpected(clause.error());
                    if (clause->captures.size() == 2) {
                        auto predicate = selected(clause->captures.at(1).node);
                        if (!predicate) return std::unexpected(predicate.error());
                        planned_type reference;
                        reference.name = qualify_symbol(qualified_symbol(predicate->captures.at(0).node), namespace_prefix);
                        reference.span = span_of(head->captures.at(4).node);
                        auto args = selected(predicate->captures.at(2).node);
                        if (!args) return std::unexpected(args.error());
                        auto arg = token_type(args->captures.at(0).node);
                        if (!arg) return std::unexpected(arg.error());
                        reference.template_arguments.push_back(qualify_type(*arg, namespace_prefix, plan.type_parameters));
                        auto tail_id = args->captures.at(1).node;
                        for (;;) {
                            auto tail = selected(tail_id);
                            if (!tail) return std::unexpected(tail.error());
                            if (tail->captures.empty()) break;
                            auto next = token_type(tail->captures.at(1).node);
                            if (!next) return std::unexpected(next.error());
                            reference.template_arguments.push_back(qualify_type(*next, namespace_prefix, plan.type_parameters));
                            tail_id = tail->captures.at(2).node;
                        }
                        plan.concept_references.push_back(std::move(reference));
                    } else {
                        auto result = parse_requirements(clause->captures.at(3).node, namespace_prefix, plan.type_parameters, plan.requirements);
                        if (!result) return std::unexpected(result.error());
                    }
                }
            }

            auto parameters = selected(function->captures.at(parameters_capture).node);
            if (!parameters) {
                return std::unexpected(parameters.error());
            }

            if (!parameters->captures.empty()) {
                const auto append_parameter = [&](forest_node::ID item) -> core::Result<void> {
                    auto parsed_item = selected(item);
                    if (!parsed_item) {
                        return std::unexpected(parsed_item.error());
                    }

                    if (owner_class && parsed_item->captures.front().kind == grammar::SymbolKind::Token) {
                        const usize first_token = forest.position(parsed_item->captures.front().token_begin).token_index;
                        if (tokens[first_token].kind == Token::Kind::kw_this) {
                            plan.has_receiver = true;
                            return {};
                        }
                        if ((tokens[first_token].kind == Token::Kind::kw_mut || tokens[first_token].kind == Token::Kind::kw_auto) && parsed_item->captures.size() > 1 &&
                            tokens[forest.position(parsed_item->captures.at(1).token_begin).token_index].kind == Token::Kind::kw_this) {
                            plan.has_receiver = true;
                            plan.receiver_mutable = tokens[first_token].kind == Token::Kind::kw_mut;
                            plan.receiver_deduced = tokens[first_token].kind == Token::Kind::kw_auto;
                            return {};
                        }
                    }

                    auto parameter_type = token_type(parsed_item->captures.at(0).node);
                    if (!parameter_type) {
                        return std::unexpected(parameter_type.error());
                    }

                    if (parsed_item->captures.size() != 2) return unsupported(item, "function parameter requires a name");
                    const usize name_token_index = forest.position(parsed_item->captures.at(1).token_begin).token_index;
                    mark_token(name_token_index, SK::parameter, true);
                    plan.parameters.push_back({tokens[name_token_index].text,
                                               qualify_type(*parameter_type, namespace_prefix, plan.type_parameters)});
                    return {};
                };

                if (auto result = append_parameter(parameters->captures.at(0).node); !result) {
                    return std::unexpected(result.error());
                }

                forest_node::ID tail_node = parameters->captures.at(1).node;
                for (;;) {
                    auto tail = selected(tail_node);
                    if (!tail) {
                        return std::unexpected(tail.error());
                    }
                    if (tail->captures.empty()) {
                        break;
                    }
                    if (auto result = append_parameter(tail->captures.at(1).node); !result) {
                        return std::unexpected(result.error());
                    }
                    tail_node = tail->captures.at(2).node;
                }
            }

            if (declares_failures) {
                const usize failure_capture = result_capture + 1;
                auto failures = selected(function->captures.at(failure_capture).node);
                if (!failures) {
                    return std::unexpected(failures.error());
                }
                auto first = token_type(failures->captures.at(1).node);
                if (!first) {
                    return std::unexpected(first.error());
                }
                plan.failure_types.push_back(qualify_type(*first, namespace_prefix, plan.type_parameters));
                forest_node::ID tail_id = failures->captures.at(2).node;
                for (;;) {
                    auto tail = selected(tail_id);
                    if (!tail) {
                        return std::unexpected(tail.error());
                    }
                    if (tail->captures.empty()) {
                        break;
                    }
                    auto alternative = token_type(tail->captures.at(1).node);
                    if (!alternative) {
                        return std::unexpected(alternative.error());
                    }
                    plan.failure_types.push_back(qualify_type(*alternative, namespace_prefix, plan.type_parameters));
                    tail_id = tail->captures.at(2).node;
                }
            }

            if (constructor) {
                auto initializers = selected(function->captures.at(6).node);
                if (!initializers) {
                    return std::unexpected(initializers.error());
                }

                const usize member_index = forest.position(initializers->captures.at(2).token_begin).token_index;
                const forest_node::ID expression = initializers->captures.at(4).node;
                plan.constructor_initializers.push_back({tokens[member_index].text, expression,
                                                          span_of(function->captures.at(6).node)});

                forest_node::ID initializer_list = initializers->captures.at(5).node;
                for (;;) {
                    auto tail = selected(initializer_list);
                    if (!tail) {
                        return std::unexpected(tail.error());
                    }
                    if (tail->captures.empty()) {
                        break;
                    }

                    const usize tail_member_index = forest.position(tail->captures.at(3).token_begin).token_index;
                    const forest_node::ID tail_expression = tail->captures.at(5).node;
                    plan.constructor_initializers.push_back({tokens[tail_member_index].text, tail_expression,
                                                              span_of(initializer_list)});
                    initializer_list = tail->captures.at(6).node;
                }
            }

            if (constructor || destructor || deleted) {
                plan.result_types.push_back(planned_type{.kind = Token::Kind::kw_void});
            } else if (fallible) {
                plan.result_types.push_back(planned_type{.kind = Token::Kind::kw_void});
                auto failures = selected(function->captures.at(result_capture).node);
                if (!failures) {
                    return std::unexpected(failures.error());
                }
                auto first = token_type(failures->captures.at(1).node);
                if (!first) {
                    return std::unexpected(first.error());
                }
                plan.failure_types.push_back(qualify_type(*first, namespace_prefix, plan.type_parameters));

                forest_node::ID tail_id = failures->captures.at(2).node;
                for (;;) {
                    auto tail = selected(tail_id);
                    if (!tail) {
                        return std::unexpected(tail.error());
                    }
                    if (tail->captures.empty()) {
                        break;
                    }
                    auto alternative = token_type(tail->captures.at(1).node);
                    if (!alternative) {
                        return std::unexpected(alternative.error());
                    }
                    plan.failure_types.push_back(qualify_type(*alternative, namespace_prefix, plan.type_parameters));
                    tail_id = tail->captures.at(2).node;
                }
            } else {
                auto result = selected(function->captures.at(result_capture).node);
                if (!result) {
                    return std::unexpected(result.error());
                }
                if (!result->captures.empty()) {
                    usize type_capture = 1;
                    if (result->captures.size() > 2 &&
                        result->captures.at(1).kind == grammar::SymbolKind::Token &&
                        tokens[forest.position(result->captures.at(1).token_begin).token_index].kind ==
                            Token::Kind::kw_discard) {
                        type_capture = 2;
                        plan.discardable = true;
                    }

                    auto type = token_type(result->captures.at(type_capture).node);
                    if (!type) {
                        return std::unexpected(type.error());
                    }
                    plan.result_types.push_back(qualify_type(*type, namespace_prefix, plan.type_parameters));

                    usize tail_capture = type_capture + 1;
                    if (tail_capture < result->captures.size()) {
                        forest_node::ID tail_id = result->captures.at(tail_capture).node;
                        for (;;) {
                            auto tail = selected(tail_id);
                            if (!tail) {
                                return std::unexpected(tail.error());
                            }
                            if (tail->captures.empty()) {
                                break;
                            }

                            auto alternative = token_type(tail->captures.at(1).node);
                            if (!alternative) {
                                return std::unexpected(alternative.error());
                            }
                            plan.result_types.push_back(qualify_type(*alternative, namespace_prefix, plan.type_parameters));
                            tail_id = tail->captures.at(2).node;
                        }
                    }
                }
            }

            if (!plan.external && !deleted) {
                const forest_node::ID block_node = function->captures.at(external ? 8 - abi_shift : body_capture).node;
                plan.body_span = span_of(block_node);
                auto block = plan_block(block_node);
                if (!block) {
                    return std::unexpected(block.error());
                }
                plan.statements = std::move(*block);
            }

            const auto deduces = [&](IdentifierTable::Symbol name) {
                if (name == sources.identifier_table().intern("this")) return plan.receiver_deduced;
                return std::any_of(plan.parameters.begin(), plan.parameters.end(), [&](const auto& p) {
                    return p.name == name && p.type.qualifier == Token::Kind::kw_auto && !p.type.qualifier_source;
                });
            };
            for (const auto& p : plan.parameters)
                if (p.type.qualifier == Token::Kind::kw_auto && p.type.qualifier_source && !deduces(p.type.qualifier_source))
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, plan.span, "auto qualifier must name an independently deduced parameter"});
            for (const auto& r : plan.result_types)
                if (r.qualifier == Token::Kind::kw_auto && (!r.qualifier_source || !deduces(r.qualifier_source)))
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, plan.span, "result auto qualifier must name an independently deduced parameter"});
            for (auto& p : plan.parameters)
                if (p.type.qualifier == Token::Kind::kw_auto && !p.type.qualifier_source)
                    p.type.qualifier_source = p.name;
            return plan;
        };
        std::function<core::Result<void>(forest_node::ID, std::string, bool)> parse_class;
        parse_class = [&](forest_node::ID declaration_node, std::string namespace_prefix, bool exported_declaration) -> core::Result<void> {
                auto parsed_class = selected(declaration_node);
                if (!parsed_class) {
                    return std::unexpected(parsed_class.error());
                }
                const bool templated = parsed_class->captures.size() == 7;
                const usize name_capture = templated ? 2 : 1;
                const usize fields_capture = templated ? 4 : 3;
                planned_class plan;
                plan.span = span_of(declaration_node);
                plan.exported = exported_declaration;
                mark_capture(parsed_class->captures.at(name_capture), SK::class_name, true);
                plan.name = sources.identifier_table().intern(namespace_prefix + std::string(sources.identifier_table().find(qualified_symbol(parsed_class->captures.at(name_capture).node))));
                if (!established_scope(sources.identifier_table().find(plan.name)))
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, plan.span, "qualified class scope is not declared"});
                if (parsed_class->captures.size() == 3) {
                    plan.incomplete = true;
                    classes.push_back(std::move(plan));
                    return {};
                }
                const decl::Class::ID owner_class{static_cast<u32>(context.declarations.pool<decl::Class>().size() + classes.size() + 1)};
                if (templated) {
                    auto template_parameters = parse_template_parameters(parsed_class->captures.at(0).node);
                    if (!template_parameters) {
                        return std::unexpected(template_parameters.error());
                    }
                    plan.template_parameters = std::move(*template_parameters);
                }
                const auto class_index = classes.size();
                classes.emplace_back();
                const std::string class_scope = std::string(sources.identifier_table().find(plan.name)) + "::";
                bool private_member = false;
                forest_node::ID fields_id = parsed_class->captures.at(fields_capture).node;
                for (;;) {
                    auto fields = selected(fields_id);
                    if (!fields) {
                        return std::unexpected(fields.error());
                    }
                    if (fields->captures.empty()) {
                        break;
                    }
                    auto field = selected(fields->captures.at(0).node);
                    if (!field) {
                        return std::unexpected(field.error());
                    }
                    if (field->captures.size() == 1 && field->captures.front().kind == grammar::SymbolKind::Rule &&
                        forest.get(field->captures.front().node).rule == grammar::language_rules::class_declaration()) {
                        auto result = parse_class(field->captures.front().node, class_scope, exported_declaration);
                        if (!result) return result;
                        fields_id = fields->captures.at(1).node;
                        continue;
                    }
                    if (field->captures.size() == 2 && field->captures.front().kind == grammar::SymbolKind::Token) {
                        const auto access = tokens[forest.position(field->captures.front().token_begin).token_index].kind;
                        if (access == Token::Kind::kw_private || access == Token::Kind::kw_public)
                            private_member = access == Token::Kind::kw_private;
                    }
                    if (field->captures.size() == 1 && field->captures.front().kind == grammar::SymbolKind::Rule &&
                        (forest.get(field->captures.front().node).rule == grammar::language_rules::function() ||
                         forest.get(field->captures.front().node).rule == grammar::language_rules::constructor_function() ||
                         forest.get(field->captures.front().node).rule == grammar::language_rules::fallible_function() ||
                         forest.get(field->captures.front().node).rule == grammar::language_rules::destructor_function() ||
                         (forest.get(field->captures.front().node).rule == grammar::language_rules::operator_function() &&
                          tokens[forest.position(selected(field->captures.front().node)->captures.at(2).token_begin).token_index].kind == Token::Kind::punc_lbracket) ||
                         (forest.get(field->captures.front().node).rule == grammar::language_rules::deleted_function() &&
                          selected(field->captures.front().node)->captures.at(1).kind == grammar::SymbolKind::Rule))) {
                        auto method = parse_function(field->captures.front().node, class_scope, exported_declaration,
                                                     false, owner_class, plan.template_parameters);
                        if (!method) {
                            return std::unexpected(method.error());
                        }

                        const std::string class_name{sources.identifier_table().find(plan.name)};
                        std::string method_name{sources.identifier_table().find(method->name)};
                        if (method_name.starts_with(class_scope)) {
                            method_name.erase(0, class_scope.size());
                        }
                        method->name = sources.identifier_table().intern(class_name + "::" + method_name);

                        if (method->kind == decl::Function::Kind::Ordinary) {
                            const usize class_separator = class_name.rfind("::");
                            const std::string_view simple_class_name = class_separator == std::string::npos
                                ? std::string_view{class_name}
                                : std::string_view{class_name}.substr(class_separator + 2);
                            const std::string method_name{sources.identifier_table().find(method->name)};
                            const std::string constructor_suffix = "::" + std::string{simple_class_name};
                            if (method_name.size() >= constructor_suffix.size() &&
                                std::string_view{method_name}.substr(method_name.size() - constructor_suffix.size()) ==
                                    constructor_suffix) {
                                method->kind = decl::Function::Kind::Constructor;
                            }
                        }

                        if (method->kind == decl::Function::Kind::Constructor) {
                            auto name = sources.declaration_name(method->span, method->name, SK::method);
                            if (name.file) sources.get(name.file).semantic.at(name.offset).kind = SK::class_name;
                        }
                        method->namespace_prefix = namespace_prefix;
                        method->private_member = private_member;
                        plan.method_indices.push_back(functions.size());
                        functions.push_back(std::move(*method));
                        fields_id = fields->captures.at(1).node;
                        continue;
                    }
                    if (field->captures.size() != 3 || field->captures.at(0).kind != grammar::SymbolKind::Rule ||
                        forest.get(field->captures.at(0).node).rule != grammar::language_rules::type()) {
                        fields_id = fields->captures.at(1).node;
                        continue;
                    }
                    auto type = token_type(field->captures.at(0).node);
                    if (!type) {
                        return std::unexpected(type.error());
                    }
                    const auto name_index = forest.position(field->captures.at(1).token_begin).token_index;
                    mark_token(name_index, SK::property, true);
                    plan.fields.push_back({tokens[name_index].text, qualify_type(*type, class_scope, plan.template_parameters),
                                           span_of(fields->captures.at(0).node)});
                    fields_id = fields->captures.at(1).node;
                }
                classes[class_index] = std::move(plan);
                return {};
        };

        struct declaration_scope {
            forest_node::ID declarations;
            std::string prefix;
        };
        std::vector<declaration_scope> declaration_stack{{unit->captures.at(0).node, {}}};

        for (;;) {
            if (declaration_stack.empty()) {
                break;
            }
            auto sequence = selected(declaration_stack.back().declarations);
            if (!sequence) {
                return std::unexpected(sequence.error());
            }
            if (sequence->captures.empty()) {
                declaration_stack.pop_back();
                continue;
            }

            const bool exported_declaration = sequence->captures.front().kind == grammar::SymbolKind::Token;
            const usize declaration_capture = exported_declaration ? 1 : 0;
            const usize tail_capture = exported_declaration ? 2 : 1;
            const auto declaration_node = sequence->captures.at(declaration_capture).node;
            declaration_stack.back().declarations = sequence->captures.at(tail_capture).node;
            const std::string namespace_prefix = declaration_stack.back().prefix;
            const auto declaration_rule = forest.get(declaration_node).rule;
            if (declaration_rule == grammar::language_rules::namespace_declaration() ||
                declaration_rule == grammar::language_rules::module_declaration()) {
                auto parsed_namespace = selected(declaration_node);
                if (!parsed_namespace) {
                    return std::unexpected(parsed_namespace.error());
                }
                mark_capture(parsed_namespace->captures.at(1), SK::namespace_name, true);
                std::string child_prefix = namespace_prefix;
                if (declaration_rule == grammar::language_rules::namespace_declaration()) {
                    child_prefix += std::string(sources.identifier_table().find(
                        qualified_symbol(parsed_namespace->captures.at(1).node))) + "::";
                }
                declaration_stack.push_back({parsed_namespace->captures.at(3).node, std::move(child_prefix)});
                continue;
            }
            if (declaration_rule == grammar::language_rules::named_concept()) {
                auto parsed = selected(declaration_node);
                if (!parsed) return std::unexpected(parsed.error());
                if (parsed->captures.size() == 6) {
                    planned_function concept_plan;
                    concept_plan.span = span_of(declaration_node);
                    concept_plan.exported = exported_declaration;
                    concept_plan.name = qualify_symbol(tokens[forest.position(parsed->captures.at(2).token_begin).token_index].text, namespace_prefix);
                    auto parameters = parse_template_parameters(parsed->captures.at(0).node);
                    if (!parameters) return std::unexpected(parameters.error());
                    concept_plan.type_parameters = std::move(*parameters);
                    auto result = parse_requirements(parsed->captures.at(4).node, namespace_prefix, concept_plan.type_parameters, concept_plan.requirements);
                    if (!result) return std::unexpected(result.error());
                    concepts.push_back(std::move(concept_plan));
                }
                continue;
            }
            if (declaration_rule == grammar::language_rules::scoped_enum()) {
                auto parsed = selected(declaration_node);
                if (!parsed) return std::unexpected(parsed.error());
                auto base = token_type(parsed->captures.at(4).node);
                if (!base) return std::unexpected(base.error());
                using K = Token::Kind;
                unsigned bits = 0;
                bool signed_base = false;
                switch (base->kind) {
                case K::kw_i08: signed_base = true; [[fallthrough]];
                case K::kw_u08: bits = 8; break;
                case K::kw_i16: signed_base = true; [[fallthrough]];
                case K::kw_u16: bits = 16; break;
                case K::kw_i32: signed_base = true; [[fallthrough]];
                case K::kw_u32: bits = 32; break;
                case K::kw_i64: signed_base = true; [[fallthrough]];
                case K::kw_u64: bits = 64; break;
                default: break;
                }
                if (!bits || base->pointer_depth || base->qualifier != K::none)
                    return unsupported(declaration_node, "enum base must be a fixed-width integer of at most 64 bits");
                planned_class plan;
                plan.span = span_of(declaration_node);
                plan.exported = exported_declaration;
                plan.enum_base = base->kind;
                mark_capture(parsed->captures.at(2), SK::enum_name, true);
                plan.name = qualify_symbol(tokens[forest.position(parsed->captures.at(2).token_begin).token_index].text, namespace_prefix);
                auto list = parsed->captures.at(6).node;
                for (;;) {
                    auto entries = selected(list);
                    if (!entries) return std::unexpected(entries.error());
                    if (entries->captures.empty()) break;
                    auto item = selected(entries->captures.at(0).node);
                    if (!item) return std::unexpected(item.error());
                    mark_capture(item->captures.at(0), SK::enum_member, true);
                    auto name = tokens[forest.position(item->captures.at(0).token_begin).token_index].text;
                    if (std::any_of(plan.enumerators.begin(), plan.enumerators.end(), [&](const auto& e) { return e.first == name; }))
                        return unsupported(declaration_node, "duplicate enumerator");
                    if (item->captures.size() != 3)
                        return unsupported(declaration_node, "enumerators currently require explicit integer literals");
                    const auto& expr = forest.get(item->captures.at(2).node);
                    const auto begin = forest.position(expr.begin).token_index;
                    const auto end = forest.position(expr.end).token_index;
                    const bool negative = end == begin + 2 && tokens[begin].kind == K::punc_minus;
                    const usize literal = begin + (negative ? 1 : 0);
                    if (end != literal + 1 || tokens[literal].kind != K::number_literal || (negative && !signed_base))
                        return unsupported(declaration_node, "enumerator initializer must be an integer literal of its underlying type");
                    std::string digits{sources.identifier_table().find(tokens[literal].text)};
                    digits.erase(std::remove(digits.begin(), digits.end(), '\''), digits.end());
                    try {
                        usize consumed = 0;
                        const bool binary = digits.starts_with("0b") || digits.starts_with("0B");
                        if (binary) digits.erase(0, 2);
                        const auto value = std::stoull(digits, &consumed, binary ? 2 : 0);
                        const unsigned width = bits - (signed_base ? 1 : 0);
                        if (consumed != digits.size() || (width < 64 &&
                            (negative ? value > (1ULL << width) : value >= (1ULL << width))))
                            return unsupported(declaration_node, "enumerator is outside its underlying type range");
                        plan.enumerators.emplace_back(name, (negative ? "-" : "") + std::to_string(value));
                    } catch (const std::exception&) {
                        return unsupported(declaration_node, "invalid enumerator integer literal");
                    }
                    auto tail = selected(entries->captures.at(1).node);
                    if (!tail) return std::unexpected(tail.error());
                    if (tail->captures.empty()) break;
                    list = tail->captures.at(1).node;
                }
                classes.push_back(std::move(plan));
                continue;
            }
            if (declaration_rule == grammar::language_rules::type_alias()) {
                auto parsed_alias = selected(declaration_node);
                if (!parsed_alias) {
                    return std::unexpected(parsed_alias.error());
                }
                auto target = token_type(parsed_alias->captures.at(3).node);
                if (!target) {
                    return std::unexpected(target.error());
                }
                const usize name_index = forest.position(parsed_alias->captures.at(1).token_begin).token_index;
                mark_token(name_index, SK::type, true);
                auto qualified = qualify_type(*target, namespace_prefix, {});
                if (qualified.inline_class) {
                    if (!qualified.pointer_depth || qualified.reference_kind != Token::Kind::none)
                        return unsupported(declaration_node, "inline incomplete class requires a pointer");
                    planned_class opaque{};
                    opaque.name = qualified.name;
                    opaque.span = span_of(declaration_node);
                    opaque.incomplete = true;
                    if (std::none_of(classes.begin(), classes.end(), [&](const auto& c) { return c.name == opaque.name; }))
                        classes.push_back(std::move(opaque));
                }
                aliases.push_back({qualify_symbol(tokens[name_index].text, namespace_prefix),
                                   qualified, span_of(declaration_node), exported_declaration});
                auto tail_id = parsed_alias->captures.at(4).node;
                for (;;) {
                    auto tail = selected(tail_id);
                    if (!tail) return std::unexpected(tail.error());
                    if (tail->captures.empty()) break;
                    auto part = token_type(tail->captures.at(1).node);
                    if (!part) return std::unexpected(part.error());
                    aliases.back().alternatives.push_back(qualify_type(*part, namespace_prefix, {}));
                    tail_id = tail->captures.at(2).node;
                }
                continue;
            }
            if (declaration_rule == grammar::language_rules::class_declaration()) {
                auto result = parse_class(declaration_node, namespace_prefix, exported_declaration);
                if (!result) return std::unexpected(result.error());
                continue;
            }
            auto function_node = declaration_node;
            auto function_rule = declaration_rule;
            if (declaration_rule == grammar::language_rules::guarded_function()) {
                auto guard = selected(declaration_node);
                if (!guard) return std::unexpected(guard.error());
                auto visible = [&](const EnvironmentEntry& entry, SourceSpan use) {
                    if (entry.span.file == use.file) return entry.span.offset <= use.offset;
                    if (!entry.exported) return false;
                    auto files = frontend::visible_source_files_at(sources, use.file, use.offset);
                    return std::find(files.begin(), files.end(), entry.span.file) != files.end();
                };
                std::function<core::Result<bool>(forest_node::ID)> evaluate;
                evaluate = [&](forest_node::ID id) -> core::Result<bool> {
                    auto expr = selected(id);
                    if (!expr) return std::unexpected(expr.error());
                    const auto& captures = expr->captures;
                    if (forest.get(id).rule == grammar::language_rules::guard_primary()) {
                        if (captures.size() == 2) { auto value = evaluate(captures.at(1).node); if (!value) return value; return !*value; }
                        if (captures.size() == 3) return evaluate(captures.at(1).node);
                        std::string name(sources.identifier_table().find(qualified_symbol(captures.at(0).node)));
                        const EnvironmentEntry* concept_entry = nullptr;
                        for (const auto& entry : environment) {
                            if (!entry.concept_declaration || !visible(entry, span_of(id))) continue;
                            if (entry.name != (name.find("::") == std::string::npos && !namespace_prefix.empty() ? namespace_prefix + name : name)) continue;
                            if (concept_entry) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span_of(id), "ambiguous concept: " + name});
                            concept_entry = &entry;
                        }
                        if (!concept_entry) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span_of(id), "unknown concept: " + name});
                        auto prefix = concept_entry->name.substr(0, concept_entry->name.rfind("::") == std::string::npos ? 0 : concept_entry->name.rfind("::") + 2);
                        for (const auto& requirement : concept_entry->requirements) {
                            // Exported, unconditional declarations form the target-wide capability environment.
                            if (std::none_of(environment.begin(), environment.end(), [&](const auto& entry) {
                                return !entry.concept_declaration && ((entry.exported && requirement.find("::") != std::string::npos) || visible(entry, concept_entry->span)) &&
                                    (entry.name == requirement || entry.name == prefix + requirement);
                            })) return false;
                        }
                        return true;
                    }
                    auto lhs = evaluate(captures.at(0).node);
                    if (!lhs || captures.size() == 1) return lhs;
                    auto rhs = evaluate(captures.at(2).node);
                    if (!rhs) return rhs;
                    return forest.get(id).rule == grammar::language_rules::guard_conjunction() ? *lhs && *rhs : *lhs || *rhs;
                };
                auto enabled = evaluate(guard->captures.at(1).node);
                if (!enabled) return std::unexpected(enabled.error());
                if (!*enabled) continue;
                function_node = guard->captures.at(2).node;
                function_rule = forest.get(function_node).rule;
            }
            const bool external = function_rule == grammar::language_rules::foreign_function();
            if (function_rule != grammar::language_rules::function() && function_rule != grammar::language_rules::fallible_function() && !external) {
                continue;
            }
            auto function = parse_function(function_node, namespace_prefix, exported_declaration, external, {}, {});
            if (!function) {
                return std::unexpected(function.error());
            }
            functions.push_back(std::move(*function));
        }

        const auto materialize_template_parameters = [&](const std::vector<planned_template_parameter>& parameters,
                                                         const std::vector<planned_template_parameter>& type_parameters) {
            TemplateParameterList list;
            list.parameters.reserve(parameters.size());
            for (const planned_template_parameter& parameter : parameters) {
                const Type::ID value_type = parameter.kind == TemplateParameterList::Parameter::Kind::Value
                    ? materialize_type(parameter.value_type, type_parameters) : Type::ID{};
                const Type::ID default_type = parameter.has_default
                    ? materialize_type(parameter.default_type, type_parameters) : Type::ID{};
                list.parameters.push_back({parameter.kind, parameter.name, value_type, default_type, parameter.span, parameter.pack});
            }
            context.template_parameter_lists.push_back(std::move(list));
            return TemplateParameterList::ID{static_cast<u32>(context.template_parameter_lists.size())};
        };

        const auto materialize_requirements = [&](const std::vector<planned_requirement>& requirements,
            const std::vector<planned_template_parameter>& parameters, std::vector<decl::Function::OperationRequirement>& out) {
            for (const auto& requirement : requirements) {
                decl::Function::OperationRequirement req;
                if (requirement.owner_type.name) req.owner_type = materialize_type(requirement.owner_type, parameters);
                req.name = requirement.name;
                req.has_receiver = requirement.has_receiver;
                req.receiver_mutable = requirement.receiver_mutable;
                req.span = requirement.span;
                for (const auto& type : requirement.parameters)
                    req.parameters.push_back(materialize_type(type, parameters));
                for (const auto& type : requirement.results)
                    req.results.push_back(materialize_type(type, parameters));
                for (const auto& type : requirement.failures)
                    req.failures.push_back(materialize_type(type, parameters));
                out.push_back(std::move(req));
            }
        };
        for (const auto& plan : concepts) {
            NamedConcept entry{plan.name, plan.span, plan.exported, materialize_template_parameters(plan.type_parameters, plan.type_parameters), {}};
            materialize_requirements(plan.requirements, plan.type_parameters, entry.requirements);
            context.concepts.push_back(std::move(entry));
        }
        for (const planned_alias& alias : aliases) {
            context.type_aliases.push_back({alias.name, materialize_type(alias.target, {}), alias.span, alias.exported});
            for (const auto& part : alias.alternatives)
                context.type_aliases.back().alternatives.push_back(materialize_type(part, {}));
        }

        std::vector<Declaration::ID> declarations_out;
        std::vector<decl::Function::ID> function_ids;
        function_ids.reserve(functions.size());
        for (const planned_function& function : functions) {
            active_namespace_prefix = function.namespace_prefix;
            active_type_scope = active_namespace_prefix;
            if (function.owner_class) {
                const std::string name(sources.identifier_table().find(function.name));
                active_type_scope = name.substr(0, name.rfind("::") + 2);
            }
            active_type_parameters = function.type_parameters;
            if (context.parameter_lists.size() >= std::numeric_limits<u32>::max() ||
                context.template_parameter_lists.size() >= std::numeric_limits<u32>::max() ||
                context.declarations.pool<decl::Function>().size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("AST function storage exhausted");
            }

            ParameterList parsed_parameters;
            for (const planned_parameter& parameter : function.parameters) {
                parsed_parameters.names.push_back(parameter.name);
                parsed_parameters.types.push_back(materialize_type(parameter.type, function.type_parameters));
            }
            context.parameter_lists.push_back(std::move(parsed_parameters));
            const ParameterList::ID parameter_id{static_cast<u32>(context.parameter_lists.size())};
            const TemplateParameterList::ID template_id = materialize_template_parameters(
                function.template_parameters, function.type_parameters);

            build_block = [&](SourceSpan block_span, const std::vector<planned_statement>& children) {
                std::vector<Statement::ID> statements;
                for (const planned_statement& statement : children) {
                    if (statement.kind == planned_statement::Kind::Return || statement.kind == planned_statement::Kind::Raise) {
                        const Expression::ID expression = statement.expression ? build_expression(statement.expression) : Expression::ID{};
                        statements.push_back(context.statements.emplace<stmt::Return>(statement.span, stmt::Return{expression, statement.kind == planned_statement::Kind::Raise}));
                    } else if (statement.kind == planned_statement::Kind::Block) {
                        statements.push_back(build_block(statement.span, statement.children));
                    } else if (statement.kind == planned_statement::Kind::Expression) {
                        const Expression::ID expression = build_expression(statement.expression);
                        statements.push_back(context.statements.emplace<stmt::Expression>(statement.span, stmt::Expression{expression}));
                    } else if (statement.kind == planned_statement::Kind::Conditional) {
                        const Expression::ID condition = build_expression(statement.condition);
                        const Statement::ID then_branch = build_block(statement.span, statement.children);
                        const Statement::ID else_branch = statement.alternate_children.empty()
                            ? Statement::ID{}
                            : build_block(statement.span, statement.alternate_children);
                        statements.push_back(context.statements.emplace<stmt::Conditional>(statement.span,
                            stmt::Conditional{condition, then_branch, else_branch}));
                    } else if (statement.kind == planned_statement::Kind::For) {
                        const Type::ID variable_type = statement.name
                            ? materialize_type(active_type_parameters.empty() ? statement.declared_type : qualify_type(statement.declared_type, active_type_scope, active_type_parameters), active_type_parameters) : Type::ID{};
                        const Expression::ID initializer = build_expression(statement.expression);
                        const Expression::ID condition = build_expression(statement.condition);
                        const Expression::ID increment = build_expression(statement.increment);
                        const Statement::ID body = build_block(statement.span, statement.children);
                        statements.push_back(context.statements.emplace<stmt::For>(statement.span,
                            stmt::For{variable_type, statement.name, initializer, condition, increment, body}));
                    } else if (statement.kind == planned_statement::Kind::Discard) {
                        const Expression::ID expression = build_expression(statement.expression);
                        statements.push_back(context.statements.emplace<stmt::Discard>(statement.span,
                            stmt::Discard{expression, statement.abandon}));
                    } else if (statement.kind == planned_statement::Kind::Break) {
                        statements.push_back(context.statements.emplace<stmt::Break>(statement.span, stmt::Break{}));
                    } else if (statement.kind == planned_statement::Kind::Continue) {
                        statements.push_back(context.statements.emplace<stmt::Continue>(statement.span, stmt::Continue{}));
                    } else if (statement.kind == planned_statement::Kind::While) {
                        const Expression::ID condition = build_expression(statement.condition);
                        const Statement::ID body = build_block(statement.span, statement.children);
                        statements.push_back(context.statements.emplace<stmt::While>(statement.span,
                            stmt::While{condition, body}));
                    } else {
                        const Expression::ID initializer = statement.expression ? build_expression(statement.expression) : Expression::ID{};
                        std::vector<Expression::ID> constructor_arguments;
                        constructor_arguments.reserve(statement.arguments.size());
                        for (forest_node::ID argument : statement.arguments) {
                            constructor_arguments.push_back(build_expression(argument));
                        }
                        Type::ID type{};
                        if (statement.type != Token::Kind::none) {
                            type = statement.type == Token::Kind::identifier
                                ? materialize_type(active_type_parameters.empty() ? statement.declared_type : qualify_type(statement.declared_type, active_type_scope, active_type_parameters), active_type_parameters)
                                : context.types.builtin_id(statement.type);
                        }
                        const auto variable = context.declarations.emplace<decl::Variable>(statement.span,
                            decl::Variable{statement.name, type, initializer, std::move(constructor_arguments),
                                           statement.has_constructor_initializer});
                        statements.push_back(context.statements.emplace<stmt::Declaration>(statement.span, stmt::Declaration{variable}));
                    }
                }
                return context.statements.emplace<stmt::Block>(block_span, stmt::Block{std::move(statements)});
            };
            const auto body = function.deleted ? Statement::ID{} : build_block(function.body_span, function.statements);
            std::vector<Type::ID> result_types;
            result_types.reserve(function.result_types.size());
            for (const planned_type& result_type : function.result_types) {
                result_types.push_back(materialize_type(result_type, function.type_parameters));
            }
            const decl::Function::ID function_id{static_cast<u32>(context.declarations.pool<decl::Function>().size() + 1)};
            decl::Function payload{};
            payload.id = function_id;
            payload.owner_class = function.owner_class;
            payload.kind = function.kind;
            payload.name = function.name;
            payload.template_parameters = template_id;
            payload.parameters = parameter_id;
            payload.return_type = result_types.empty() ? Type::ID{} : result_types.front();
            payload.return_alternatives = std::move(result_types);
            payload.failure_types.reserve(function.failure_types.size());
            for (const planned_type& failure_type : function.failure_types) {
                payload.failure_types.push_back(materialize_type(failure_type, function.type_parameters));
            }
            payload.private_member = function.private_member;
            materialize_requirements(function.requirements, function.type_parameters, payload.requirements);
            for (const auto& reference : function.concept_references) {
                decl::Function::ConceptReference ref{reference.name, {}, reference.span};
                for (const auto& arg : reference.template_arguments) ref.arguments.push_back(materialize_type(arg, function.type_parameters));
                payload.concept_references.push_back(std::move(ref));
            }
            payload.body = body;
            payload.constructor_initializers.reserve(function.constructor_initializers.size());
            for (const planned_constructor_initializer& initializer : function.constructor_initializers) {
                payload.constructor_initializers.push_back({initializer.member, build_expression(initializer.expression),
                                                             initializer.span});
            }
            payload.has_receiver = function.has_receiver;
            payload.receiver_mutable = function.receiver_mutable;
            payload.receiver_deduced = function.receiver_deduced;
            payload.exported = function.exported;
            payload.external = function.external;
            payload.function_abi = function.function_abi;
            payload.native_extern = function.native_extern;
            payload.discardable = function.discardable;
            payload.span = function.span;
            declarations_out.push_back(context.declarations.emplace<decl::Function>(function.span, std::move(payload)));
            function_ids.push_back(function_id);
        }
        for (const planned_class& parsed_class : classes) {
            if (context.template_parameter_lists.size() >= std::numeric_limits<u32>::max() ||
                context.declarations.pool<decl::Class>().size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("AST class storage exhausted");
            }
            const TemplateParameterList::ID template_id = materialize_template_parameters(
                parsed_class.template_parameters, parsed_class.template_parameters);
            std::vector<decl::Class::Field> fields;
            fields.reserve(parsed_class.fields.size());
            for (const planned_field& field : parsed_class.fields)
                fields.push_back({field.name, materialize_type(field.type, parsed_class.template_parameters), field.span});
            const decl::Class::ID class_id{static_cast<u32>(context.declarations.pool<decl::Class>().size() + 1)};
            std::vector<decl::Function::ID> methods;
            methods.reserve(parsed_class.method_indices.size());
            for (usize method_index : parsed_class.method_indices) {
                methods.push_back(function_ids.at(method_index));
            }
            decl::Class payload{};
            payload.id = class_id;
            payload.name = parsed_class.name;
            payload.template_parameters = template_id;
            payload.fields = std::move(fields);
            payload.methods = std::move(methods);
            payload.exported = parsed_class.exported;
            payload.incomplete = parsed_class.incomplete;
            payload.enum_base = parsed_class.enum_base;
            payload.enumerators = parsed_class.enumerators;
            payload.span = parsed_class.span;
            declarations_out.push_back(context.declarations.emplace<decl::Class>(parsed_class.span, std::move(payload)));
        }
        return declarations_out;
    }

} // namespace frontend::ast
