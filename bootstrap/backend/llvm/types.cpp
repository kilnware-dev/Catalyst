#include "types.hpp"

#include "core/integer_type.hpp"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Type.h>

namespace backend {

    llvm::Type* lower_type(const intermediate::TypeSyntax& type, llvm::LLVMContext& context,
                           const std::unordered_map<std::string, llvm::StructType*>& class_types) {
        if (type.intrinsic_type) {
            const intermediate::IntrinsicTypeDescriptor* intrinsic =
                intermediate::find_intrinsic_type(*type.intrinsic_type);
            if (!intrinsic || !intermediate::valid_intrinsic_type_application(
                    *intrinsic, type.type_arguments.size(),
                    type.is_const && type.pointer_depth == 0, type.is_mutable_qualified,
                    type.pointer_depth, !type.array_extents.empty(), type.is_slice)) return nullptr;
            if (intrinsic->lowering != intermediate::IntrinsicTypeLowering::sequence_descriptor ||
                type.type_arguments.empty()) return nullptr;
            const auto usize_type = core::find_integer_type("usize");
            if (!usize_type) return nullptr;
            const intermediate::TypeSyntax& element = type.type_arguments.front();
            std::string list_name = "__cinnabar.intrinsic." + std::string(intrinsic->name) + "." +
                element.name + ".p" +
                std::to_string(element.pointer_depth) + (element.is_const ? ".c" : ".m") +
                (element.is_mutable_qualified ? ".mut" : ".const");
            for (const usize extent : element.array_extents) {
                list_name += ".a" + std::to_string(extent);
            }
            auto* list_type = llvm::StructType::getTypeByName(context, list_name);
            if (!list_type) {
                list_type = llvm::StructType::create(context, list_name);
                list_type->setBody({
                    llvm::PointerType::get(context, 0),
                    llvm::IntegerType::get(context, usize_type->bit_width)});
            }
            return list_type;
        }

        llvm::Type* base = nullptr;
        if (type.name == "void") {
            base = llvm::Type::getVoidTy(context);
        } else if (type.name == "char") {
            base = llvm::Type::getInt8Ty(context);
        } else if (type.name == "wchar") {
            base = llvm::Type::getInt16Ty(context);
        } else if (type.name == "wwchar") {
            base = llvm::Type::getInt32Ty(context);
        } else if (type.name == "bool") {
            base = llvm::Type::getInt1Ty(context);
        } else if (type.name == "f32") {
            base = llvm::Type::getFloatTy(context);
        } else if (type.name == "f64") {
            base = llvm::Type::getDoubleTy(context);
        } else if (const auto integer = core::find_integer_type(type.name)) {
            base = llvm::IntegerType::get(context, integer->bit_width);
        } else if (const auto class_type = class_types.find(type.name); class_type != class_types.end()) {
            base = class_type->second;
        } else {
            return nullptr;
        }

        if (type.pointer_depth > 0 && base->isVoidTy()) {
            base = llvm::Type::getInt8Ty(context);
        }

        for (usize depth = 0; depth < type.pointer_depth; ++depth) {
            base = llvm::PointerType::get(context, 0);
        }

        for (auto extent = type.array_extents.rbegin(); extent != type.array_extents.rend(); ++extent) {
            base = llvm::ArrayType::get(base, *extent);
        }

        if (type.is_slice) {
            const auto usize_type = core::find_integer_type("usize");
            if (!usize_type) return nullptr;
            std::string slice_name = "__cinnabar.slice." + type.name + ".p" +
                std::to_string(type.pointer_depth) + (type.is_const ? ".c" : ".m") +
                (type.is_mutable_qualified ? ".mut" : ".const");
            for (const usize extent : type.array_extents) {
                slice_name += ".a" + std::to_string(extent);
            }
            auto* slice_type = llvm::StructType::getTypeByName(context, slice_name);
            if (!slice_type) {
                slice_type = llvm::StructType::create(context, slice_name);
                slice_type->setBody({
                    llvm::PointerType::get(context, 0),
                    llvm::IntegerType::get(context, usize_type->bit_width)});
            }
            base = slice_type;
        }

        return base;
    }

} // namespace backend
