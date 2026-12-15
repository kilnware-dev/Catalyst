#pragma once

#include "core/diagnostic.hpp"
#include "intermediate/program.hpp"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/DerivedTypes.h>

#include <string>
#include <string_view>
#include <unordered_map>

namespace backend {

class llvm_lowerer {
public:
    llvm_lowerer(const intermediate::Program& program, llvm::Module& module, llvm::LLVMContext& context,
                 const IdentifierTable& identifiers);

    core::Result<void> lower();

private:
    const intermediate::Program& program;
    llvm::Module& module;
    llvm::LLVMContext& context;
    const IdentifierTable& identifiers;
    std::unordered_map<intermediate::Function::ID, llvm::Function*, intermediate::Function::ID::Hash> functions;
    std::unordered_map<intermediate::Class::ID, llvm::StructType*, intermediate::Class::ID::Hash> classes;
    std::unordered_map<intermediate::Function::BasicBlock::ID, llvm::BasicBlock*, intermediate::Function::BasicBlock::ID::Hash> blocks;
    std::unordered_map<intermediate::Value::ID, llvm::Value*, intermediate::Value::ID::Hash> values;

    llvm::Type* lower_type(const intermediate::Type& type) const;
    frontend::Token::Kind builtin_kind(const intermediate::Type& type) const noexcept;
    std::string decode_string_literal(std::string_view spelling) const;
    bool is_signed_integer(frontend::Token::Kind type) const noexcept;
    bool is_floating(frontend::Token::Kind type) const noexcept;
    std::string function_name(const intermediate::Function& function) const;
    core::Result<void> declare_classes();
    core::Result<void> lower_classes();
    core::Result<void> declare_functions();
    core::Result<void> lower_function(const intermediate::Function& function);
    core::Result<llvm::Value*> lower_instruction(const intermediate::Function::Instruction& instruction,
                                                 llvm::IRBuilder<>& builder);
};

core::Result<void> lower_to_llvm(const intermediate::Program& program, llvm::Module& module,
                                 llvm::LLVMContext& context, const IdentifierTable& identifiers);

} // namespace backend
