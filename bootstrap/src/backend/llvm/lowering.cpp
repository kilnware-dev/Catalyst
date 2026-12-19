#include "intermediate/native_symbol.hpp"
#include <set>
#include "backend/llvm/lowering.hpp"

#include <llvm/ADT/APInt.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/ConvertUTF.h>
#include <llvm/TargetParser/Triple.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Verifier.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace backend {

llvm_lowerer::llvm_lowerer(const intermediate::Program& program, llvm::Module& module, llvm::LLVMContext& context,
                           const IdentifierTable& identifiers)
    : program(program), module(module), context(context), identifiers(identifiers) {}

frontend::Token::Kind llvm_lowerer::builtin_kind(const intermediate::Type& type) const noexcept {
    const intermediate::ClassDefinition* definition = program.find(type.class_type);
    return definition == nullptr ? frontend::Token::Kind::none : definition->builtin_type;
}

llvm::Type* llvm_lowerer::lower_type(const intermediate::Type& type) const {
    if (const auto* definition = program.find(type.class_type); definition && definition->function_signature) {
        if (type.pointer_depth) return llvm::PointerType::get(context, 0);
        return nullptr; // function signatures are not object types
    }
    llvm::Type* lowered = nullptr;
    const frontend::Token::Kind builtin = builtin_kind(type);
    if (builtin == frontend::Token::Kind::none) {
        const auto definition = classes.find(type.class_type);
        lowered = definition == classes.end() ? nullptr : definition->second;
    } else {
        switch (builtin) {
    case frontend::Token::Kind::kw_void: lowered = llvm::Type::getVoidTy(context); break;
    case frontend::Token::Kind::kw_bool: lowered = llvm::Type::getInt1Ty(context); break;
    case frontend::Token::Kind::kw_i08:
    case frontend::Token::Kind::kw_u08:
    case frontend::Token::Kind::kw_char: lowered = llvm::Type::getInt8Ty(context); break;
    case frontend::Token::Kind::kw_i16:
    case frontend::Token::Kind::kw_u16:
    case frontend::Token::Kind::kw_wchar: lowered = llvm::Type::getInt16Ty(context); break;
    case frontend::Token::Kind::kw_i32:
    case frontend::Token::Kind::kw_u32:
    case frontend::Token::Kind::kw_wwchar: lowered = llvm::Type::getInt32Ty(context); break;
    case frontend::Token::Kind::kw_i64:
    case frontend::Token::Kind::kw_u64: lowered = llvm::Type::getInt64Ty(context); break;
    case frontend::Token::Kind::kw_i128:
    case frontend::Token::Kind::kw_u128: lowered = llvm::IntegerType::get(context, 128); break;
    case frontend::Token::Kind::kw_f32: lowered = llvm::Type::getFloatTy(context); break;
    case frontend::Token::Kind::kw_f64: lowered = llvm::Type::getDoubleTy(context); break;
    case frontend::Token::Kind::kw_ptrdiff:
    case frontend::Token::Kind::kw_usize:
        lowered = llvm::IntegerType::get(context, module.getDataLayout().getPointerSizeInBits());
        break;
    default: return nullptr;
        }
    }
    if (lowered == nullptr) {
        return nullptr;
    }
    for (u32 depth = 0; depth < type.pointer_depth; ++depth) {
        lowered = llvm::PointerType::get(context, 0);
    }
    return lowered;
}

bool llvm_lowerer::is_signed_integer(frontend::Token::Kind type) const noexcept {
    switch (type) {
    case frontend::Token::Kind::kw_i08:
    case frontend::Token::Kind::kw_i16:
    case frontend::Token::Kind::kw_i32:
    case frontend::Token::Kind::kw_i64:
    case frontend::Token::Kind::kw_i128:
    case frontend::Token::Kind::kw_ptrdiff:
        return true;
    default:
        return false;
    }
}

bool llvm_lowerer::is_floating(frontend::Token::Kind type) const noexcept {
    return type == frontend::Token::Kind::kw_f32 || type == frontend::Token::Kind::kw_f64;
}

