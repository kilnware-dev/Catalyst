#include "string_literals.hpp"

#include <llvm/ADT/ArrayRef.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/Support/Alignment.h>

namespace backend {

    llvm::Value* lower_string(std::span<const std::uint8_t> bytes, llvm::Module& module) {
        if (bytes.empty() || bytes.back() != 0) {
            return nullptr;
        }
        auto& context = module.getContext();
        const llvm::ArrayRef<std::uint8_t> contents(bytes.data(), bytes.size());
        llvm::Constant* data = llvm::ConstantDataArray::get(context, contents);
        auto* global = new llvm::GlobalVariable(module, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data, ".str");
        global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        global->setAlignment(llvm::Align(1));
        llvm::Constant* indices[] = {llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0),
                                     llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0)};
        return llvm::ConstantExpr::getInBoundsGetElementPtr(data->getType(), global, indices);
    }

} // namespace backend
