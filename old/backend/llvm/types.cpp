#include "types.hpp"

#include "core/integer_type.hpp"
#include "intermediate/ir/program.hpp"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Type.h>

#include <limits>
#include <vector>

namespace backend {

    namespace {

        using core::BuiltinType;

        llvm::Type* lower_builtin_type(BuiltinType type, llvm::LLVMContext& context) {
            switch (type) {
            case BuiltinType::void_type:
                return llvm::Type::getVoidTy(context);
            case BuiltinType::bool_type:
                return llvm::Type::getInt1Ty(context);
            case BuiltinType::char_type:
                return llvm::Type::getInt8Ty(context);
            case BuiltinType::wchar_type:
                return llvm::Type::getInt16Ty(context);
            case BuiltinType::wwchar_type:
                return llvm::Type::getInt32Ty(context);
            case BuiltinType::f32:
                return llvm::Type::getFloatTy(context);
            case BuiltinType::f64:
                return llvm::Type::getDoubleTy(context);
            default:
                if (const auto integer = core::find_integer_type(type)) {
                    return llvm::IntegerType::get(context, integer->bit_width);
                }
                return nullptr;
            }
        }

        template <typename Type>
        llvm::StructType* lower_sequence_type(std::string name, std::string_view element_name, const Type& element, llvm::LLVMContext& context) {
            name += element_name;
            name += ".p" + std::to_string(element.pointer_depth);
            name += element.qualifiers.object_is_const() ? ".c" : ".m";
            name += element.qualifiers.has_mutable_access() ? ".mut" : ".const";
            for (const usize extent : element.array_extents) {
                name += ".a" + std::to_string(extent);
            }
            auto* sequence = llvm::StructType::getTypeByName(context, name);
            if (!sequence) {
                sequence = llvm::StructType::create(context, name);
                const auto usize_type = core::find_integer_type(BuiltinType::usize);
                sequence->setBody({llvm::PointerType::get(context, 0), llvm::IntegerType::get(context, usize_type->bit_width)});
            }
            return sequence;
        }

        template <typename Type>
        const intermediate::IntrinsicTypeDescriptor* sequence_intrinsic(const Type& type) {
            const auto* intrinsic = type.intrinsic_type ? intermediate::find_intrinsic_type(*type.intrinsic_type) : nullptr;
            if (!intrinsic ||
                !intermediate::valid_intrinsic_type_application(*intrinsic, type.type_arguments.size(), type.qualifiers, type.pointer_depth,
                                                                type.array_extents) ||
                intrinsic->lowering != intermediate::IntrinsicTypeLowering::sequence_descriptor || type.type_arguments.empty()) {
                return nullptr;
            }
            return intrinsic;
        }

        template <typename Type>
        llvm::Type* lower_declarator(llvm::Type* base, std::string_view name, const Type& type, llvm::LLVMContext& context) {
            if (!base) {
                return nullptr;
            }

            if (type.pointer_depth != 0 || type.reference_kind != intermediate::ReferenceKind::none) {
                base = llvm::PointerType::get(context, 0);
            }
            for (auto extent = type.array_extents.rbegin(); extent != type.array_extents.rend(); ++extent) {
                base = llvm::ArrayType::get(base, *extent);
            }
            if (type.qualifiers.is_slice()) {
                return lower_sequence_type("__cinnabar.slice.", name, type, context);
            }
            return base;
        }

        const intermediate::ir::Class* find_class(const intermediate::ir::Type& type, const intermediate::ir::Program& program) {
            return type.class_type ? program.find_class(*type.class_type) : nullptr;
        }

    } // namespace

    llvm::Type* lower_type(const intermediate::ir::Type& type, const intermediate::ir::Program& program, llvm::LLVMContext& context,
                           std::span<llvm::StructType* const> class_layouts) {
        using intermediate::ir::TypeKind;
        switch (type.kind) {
        case TypeKind::null_pointer:
            if (type.pointer_depth != 0 || type.reference_kind != intermediate::ReferenceKind::none || !type.array_extents.empty() ||
                type.qualifiers != intermediate::TypeQualifiers{}) {
                return nullptr;
            }
            return llvm::PointerType::get(context, 0);
        case TypeKind::builtin:
            return lower_declarator(lower_builtin_type(type.builtin, context), core::builtin_type_name(type.builtin), type, context);
        case TypeKind::class_type: {
            const auto* declaration = find_class(type, program);
            if (!declaration || declaration->id.index() >= class_layouts.size()) {
                return nullptr;
            }
            return lower_declarator(class_layouts[declaration->id.index()], declaration->name, type, context);
        }
        case TypeKind::intrinsic: {
            const auto* intrinsic = sequence_intrinsic(type);
            if (!intrinsic) {
                return nullptr;
            }
            const auto* element = program.find_type(type.type_arguments.front());
            if (!element) {
                return nullptr;
            }

            std::string_view name;
            if (element->kind == TypeKind::builtin) {
                name = core::builtin_type_name(element->builtin);
            } else if (const auto* declaration = find_class(*element, program)) {
                name = declaration->name;
            } else {
                return nullptr;
            }
            return lower_sequence_type("__cinnabar.intrinsic." + std::string(intrinsic->name) + ".", name, *element, context);
        }
        case TypeKind::tagged_result: {
            if (type.result_alternatives.empty() || type.result_alternatives.size() > std::numeric_limits<u32>::max()) {
                return nullptr;
            }
            std::vector<llvm::Type*> fields;
            fields.reserve(type.result_alternatives.size() + 1);
            fields.push_back(llvm::IntegerType::get(context, 32));
            for (const intermediate::ir::Type::ID alternative_id : type.result_alternatives) {
                const auto* alternative = program.find_type(alternative_id);
                if (alternative == nullptr || alternative->array_extents.size() != 0 ||
                    alternative->reference_kind != intermediate::ReferenceKind::none || alternative->qualifiers.is_slice()) {
                    return nullptr;
                }
                const bool builtin_scalar = alternative->kind == TypeKind::builtin &&
                                            alternative->builtin != BuiltinType::void_type && alternative->pointer_depth == 0;
                const bool pointer_scalar = alternative->pointer_depth != 0;
                const bool object_alternative = alternative->kind == TypeKind::class_type && alternative->pointer_depth == 0;
                const bool void_alternative = alternative->kind == TypeKind::builtin &&
                                              alternative->builtin == BuiltinType::void_type && alternative->pointer_depth == 0;
                if (!builtin_scalar && !pointer_scalar && !object_alternative && !void_alternative) {
                    return nullptr;
                }
                llvm::Type* payload_type = void_alternative ? llvm::Type::getInt8Ty(context)
                                                            : lower_type(*alternative, program, context, class_layouts);
                if (payload_type == nullptr || payload_type->isVoidTy()) {
                    return nullptr;
                }
                fields.push_back(payload_type);
            }
            return llvm::StructType::get(context, fields, false);
        }
        case TypeKind::template_parameter:
        case TypeKind::unresolved:
            return nullptr;
        }
        return nullptr;
    }

} // namespace backend