std::string llvm_lowerer::decode_string_literal(std::string_view spelling) const {
    const usize opening_quote = spelling.find('"');
    if (opening_quote == std::string_view::npos || spelling.size() <= opening_quote + 1 || spelling.back() != '"') {
        return {};
    }

    std::string decoded;
    decoded.reserve(spelling.size() - opening_quote - 2);

    for (usize index = opening_quote + 1; index + 1 < spelling.size(); ++index) {
        const char character = spelling[index];
        if (character != '\\') {
            decoded.push_back(character);
            continue;
        }

        if (++index + 1 >= spelling.size()) {
            return {};
        }

        switch (spelling[index]) {
        case '\'': decoded.push_back('\''); break;
        case '"': decoded.push_back('"'); break;
        case '?': decoded.push_back('?'); break;
        case '\\': decoded.push_back('\\'); break;
        case 'a': decoded.push_back('\a'); break;
        case 'b': decoded.push_back('\b'); break;
        case 'f': decoded.push_back('\f'); break;
        case 'n': decoded.push_back('\n'); break;
        case 'r': decoded.push_back('\r'); break;
        case 't': decoded.push_back('\t'); break;
        case 'v': decoded.push_back('\v'); break;
        default: decoded.push_back(spelling[index]); break;
        }
    }

    return decoded;
}

core::Result<void> llvm_lowerer::declare_classes() {
    for (const intermediate::ClassDefinition& definition : program.classes) {
        if (definition.builtin_type != frontend::Token::Kind::none || definition.function_signature) {
            continue;
        }
        const std::string name = "cinnabar." + std::string{identifiers.find(definition.name)} + "." +
                                 std::to_string(definition.id.index());
        llvm::StructType* generated = llvm::StructType::create(context, name);
        classes.emplace(definition.id, generated);
    }

    return {};
}

core::Result<void> llvm_lowerer::lower_classes() {
    for (const intermediate::ClassDefinition& definition : program.classes) {
        if (definition.builtin_type != frontend::Token::Kind::none || definition.function_signature) {
            continue;
        }
        if (definition.incomplete) continue;
        if (definition.result_type) {
            std::vector<llvm::Type*> fields;
            fields.reserve(definition.result_alternatives.size() + 1);
            fields.push_back(llvm::Type::getInt32Ty(context));
            for (const intermediate::Type& alternative : definition.result_alternatives) {
                llvm::Type* type = lower_type(alternative);
                if (type == nullptr) {
                    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, definition.span,
                                                       "LLVM cannot represent this result alternative"});
                }
                fields.push_back(type->isVoidTy() ? llvm::Type::getInt8Ty(context) : type);
            }
            classes.at(definition.id)->setBody(fields, false);
            continue;
        }

        std::vector<llvm::Type*> fields;
        fields.reserve(definition.fields.size());
        for (const intermediate::ClassDefinition::Field& field : definition.fields) {
            llvm::Type* type = lower_type(field.type);
            if (type == nullptr || type->isVoidTy()) {
                return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, field.span,
                                                   "LLVM cannot represent this class field type"});
            }

            fields.push_back(type);
        }

        // Distinct empty objects must occupy distinct storage.
        if (fields.empty()) fields.push_back(llvm::Type::getInt8Ty(context));
        classes.at(definition.id)->setBody(fields, false);
    }

    return {};
}

static llvm::CallingConv::ID calling_convention(const llvm::Module& module, std::string_view abi) {
    if (abi == "\"system\"" && llvm::Triple(module.getTargetTriple()).isOSWindows()) {
        const llvm::Triple triple(module.getTargetTriple());
        if (triple.getArch() == llvm::Triple::x86) return llvm::CallingConv::X86_StdCall;
        if (triple.getArch() == llvm::Triple::x86_64) return llvm::CallingConv::Win64;
    }
    return llvm::CallingConv::C;
}

std::string llvm_lowerer::function_name(const intermediate::Function& function) const {
    const std::string source_name{identifiers.find(function.name)};
    if(!function.native_symbol.empty())return function.native_symbol;
    if (function.external || !function.function_abi.empty()) {
        const usize separator = source_name.rfind("::");
        return separator == std::string::npos ? source_name : source_name.substr(separator + 2);
    }
    if (source_name == "main" && program.library_name.empty()) {
        return source_name;
    }

    return intermediate::NativeMangler(program, identifiers).function(function) + "#" + std::to_string(function.id.index());
}

