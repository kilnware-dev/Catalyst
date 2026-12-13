#include "intermediate/ir/canonical_type.hpp"

#include <array>
#include <iostream>
#include <string_view>

namespace {

    using namespace intermediate;
    using namespace intermediate::ir;

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    Class::ID add_class(Program& program, std::string name, ClassEntity::ID entity) {
        Class value;
        value.id = Class::ID{static_cast<u32>(program.classes.size() + 1)};
        value.name = std::move(name);
        value.semantic_entity = entity;
        program.classes.push_back(std::move(value));
        return program.classes.back().id;
    }

    Type::ID add_builtin(Program& program, core::BuiltinType builtin, TypeQualifiers qualifiers = {}) {
        Type type;
        type.kind = TypeKind::builtin;
        type.builtin = builtin;
        type.qualifiers = qualifiers;
        return program.intern_type(std::move(type));
    }

    Type::ID add_box(Program& program, Class::ID primary, Type::ID argument, TypeQualifiers qualifiers = {}) {
        Class specialization;
        specialization.id = Class::ID{static_cast<u32>(program.classes.size() + 1)};
        specialization.name = "Box specialization";
        specialization.primary_template = primary;
        specialization.template_arguments.push_back(argument);
        specialization.semantic_entity = program.classes.at(primary.index()).semantic_entity;
        program.classes.push_back(std::move(specialization));

        Type type;
        type.kind = TypeKind::class_type;
        type.class_type = program.classes.back().id;
        type.qualifiers = qualifiers;
        return program.intern_type(std::move(type));
    }

    Type::ID make_nested_box(Program& program, bool reverse_allocation_order, core::BuiltinType argument_kind = core::BuiltinType::i32,
                             TypeQualifiers argument_qualifiers = {}, ClassEntity::ID box_entity = ClassEntity::ID{8}) {
        if (reverse_allocation_order) {
            add_builtin(program, core::BuiltinType::u64);
            add_class(program, "Unrelated", ClassEntity::ID{12});
        }

        const Class::ID primary = add_class(program, "Box", box_entity);
        const Type::ID base = add_builtin(program, argument_kind, argument_qualifiers);
        const Type::ID inner = add_box(program, primary, base);
        const Type::ID outer = add_box(program, primary, inner);

        return outer;
    }

    void add_function_entity(Program& program, FunctionEntity::ID entity) {
        Function function;
        function.entity = entity;
        program.functions.push_back(std::move(function));
    }

    bool same_function_key(Program& left, Type::ID left_argument, Program& right, Type::ID right_argument) {
        add_function_entity(left, FunctionEntity::ID{5});
        add_function_entity(right, FunctionEntity::ID{5});
        const std::array left_arguments{left_argument};
        const std::array right_arguments{right_argument};
        const LookupPoint point{identifier<frontend::SourceFile>{3}, 41};
        const auto left_key = canonical_function_instance_key(left, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, left_arguments, point);
        const auto right_key = canonical_function_instance_key(right, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, right_arguments, point);
        return left_key && right_key && *left_key == *right_key &&
               CanonicalFunctionInstanceKey::Hash{}(*left_key) == CanonicalFunctionInstanceKey::Hash{}(*right_key);
    }

} // namespace

