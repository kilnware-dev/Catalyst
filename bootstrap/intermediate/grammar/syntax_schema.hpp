#pragma once

#include "intermediate/grammar/grammar.hpp"
#include "intermediate/syntax_plan.hpp"

#include <algorithm>
#include <string>
#include <type_traits>
#include <vector>

namespace intermediate::grammar {

    struct SchemaBuildResult {
        ProductionSchema production;
        std::string error;

        explicit operator bool() const noexcept { return error.empty(); }
    };

    template <typename Rule>
    consteval CaptureValueKind capture_value_kind() {
        using Type = std::remove_cvref_t<Rule>;
        if constexpr (requires { Type::kind; }) {
            return CaptureValueKind::token;
        } else if constexpr (requires { typename Type::Tag; } || requires { typename Type::RuleTagType; }) {
            return CaptureValueKind::production;
        } else {
            return CaptureValueKind::plan_node;
        }
    }

    template <typename Rule>
    struct CapturedListCardinalityOf {
        static constexpr CapturedListCardinality value = CapturedListCardinality::none;
    };

    template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, bool AllowEmpty>
    struct CapturedListCardinalityOf<DelimitedList<Rule, Separator, Terminator, AllowEmpty>> {
        static constexpr CapturedListCardinality value = AllowEmpty ? CapturedListCardinality::zero_or_more : CapturedListCardinality::one_or_more;
    };

    template <typename Rule>
    inline constexpr CapturedListCardinality captured_list_cardinality_v = CapturedListCardinalityOf<std::remove_cvref_t<Rule>>::value;

    inline void append_rule_dependencies(const auto&, std::vector<ProductionId>&) {}

    template <typename Tag>
    void append_rule_dependencies(const Nonterminal<Tag>&, std::vector<ProductionId>& dependencies) {
        const ProductionId dependency{Tag::rule_id};
        if (std::find(dependencies.begin(), dependencies.end(), dependency) == dependencies.end()) {
            dependencies.push_back(dependency);
        }
    }

    template <typename Tag>
    void append_rule_dependencies(const RuleRef<Tag>&, std::vector<ProductionId>& dependencies) {
        const ProductionId dependency{Tag::rule_id};
        if (std::find(dependencies.begin(), dependencies.end(), dependency) == dependencies.end()) {
            dependencies.push_back(dependency);
        }
    }

    template <typename Rule, unsigned char Roles>
    void append_rule_dependencies(const Categorized<Rule, Roles>& categorized, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(categorized.rule, dependencies);
    }

    template <typename Rule>
    void append_rule_dependencies(const Optional<Rule>& value, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(value.rule, dependencies);
    }

    template <typename Rule>
    void append_rule_dependencies(const Repeat<Rule>& value, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(value.rule, dependencies);
    }

    template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, bool AllowEmpty>
    void append_rule_dependencies(const DelimitedList<Rule, Separator, Terminator, AllowEmpty>& value, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(value.rule, dependencies);
    }

    template <FixedString Name, typename Rule>
    void append_rule_dependencies(const Capture<Name, Rule>& value, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(value.rule, dependencies);
    }

    template <typename Tag, typename Rule>
    void append_rule_dependencies(const WithContext<Tag, Rule>& value, std::vector<ProductionId>& dependencies) {
        append_rule_dependencies(value.rule, dependencies);
    }

    template <typename... Rules>
    void append_rule_dependencies(const Sequence<Rules...>& sequence, std::vector<ProductionId>& dependencies) {
        std::apply([&](const auto&... rule) { (append_rule_dependencies(rule, dependencies), ...); }, sequence.rules);
    }

    template <typename... Rules>
    void append_rule_dependencies(const Alternative<Rules...>& alternatives, std::vector<ProductionId>& dependencies) {
        std::apply([&](const auto&... rule) { (append_rule_dependencies(rule, dependencies), ...); }, alternatives.rules);
    }