core::Result<void> llvm_lowerer::declare_functions() {
    std::set<std::string> definitions;
    for (const intermediate::Function& function : program.functions) {
        std::vector<llvm::Type*> parameters;
        parameters.reserve(function.parameters.size());
        for (const intermediate::Function::Parameter& parameter : function.parameters) {
            llvm::Type* type = lower_type(parameter.type);
            if (type == nullptr || type->isVoidTy()) {
                return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, parameter.span,
                                                   "LLVM cannot represent this function parameter type"});
            }

            parameters.push_back(type);
        }
        llvm::Type* result = lower_type(function.return_type);
        if (result == nullptr) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, function.span,
                                               "LLVM cannot represent this function result type"});
        }

        llvm::FunctionType* signature = llvm::FunctionType::get(result, parameters, false);
        auto linkage=(!program.library_name.empty()&&!function.external&&function.native_symbol.empty()&&function.function_abi.empty())
            ?llvm::GlobalValue::InternalLinkage:llvm::GlobalValue::ExternalLinkage;
        const auto symbol=function_name(function);
        if (!function.external && !definitions.insert(symbol).second)
            return std::unexpected(core::Error(core::ErrorCode::SemanticError,function.span,"duplicate native function definition: "+symbol));
        if(auto* existing=module.getFunction(symbol)) {
            if((function.external || function.native_extern)&&existing->isDeclaration()&&existing->getFunctionType()==signature&&existing->getCallingConv()==calling_convention(module,function.function_abi)) {
                if (!function.external) existing->setDLLStorageClass(llvm::GlobalValue::DefaultStorageClass);
                functions.emplace(function.id,existing);continue;
            }
            return std::unexpected(core::Error(core::ErrorCode::SemanticError,function.span,"duplicate native function symbol: "+symbol));
        }
        llvm::Function* generated = llvm::Function::Create(signature,linkage,symbol,module);
        if (generated == nullptr) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, function.span,
                                               "could not declare the LLVM function"});
        }

        generated->setCallingConv(calling_convention(module, function.function_abi));
#if defined(_WIN32)
        if(function.external&&function.dynamic_import)generated->setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
#endif
        functions.emplace(function.id, generated);
    }
    return {};
}