int main() {
    using namespace intermediate;
    using namespace intermediate::ir;

    Program first;
    Program second;
    const Type::ID first_type = make_nested_box(first, false);
    const Type::ID second_type = make_nested_box(second, true);
    if (!require(first_type != second_type, "fixture must assign different Program-local type IDs") ||
        !require(same_function_key(first, first_type, second, second_type), "canonical keys must ignore Program-local allocation order")) {
        return 1;
    }

    Program different_argument;
    const Type::ID different_type = make_nested_box(different_argument, true, core::BuiltinType::u32);
    if (!require(!same_function_key(first, first_type, different_argument, different_type),
                 "different nested template arguments must not collapse")) {
        return 1;
    }

    Program different_qualifier;
    add_function_entity(different_qualifier, FunctionEntity::ID{5});
    TypeQualifiers const_qualifiers;
    const_qualifiers.object_constness = ObjectConstness::const_object;
    const Type::ID qualified_type = make_nested_box(different_qualifier, true, core::BuiltinType::i32, const_qualifiers);
    if (!require(!same_function_key(first, first_type, different_qualifier, qualified_type), "different qualifiers must not collapse")) {
        return 1;
    }

    Program different_entity;
    const Type::ID same_shape = make_nested_box(different_entity, true);
    add_function_entity(first, FunctionEntity::ID{5});
    add_function_entity(different_entity, FunctionEntity::ID{6});
    const std::array first_arguments{first_type};
    const std::array same_shape_arguments{same_shape};
    const auto first_key = canonical_function_instance_key(first, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, first_arguments,
                                                           LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    const auto different_entity_key = canonical_function_instance_key(different_entity, FunctionEntity::ID{6}, ClassEntity::ID{8}, {},
                                                                      same_shape_arguments, LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    if (!require(first_key && different_entity_key && *first_key != *different_entity_key, "different primary function entities must not collapse")) {
        return 1;
    }

    Program different_class_entity;
    add_class(different_class_entity, "Function owner", ClassEntity::ID{8});
    const Type::ID other_class_shape = make_nested_box(different_class_entity, true, core::BuiltinType::i32, {}, ClassEntity::ID{9});
    add_function_entity(different_class_entity, FunctionEntity::ID{5});
    const std::array other_class_arguments{other_class_shape};
    const auto different_class_key = canonical_function_instance_key(different_class_entity, FunctionEntity::ID{5}, ClassEntity::ID{8}, {},
                                                                     other_class_arguments, LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    if (!require(first_key && different_class_key && *first_key != *different_class_key, "different nested class entities must not collapse")) {
        return 1;
    }

    Type unresolved;
    unresolved.kind = TypeKind::unresolved;
    const Type::ID unresolved_id = first.intern_type(std::move(unresolved));
    const std::array unresolved_arguments{unresolved_id};
    const auto unresolved_key = canonical_function_instance_key(first, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, unresolved_arguments,
                                                                LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    if (!require(!unresolved_key, "unresolved types must not receive a canonical specialization key")) {
        return 1;
    }

    Type cycle;
    cycle.kind = TypeKind::tagged_result;
    const Type::ID cycle_id = first.intern_type(std::move(cycle));
    first.types.at(cycle_id.index()).result_alternatives.push_back(cycle_id);
    if (!require(!canonical_type_key(first, cycle_id), "recursive semantic type graphs must not receive a canonical type key")) {
        return 1;
    }

    Class missing_entity;
    missing_entity.id = Class::ID{static_cast<u32>(first.classes.size() + 1)};
    missing_entity.name = "Missing identity";
    first.classes.push_back(std::move(missing_entity));
    Type missing_entity_type;
    missing_entity_type.kind = TypeKind::class_type;
    missing_entity_type.class_type = first.classes.back().id;
    const Type::ID missing_entity_id = first.intern_type(std::move(missing_entity_type));
    const std::array missing_entity_arguments{missing_entity_id};
    const auto missing_entity_key = canonical_function_instance_key(first, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, missing_entity_arguments,
                                                                    LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    if (!require(!missing_entity_key, "classes without a canonical entity must not receive a specialization key")) {
        return 1;
    }

    Type parameter;
    parameter.kind = TypeKind::template_parameter;
    parameter.template_parameter = TemplateParameterId{2};
    const Type::ID parameter_id = first.intern_type(std::move(parameter));
    const std::array parameter_arguments{parameter_id};
    const auto parameter_key = canonical_function_instance_key(first, FunctionEntity::ID{5}, ClassEntity::ID{8}, {}, parameter_arguments,
                                                               LookupPoint{identifier<frontend::SourceFile>{3}, 41});
    return require(!parameter_key, "dependent binder types must not receive a concrete specialization key") ? 0 : 1;
}
