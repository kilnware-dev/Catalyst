#include "llvm_lowering.hpp"

#include "core/integer_type.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/raw_ostream.h>

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace backend {
    namespace {
        core::Error unsupported(std::string message) {
            return core::Error(core::ErrorCode::UnsupportedFeature, core::SourceSpan(), std::move(message));
        }

        bool is_logical_operator(frontend::Token::Kind operation) {
            using Kind = frontend::Token::Kind;
            return operation == Kind::punc_ampersandampersand || operation == Kind::punc_pipepipe;
        }

        bool is_comparison_operator(frontend::Token::Kind operation) {
            using Kind = frontend::Token::Kind;
            switch (operation) {
            case Kind::punc_equalequal:
            case Kind::punc_exclamationequal:
            case Kind::punc_lchevron:
            case Kind::punc_rchevron:
            case Kind::punc_lchevron_equal:
            case Kind::punc_rchevron_equal:
                return true;
            default:
                return false;
            }
        }

        struct LocalValue {
            llvm::AllocaInst* slot;
            intermediate::TypeSyntax type;
        };

        llvm::Type* lower_type(const intermediate::TypeSyntax& type, llvm::LLVMContext& context) {
            llvm::Type* base = nullptr;
            if (type.name == "void") {
                base = llvm::Type::getVoidTy(context);
            } else if (type.name == "char") {
                base = llvm::Type::getInt8Ty(context);
            } else if (type.name == "bool") {
                base = llvm::Type::getInt1Ty(context);
            } else if (const auto integer = core::find_integer_type(type.name)) {
                base = llvm::IntegerType::get(context, integer->bit_width);
            } else {
                return nullptr;
            }

            if (type.pointer_depth > 0 && base->isVoidTy()) {
                base = llvm::Type::getInt8Ty(context);
            }

            for (usize depth = 0; depth < type.pointer_depth; ++depth) {
                base = llvm::PointerType::getUnqual(base);
            }

            return base;
        }

        std::string decode_string(std::string_view spelling) {
            const usize quote = spelling.find('"');
            if (quote == std::string_view::npos || spelling.size() <= quote + 1) return {};
            const usize end = spelling.back() == '"' ? spelling.size() - 1 : spelling.size();
            std::string value;
            for (usize index = quote + 1; index < end; ++index) {
                char character = spelling[index];
                if (character == '\\' && index + 1 < end) {
                    character = spelling[++index];
                    switch (character) {
                    case 'n': character = '\n'; break;
                    case 'r': character = '\r'; break;
                    case 't': character = '\t'; break;
                    case '0': character = '\0'; break;
                    default: break;
                    }
                }
                value.push_back(character);
            }
            return value;
        }

        llvm::Value* lower_string(std::string_view spelling, llvm::Module& module) {
        auto& context = module.getContext();
        llvm::Constant* data = llvm::ConstantDataArray::getString(context, decode_string(spelling), true);
        auto* global = new llvm::GlobalVariable(module, data->getType(), true,
            llvm::GlobalValue::PrivateLinkage, data, ".str");
        global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        global->setAlignment(llvm::Align(1));
        llvm::Constant* zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0);
        llvm::Constant* indices[] = {zero, zero};
        return llvm::ConstantExpr::getInBoundsGetElementPtr(data->getType(), global, indices);
    }
    } // namespace

    core::Result<void> lower_to_llvm(const CinnabarAST& ast, const frontend::TokenBuffer& tokens, llvm::Module& module) {
        auto& context = module.getContext();
        const auto& interner = tokens.string_interner();
        llvm::IRBuilder<> builder(context);

        for (const auto& declaration : ast.pool<intermediate::FunctionDecl>()) {
            const std::string name(interner.find(declaration.name));
            llvm::Type* result_type = lower_type(declaration.return_type, context);
            if (!result_type) {
                return std::unexpected(unsupported("Unsupported return type in " + name));
            }

            std::vector<llvm::Type*> parameter_types;
            for (const auto& parameter : declaration.parameters) {
                llvm::Type* parameter_type = lower_type(parameter.type, context);
                if (!parameter_type || parameter_type->isVoidTy()) {
                    return std::unexpected(unsupported("Unsupported parameter type in " + name));
                }

                parameter_types.push_back(parameter_type);
            }

            auto* signature = llvm::FunctionType::get(result_type, parameter_types, declaration.is_variadic);
            llvm::Function* target = module.getFunction(name);
            if (target && target->getFunctionType() != signature) {
                return std::unexpected(unsupported("Conflicting declarations for function: " + name));
            }

            if (!target) {
                llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, name, module);
            }
        }

        for (const auto& function : ast.pool<intermediate::FunctionDecl>()) {
            if (!function.is_definition) continue;
            const std::string function_name(interner.find(function.name));
            llvm::Function* llvm_function = module.getFunction(function_name);
            if (!llvm_function || !llvm_function->empty()) {
                return std::unexpected(unsupported("Duplicate function definition: " + function_name));
            }
            llvm::Type* return_type = llvm_function->getReturnType();
            auto* entry = llvm::BasicBlock::Create(context, "entry", llvm_function);
            builder.SetInsertPoint(entry);
            std::unordered_map<std::string, LocalValue> locals;
            auto argument = llvm_function->arg_begin();
            for (const auto& parameter : function.parameters) {
                const std::string name(interner.find(parameter.name));
                argument->setName(name);
                auto* slot = builder.CreateAlloca(lower_type(parameter.type, context), nullptr, name);
                builder.CreateStore(&*argument, slot);
                locals.emplace(name, LocalValue{slot, parameter.type});
                ++argument;
            }

            usize temporary_index = 0;
            bool has_return = false;
            std::function<core::Result<llvm::Value*>(intermediate::Expr::ID, llvm::Type*)> emit;
            emit = [&](intermediate::Expr::ID id, llvm::Type* expected) -> core::Result<llvm::Value*> {
                if (ast.is<intermediate::IntegerExpr>(id)) {
                    llvm::Type* type = expected && expected->isIntegerTy() ? expected : llvm::Type::getInt32Ty(context);
                    return llvm::ConstantInt::get(type, ast.get<intermediate::IntegerExpr>(id).value);
                }
                if (ast.is<intermediate::StringExpr>(id)) {
                    llvm::Value* value = lower_string(interner.find(ast.get<intermediate::StringExpr>(id).value), module);
                    if (expected && value->getType() != expected) {
                        return std::unexpected(unsupported("String literal does not match the expected pointer type"));
                    }
                    return value;
                }
                if (ast.is<intermediate::NameExpr>(id)) {
                    const std::string name(interner.find(ast.get<intermediate::NameExpr>(id).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) return std::unexpected(unsupported("Unknown local variable: " + name));
                    llvm::Type* type = lower_type(local->second.type, context);
                    if (expected && expected != type) return std::unexpected(unsupported("Local type mismatch: " + name));
                    return builder.CreateLoad(type, local->second.slot, "load." + std::to_string(temporary_index++));
                }
                if (ast.is<intermediate::UnaryExpr>(id)) {
                    const auto& expression = ast.get<intermediate::UnaryExpr>(id);
                    auto operand = emit(expression.operand, nullptr);
                    if (!operand) return std::unexpected(operand.error());
                    llvm::Value* result = nullptr;
                    using Kind = frontend::Token::Kind;
                    switch (expression.operation) {
                    case Kind::punc_plus: result = *operand; break;
                    case Kind::punc_minus: result = builder.CreateNeg(*operand, "neg"); break;
                    case Kind::punc_tilde: result = builder.CreateNot(*operand, "not"); break;
                    case Kind::punc_exclamation: {
                        auto* zero = llvm::ConstantInt::get((*operand)->getType(), 0);
                        result = builder.CreateICmpEQ(*operand, zero, "logical.not");
                        break;
                    }
                    default: return std::unexpected(unsupported("Unsupported unary operator"));
                    }
                    if (expected && result->getType() != expected) {
                        if (result->getType()->isIntegerTy() && expected->isIntegerTy()) {
                            result = builder.CreateIntCast(result, expected, true, "int.cast");
                        } else return std::unexpected(unsupported("Unary expression type mismatch"));
                    }
                    return result;
                }
                if (ast.is<intermediate::AssignmentExpr>(id)) {
                    const auto& assignment = ast.get<intermediate::AssignmentExpr>(id);
                    if (!ast.is<intermediate::NameExpr>(assignment.target)) {
                        return std::unexpected(unsupported("Assignment target must be a local variable"));
                    }
                    const std::string name(interner.find(
                        ast.get<intermediate::NameExpr>(assignment.target).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) return std::unexpected(unsupported("Unknown local variable: " + name));
                    llvm::Type* type = lower_type(local->second.type, context);
                    auto value = emit(assignment.value, type);
                    if (!value) return std::unexpected(value.error());
                    llvm::Value* stored_value = *value;
                    if (assignment.operation != frontend::Token::Kind::punc_equal) {
                        auto* current = builder.CreateLoad(type, local->second.slot, "assign.current");
                        using Kind = frontend::Token::Kind;
                        switch (assignment.operation) {
                        case Kind::punc_plusequal:
                            stored_value = builder.CreateAdd(current, *value, "add.assign");
                            break;
                        case Kind::punc_minusequal:
                            stored_value = builder.CreateSub(current, *value, "sub.assign");
                            break;
                        case Kind::punc_starequal:
                            stored_value = builder.CreateMul(current, *value, "mul.assign");
                            break;
                        case Kind::punc_slashequal:
                            stored_value = builder.CreateSDiv(current, *value, "div.assign");
                            break;
                        case Kind::punc_percentequal:
                            stored_value = builder.CreateSRem(current, *value, "rem.assign");
                            break;
                        case Kind::punc_ampersandequal:
                            stored_value = builder.CreateAnd(current, *value, "and.assign");
                            break;
                        case Kind::punc_pipeequal:
                            stored_value = builder.CreateOr(current, *value, "or.assign");
                            break;
                        case Kind::punc_caretequal:
                            stored_value = builder.CreateXor(current, *value, "xor.assign");
                            break;
                        case Kind::punc_lchevron_lchevron_equal:
                            stored_value = builder.CreateShl(current, *value, "shl.assign");
                            break;
                        case Kind::punc_rchevron_rchevron_equal:
                            stored_value = builder.CreateAShr(current, *value, "shr.assign");
                            break;
                        default:
                            return std::unexpected(unsupported("Unsupported compound assignment"));
                        }
                    }
                    builder.CreateStore(stored_value, local->second.slot);
                    if (expected && stored_value->getType() != expected) {
                        return std::unexpected(unsupported("Assignment result type mismatch"));
                    }
                    return stored_value;
                }
                if (ast.is<intermediate::BinaryExpr>(id)) {
                    const auto& expression = ast.get<intermediate::BinaryExpr>(id);
                    const auto operation = expression.operation;
                    const bool logical = is_logical_operator(operation);
                    const bool comparison = is_comparison_operator(operation);
                    auto left = emit(expression.left, comparison || logical ? nullptr : expected);
                    if (!left) return std::unexpected(left.error());
                    if (!(*left)->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("Binary operators require integer operands"));
                    }
                    auto right = emit(expression.right, (*left)->getType());
                    if (!right) return std::unexpected(right.error());
                    if ((*left)->getType() != (*right)->getType()) {
                        return std::unexpected(unsupported("Binary operands must have the same type"));
                    }

                    llvm::Value* result = nullptr;
                    using Kind = frontend::Token::Kind;
                    switch (operation) {
                    case Kind::punc_plus:
                        result = builder.CreateAdd(*left, *right, "add");
                        break;
                    case Kind::punc_minus:
                        result = builder.CreateSub(*left, *right, "sub");
                        break;
                    case Kind::punc_star:
                        result = builder.CreateMul(*left, *right, "mul");
                        break;
                    case Kind::punc_slash:
                        result = builder.CreateSDiv(*left, *right, "div");
                        break;
                    case Kind::punc_percent:
                        result = builder.CreateSRem(*left, *right, "rem");
                        break;
                    case Kind::punc_ampersand:
                        result = builder.CreateAnd(*left, *right, "and");
                        break;
                    case Kind::punc_pipe:
                        result = builder.CreateOr(*left, *right, "or");
                        break;
                    case Kind::punc_caret:
                        result = builder.CreateXor(*left, *right, "xor");
                        break;
                    case Kind::punc_lchevron_lchevron:
                        result = builder.CreateShl(*left, *right, "shl");
                        break;
                    case Kind::punc_rchevron_rchevron:
                        result = builder.CreateAShr(*left, *right, "shr");
                        break;
                    case Kind::punc_equalequal:
                        result = builder.CreateICmpEQ(*left, *right, "eq");
                        break;
                    case Kind::punc_exclamationequal:
                        result = builder.CreateICmpNE(*left, *right, "ne");
                        break;
                    case Kind::punc_lchevron:
                        result = builder.CreateICmpSLT(*left, *right, "lt");
                        break;
                    case Kind::punc_rchevron:
                        result = builder.CreateICmpSGT(*left, *right, "gt");
                        break;
                    case Kind::punc_lchevron_equal:
                        result = builder.CreateICmpSLE(*left, *right, "le");
                        break;
                    case Kind::punc_rchevron_equal:
                        result = builder.CreateICmpSGE(*left, *right, "ge");
                        break;
                    case Kind::punc_ampersandampersand: {
                        auto* zero = llvm::ConstantInt::get((*left)->getType(), 0);
                        auto* lhs = builder.CreateICmpNE(*left, zero, "truthy.lhs");
                        auto* rhs = builder.CreateICmpNE(*right, zero, "truthy.rhs");
                        result = builder.CreateAnd(lhs, rhs, "logical.and");
                        break;
                    }
                    case Kind::punc_pipepipe: {
                        auto* zero = llvm::ConstantInt::get((*left)->getType(), 0);
                        auto* lhs = builder.CreateICmpNE(*left, zero, "truthy.lhs");
                        auto* rhs = builder.CreateICmpNE(*right, zero, "truthy.rhs");
                        result = builder.CreateOr(lhs, rhs, "logical.or");
                        break;
                    }
                    default:
                        return std::unexpected(unsupported("Unsupported binary operator"));
                    }
                    if (expected && result->getType() != expected) {
                        return std::unexpected(unsupported("Binary expression type does not match its context"));
                    }
                    return result;
                }
                if (ast.is<intermediate::CallExpr>(id)) {
                    const auto& call = ast.get<intermediate::CallExpr>(id);
                    const std::string name(interner.find(call.callee));
                    llvm::Function* target = module.getFunction(name);
                    if (!target) return std::unexpected(unsupported("Unknown function: " + name));
                    const auto* signature = target->getFunctionType();
                    if (call.arguments.size() < signature->getNumParams() ||
                        (!signature->isVarArg() && call.arguments.size() != signature->getNumParams())) {
                        return std::unexpected(unsupported("Wrong number of arguments for function: " + name));
                    }
                    std::vector<llvm::Value*> arguments;
                    for (usize index = 0; index < call.arguments.size(); ++index) {
                        llvm::Type* parameter_type = index < signature->getNumParams()
                            ? signature->getParamType(static_cast<unsigned>(index)) : nullptr;
                        auto value = emit(call.arguments[index], parameter_type);
                        if (!value) return std::unexpected(value.error());
                        arguments.push_back(*value);
                    }
                    const std::string call_name = target->getReturnType()->isVoidTy() ? "" : "call." + name;
                    auto* result = builder.CreateCall(target, arguments, call_name);
                    if (expected && result->getType() != expected) {
                        return std::unexpected(unsupported("Function call result type mismatch: " + name));
                    }
                    return result;
                }
                return std::unexpected(unsupported("Unsupported expression"));
            };

            for (intermediate::Expr::ID id : function.body) {
                if (has_return) return std::unexpected(unsupported("A statement cannot follow return"));
                if (ast.is<intermediate::VariableDecl>(id)) {
                    const auto& declaration = ast.get<intermediate::VariableDecl>(id);
                    const std::string name(interner.find(declaration.name));
                    llvm::Type* type = lower_type(declaration.type, context);
                    if (!type || type->isVoidTy()) return std::unexpected(unsupported("Unsupported local type: " + declaration.type.name));
                    if (locals.contains(name)) return std::unexpected(unsupported("Duplicate local variable: " + name));
                    auto initial = emit(declaration.initializer, type);
                    if (!initial) return std::unexpected(initial.error());
                    auto* slot = builder.CreateAlloca(type, nullptr, name);
                    builder.CreateStore(*initial, slot);
                    locals.emplace(name, LocalValue{slot, declaration.type});
                    continue;
                }
                if (ast.is<intermediate::CallExpr>(id)) {
                    auto result = emit(id, nullptr);
                    if (!result) return std::unexpected(result.error());
                    continue;
                }
                if (!ast.is<intermediate::ReturnStmt>(id)) {
                    return std::unexpected(unsupported("Unsupported statement"));
                }
                auto value = emit(ast.get<intermediate::ReturnStmt>(id).value, return_type);
                if (!value) return std::unexpected(value.error());
                builder.CreateRet(*value);
                has_return = true;
            }
            if (!has_return) {
                if (return_type->isVoidTy()) builder.CreateRetVoid();
                else return std::unexpected(unsupported("Every non-void function must return a value"));
            }
        }

        if (llvm::verifyModule(module, &llvm::errs())) {
            return std::unexpected(unsupported("LLVM rejected the generated module"));
        }
        return core::Result<void>();
    }

} // namespace backend