core::Result<llvm::Value*> llvm_lowerer::lower_instruction(const intermediate::Function::Instruction& instruction,
                                                           llvm::IRBuilder<>& builder) {
    if (instruction.kind == intermediate::Function::Instruction::Kind::SizeOf ||
        instruction.kind == intermediate::Function::Instruction::Kind::AlignOf) {
        auto* measured = lower_type(instruction.operand_type);
        auto* result = lower_type(instruction.type);
        if (!measured || !measured->isSized() || !result || !result->isIntegerTy())
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "cannot measure this object type"});
        const auto& layout = module.getDataLayout();
        const auto amount = instruction.kind == intermediate::Function::Instruction::Kind::SizeOf
            ? layout.getTypeAllocSize(measured).getFixedValue() : layout.getABITypeAlign(measured).value();
        return llvm::ConstantInt::get(result, amount);
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::Integer) {
        llvm::Type* type = lower_type(instruction.type);
        if (type == nullptr || !type->isIntegerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, instruction.span,
                                               "integer literals currently require an integer result type"});
        }

        const unsigned width = llvm::cast<llvm::IntegerType>(type)->getBitWidth();
        llvm::APInt value{width, llvm::StringRef{instruction.integer}, 10};
        return llvm::ConstantInt::get(context, value);
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::Boolean) {
        llvm::Type* type = lower_type(instruction.type);
        if (type == nullptr || !type->isIntegerTy(1)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "boolean literal requires the bool type"});
        }

        return llvm::ConstantInt::get(type, instruction.boolean ? 1 : 0);
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::NullPointer) {
        llvm::Type* type = lower_type(instruction.type);
        if (type == nullptr || !type->isPointerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "nullptr requires a pointer IR type"});
        }

        return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(type));
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::ZeroInitialize) {
        llvm::Type* type = lower_type(instruction.type);
        if (type == nullptr || type->isVoidTy() || type->isFunctionTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR zero initialization has an invalid value type"});
        }
        return llvm::Constant::getNullValue(type);
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::String) {
        const std::string value = decode_string_literal(instruction.string_literal);
        if (builtin_kind(instruction.type) == frontend::Token::Kind::kw_wchar) {
            llvm::SmallVector<llvm::UTF16, 32> utf16;
            if (!llvm::convertUTF8ToUTF16String(value, utf16))
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span, "invalid UTF-8 string literal"});
            utf16.push_back(0);
            auto* data = llvm::ConstantDataArray::get(context, llvm::ArrayRef<llvm::UTF16>(utf16));
            auto* global = new llvm::GlobalVariable(module, data->getType(), true,
                llvm::GlobalValue::PrivateLinkage, data, "wstring");
            global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
            return global;
        }
        return builder.CreateGlobalString(value, "string", 0, &module);
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Parameter) {
        llvm::Function* parent = builder.GetInsertBlock()->getParent();
        if (instruction.parameter_index >= parent->arg_size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR parameter index is outside the function signature"});
        }

        auto argument = parent->arg_begin();
        std::advance(argument, static_cast<std::ptrdiff_t>(instruction.parameter_index));
        return &*argument;
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Load) {
        if (instruction.arguments.size() != 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR load instruction requires one pointer operand"});
        }

        const auto address = values.find(instruction.arguments.front());
        llvm::Type* type = lower_type(instruction.type);
        if (address == values.end() || type == nullptr || !address->second->getType()->isPointerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR load instruction has an invalid pointer or result type"});
        }

        return builder.CreateLoad(type, address->second, "load");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Allocate) {
        llvm::Type* type = lower_type(instruction.operand_type);
        if (type == nullptr) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR allocation has an invalid element type"});
        }

        return builder.CreateAlloca(type, nullptr, "local");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::FieldAddress) {
        if (instruction.arguments.size() != 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR field address requires one object pointer"});
        }

        const auto object = values.find(instruction.arguments.front());
        llvm::Type* object_type = lower_type(instruction.operand_type);
        if (object == values.end() || object_type == nullptr || !object_type->isStructTy() ||
            !object->second->getType()->isPointerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR field address has an invalid object or class type"});
        }
        return builder.CreateStructGEP(object_type, object->second,
            static_cast<unsigned>(instruction.field_index), "field.address");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::PointerOffset) {
        if (instruction.arguments.size() != 2) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR pointer offset requires a pointer and an integer index"});
        }

        const auto pointer = values.find(instruction.arguments[0]);
        const auto index = values.find(instruction.arguments[1]);
        llvm::Type* element_type = lower_type(instruction.operand_type);
        if (pointer == values.end() || index == values.end() || element_type == nullptr ||
            !pointer->second->getType()->isPointerTy() || !index->second->getType()->isIntegerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR pointer offset has an invalid pointer, index, or element type"});
        }
        return builder.CreateGEP(element_type, pointer->second, index->second, "element.address");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::MakeResult) {
        const auto definition = program.find(instruction.type.class_type);
        llvm::Type* result_type = lower_type(instruction.type);
        if (definition == nullptr || !definition->result_type || result_type == nullptr ||
            instruction.result_alternative_index >= definition->result_alternatives.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR result construction has an invalid alternative"});
        }

        llvm::Value* result = llvm::UndefValue::get(result_type);
        llvm::Value* tag = llvm::ConstantInt::get(llvm::Type::getInt32Ty(context),
            instruction.result_alternative_index);
        result = builder.CreateInsertValue(result, tag, 0, "result.tag");
        if (!instruction.arguments.empty()) {
            if (instruction.arguments.size() != 1) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                                   "IR result construction requires at most one payload"});
            }

            const auto payload = values.find(instruction.arguments.front());
            if (payload == values.end()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                                   "IR result construction refers to an undefined payload"});
            }
            result = builder.CreateInsertValue(result, payload->second,
                instruction.result_alternative_index + 1, "result.payload");
        }
        return result;
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::ResultAlternativeCheck) {
        if (instruction.arguments.size() != 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR result alternative check requires one result value"});
        }

        const auto value = values.find(instruction.arguments.front());
        const auto definition = program.find(instruction.operand_type.class_type);
        if (value == values.end() || definition == nullptr || !definition->result_type ||
            !value->second->getType()->isStructTy() ||
            instruction.result_alternative_index >= definition->result_alternatives.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR result alternative check has invalid operands"});
        }

        llvm::Value* tag = builder.CreateExtractValue(value->second, 0, "result.tag");
        llvm::Value* expected = llvm::ConstantInt::get(tag->getType(), instruction.result_alternative_index);
        return builder.CreateICmpEQ(tag, expected, "result.matches");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::ResultPayload) {
        if (instruction.arguments.size() != 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR result payload extraction requires one result value"});
        }

        const auto value = values.find(instruction.arguments.front());
        const auto definition = program.find(instruction.operand_type.class_type);
        if (value == values.end() || definition == nullptr || !definition->result_type ||
            instruction.result_alternative_index >= definition->result_alternatives.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR result payload extraction has invalid operands"});
        }

        return builder.CreateExtractValue(value->second,
            static_cast<unsigned>(instruction.result_alternative_index + 1), "result.payload");
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Store) {
        if (instruction.arguments.size() != 2) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR store instruction requires an address and a value"});
        }

        const auto address = values.find(instruction.arguments[0]);
        const auto value = values.find(instruction.arguments[1]);
        if (address == values.end() || value == values.end() || !address->second->getType()->isPointerTy()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR store instruction has an invalid address or value"});
        }

        builder.CreateStore(value->second, address->second);
        return static_cast<llvm::Value*>(nullptr);
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Binary) {
        if (instruction.arguments.size() != 2) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR binary instruction requires two operands"});
        }

        const auto left = values.find(instruction.arguments[0]);
        const auto right = values.find(instruction.arguments[1]);
        if (left == values.end() || right == values.end()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR binary instruction refers to an undefined operand"});
        }

        const bool floating = is_floating(builtin_kind(instruction.operand_type));
        const bool signed_integer = is_signed_integer(builtin_kind(instruction.operand_type));
        const auto operation = instruction.operation;
        if (operation == frontend::Token::Kind::punc_plus) {
            return floating ? builder.CreateFAdd(left->second, right->second, "add") : builder.CreateAdd(left->second, right->second, "add");
        }

        if (operation == frontend::Token::Kind::punc_minus) {
            return floating ? builder.CreateFSub(left->second, right->second, "sub") : builder.CreateSub(left->second, right->second, "sub");
        }

        if (operation == frontend::Token::Kind::punc_star) {
            return floating ? builder.CreateFMul(left->second, right->second, "mul") : builder.CreateMul(left->second, right->second, "mul");
        }

        if (operation == frontend::Token::Kind::punc_slash) {
            if (floating) {
                return builder.CreateFDiv(left->second, right->second, "div");
            }

            return signed_integer ? builder.CreateSDiv(left->second, right->second, "div")
                                  : builder.CreateUDiv(left->second, right->second, "div");
        }

        if (operation == frontend::Token::Kind::punc_percent) {
            return signed_integer ? builder.CreateSRem(left->second, right->second, "rem")
                                  : builder.CreateURem(left->second, right->second, "rem");
        }

        if (operation == frontend::Token::Kind::punc_ampersand) {
            return builder.CreateAnd(left->second, right->second, "and");
        }

        if (operation == frontend::Token::Kind::punc_pipe) {
            return builder.CreateOr(left->second, right->second, "or");
        }

        if (operation == frontend::Token::Kind::punc_caret) {
            return builder.CreateXor(left->second, right->second, "xor");
        }

        if (operation == frontend::Token::Kind::punc_lchevron_lchevron) {
            return builder.CreateShl(left->second, right->second, "shl");
        }

        if (operation == frontend::Token::Kind::punc_rchevron_rchevron) {
            return signed_integer ? builder.CreateAShr(left->second, right->second, "shr")
                                  : builder.CreateLShr(left->second, right->second, "shr");
        }

        if (operation == frontend::Token::Kind::punc_ampersandampersand) {
            return builder.CreateAnd(left->second, right->second, "and");
        }

        if (operation == frontend::Token::Kind::punc_pipepipe) {
            return builder.CreateOr(left->second, right->second, "or");
        }

        if (floating) {
            if (operation == frontend::Token::Kind::punc_equalequal) {
                return builder.CreateFCmpOEQ(left->second, right->second, "eq");
            }

            if (operation == frontend::Token::Kind::punc_exclamationequal) {
                return builder.CreateFCmpONE(left->second, right->second, "ne");
            }

            if (operation == frontend::Token::Kind::punc_lchevron) {
                return builder.CreateFCmpOLT(left->second, right->second, "lt");
            }

            if (operation == frontend::Token::Kind::punc_lchevron_equal) {
                return builder.CreateFCmpOLE(left->second, right->second, "le");
            }

            if (operation == frontend::Token::Kind::punc_rchevron) {
                return builder.CreateFCmpOGT(left->second, right->second, "gt");
            }

            if (operation == frontend::Token::Kind::punc_rchevron_equal) {
                return builder.CreateFCmpOGE(left->second, right->second, "ge");
            }
        } else {
            if (operation == frontend::Token::Kind::punc_equalequal) {
                return builder.CreateICmpEQ(left->second, right->second, "eq");
            }

            if (operation == frontend::Token::Kind::punc_exclamationequal) {
                return builder.CreateICmpNE(left->second, right->second, "ne");
            }

            if (operation == frontend::Token::Kind::punc_lchevron) {
                return signed_integer ? builder.CreateICmpSLT(left->second, right->second, "lt")
                                      : builder.CreateICmpULT(left->second, right->second, "lt");
            }

            if (operation == frontend::Token::Kind::punc_lchevron_equal) {
                return signed_integer ? builder.CreateICmpSLE(left->second, right->second, "le")
                                      : builder.CreateICmpULE(left->second, right->second, "le");
            }

            if (operation == frontend::Token::Kind::punc_rchevron) {
                return signed_integer ? builder.CreateICmpSGT(left->second, right->second, "gt")
                                      : builder.CreateICmpUGT(left->second, right->second, "gt");
            }

            if (operation == frontend::Token::Kind::punc_rchevron_equal) {
                return signed_integer ? builder.CreateICmpSGE(left->second, right->second, "ge")
                                      : builder.CreateICmpUGE(left->second, right->second, "ge");
            }
        }

        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, instruction.span,
                                           "LLVM lowering does not support this binary operator"});
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::Conversion) {
        if (instruction.arguments.size() != 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR conversion instruction requires one operand"});
        }

        const auto operand = values.find(instruction.arguments.front());
        if (operand == values.end()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR conversion refers to an undefined operand"});
        }

        llvm::Type* source = lower_type(instruction.operand_type);
        llvm::Type* target = lower_type(instruction.type);
        if (source == nullptr || target == nullptr) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, instruction.span,
                                               "LLVM cannot represent this conversion"});
        }

        if (target->isIntegerTy(1) && (source->isIntegerTy() || source->isPointerTy())) {
            return builder.CreateICmpNE(operand->second, llvm::Constant::getNullValue(source), "truth");
        }

        if (source == target) {
            return operand->second;
        }

        if (source->isIntegerTy() && target->isIntegerTy()) {
            return builder.CreateIntCast(operand->second, target, is_signed_integer(builtin_kind(instruction.operand_type)), "cast");
        }

        if (source->isIntegerTy() && target->isFloatingPointTy()) {
            return is_signed_integer(builtin_kind(instruction.operand_type))
                ? builder.CreateSIToFP(operand->second, target, "cast") : builder.CreateUIToFP(operand->second, target, "cast");
        }

        if (source->isFloatingPointTy() && target->isIntegerTy()) {
            return is_signed_integer(builtin_kind(instruction.type))
                ? builder.CreateFPToSI(operand->second, target, "cast") : builder.CreateFPToUI(operand->second, target, "cast");
        }

        if (source->isFloatingPointTy() && target->isFloatingPointTy()) {
            return builder.CreateFPCast(operand->second, target, "cast");
        }

        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, instruction.span,
                                           "LLVM cannot lower this conversion category"});
    }

    if (instruction.kind == intermediate::Function::Instruction::Kind::FunctionAddress) {
        const auto callee = functions.find(instruction.callee);
        if (callee == functions.end())
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span, "unknown function address"});
        return callee->second;
    }
    if (instruction.kind == intermediate::Function::Instruction::Kind::IndirectCall) {
        const auto* definition = program.find(instruction.operand_type.class_type);
        if (!definition || !definition->function_signature || definition->signature_types.empty())
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span, "invalid indirect call signature"});
        std::vector<llvm::Type*> parameters;
        for (usize i = 1; i < definition->signature_types.size(); ++i)
            parameters.push_back(lower_type(definition->signature_types[i]));
        auto* signature = llvm::FunctionType::get(lower_type(definition->signature_types.front()), parameters, false);
        std::vector<llvm::Value*> arguments;
        for (usize i = 1; i < instruction.arguments.size(); ++i)
            arguments.push_back(values.at(instruction.arguments[i]));
        auto* call = builder.CreateCall(signature, values.at(instruction.arguments.front()), arguments,
                                        signature->getReturnType()->isVoidTy() ? "" : "indirect.call");
        call->setCallingConv(calling_convention(module, definition->function_abi));
        return call;
    }
    if (instruction.kind != intermediate::Function::Instruction::Kind::Call) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, instruction.span,
                                           "LLVM lowering does not support this IR instruction"});
    }

    const auto callee = functions.find(instruction.callee);
    if (callee == functions.end()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                           "IR call refers to an undeclared function instance"});
    }

    std::vector<llvm::Value*> arguments;
    arguments.reserve(instruction.arguments.size());
    for (intermediate::Value::ID argument : instruction.arguments) {
        const auto value = values.find(argument);
        if (value == values.end()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, instruction.span,
                                               "IR call argument refers to an undefined value"});
        }

        arguments.push_back(value->second);
    }
    auto* call = builder.CreateCall(callee->second, arguments, callee->second->getReturnType()->isVoidTy() ? "" : "call");
    call->setCallingConv(callee->second->getCallingConv());
    return call;
}