    inline bool append_capture_schemas(const auto&, std::vector<CaptureSchema>&, bool, bool, std::string&) { return true; }

    template <typename Rule, unsigned char Roles>
    bool append_capture_schemas(const Categorized<Rule, Roles>& categorized, std::vector<CaptureSchema>& output, bool optional, bool repeated,
                                std::string& error) {
        return append_capture_schemas(categorized.rule, output, optional, repeated, error);
    }

    template <typename Rule>
    bool append_capture_schemas(const Optional<Rule>& value, std::vector<CaptureSchema>& output, bool optional, bool repeated, std::string& error) {
        return append_capture_schemas(value.rule, output, optional || !repeated, repeated, error);
    }

    template <typename Rule>
    bool append_capture_schemas(const Repeat<Rule>& value, std::vector<CaptureSchema>& output, bool, bool, std::string& error) {
        return append_capture_schemas(value.rule, output, false, true, error);
    }

    template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, bool AllowEmpty>
    bool append_capture_schemas(const DelimitedList<Rule, Separator, Terminator, AllowEmpty>& value, std::vector<CaptureSchema>& output, bool, bool,
                                std::string& error) {
        return append_capture_schemas(value.rule, output, false, true, error);
    }

    template <FixedString Name, typename Rule>
    bool append_capture_schemas(const Capture<Name, Rule>& value, std::vector<CaptureSchema>& output, bool optional, bool repeated,
                                std::string& error) {
        const CaptureId id{Name.view()};
        if (std::find_if(output.begin(), output.end(), [&](const CaptureSchema& schema) { return schema.id == id; }) != output.end()) {
            error = "Capture names must be unique within a production: " + std::string(Name.view());
            return false;
        }
        const CaptureCardinality cardinality = repeated   ? CaptureCardinality::repeated
                                               : optional ? CaptureCardinality::optional
                                                          : CaptureCardinality::exactly_one;
        output.push_back(CaptureSchema{id, capture_value_kind<Rule>(), cardinality, captured_list_cardinality_v<Rule>});
        return append_capture_schemas(value.rule, output, optional, repeated, error);
    }

    template <typename... Rules>
    bool append_capture_schemas(const Sequence<Rules...>& sequence, std::vector<CaptureSchema>& output, bool optional, bool repeated,
                                std::string& error) {
        bool success = true;
        std::apply([&](const auto&... rule) { ((success = success && append_capture_schemas(rule, output, optional, repeated, error)), ...); },
                   sequence.rules);
        return success;
    }

    template <typename... Rules>
    bool append_capture_schemas(const Alternative<Rules...>& alternatives, std::vector<CaptureSchema>& output, bool optional, bool repeated,
                                std::string& error) {
        bool success = true;
        std::apply([&](const auto&... rule) { ((success = success && append_capture_schemas(rule, output, true, repeated, error)), ...); },
                   alternatives.rules);
        return success;
    }

    template <auto Family>
    bool append_capture_schemas(const Commit<Family>&, std::vector<CaptureSchema>&, bool, bool, std::string&) {
        return true;
    }

    template <typename Tag>
    bool append_capture_schemas(const Nonterminal<Tag>&, std::vector<CaptureSchema>&, bool, bool, std::string&) {
        return true;
    }

    template <typename Rule>
    SchemaBuildResult make_syntax_schema(ProductionId id, std::string_view name, const Rule& rule,
                                         ProductionCompleteness completeness = ProductionCompleteness::unresolved) {
        SchemaBuildResult result{ProductionSchema{id, name, {}}, {}};
        result.production.completeness = completeness;
        if (id.value == 0 || name.empty()) {
            result.error = "A syntax production requires a stable nonzero ID and a name";
            return result;
        }
        if (!append_capture_schemas(rule, result.production.captures, false, false, result.error)) {
            result.production.captures.clear();
        }
        append_rule_dependencies(rule, result.production.dependencies);
        return result;
    }

} // namespace intermediate::grammar