core::Result<void> llvm_lowerer::lower_function(const intermediate::Function& function) {
    llvm::Function* generated = functions.at(function.id);
    if (!generated->empty()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, function.span,
                                           "duplicate definition for a generated function"});
    }

    blocks.clear();
    values.clear();
    for (const intermediate::Function::BasicBlock& block : function.blocks) {
        const std::string name = "block." + std::to_string(block.id.index());
        llvm::BasicBlock* generated_block = llvm::BasicBlock::Create(context, name, generated);
        blocks.emplace(block.id, generated_block);
    }

    for (const intermediate::Function::BasicBlock& block : function.blocks) {
        llvm::IRBuilder<> builder{blocks.at(block.id)};
        for (const intermediate::Function::Instruction& instruction : block.instructions) {
            auto result = lower_instruction(instruction, builder);
            if (!result) {
                return std::unexpected(result.error());
            }

            if (*result != nullptr && !(*result)->getType()->isVoidTy()) {
                values.emplace(instruction.result, *result);
            }
        }

        const auto& terminator = block.terminator;
        if (terminator.kind == intermediate::Function::BasicBlock::Terminator::Kind::Return) {
            if (function.return_type.pointer_depth == 0 && builtin_kind(function.return_type) == frontend::Token::Kind::kw_void) {
                if (terminator.value) {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                                       "void function contains a return value"});
                }

                builder.CreateRetVoid();
            } else {
                const auto value = values.find(terminator.value);
                if (value == values.end()) {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                                       "non-void IR return refers to an undefined value"});
                }

                builder.CreateRet(value->second);
            }

            continue;
        }

        if (terminator.kind == intermediate::Function::BasicBlock::Terminator::Kind::Branch) {
            const auto target = blocks.find(terminator.target);
            if (target == blocks.end()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                                   "IR branch refers to an undefined block"});
            }

            builder.CreateBr(target->second);
            continue;
        }

        if (terminator.kind == intermediate::Function::BasicBlock::Terminator::Kind::ConditionalBranch) {
            const auto condition = values.find(terminator.condition);
            const auto target = blocks.find(terminator.target);
            const auto alternate = blocks.find(terminator.alternate_target);
            if (condition == values.end() || target == blocks.end() || alternate == blocks.end()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                                   "IR conditional branch refers to an undefined value or block"});
            }

            if (!condition->second->getType()->isIntegerTy(1)) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                                   "IR conditional branch condition must be boolean"});
            }

            builder.CreateCondBr(condition->second, target->second, alternate->second);
            continue;
        }

        if (terminator.kind == intermediate::Function::BasicBlock::Terminator::Kind::Unreachable) {
            builder.CreateUnreachable();
            continue;
        }

        return std::unexpected(core::Error{core::ErrorCode::SemanticError, terminator.span,
                                           "IR basic block has no terminator"});
    }

    if (llvm::verifyFunction(*generated, &llvm::errs())) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, function.span,
                                           "LLVM rejected a generated function"});
    }

    return {};
}

core::Result<void> llvm_lowerer::lower() {
    auto class_declarations = declare_classes();
    if (!class_declarations) {
        return class_declarations;
    }

    auto class_bodies = lower_classes();
    if (!class_bodies) {
        return class_bodies;
    }

    auto declarations = declare_functions();
    if (!declarations) {
        return declarations;
    }

    for (const intermediate::Function& function : program.functions) {
        if (function.external) continue;
        auto lowered = lower_function(function);
        if (!lowered) {
            return lowered;
        }
    }
    return {};
}

core::Result<void> lower_to_llvm(const intermediate::Program& program, llvm::Module& module,
                                 llvm::LLVMContext& context, const IdentifierTable& identifiers) {
    return llvm_lowerer{program, module, context, identifiers}.lower();
}

} // namespace backend
