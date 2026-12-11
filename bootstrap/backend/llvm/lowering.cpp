#include "lowering.hpp"
#include "string_literals.hpp"
#include "types.hpp"

#include "core/integer_type.hpp"
#include "intermediate/constant_expression.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/TypeSize.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace backend {
    using core::BuiltinType;

    namespace {
        llvm::IntegerType* pointer_index_type(llvm::Module& module, llvm::LLVMContext& context) {
            unsigned width = module.getDataLayout().getIndexSizeInBits(0);
            if (width == 0) {
                width = module.getDataLayout().getPointerSizeInBits(0);
            }
            if (width == 0) {
                width = std::numeric_limits<usize>::digits;
            }
            return llvm::IntegerType::get(context, width);
        }

        u64 maximum_pointer_index(llvm::Module& module) {
            unsigned width = module.getDataLayout().getIndexSizeInBits(0);
            if (width == 0) {
                width = module.getDataLayout().getPointerSizeInBits(0);
            }
            if (width == 0) {
                width = std::numeric_limits<usize>::digits;
            }
            if (width > 64) {
                return std::numeric_limits<u64>::max();
            }
            if (width == 64) {
                return static_cast<u64>(std::numeric_limits<i64>::max());
            }
            return (u64{1} << (width - 1)) - 1;
        }

        llvm::ConstantInt* pointer_index_constant(llvm::Module& module, llvm::LLVMContext& context, u64 value) {
            return llvm::ConstantInt::get(pointer_index_type(module, context), value);
        }

        llvm::ConstantInt* signed_pointer_index_constant(llvm::Module& module, llvm::LLVMContext& context, i64 value) {
            return llvm::ConstantInt::getSigned(pointer_index_type(module, context), value);
        }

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
            llvm::Value* slot;
            intermediate::TypeSyntax type;
        };

    } // namespace

    core::Result<void> lower_to_llvm(const CinnabarAST& ast, const intermediate::ir::Program& program,
                                     const frontend::TokenBuffer& tokens, llvm::Module& module) {
        auto& context = module.getContext();
        const auto& interner = tokens.string_interner();
        llvm::IRBuilder<> builder(context);
        const auto find_function_declaration = [&](intermediate::FunctionDeclId id) -> const intermediate::FunctionDecl* {
            const intermediate::ir::Function* function = program.find_function(id);
            return function ? &ast.get<intermediate::FunctionDecl>(function->syntax_declaration) : nullptr;
        };
        const auto find_function_link_name = [&](intermediate::FunctionDeclId id) -> const std::string* {
            const intermediate::ir::Function* function = program.find_function(id);
            return function ? &function->link_name : nullptr;
        };

        std::unordered_map<frontend::Token::Symbol, llvm::StructType*, frontend::Token::Symbol::Hash> class_types;
        std::vector<llvm::StructType*> class_layouts(program.classes.size(), nullptr);
        for (const intermediate::ir::Class& declaration : program.classes) {
            const std::string name = std::format("{}.__cinnabar_{}", declaration.name, declaration.id.index() + 1);
            if (!class_types.contains(declaration.symbol)) {
                llvm::StructType* class_type = llvm::StructType::create(context, name);
                class_types.emplace(declaration.symbol, class_type);
                class_layouts[declaration.id.index()] = class_type;
            }
        }
        for (const intermediate::ir::Class& declaration : program.classes) {
            if (!declaration.is_complete) {
                continue;
            }

            const std::string& name = declaration.name;
            llvm::StructType* class_type = class_types.at(declaration.symbol);
            if (!class_type->isOpaque()) {
                return std::unexpected(unsupported("Duplicate class definition: " + name));
            }

            std::vector<llvm::Type*> fields;
            const intermediate::ClassDecl& syntax =
                ast.get<intermediate::ClassDecl>(declaration.syntax_declaration);
            fields.reserve(syntax.base_classes.size() + declaration.fields.size());
            for (const intermediate::BaseClassDecl& base : syntax.base_classes) {
                const auto base_type = class_types.find(base.type.symbol);
                if (base_type == class_types.end()) {
                    return std::unexpected(unsupported("Base class layout is incomplete in " + name));
                }
                fields.push_back(base_type->second);
            }
            for (const intermediate::ir::ClassField& member : declaration.fields) {
                if (member.is_static) {
                    continue;
                }
                const intermediate::ir::Type* field = program.find_type(member.type);
                if (!field) {
                    return std::unexpected(unsupported("Class layout contains an invalid TypeId"));
                }
                llvm::Type* field_type = lower_type(*field, program, context, class_layouts);
                if (!field_type || field_type->isVoidTy()) {
                    return std::unexpected(unsupported("Unsupported data member type in class " + name));
                }
                fields.push_back(field_type);
            }
            class_type->setBody(fields, false);
        }

        const auto validate_array_addressability = [&](llvm::Type* array_type, u64 last_index,
                                                       std::string_view description) -> core::Result<void> {
            if (last_index > maximum_pointer_index(module)) {
                return std::unexpected(
                    unsupported(std::string(description) + " has an index outside the target pointer-index range"));
            }
            const llvm::TypeSize allocation_size = module.getDataLayout().getTypeAllocSize(array_type);
            if (allocation_size.isScalable() || allocation_size.getFixedValue() > maximum_pointer_index(module)) {
                return std::unexpected(unsupported(std::string(description) + " exceeds the target pointer-index range"));
            }
            return {};
        };
        const auto validate_array_type = [&](const auto& type) -> core::Result<void> {
            if (type.array_extents.empty()) {
                return {};
            }
            llvm::Type* array_type = nullptr;
            if constexpr (requires { type.id; }) {
                array_type = lower_type(type, program, context, class_layouts);
            } else {
                intermediate::TypeSyntax array = type;
                array.qualifiers.shape = intermediate::TypeShape::scalar_or_array;
                array_type = lower_type(array, context, class_types);
            }
            if (!array_type || !array_type->isArrayTy()) {
                return std::unexpected(unsupported("Invalid fixed-array type during addressability check"));
            }
            for (const usize extent : type.array_extents) {
                if (extent == 0) {
                    return std::unexpected(unsupported("A fixed-array extent must be positive"));
                }
                auto extent_check = validate_array_addressability(array_type, static_cast<u64>(extent - 1), "Fixed array");
                if (!extent_check) {
                    return std::unexpected(extent_check.error());
                }
            }
            return validate_array_addressability(array_type, 0, "Fixed array");
        };
        for (const intermediate::ir::Class& declaration : program.classes) {
            for (const intermediate::ir::ClassField& member : declaration.fields) {
                const intermediate::ir::Type* field = program.find_type(member.type);
                if (!field) {
                    return std::unexpected(unsupported("Class field has an invalid TypeId"));
                }
                auto valid = validate_array_type(*field);
                if (!valid) {
                    return std::unexpected(valid.error());
                }
            }
        }
        for (const intermediate::ir::Function& declaration : program.functions) {
            if (declaration.is_template) {
                continue;
            }
            const intermediate::ir::Type* return_type = program.find_type(declaration.return_type);
            if (!return_type) {
                return std::unexpected(unsupported("Function has an invalid return TypeId"));
            }
            auto valid_return = validate_array_type(*return_type);
            if (!valid_return) {
                return std::unexpected(valid_return.error());
            }
            for (const intermediate::ir::Parameter& parameter : declaration.parameters) {
                const intermediate::ir::Type* type = program.find_type(parameter.type);
                if (!type) {
                    return std::unexpected(unsupported("Function has an invalid parameter TypeId"));
                }
                auto valid_parameter = validate_array_type(*type);
                if (!valid_parameter) {
                    return std::unexpected(valid_parameter.error());
                }
            }
        }
        for (const intermediate::VariableDecl& declaration : ast.pool<intermediate::VariableDecl>()) {
            auto valid = validate_array_type(declaration.type);
            if (!valid) {
                return std::unexpected(valid.error());
            }
        }
        const auto memset_zero_representation = [](const intermediate::TypeSyntax& type) {
            intermediate::TypeSyntax leaf_type = type;
            leaf_type.array_extents.clear();
            if (leaf_type.pointer_depth != 0 || leaf_type.qualifiers.is_slice() || leaf_type.intrinsic_type) {
                return false;
            }
            if (leaf_type.builtin == BuiltinType::f32 || leaf_type.builtin == BuiltinType::f64) {
                return true;
            }
            const auto integer = core::find_integer_type(leaf_type.builtin);
            return integer && leaf_type.builtin != BuiltinType::usize && leaf_type.builtin != BuiltinType::ptrdiff;
        };
        std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*)> zero_initialize_array;
        zero_initialize_array = [&](const intermediate::TypeSyntax& type, llvm::Value* address) -> core::Result<void> {
            llvm::Type* llvm_type = lower_type(type, context, class_types);
            if (!llvm_type || llvm_type->isVoidTy()) {
                return std::unexpected(unsupported("Invalid type in zero initialization"));
            }
            if (type.array_extents.empty()) {
                if (type.pointer_depth == 0 && class_types.contains(type.symbol)) {
                    return std::unexpected(unsupported("A class object cannot be zero-initialized without its constructor"));
                }
                builder.CreateStore(llvm::Constant::getNullValue(llvm_type), address);
                return {};
            }
            if (memset_zero_representation(type)) {
                const llvm::TypeSize size = module.getDataLayout().getTypeAllocSize(llvm_type);
                if (size.isScalable()) {
                    return std::unexpected(unsupported("A fixed array has a scalable allocation size"));
                }
                llvm::IntegerType* index_type = pointer_index_type(module, context);
                llvm::Value* length = llvm::ConstantInt::get(index_type, size.getFixedValue());
                llvm::BasicBlock* preheader = builder.GetInsertBlock();
                llvm::Function* function = preheader->getParent();
                llvm::BasicBlock* loop = llvm::BasicBlock::Create(context, "array.zero.loop", function);
                llvm::BasicBlock* body = llvm::BasicBlock::Create(context, "array.zero.body", function);
                llvm::BasicBlock* done = llvm::BasicBlock::Create(context, "array.zero.done", function);
                builder.CreateBr(loop);
                builder.SetInsertPoint(loop);
                llvm::PHINode* index = builder.CreatePHI(index_type, 2, "array.zero.index");
                index->addIncoming(llvm::ConstantInt::get(index_type, 0), preheader);
                builder.CreateCondBr(builder.CreateICmpULT(index, length), body, done);
                builder.SetInsertPoint(body);
                llvm::Value* byte_address =
                    builder.CreateInBoundsGEP(llvm::Type::getInt8Ty(context), address, index, "array.zero.byte");
                builder.CreateStore(llvm::ConstantInt::get(llvm::Type::getInt8Ty(context), 0), byte_address);
                llvm::Value* next_index = builder.CreateAdd(index, llvm::ConstantInt::get(index_type, 1), "array.zero.next");
                llvm::BasicBlock* latch = builder.GetInsertBlock();
                builder.CreateBr(loop);
                index->addIncoming(next_index, latch);
                builder.SetInsertPoint(done);
                return {};
            }

            intermediate::TypeSyntax element_type = type;
            const usize extent = element_type.array_extents.front();
            element_type.array_extents.erase(element_type.array_extents.begin());
            llvm::IntegerType* index_type = pointer_index_type(module, context);
            llvm::Value* length = llvm::ConstantInt::get(index_type, extent);
            llvm::BasicBlock* preheader = builder.GetInsertBlock();
            llvm::Function* function = preheader->getParent();
            llvm::BasicBlock* loop = llvm::BasicBlock::Create(context, "array.init.loop", function);
            llvm::BasicBlock* body = llvm::BasicBlock::Create(context, "array.init.body", function);
            llvm::BasicBlock* done = llvm::BasicBlock::Create(context, "array.init.done", function);
            builder.CreateBr(loop);
            builder.SetInsertPoint(loop);
            llvm::PHINode* index = builder.CreatePHI(index_type, 2, "array.init.index");
            index->addIncoming(llvm::ConstantInt::get(index_type, 0), preheader);
            builder.CreateCondBr(builder.CreateICmpULT(index, length), body, done);
            builder.SetInsertPoint(body);
            const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0), index};
            llvm::Value* element_address = builder.CreateInBoundsGEP(llvm_type, address, indices, "array.init.element");
            auto initialized = zero_initialize_array(element_type, element_address);
            if (!initialized) {
                return std::unexpected(initialized.error());
            }
            llvm::Value* next_index = builder.CreateAdd(index, llvm::ConstantInt::get(index_type, 1), "array.init.next");
            llvm::BasicBlock* latch = builder.GetInsertBlock();
            builder.CreateBr(loop);
            index->addIncoming(next_index, latch);
            builder.SetInsertPoint(done);
            return {};
        };

        std::unordered_map<usize, llvm::Function*> function_targets;
        function_targets.reserve(program.functions.size());
        for (const intermediate::ir::Function& declaration : program.functions) {
            if (declaration.is_template) {
                continue;
            }
            const std::string& name = declaration.link_name;
            const intermediate::ir::Type* return_type = program.find_type(declaration.return_type);
            if (!return_type) {
                return std::unexpected(unsupported("Function signature has an invalid return TypeId"));
            }
            llvm::Type* result_type = lower_type(*return_type, program, context, class_layouts);
            if (!result_type) {
                return std::unexpected(unsupported("Unsupported return type in " + name));
            }

            std::vector<llvm::Type*> parameter_types;
            for (usize index = 0; index < declaration.parameters.size(); ++index) {
                const intermediate::ir::Parameter& parameter = declaration.parameters[index];
                const intermediate::ir::Type* parameter_ir_type = program.find_type(parameter.type);
                if (!parameter_ir_type) {
                    return std::unexpected(unsupported("Function signature has an invalid parameter TypeId"));
                }
                llvm::Type* parameter_type = parameter.is_object_parameter || parameter.requires_mutable_access
                                                 ? llvm::PointerType::get(context, 0)
                                                 : lower_type(*parameter_ir_type, program, context, class_layouts);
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
                target = llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, name, module);
            }
            if (!function_targets.emplace(declaration.id.index(), target).second) {
                return std::unexpected(unsupported("Duplicate function declaration ID in intermediate program"));
            }
        }

        for (const intermediate::ir::Function& signature : program.functions) {
            if (!signature.is_definition || signature.is_template) {
                continue;
            }
            const intermediate::FunctionDecl& function = ast.get<intermediate::FunctionDecl>(signature.syntax_declaration);
            const std::string& function_name = signature.link_name;
            const auto target = function_targets.find(signature.id.index());
            llvm::Function* llvm_function = target == function_targets.end() ? nullptr : target->second;
            if (!llvm_function || !llvm_function->empty()) {
                return std::unexpected(unsupported("Duplicate function definition: " + function_name));
            }
            llvm::Type* return_type = llvm_function->getReturnType();
            auto* entry = llvm::BasicBlock::Create(context, "entry", llvm_function);
            builder.SetInsertPoint(entry);
            std::unordered_map<std::string, LocalValue> locals;
            struct CleanupAction {
                llvm::Value* object;
                intermediate::TypeSyntax type;
                llvm::Value* active;
            };
            std::vector<CleanupAction> cleanups;
            auto argument = llvm_function->arg_begin();
            for (usize index = 0; index < function.parameters.size(); ++index) {
                const auto& parameter = function.parameters[index];
                const std::string name(interner.find(parameter.name));
                argument->setName(name);
                intermediate::TypeSyntax local_type = parameter.type;
                if (function.is_destructor && index == 0) {
                    local_type.qualifiers.object_constness = intermediate::ObjectConstness::mutable_object;
                }
                if ((function.has_object_parameter && index == 0) ||
                    (parameter.type.qualifiers.has_mutable_access() && !parameter.type.qualifiers.is_slice())) {
                    locals.emplace(name, LocalValue{&*argument, std::move(local_type)});
                } else {
                    auto* slot = builder.CreateAlloca(lower_type(parameter.type, context, class_types), nullptr, name);
                    builder.CreateStore(&*argument, slot);
                    locals.emplace(name, LocalValue{slot, std::move(local_type)});
                }
                ++argument;
            }

            usize temporary_index = 0;
            bool has_return = false;
            auto class_declaration = [&](frontend::Token::Symbol symbol) -> const intermediate::ClassDecl* {
                for (const intermediate::ClassDecl& declaration : ast.pool<intermediate::ClassDecl>()) {
                    if (declaration.symbol == symbol && declaration.is_definition) {
                        return &declaration;
                    }
                }
                return nullptr;
            };
            auto member_index = [&](const intermediate::ClassDecl& declaration,
                                    frontend::Token::Symbol member,
                                    intermediate::MemberAccess access) -> std::optional<usize> {
                usize index = declaration.base_classes.size();
                for (const intermediate::DataMemberDecl& field : declaration.data_members) {
                    if (field.is_static) {
                        continue;
                    }
                    if (interner.find(field.name) == interner.find(member) && field.access == access) {
                        return index;
                    }
                    ++index;
                }
                return std::nullopt;
            };
            auto member_path = [&](const intermediate::ClassDecl& root,
                                   frontend::Token::Symbol member,
                                   std::optional<intermediate::MemberAccess> access = std::nullopt)
                -> std::optional<std::vector<usize>> {
                auto find_paths = [&](auto&& self, const intermediate::ClassDecl& declaration,
                                      std::unordered_set<frontend::Token::Symbol,
                                                         frontend::Token::Symbol::Hash>& active,
                                      bool is_root)
                    -> std::vector<std::vector<usize>> {
                    if (!active.insert(declaration.symbol).second) return {};
                    usize field_index = declaration.base_classes.size();
                    for (const intermediate::DataMemberDecl& field : declaration.data_members) {
                        if (field.is_static) continue;
                        if (interner.find(field.name) == interner.find(member) &&
                            (!is_root || !access || field.access == *access)) {
                            active.erase(declaration.symbol);
                            return {{field_index}};
                        }
                        ++field_index;
                    }
                    std::vector<std::vector<usize>> result;
                    for (usize index = 0; index < declaration.base_classes.size(); ++index) {
                        const intermediate::ClassDecl* base = class_declaration(declaration.base_classes[index].type.symbol);
                        if (!base) continue;
                        for (auto path : self(self, *base, active, false)) {
                            path.insert(path.begin(), index);
                            result.push_back(std::move(path));
                        }
                    }
                    active.erase(declaration.symbol);
                    return result;
                };
                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active;
                auto paths = find_paths(find_paths, root, active, true);
                if (paths.size() != 1) return std::nullopt;
                return paths.front();
            };
            auto class_base_path = [&](frontend::Token::Symbol derived,
                                       frontend::Token::Symbol base) -> std::optional<std::vector<usize>> {
                auto find_paths = [&](auto&& self, frontend::Token::Symbol current,
                                      std::unordered_set<frontend::Token::Symbol,
                                                         frontend::Token::Symbol::Hash>& active)
                    -> std::vector<std::vector<usize>> {
                    if (!active.insert(current).second) return {};
                    const intermediate::ClassDecl* declaration = class_declaration(current);
                    if (!declaration) { active.erase(current); return {}; }
                    std::vector<std::vector<usize>> result;
                    for (usize index = 0; index < declaration->base_classes.size(); ++index) {
                        const frontend::Token::Symbol direct = declaration->base_classes[index].type.symbol;
                        if (direct == base) {
                            result.push_back({index});
                            continue;
                        }
                        for (auto path : self(self, direct, active)) {
                            path.insert(path.begin(), index);
                            result.push_back(std::move(path));
                        }
                    }
                    active.erase(current);
                    return result;
                };
                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active;
                auto paths = find_paths(find_paths, derived, active);
                if (paths.size() != 1) return std::nullopt;
                return paths.front();
            };
            std::unordered_map<frontend::Token::Symbol, bool, frontend::Token::Symbol::Hash> destruction_cache;
            std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active_destruction_checks;
            std::function<bool(const intermediate::TypeSyntax&)> needs_destruction;
            needs_destruction = [&](const intermediate::TypeSyntax& type) {
                if (type.pointer_depth != 0 || type.qualifiers.is_slice() || type.intrinsic_type) {
                    return false;
                }
                if (!type.array_extents.empty()) {
                    intermediate::TypeSyntax element_type = type;
                    element_type.array_extents.clear();
                    return needs_destruction(element_type);
                }
                if (!class_types.contains(type.symbol)) {
                    return false;
                }
                if (const auto cached = destruction_cache.find(type.symbol); cached != destruction_cache.end()) {
                    return cached->second;
                }
                if (active_destruction_checks.contains(type.symbol)) {
                    return false;
                }

                const intermediate::ClassDecl* declaration = class_declaration(type.symbol);
                if (!declaration) {
                    return false;
                }
                for (const intermediate::MemberFunctionDecl& method : declaration->member_functions) {
                    if (ast.get<intermediate::FunctionDecl>(method.function).is_destructor) {
                        destruction_cache.insert_or_assign(type.symbol, true);
                        return true;
                    }
                }

                active_destruction_checks.insert(type.symbol);
                bool result = false;
                for (const intermediate::BaseClassDecl& base : declaration->base_classes) {
                    if (needs_destruction(base.type)) {
                        result = true;
                        break;
                    }
                }
                for (const intermediate::DataMemberDecl& member : declaration->data_members) {
                    if (result) break;
                    if (!member.is_static && needs_destruction(member.type)) {
                        result = true;
                        break;
                    }
                }
                active_destruction_checks.erase(type.symbol);
                destruction_cache.insert_or_assign(type.symbol, result);
                return result;
            };
            std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*)> destroy_subobject;
            destroy_subobject = [&](const intermediate::TypeSyntax& type, llvm::Value* address) -> core::Result<void> {
                if (!needs_destruction(type)) {
                    return {};
                }
                if (!type.array_extents.empty()) {
                    llvm::Type* array_type = lower_type(type, context, class_types);
                    if (!array_type || !array_type->isArrayTy()) {
                        return std::unexpected(unsupported("Invalid array subobject type"));
                    }
                    intermediate::TypeSyntax element_type = type;
                    const usize count = element_type.array_extents.front();
                    element_type.array_extents.erase(element_type.array_extents.begin());
                    for (usize index = count; index > 0; --index) {
                        const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0),
                                                                  pointer_index_constant(module, context, index - 1)};
                        llvm::Value* element_address =
                            builder.CreateInBoundsGEP(array_type, address, indices, "array.subobject.destroy");
                        auto destroyed = destroy_subobject(element_type, element_address);
                        if (!destroyed) {
                            return std::unexpected(destroyed.error());
                        }
                    }
                    return {};
                }

                if (type.pointer_depth != 0 || !class_types.contains(type.symbol)) {
                    return {};
                }
                const intermediate::ClassDecl* declaration = class_declaration(type.symbol);
                if (!declaration) {
                    return std::unexpected(unsupported("Missing class declaration during destruction"));
                }

                for (const intermediate::MemberFunctionDecl& method : declaration->member_functions) {
                    const intermediate::FunctionDecl& candidate = ast.get<intermediate::FunctionDecl>(method.function);
                    if (!candidate.is_destructor) {
                        continue;
                    }
                    const intermediate::FunctionDeclId destructor_id{static_cast<u32>(method.function.index.index() + 1)};
                    const std::string* destructor_name = find_function_link_name(destructor_id);
                    llvm::Function* destructor = destructor_name ? module.getFunction(*destructor_name) : nullptr;
                    if (!destructor || destructor->arg_size() != 1) {
                        return std::unexpected(unsupported("Invalid destructor declaration"));
                    }
                    builder.CreateCall(destructor, {address});
                    break;
                }

                llvm::StructType* class_type = class_types.at(type.symbol);
                for (usize reverse_index = declaration->data_members.size(); reverse_index > 0; --reverse_index) {
                    const intermediate::DataMemberDecl& member = declaration->data_members[reverse_index - 1];
                    if (member.is_static) {
                        continue;
                    }
                    const auto field_index = member_index(*declaration, member.name, member.access);
                    if (!field_index) {
                        return std::unexpected(unsupported("Missing class member layout index"));
                    }
                    const std::array<llvm::Value*, 2> indices{
                        pointer_index_constant(module, context, 0),
                        llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), *field_index)};
                    llvm::Value* field_address =
                        builder.CreateInBoundsGEP(class_type, address, indices, "class.member.destroy");
                    auto destroyed = destroy_subobject(member.type, field_address);
                    if (!destroyed) {
                        return std::unexpected(destroyed.error());
                    }
                }
                for (usize reverse_index = declaration->base_classes.size(); reverse_index > 0; --reverse_index) {
                    const usize base_index = reverse_index - 1;
                    const intermediate::TypeSyntax& base_type = declaration->base_classes[base_index].type;
                    const std::array<llvm::Value*, 2> indices{
                        pointer_index_constant(module, context, 0),
                        llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), base_index)};
                    llvm::Value* base_address =
                        builder.CreateInBoundsGEP(class_type, address, indices, "class.base.destroy");
                    auto destroyed = destroy_subobject(base_type, base_address);
                    if (!destroyed) return std::unexpected(destroyed.error());
                }
                return {};
            };
            auto emit_cleanups_to = [&](usize depth) -> core::Result<void> {
                if (depth > cleanups.size()) {
                    return std::unexpected(unsupported("Invalid object cleanup depth"));
                }
                for (usize index = cleanups.size(); index > depth; --index) {
                    const CleanupAction& cleanup = cleanups[index - 1];
                    auto* destroy_block = llvm::BasicBlock::Create(context, "cleanup.destroy", llvm_function);
                    auto* continue_block = llvm::BasicBlock::Create(context, "cleanup.continue", llvm_function);
                    llvm::Value* active =
                        builder.CreateLoad(llvm::Type::getInt1Ty(context), cleanup.active, "cleanup.active");
                    builder.CreateCondBr(active, destroy_block, continue_block);
                    builder.SetInsertPoint(destroy_block);
                    auto destroyed = destroy_subobject(cleanup.type, cleanup.object);
                    if (!destroyed) {
                        return std::unexpected(destroyed.error());
                    }
                    builder.CreateBr(continue_block);
                    builder.SetInsertPoint(continue_block);
                }
                cleanups.resize(depth);
                return {};
            };
            auto register_cleanup = [&](const intermediate::TypeSyntax& type, llvm::Value* object) {
                if (type.pointer_depth == 0 && class_types.contains(type.symbol)) {
                    auto* active = builder.CreateAlloca(llvm::Type::getInt1Ty(context), nullptr, "cleanup.active.flag");
                    builder.CreateStore(llvm::ConstantInt::getTrue(context), active);
                    cleanups.push_back(CleanupAction{object, type, active});
                }
            };
            std::function<core::Result<llvm::Value*>(intermediate::Expr::ID, llvm::Type*)> emit;
            std::function<core::Result<intermediate::TypeSyntax>(intermediate::Expr::ID)> type_of;
            type_of = [&](intermediate::Expr::ID id) -> core::Result<intermediate::TypeSyntax> {
                if (ast.is<intermediate::CastExpr>(id)) {
                    return ast.get<intermediate::CastExpr>(id).target_type;
                }
                if (ast.is<intermediate::BooleanExpr>(id)) {
                    return intermediate::TypeSyntax(BuiltinType::bool_type);
                }
                if (ast.is<intermediate::NullptrExpr>(id)) {
                    intermediate::TypeSyntax type(BuiltinType::void_type);
                    type.pointer_depth = 1;
                    type.qualifiers.object_constness = intermediate::ObjectConstness::mutable_object;
                    type.qualifiers.access = intermediate::AccessQualification::mutable_access;
                    return type;
                }
                if (ast.is<intermediate::NewExpr>(id)) {
                    intermediate::TypeSyntax type = ast.get<intermediate::NewExpr>(id).type;
                    type.reference_kind = intermediate::ReferenceKind::ordinary;
                    return type;
                }
                if (ast.is<intermediate::NameExpr>(id)) {
                    const std::string name(interner.find(ast.get<intermediate::NameExpr>(id).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) {
                        return std::unexpected(unsupported("Unknown local variable: " + name));
                    }
                    return local->second.type;
                }
                if (ast.is<intermediate::CallExpr>(id)) {
                    const auto& call = ast.get<intermediate::CallExpr>(id);
                    if (call.selected_constructor_id && call.resolved_return_type) {
                        return *call.resolved_return_type;
                    }
                    if (call.selected_function) {
                        if (const auto* declaration = find_function_declaration(*call.selected_function)) {
                            return declaration->return_type;
                        }
                    }
                    return std::unexpected(unsupported("Unknown function result type"));
                }
                if (ast.is<intermediate::AssignmentExpr>(id)) {
                    const auto& assignment = ast.get<intermediate::AssignmentExpr>(id);
                    if (assignment.selected_function) {
                        if (const auto* declaration = find_function_declaration(*assignment.selected_function)) {
                            return declaration->return_type;
                        }
                    }
                    return type_of(assignment.target);
                }
                if (ast.is<intermediate::BinaryExpr>(id)) {
                    const auto& binary = ast.get<intermediate::BinaryExpr>(id);
                    if (binary.selected_function) {
                        if (const auto* declaration = find_function_declaration(*binary.selected_function)) {
                            return declaration->return_type;
                        }
                        return std::unexpected(unsupported("Selected binary operator metadata is missing"));
                    }
                    if (binary.operation == frontend::Token::Kind::punc_comma) {
                        return type_of(binary.right);
                    }
                    auto operand_type = type_of(binary.left);
                    auto right_type = type_of(binary.right);
                    if ((operand_type && operand_type->pointer_depth == 0 && class_types.contains(operand_type->symbol)) ||
                        (right_type && right_type->pointer_depth == 0 && class_types.contains(right_type->symbol))) {
                        return std::unexpected(unsupported("Overloaded operator result type is not recorded"));
                    }
                    if (is_comparison_operator(binary.operation) || is_logical_operator(binary.operation)) {
                        return intermediate::TypeSyntax(BuiltinType::bool_type);
                    }
                    return operand_type;
                }
                if (ast.is<intermediate::ConditionalExpr>(id)) {
                    const auto& conditional = ast.get<intermediate::ConditionalExpr>(id);
                    auto true_type = type_of(conditional.when_true);
                    if (true_type) {
                        return true_type;
                    }
                    return type_of(conditional.when_false);
                }
                if (ast.is<intermediate::OperatorCallExpr>(id)) {
                    const auto& call = ast.get<intermediate::OperatorCallExpr>(id);
                    if (!call.selected_function) {
                        return std::unexpected(unsupported("Explicit operator call has no selected overload"));
                    }
                    if (const auto* declaration = find_function_declaration(*call.selected_function)) {
                        return declaration->return_type;
                    }
                    return std::unexpected(unsupported("Selected operator overload metadata is missing"));
                }
                if (ast.is<intermediate::SubscriptExpr>(id)) {
                    const auto& subscript = ast.get<intermediate::SubscriptExpr>(id);
                    auto object_type = type_of(subscript.object);
                    if (!object_type) {
                        return std::unexpected(object_type.error());
                    }
                    if (object_type->intrinsic_type) {
                        const intermediate::IntrinsicTypeDescriptor* intrinsic =
                            intermediate::find_intrinsic_type(*object_type->intrinsic_type);
                        if (!intrinsic || intrinsic->lowering != intermediate::IntrinsicTypeLowering::sequence_descriptor ||
                            object_type->type_arguments.size() != 1) {
                            return std::unexpected(unsupported("Invalid intrinsic sequence type"));
                        }
                        intermediate::TypeSyntax element_type = object_type->type_arguments.front();
                        element_type.qualifiers.object_constness = intrinsic->elements_are_const
                                                                       ? intermediate::ObjectConstness::const_object
                                                                       : intermediate::ObjectConstness::mutable_object;
                        return element_type;
                    }
                    if (object_type->qualifiers.is_slice()) {
                        object_type->qualifiers.shape = intermediate::TypeShape::scalar_or_array;
                        return *object_type;
                    }
                    if (!object_type->array_extents.empty()) {
                        object_type->array_extents.erase(object_type->array_extents.begin());
                        return *object_type;
                    }
                    if (object_type->pointer_depth == 0) {
                        return std::unexpected(unsupported("Subscript requires an array or pointer operand"));
                    }
                    --object_type->pointer_depth;
                    return *object_type;
                }
                if (ast.is<intermediate::UnaryExpr>(id)) {
                    const auto& unary = ast.get<intermediate::UnaryExpr>(id);
                    if (unary.selected_function) {
                        if (const auto* declaration = find_function_declaration(*unary.selected_function)) {
                            return declaration->return_type;
                        }
                        return std::unexpected(unsupported("Selected unary operator metadata is missing"));
                    }
                    if (unary.operation == frontend::Token::Kind::punc_exclamation) {
                        auto operand_type = type_of(unary.operand);
                        if (operand_type && operand_type->pointer_depth == 0 && class_types.contains(operand_type->symbol)) {
                            return std::unexpected(unsupported("Overloaded operator result type is not recorded"));
                        }
                        return intermediate::TypeSyntax(BuiltinType::bool_type);
                    }
                    if (unary.operation == frontend::Token::Kind::punc_dollar) {
                        auto operand_type = type_of(unary.operand);
                        if (unary.member_relocation && operand_type) {
                            return *operand_type;
                        }
                        if (!operand_type || operand_type->array_extents.empty()) {
                            return std::unexpected(unsupported("Relocation is currently supported for arrays only"));
                        }
                        return *operand_type;
                    }
                    auto operand_type = type_of(unary.operand);
                    if (!operand_type) {
                        return std::unexpected(operand_type.error());
                    }
                    if (unary.operation == frontend::Token::Kind::punc_star) {
                        if (operand_type->pointer_depth == 0) {
                            return std::unexpected(unsupported("Indirection requires a pointer operand"));
                        }
                        --operand_type->pointer_depth;
                    } else if (unary.operation == frontend::Token::Kind::punc_ampersand) {
                        ++operand_type->pointer_depth;
                    }
                    return *operand_type;
                }
                if (ast.is<intermediate::MemberExpr>(id)) {
                    const auto& member = ast.get<intermediate::MemberExpr>(id);
                    auto object_type = type_of(member.object);
                    if (!object_type) {
                        return std::unexpected(object_type.error());
                    }
                    if (member.through_pointer) {
                        if (object_type->pointer_depth == 0) {
                            return std::unexpected(unsupported("The '->' operator requires a pointer object"));
                        }
                        --object_type->pointer_depth;
                    } else if (object_type->pointer_depth != 0) {
                        return std::unexpected(unsupported("A pointer object requires the '->' operator"));
                    }
                    const intermediate::ClassDecl* declaration = class_declaration(object_type->symbol);
                    if (!declaration) {
                        return std::unexpected(unsupported("Member access requires a class object"));
                    }
                    const auto path = member_path(*declaration, member.member, member.access);
                    if (path) {
                        frontend::Token::Symbol owner = object_type->symbol;
                        const intermediate::DataMemberDecl* found = nullptr;
                        for (usize index : *path) {
                            const intermediate::ClassDecl* current = class_declaration(owner);
                            if (!current) break;
                            if (index >= current->base_classes.size()) {
                                const usize field_index = index - current->base_classes.size();
                                usize seen = 0;
                                for (const auto& field : current->data_members) {
                                    if (field.is_static) continue;
                                    if (seen++ == field_index) { found = &field; break; }
                                }
                                break;
                            }
                            owner = current->base_classes[index].type.symbol;
                        }
                        if (found) return found->type;
                    }
                    return std::unexpected(
                        unsupported("Unknown class member: " + std::string(interner.find(member.member))));
                }
                if (ast.is<intermediate::MemberCallExpr>(id)) {
                    const auto& call = ast.get<intermediate::MemberCallExpr>(id);
                    if (!call.selected_function) {
                        return std::unexpected(unsupported("Member call has no selected overload"));
                    }
                    if (const auto* declaration = find_function_declaration(*call.selected_function)) {
                        return declaration->return_type;
                    }
                    return std::unexpected(unsupported("Selected member overload metadata is missing"));
                }
                return std::unexpected(unsupported("Expression is not an assignable value"));
            };
            auto normalize_gep_index = [&](llvm::Value* index,
                                           intermediate::Expr::ID expression) -> core::Result<llvm::Value*> {
                if (!index->getType()->isIntegerTy()) {
                    return std::unexpected(unsupported("A pointer offset must have integer type"));
                }
                bool is_signed = false;
                if (!ast.is<intermediate::IntegerExpr>(expression) && !ast.is<intermediate::BooleanExpr>(expression)) {
                    auto syntax = type_of(expression);
                    if (!syntax) {
                        return std::unexpected(syntax.error());
                    }
                    const auto integer = core::find_integer_type(syntax->builtin);
                    is_signed = integer && integer->is_signed;
                } else if (ast.is<intermediate::IntegerExpr>(expression)) {
                    const u64 value = ast.get<intermediate::IntegerExpr>(expression).value;
                    if (value > maximum_pointer_index(module)) {
                        return std::unexpected(unsupported("Integer subscript exceeds the target pointer-index range"));
                    }
                }
                llvm::IntegerType* target_type = pointer_index_type(module, context);
                if (index->getType() == target_type) {
                    return index;
                }
                return builder.CreateIntCast(index, target_type, is_signed, "gep.index");
            };
            std::function<core::Result<llvm::Value*>(intermediate::Expr::ID, const intermediate::TypeSyntax&, llvm::Type*)>
                emit_integer_conversion;
            emit_integer_conversion = [&](intermediate::Expr::ID id, const intermediate::TypeSyntax& target_syntax,
                                          llvm::Type* target_type) -> core::Result<llvm::Value*> {
                if (ast.is<intermediate::IntegerExpr>(id)) {
                    const auto target_integer = core::find_integer_type(target_syntax.builtin);
                    const bool valid_target = target_syntax.pointer_depth == 0 && target_syntax.array_extents.empty() &&
                                              !target_syntax.qualifiers.is_slice() && target_integer &&
                                              target_integer->can_represent(ast.get<intermediate::IntegerExpr>(id).value);
                    if (!valid_target) {
                        return std::unexpected(unsupported("Integer literal is not representable in " + target_syntax.name));
                    }
                    return emit(id, target_type);
                }
                std::optional<intermediate::TypeSyntax> source_syntax;
                if (ast.is<intermediate::ConditionalExpr>(id)) {
                    const auto& conditional = ast.get<intermediate::ConditionalExpr>(id);
                    auto true_type = type_of(conditional.when_true);
                    auto false_type = type_of(conditional.when_false);
                    if (!true_type || !false_type || !true_type->same_base_type(*false_type) ||
                        true_type->pointer_depth != false_type->pointer_depth ||
                        true_type->array_extents != false_type->array_extents ||
                        true_type->qualifiers.is_slice() != false_type->qualifiers.is_slice() ||
                        (true_type->pointer_depth != 0 &&
                         true_type->qualifiers.object_is_const() != false_type->qualifiers.object_is_const())) {
                        return std::unexpected(unsupported("Conditional expression branches do not have one type"));
                    }
                    source_syntax = *true_type;
                } else {
                    auto source_result = type_of(id);
                    if (source_result) {
                        source_syntax = *source_result;
                    }
                }
                if (source_syntax && source_syntax->pointer_depth == 1 && target_syntax.pointer_depth == 1 &&
                    source_syntax->array_extents.empty() && target_syntax.array_extents.empty() &&
                    class_types.contains(source_syntax->symbol) && class_types.contains(target_syntax.symbol) &&
                    source_syntax->symbol != target_syntax.symbol) {
                    const auto path = class_base_path(source_syntax->symbol, target_syntax.symbol);
                    if (path) {
                        llvm::Type* source_type = lower_type(*source_syntax, context, class_types);
                        auto value = emit(id, source_type);
                        if (!value) return std::unexpected(value.error());
                        llvm::Value* adjusted = *value;
                        const intermediate::ClassDecl* current_decl = class_declaration(source_syntax->symbol);
                        auto current_type = class_types.find(source_syntax->symbol);
                        for (usize index : *path) {
                            if (!current_decl || current_type == class_types.end() ||
                                index >= current_decl->base_classes.size()) {
                                return std::unexpected(unsupported("Invalid derived-to-base pointer conversion path"));
                            }
                            adjusted = builder.CreateStructGEP(current_type->second, adjusted,
                                                               static_cast<unsigned>(index), "base.pointer.adjust");
                            current_decl = class_declaration(current_decl->base_classes[index].type.symbol);
                            if (current_decl) current_type = class_types.find(current_decl->symbol);
                        }
                        return adjusted;
                    }
                }
                if (!source_syntax || source_syntax->pointer_depth != 0 || !source_syntax->array_extents.empty() ||
                    source_syntax->qualifiers.is_slice() || target_syntax.pointer_depth != 0 ||
                    !target_syntax.array_extents.empty() || target_syntax.qualifiers.is_slice() || !target_type ||
                    !target_type->isIntegerTy()) {
                    return emit(id, target_type);
                }
                if (source_syntax->same_base_type(target_syntax)) {
                    return emit(id, target_type);
                }

                if (source_syntax->builtin == BuiltinType::bool_type) {
                    const auto target_integer = core::find_integer_type(target_syntax.builtin);
                    if (!target_integer || !target_integer->can_represent(1)) {
                        return std::unexpected(unsupported("Invalid Boolean promotion reached LLVM lowering"));
                    }
                    auto value = emit(id, llvm::Type::getInt1Ty(context));
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    return builder.CreateZExt(*value, target_type, "bool.promote");
                }

                const auto source_integer = core::find_integer_type(source_syntax->builtin);
                const auto target_integer = core::find_integer_type(target_syntax.builtin);
                if (!source_integer || !target_integer ||
                    !core::can_represent_all_values(*source_integer, *target_integer)) {
                    return std::unexpected(unsupported("Invalid integer promotion from " + source_syntax->name +
                                                       " to " + target_syntax.name + " reached LLVM lowering"));
                }

                if (source_integer->id == target_integer->id) {
                    return emit(id, target_type);
                }

                llvm::Type* source_type = lower_type(*source_syntax, context, class_types);
                auto value = emit(id, source_type);
                if (!value) {
                    return std::unexpected(value.error());
                }
                return builder.CreateIntCast(*value, target_type, source_integer->is_signed, "integer.promote");
            };
            auto create_entry_alloca = [&](llvm::Type* allocated_type, std::string_view name) {
                llvm::BasicBlock& entry_block = llvm_function->getEntryBlock();
                llvm::IRBuilder<> allocation_builder(context);
                allocation_builder.SetInsertPoint(&entry_block, entry_block.getFirstInsertionPt());
                return allocation_builder.CreateAlloca(allocated_type, nullptr, name);
            };
            std::function<core::Result<llvm::Value*>(intermediate::Expr::ID, const intermediate::TypeSyntax&, llvm::Type*)>
                emit_braced_intrinsic_argument;
            emit_braced_intrinsic_argument = [&](intermediate::Expr::ID initializer_id,
                                                 const intermediate::TypeSyntax& parameter_syntax,
                                                 llvm::Type* parameter_type) -> core::Result<llvm::Value*> {
                const intermediate::IntrinsicTypeDescriptor* intrinsic =
                    parameter_syntax.intrinsic_type ? intermediate::find_intrinsic_type(*parameter_syntax.intrinsic_type)
                                                    : nullptr;
                if (!ast.is<intermediate::InitializerListExpr>(initializer_id) || !intrinsic ||
                    !intrinsic->accepts_braced_argument ||
                    intrinsic->lowering != intermediate::IntrinsicTypeLowering::sequence_descriptor ||
                    parameter_syntax.type_arguments.size() != 1 || !parameter_type || !parameter_type->isStructTy()) {
                    return std::unexpected(
                        unsupported("A braced constructor argument requires a compatible intrinsic parameter"));
                }

                const auto& list = ast.get<intermediate::InitializerListExpr>(initializer_id);
                const intermediate::TypeSyntax& element_syntax = parameter_syntax.type_arguments.front();
                llvm::Type* element_type = lower_type(element_syntax, context, class_types);
                auto* descriptor_type = llvm::cast<llvm::StructType>(parameter_type);
                if (!element_type || element_type->isVoidTy() || descriptor_type->getNumElements() != 2 ||
                    !descriptor_type->getElementType(0)->isPointerTy() ||
                    !descriptor_type->getElementType(1)->isIntegerTy()) {
                    return std::unexpected(unsupported("Invalid initializer_list<T> parameter type"));
                }
                auto* count_type = llvm::cast<llvm::IntegerType>(descriptor_type->getElementType(1));
                if (count_type->getBitWidth() < 64 &&
                    list.elements.size() >= (static_cast<u64>(1) << count_type->getBitWidth())) {
                    return std::unexpected(unsupported("initializer_list element count exceeds usize"));
                }

                llvm::Value* data = nullptr;
                if (list.elements.empty()) {
                    data = llvm::ConstantPointerNull::get(llvm::PointerType::get(context, 0));
                } else {
                    llvm::ArrayType* backing_type = llvm::ArrayType::get(element_type, list.elements.size());
                    auto backing_is_addressable = validate_array_addressability(
                        backing_type, static_cast<u64>(list.elements.size() - 1), "initializer_list backing storage");
                    if (!backing_is_addressable) {
                        return std::unexpected(backing_is_addressable.error());
                    }
                    llvm::Value* backing = create_entry_alloca(backing_type, "initializer_list.storage");
                    for (usize element_index = 0; element_index < list.elements.size(); ++element_index) {
                        if (ast.is<intermediate::InitializerListExpr>(list.elements[element_index])) {
                            return std::unexpected(unsupported("Nested initializer_list elements are not supported"));
                        }
                        auto value = emit_integer_conversion(list.elements[element_index], element_syntax, element_type);
                        if (!value) {
                            return std::unexpected(value.error());
                        }
                        llvm::Value* indices[2];
                        indices[0] = pointer_index_constant(module, context, 0);
                        indices[1] = pointer_index_constant(module, context, element_index);
                        llvm::Value* element_address =
                            builder.CreateInBoundsGEP(backing_type, backing, indices, "initializer_list.element");
                        builder.CreateStore(*value, element_address);
                    }
                    llvm::Value* data_indices[2];
                    data_indices[0] = pointer_index_constant(module, context, 0);
                    data_indices[1] = pointer_index_constant(module, context, 0);
                    data = builder.CreateInBoundsGEP(backing_type, backing, data_indices, "initializer_list.data");
                }

                llvm::Value* result = llvm::UndefValue::get(parameter_type);
                result = builder.CreateInsertValue(result, data, 0, "initializer_list.with_data");
                llvm::Value* count = llvm::ConstantInt::get(count_type, static_cast<u64>(list.elements.size()));
                return builder.CreateInsertValue(result, count, 1, "initializer_list.with_count");
            };
            std::function<core::Result<std::pair<llvm::Value*, intermediate::TypeSyntax>>(intermediate::Expr::ID)>
                emit_lvalue;
            emit_lvalue = [&](intermediate::Expr::ID id) -> core::Result<std::pair<llvm::Value*, intermediate::TypeSyntax>> {
                if (ast.is<intermediate::NameExpr>(id)) {
                    const std::string name(interner.find(ast.get<intermediate::NameExpr>(id).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) {
                        return std::unexpected(unsupported("Unknown local variable: " + name));
                    }
                    return std::pair<llvm::Value*, intermediate::TypeSyntax>{local->second.slot, local->second.type};
                }
                if (ast.is<intermediate::UnaryExpr>(id) &&
                    ast.get<intermediate::UnaryExpr>(id).operation == frontend::Token::Kind::punc_star) {
                    const auto& unary = ast.get<intermediate::UnaryExpr>(id);
                    auto pointer = emit(unary.operand, nullptr);
                    if (!pointer) {
                        return std::unexpected(pointer.error());
                    }
                    auto value_type = type_of(id);
                    if (!value_type) {
                        return std::unexpected(value_type.error());
                    }
                    return std::pair<llvm::Value*, intermediate::TypeSyntax>{*pointer, *value_type};
                }
                if (ast.is<intermediate::SubscriptExpr>(id)) {
                    const auto& subscript = ast.get<intermediate::SubscriptExpr>(id);
                    auto object_type = type_of(subscript.object);
                    if (!object_type) {
                        return std::unexpected(object_type.error());
                    }
                    auto index = emit(subscript.index, nullptr);
                    if (!index) {
                        return std::unexpected(index.error());
                    }
                    llvm::Value* element_address = nullptr;
                    if (object_type->intrinsic_type) {
                        const intermediate::IntrinsicTypeDescriptor* intrinsic =
                            intermediate::find_intrinsic_type(*object_type->intrinsic_type);
                        if (!intrinsic || intrinsic->lowering != intermediate::IntrinsicTypeLowering::sequence_descriptor ||
                            object_type->type_arguments.size() != 1) {
                            return std::unexpected(unsupported("Invalid intrinsic sequence type"));
                        }
                        intermediate::TypeSyntax element_type = object_type->type_arguments.front();
                        element_type.qualifiers.object_constness = intrinsic->elements_are_const
                                                                       ? intermediate::ObjectConstness::const_object
                                                                       : intermediate::ObjectConstness::mutable_object;
                        llvm::Type* llvm_element_type = lower_type(element_type, context, class_types);
                        if (!llvm_element_type) {
                            return std::unexpected(unsupported("Invalid initializer_list element type"));
                        }
                        auto initializer_list = emit(subscript.object, nullptr);
                        if (!initializer_list) {
                            return std::unexpected(initializer_list.error());
                        }
                        llvm::Value* pointer = builder.CreateExtractValue(*initializer_list, 0, "initializer_list.data");
                        auto normalized_index = normalize_gep_index(*index, subscript.index);
                        if (!normalized_index) {
                            return std::unexpected(normalized_index.error());
                        }
                        element_address = builder.CreateInBoundsGEP(llvm_element_type, pointer, *normalized_index,
                                                                    "initializer_list.element.addr");
                    } else if (object_type->qualifiers.is_slice()) {
                        intermediate::TypeSyntax element_type = *object_type;
                        element_type.qualifiers.shape = intermediate::TypeShape::scalar_or_array;
                        llvm::Type* llvm_element_type = lower_type(element_type, context, class_types);
                        if (!llvm_element_type) {
                            return std::unexpected(unsupported("Invalid array parameter element type"));
                        }
                        auto slice = emit(subscript.object, nullptr);
                        if (!slice) {
                            return std::unexpected(slice.error());
                        }
                        llvm::Value* pointer = builder.CreateExtractValue(*slice, 0, "slice.data");
                        auto normalized_index = normalize_gep_index(*index, subscript.index);
                        if (!normalized_index) {
                            return std::unexpected(normalized_index.error());
                        }
                        element_address =
                            builder.CreateInBoundsGEP(llvm_element_type, pointer, *normalized_index, "slice.element.addr");
                    } else if (!object_type->array_extents.empty()) {
                        auto array = emit_lvalue(subscript.object);
                        if (!array) {
                            return std::unexpected(array.error());
                        }
                        llvm::Type* array_type = lower_type(*object_type, context, class_types);
                        if (!array_type || !array_type->isArrayTy()) {
                            return std::unexpected(unsupported("Invalid array type in subscript"));
                        }
                        llvm::Value* zero = pointer_index_constant(module, context, 0);
                        auto normalized_index = normalize_gep_index(*index, subscript.index);
                        if (!normalized_index) {
                            return std::unexpected(normalized_index.error());
                        }
                        const std::array<llvm::Value*, 2> indices{zero, *normalized_index};
                        element_address = builder.CreateInBoundsGEP(array_type, array->first, indices, "array.element.addr");
                    } else {
                        if (object_type->pointer_depth == 0) {
                            return std::unexpected(unsupported("Subscript requires an array or pointer operand"));
                        }
                        --object_type->pointer_depth;
                        llvm::Type* element_type = lower_type(*object_type, context, class_types);
                        if (!element_type) {
                            return std::unexpected(unsupported("Unsupported subscript element type"));
                        }
                        auto pointer = emit(subscript.object, nullptr);
                        if (!pointer) {
                            return std::unexpected(pointer.error());
                        }
                        auto normalized_index = normalize_gep_index(*index, subscript.index);
                        if (!normalized_index) {
                            return std::unexpected(normalized_index.error());
                        }
                        element_address =
                            builder.CreateInBoundsGEP(element_type, *pointer, *normalized_index, "pointer.element.addr");
                    }
                    auto value_type = type_of(id);
                    if (!value_type) {
                        return std::unexpected(value_type.error());
                    }
                    return std::pair<llvm::Value*, intermediate::TypeSyntax>{element_address, *value_type};
                }
                if (!ast.is<intermediate::MemberExpr>(id)) {
                    return std::unexpected(unsupported("Assignment target is not an lvalue"));
                }
                const auto& member = ast.get<intermediate::MemberExpr>(id);
                auto object_type = type_of(member.object);
                if (!object_type) {
                    return std::unexpected(object_type.error());
                }
                llvm::Value* object_pointer = nullptr;
                if (member.through_pointer) {
                    auto pointer = emit(member.object, nullptr);
                    if (!pointer) {
                        return std::unexpected(pointer.error());
                    }
                    object_pointer = *pointer;
                    --object_type->pointer_depth;
                } else {
                    auto object_lvalue = emit_lvalue(member.object);
                    if (!object_lvalue) {
                        return std::unexpected(object_lvalue.error());
                    }
                    object_pointer = object_lvalue->first;
                }
                const intermediate::ClassDecl* declaration = class_declaration(object_type->symbol);
                const auto path = declaration ? member_path(*declaration, member.member, member.access) : std::nullopt;
                const auto llvm_class = class_types.find(object_type->symbol);
                if (!declaration || !path || llvm_class == class_types.end()) {
                    return std::unexpected(
                        unsupported("Unknown class member: " + std::string(interner.find(member.member))));
                }
                llvm::StructType* current_type = llvm_class->second;
                llvm::Value* field = object_pointer;
                const intermediate::ClassDecl* current_decl = declaration;
                for (usize index : *path) {
                    field = builder.CreateStructGEP(current_type, field, static_cast<unsigned>(index), "member.base");
                    if (index < current_decl->base_classes.size()) {
                        current_decl = class_declaration(current_decl->base_classes[index].type.symbol);
                        if (!current_decl) return std::unexpected(unsupported("Missing base class during member access"));
                        current_type = class_types.at(current_decl->symbol);
                    }
                }
                auto field_type = type_of(id);
                if (!field_type) {
                    return std::unexpected(field_type.error());
                }
                return std::pair<llvm::Value*, intermediate::TypeSyntax>{field, *field_type};
            };
            emit = [&](intermediate::Expr::ID id, llvm::Type* expected) -> core::Result<llvm::Value*> {
                const bool expected_slice =
                    expected && expected->isStructTy() && llvm::cast<llvm::StructType>(expected)->hasName() &&
                    llvm::cast<llvm::StructType>(expected)->getName().starts_with("__cinnabar.slice.");
                if (expected_slice) {
                    auto source_type = type_of(id);
                    if (source_type && !source_type->array_extents.empty() && !source_type->qualifiers.is_slice()) {
                        auto array = emit_lvalue(id);
                        if (!array) {
                            return std::unexpected(array.error());
                        }
                        llvm::Type* array_type = lower_type(*source_type, context, class_types);
                        if (!array_type || !array_type->isArrayTy()) {
                            return std::unexpected(unsupported("Invalid array-to-slice conversion"));
                        }
                        intermediate::TypeSyntax element_syntax = *source_type;
                        const usize length = element_syntax.array_extents.front();
                        element_syntax.array_extents.erase(element_syntax.array_extents.begin());
                        llvm::Type* element_type = lower_type(element_syntax, context, class_types);
                        if (!element_type) {
                            return std::unexpected(unsupported("Invalid slice element type"));
                        }
                        const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0),
                                                                  pointer_index_constant(module, context, 0)};
                        llvm::Value* data = builder.CreateInBoundsGEP(array_type, array->first, indices, "slice.data");
                        llvm::Value* result = llvm::UndefValue::get(expected);
                        result = builder.CreateInsertValue(result, data, 0, "slice.with.data");
                        const auto usize_type = core::find_integer_type(BuiltinType::usize);
                        if (!usize_type) {
                            return std::unexpected(unsupported("Missing usize type"));
                        }
                        llvm::Value* count =
                            llvm::ConstantInt::get(llvm::IntegerType::get(context, usize_type->bit_width), length);
                        return builder.CreateInsertValue(result, count, 1, "slice.with.length");
                    }
                }
                if (ast.is<intermediate::BooleanExpr>(id)) {
                    llvm::Value* value = llvm::ConstantInt::getBool(context, ast.get<intermediate::BooleanExpr>(id).value);
                    if (expected && value->getType() != expected) {
                        if (expected->isIntegerTy()) {
                            return builder.CreateIntCast(value, expected, false, "bool.cast");
                        }
                        return std::unexpected(unsupported("Boolean literal type mismatch"));
                    }
                    return value;
                }
                if (ast.is<intermediate::NullptrExpr>(id)) {
                    if (!expected || !expected->isPointerTy()) {
                        return std::unexpected(unsupported("nullptr requires a pointer context"));
                    }
                    return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(expected));
                }
                if (ast.is<intermediate::NewExpr>(id)) {
                    return std::unexpected(unsupported("new-expression lowering is not implemented yet"));
                }
                if (ast.is<intermediate::IntegerExpr>(id)) {
                    const u64 literal = ast.get<intermediate::IntegerExpr>(id).value;
                    const unsigned width = expected && expected->isIntegerTy()
                                               ? llvm::cast<llvm::IntegerType>(expected)->getBitWidth()
                                               : static_cast<unsigned>(std::max(1, std::bit_width(literal) + 1));
                    llvm::Type* type = llvm::IntegerType::get(context, width);
                    return llvm::ConstantInt::get(type, literal);
                }
                if (ast.is<intermediate::IntegerMetaValueExpr>(id)) {
                    const auto& meta = ast.get<intermediate::IntegerMetaValueExpr>(id);
                    const auto integer_type = core::find_integer_type(meta.type);
                    if (!integer_type) {
                        return std::unexpected(unsupported("Invalid integer primitive meta value type"));
                    }
                    llvm::APInt value(integer_type->bit_width, 0);
                    if (meta.is_max) {
                        value = integer_type->is_signed ? llvm::APInt::getSignedMaxValue(integer_type->bit_width)
                                                        : llvm::APInt::getMaxValue(integer_type->bit_width);
                    } else if (integer_type->is_signed) {
                        value = llvm::APInt::getSignedMinValue(integer_type->bit_width);
                    }
                    return llvm::ConstantInt::get(context, value);
                }
                if (ast.is<intermediate::TypeTraitExpr>(id)) {
                    const auto& trait = ast.get<intermediate::TypeTraitExpr>(id);
                    llvm::Type* operand_type = lower_type(trait.type, context, class_types);
                    if (!operand_type->isSized()) {
                        return std::unexpected(unsupported("sizeof and alignof require a complete object type"));
                    }
                    const llvm::DataLayout& layout = module.getDataLayout();
                    const u64 value = trait.kind == intermediate::TypeTraitExpr::Kind::size
                                          ? layout.getTypeAllocSize(operand_type).getFixedValue()
                                          : layout.getABITypeAlign(operand_type).value();
                    const auto usize_type = core::find_integer_type(BuiltinType::usize);
                    if (!usize_type) return std::unexpected(unsupported("Missing usize type"));
                    llvm::Type* result_type = llvm::IntegerType::get(context, usize_type->bit_width);
                    return llvm::ConstantInt::get(result_type, value);
                }
                if (ast.is<intermediate::StringExpr>(id)) {
                    llvm::Value* value = lower_string(interner.find(ast.get<intermediate::StringExpr>(id).value), module);
                    if (expected && value->getType() != expected) {
                        return std::unexpected(unsupported("String literal does not match the expected pointer type"));
                    }
                    return value;
                }
                if (ast.is<intermediate::CastExpr>(id)) {
                    const auto& cast = ast.get<intermediate::CastExpr>(id);
                    auto operand = emit(cast.operand, nullptr);
                    if (!operand) {
                        return std::unexpected(operand.error());
                    }
                    llvm::Value* value = *operand;
                    llvm::Type* target_type = lower_type(cast.target_type, context, class_types);
                    if (value->getType()->isPointerTy() && target_type->isPointerTy()) {
                        if (expected && expected != target_type) {
                            return std::unexpected(unsupported("Cast result type mismatch"));
                        }
                        return value;
                    }
                    const unsigned pointer_width = module.getDataLayout().getPointerSizeInBits(0);
                    if (value->getType()->isPointerTy() && target_type->isIntegerTy() &&
                        cast.target_type.builtin == BuiltinType::usize &&
                        llvm::cast<llvm::IntegerType>(target_type)->getBitWidth() == pointer_width) {
                        llvm::Value* result = builder.CreatePtrToInt(value, target_type, "pointer.to.usize");
                        if (expected && expected != target_type) {
                            return std::unexpected(unsupported("Cast result type mismatch"));
                        }
                        return result;
                    }
                    if (value->getType()->isIntegerTy() && target_type->isPointerTy() && type_of(cast.operand) &&
                        type_of(cast.operand)->builtin == BuiltinType::usize &&
                        llvm::cast<llvm::IntegerType>(value->getType())->getBitWidth() == pointer_width) {
                        llvm::Value* result = builder.CreateIntToPtr(value, target_type, "usize.to.pointer");
                        if (expected && expected != target_type) {
                            return std::unexpected(unsupported("Cast result type mismatch"));
                        }
                        return result;
                    }
                    if (expected && expected != target_type) {
                        return std::unexpected(unsupported("Cast result type mismatch"));
                    }
                    return std::unexpected(unsupported("Unsupported explicit cast conversion"));
                }
                if (ast.is<intermediate::NameExpr>(id)) {
                    const std::string name(interner.find(ast.get<intermediate::NameExpr>(id).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) {
                        return std::unexpected(unsupported("Unknown local variable: " + name));
                    }
                    llvm::Type* type = lower_type(local->second.type, context, class_types);
                    if (expected && expected != type) {
                        return std::unexpected(unsupported("Local type mismatch: " + name));
                    }
                    return builder.CreateLoad(type, local->second.slot, "load." + std::to_string(temporary_index++));
                }
                if (ast.is<intermediate::OperatorCallExpr>(id)) {
                    const auto& call = ast.get<intermediate::OperatorCallExpr>(id);
                    if (!call.selected_function) {
                        return std::unexpected(unsupported("Explicit operator call has no selected overload"));
                    }
                    const std::string* name = find_function_link_name(*call.selected_function);
                    llvm::Function* target = name ? module.getFunction(*name) : nullptr;
                    if (!target) {
                        return std::unexpected(unsupported("Selected operator overload is missing from the module"));
                    }
                    std::vector<intermediate::Expr::ID> operands;
                    if (call.receiver) {
                        operands.push_back(*call.receiver);
                    }
                    operands.insert(operands.end(), call.arguments.begin(), call.arguments.end());
                    if (operands.size() != target->arg_size()) {
                        return std::unexpected(unsupported("Selected operator overload arity mismatch"));
                    }
                    const intermediate::FunctionDecl* declaration = find_function_declaration(*call.selected_function);
                    if (!declaration || declaration->parameters.size() != operands.size()) {
                        return std::unexpected(unsupported("Selected operator parameter metadata is missing"));
                    }
                    std::vector<llvm::Value*> arguments;
                    for (usize index = 0; index < operands.size(); ++index) {
                        const bool object_parameter = index == 0 && declaration->has_object_parameter;
                        if (object_parameter && call.receiver_through_pointer) {
                            auto pointer =
                                emit(operands[index], target->getFunctionType()->getParamType(static_cast<unsigned>(index)));
                            if (!pointer) {
                                return std::unexpected(pointer.error());
                            }
                            arguments.push_back(*pointer);
                        } else if (object_parameter ||
                                   (declaration->parameters[index].type.qualifiers.has_mutable_access() &&
                                    !declaration->parameters[index].type.qualifiers.is_slice())) {
                            auto location = emit_lvalue(operands[index]);
                            if (!location) {
                                return std::unexpected(location.error());
                            }
                            arguments.push_back(location->first);
                        } else {
                            auto value = emit_integer_conversion(
                                operands[index], declaration->parameters[index].type,
                                target->getFunctionType()->getParamType(static_cast<unsigned>(index)));
                            if (!value) {
                                return std::unexpected(value.error());
                            }
                            arguments.push_back(*value);
                        }
                    }
                    const std::string call_name = target->getReturnType()->isVoidTy() ? "" : "operator.call";
                    llvm::Value* result = builder.CreateCall(target, arguments, call_name);
                    if (expected && result->getType() != expected) {
                        return std::unexpected(unsupported("Operator call result type mismatch"));
                    }
                    return result;
                }
                if (ast.is<intermediate::MemberExpr>(id)) {
                    auto location = emit_lvalue(id);
                    if (!location) {
                        return std::unexpected(location.error());
                    }
                    llvm::Type* type = lower_type(location->second, context, class_types);
                    llvm::Value* value =
                        builder.CreateLoad(type, location->first, "member." + std::to_string(temporary_index++));
                    if (expected && value->getType() != expected) {
                        return std::unexpected(unsupported("Member expression type mismatch"));
                    }
                    return value;
                }
                if (ast.is<intermediate::SubscriptExpr>(id)) {
                    auto location = emit_lvalue(id);
                    if (!location) {
                        return std::unexpected(location.error());
                    }
                    llvm::Type* type = lower_type(location->second, context, class_types);
                    llvm::Value* value =
                        builder.CreateLoad(type, location->first, "element." + std::to_string(temporary_index++));
                    if (expected && value->getType() != expected) {
                        return std::unexpected(unsupported("Subscript expression type mismatch"));
                    }
                    return value;
                }
                if (ast.is<intermediate::UnaryExpr>(id)) {
                    const auto& expression = ast.get<intermediate::UnaryExpr>(id);
                    using Kind = frontend::Token::Kind;
                    if (expression.operation == Kind::punc_dollar) {
                        auto operand_type = type_of(expression.operand);
                        if (expression.member_relocation) {
                            const intermediate::MemberRelocationPlan& plan = *expression.member_relocation;
                            intermediate::Expr::ID root_identity = plan.selected_member;
                            while (ast.is<intermediate::MemberExpr>(root_identity)) {
                                root_identity = ast.get<intermediate::MemberExpr>(root_identity).object;
                            }
                            if (!ast.is<intermediate::MemberExpr>(plan.selected_member) ||
                                root_identity.kind != plan.root_identity.kind ||
                                root_identity.index != plan.root_identity.index) {
                                return std::unexpected(unsupported("Member relocation plan has an inconsistent root"));
                            }
                            auto field = emit_lvalue(plan.selected_member);
                            if (!field) {
                                return std::unexpected(field.error());
                            }
                            llvm::Type* value_type = lower_type(field->second, context, class_types);
                            if (!value_type || !value_type->isFirstClassType()) {
                                return std::unexpected(unsupported("Member relocation requires a scalar or pointer field"));
                            }
                            llvm::AllocaInst* replacement_storage = create_entry_alloca(value_type, "member.replacement");
                            llvm::AllocaInst* result_storage = create_entry_alloca(value_type, "member.extracted");
                            builder.CreateStore(llvm::Constant::getNullValue(value_type), replacement_storage);
                            llvm::Value* source = builder.CreateLoad(value_type, field->first, "member.source");
                            builder.CreateStore(source, result_storage);
                            llvm::Value* replacement =
                                builder.CreateLoad(value_type, replacement_storage, "member.replacement.value");
                            builder.CreateStore(replacement, field->first);
                            llvm::Value* result = builder.CreateLoad(value_type, result_storage, "member.result");
                            if (expected && result->getType() != expected) {
                                return std::unexpected(unsupported("Member relocation result type mismatch"));
                            }
                            return result;
                        }
                        if (!operand_type || operand_type->array_extents.empty()) {
                            return std::unexpected(unsupported("Relocation is currently supported for arrays only"));
                        }
                        return emit(expression.operand, expected);
                    }
                    const intermediate::FunctionDecl* selected_operator = nullptr;
                    if (expression.selected_function) {
                        selected_operator = find_function_declaration(*expression.selected_function);
                    }
                    if (selected_operator &&
                        (!selected_operator->operator_kind || *selected_operator->operator_kind != expression.operation ||
                         selected_operator->parameters.size() != 1)) {
                        selected_operator = nullptr;
                    }
                    if (selected_operator) {
                        const intermediate::FunctionDecl& candidate = *selected_operator;
                        const auto& parameter_type = candidate.parameters.front().type;
                        bool matches = false;
                        const bool requires_mutable = candidate.has_object_parameter
                                                          ? candidate.object_is_mutable
                                                          : parameter_type.qualifiers.has_mutable_access();
                        if (ast.is<intermediate::IntegerExpr>(expression.operand)) {
                            const auto integer_type = core::find_integer_type(parameter_type.builtin);
                            matches =
                                !requires_mutable && parameter_type.pointer_depth == 0 && integer_type &&
                                integer_type->can_represent(ast.get<intermediate::IntegerExpr>(expression.operand).value);
                        } else if (ast.is<intermediate::BooleanExpr>(expression.operand)) {
                            matches = !requires_mutable && parameter_type.builtin == BuiltinType::bool_type &&
                                      parameter_type.pointer_depth == 0;
                        } else {
                            auto operand_type = type_of(expression.operand);
                            matches = operand_type && operand_type->same_base_type(parameter_type) &&
                                      operand_type->pointer_depth == parameter_type.pointer_depth;
                            if (matches && requires_mutable) {
                                const bool lvalue =
                                    ast.is<intermediate::NameExpr>(expression.operand) ||
                                    ast.is<intermediate::MemberExpr>(expression.operand) ||
                                    ast.is<intermediate::SubscriptExpr>(expression.operand) ||
                                    (ast.is<intermediate::UnaryExpr>(expression.operand) &&
                                     ast.get<intermediate::UnaryExpr>(expression.operand).operation == Kind::punc_star);
                                matches = lvalue &&
                                          operand_type->binding_constness != intermediate::BindingConstness::const_binding &&
                                          !(operand_type->qualifiers.object_is_const() && operand_type->pointer_depth == 0);
                            }
                        }
                        if (!matches) {
                            selected_operator = nullptr;
                        }
                    }
                    if (selected_operator) {
                        const std::string* selected_name = find_function_link_name(*expression.selected_function);
                        if (!selected_name) {
                            return std::unexpected(unsupported("Selected unary operator metadata is missing"));
                        }
                        const std::string& name = *selected_name;
                        llvm::Function* target = module.getFunction(name);
                        if (!target) {
                            return std::unexpected(unsupported("Missing unary operator function: " + name));
                        }
                        llvm::Value* argument = nullptr;
                        if (selected_operator->has_object_parameter ||
                            (selected_operator->parameters.front().type.qualifiers.has_mutable_access() &&
                             !selected_operator->parameters.front().type.qualifiers.is_slice())) {
                            auto location = emit_lvalue(expression.operand);
                            if (!location) {
                                return std::unexpected(location.error());
                            }
                            argument = location->first;
                        } else {
                            auto value =
                                emit_integer_conversion(expression.operand, selected_operator->parameters.front().type,
                                                        target->getFunctionType()->getParamType(0));
                            if (!value) {
                                return std::unexpected(value.error());
                            }
                            argument = *value;
                        }
                        llvm::Value* result = builder.CreateCall(target, {argument}, "operator.call");
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Operator result type does not match its context"));
                        }
                        return result;
                    }
                    auto builtin_operand_type = type_of(expression.operand);
                    if (!builtin_operand_type) {
                        return std::unexpected(builtin_operand_type.error());
                    }
                    if (expression.operation != Kind::punc_star && expression.operation != Kind::punc_ampersand &&
                        builtin_operand_type->pointer_depth == 0 &&
                        !core::find_integer_type(builtin_operand_type->builtin) &&
                        builtin_operand_type->builtin != BuiltinType::bool_type) {
                        return std::unexpected(unsupported("No matching overload for this unary operator"));
                    }
                    if (expression.operation == Kind::punc_star) {
                        auto location = emit_lvalue(id);
                        if (!location) {
                            return std::unexpected(location.error());
                        }
                        llvm::Type* type = lower_type(location->second, context, class_types);
                        llvm::Value* result = builder.CreateLoad(type, location->first, "indirect.value");
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Indirection expression type mismatch"));
                        }
                        return result;
                    }
                    if (expression.operation == Kind::punc_ampersand) {
                        auto location = emit_lvalue(expression.operand);
                        if (!location) {
                            return std::unexpected(location.error());
                        }
                        return location->first;
                    }
                    if (expression.operation == Kind::punc_plusplus || expression.operation == Kind::punc_minusminus) {
                        auto location = emit_lvalue(expression.operand);
                        if (!location) {
                            return std::unexpected(location.error());
                        }
                        llvm::Type* type = lower_type(location->second, context, class_types);
                        llvm::Value* previous = builder.CreateLoad(type, location->first, "increment.old");
                        llvm::Value* updated = nullptr;
                        if (type->isIntegerTy()) {
                            llvm::Value* one = llvm::ConstantInt::get(type, 1);
                            const auto integer_type = core::find_integer_type(location->second.builtin);
                            const bool signed_operation = integer_type && integer_type->is_signed;
                            updated = expression.operation == Kind::punc_plusplus
                                          ? builder.CreateAdd(previous, one, "increment", false, signed_operation)
                                          : builder.CreateSub(previous, one, "decrement", false, signed_operation);
                        } else if (type->isPointerTy()) {
                            auto pointer_type = type_of(expression.operand);
                            if (!pointer_type || pointer_type->pointer_depth == 0) {
                                return std::unexpected(unsupported("Pointer increment requires a complete object pointer"));
                            }
                            --pointer_type->pointer_depth;
                            llvm::Type* element_type = lower_type(*pointer_type, context, class_types);
                            if (!element_type || element_type->isVoidTy()) {
                                return std::unexpected(unsupported("Pointer increment requires a complete object pointer"));
                            }
                            llvm::Value* offset = signed_pointer_index_constant(
                                module, context, expression.operation == Kind::punc_plusplus ? 1 : -1);
                            updated = builder.CreateGEP(element_type, previous, offset, "pointer.increment");
                        } else {
                            return std::unexpected(unsupported("Increment requires an integer or object pointer"));
                        }
                        builder.CreateStore(updated, location->first);
                        llvm::Value* result = expression.is_postfix ? previous : updated;
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Increment expression type mismatch"));
                        }
                        return result;
                    }
                    auto operand = emit(expression.operand, nullptr);
                    if (!operand) {
                        return std::unexpected(operand.error());
                    }
                    llvm::Value* result = nullptr;
                    switch (expression.operation) {
                    case Kind::punc_plus:
                        result = *operand;
                        break;
                    case Kind::punc_minus: {
                        const auto operand_type = type_of(expression.operand);
                        const auto integer_type =
                            operand_type ? core::find_integer_type(operand_type->builtin) : std::nullopt;
                        result = integer_type && integer_type->is_signed ? builder.CreateNSWNeg(*operand, "neg")
                                                                         : builder.CreateNeg(*operand, "neg");
                        break;
                    }
                    case Kind::punc_tilde:
                        result = builder.CreateNot(*operand, "not");
                        break;
                    case Kind::punc_exclamation: {
                        if ((*operand)->getType()->isPointerTy()) {
                            result = builder.CreateIsNull(*operand, "logical.not");
                        } else if ((*operand)->getType()->isIntegerTy()) {
                            auto* zero = llvm::ConstantInt::get((*operand)->getType(), 0);
                            result = builder.CreateICmpEQ(*operand, zero, "logical.not");
                        } else {
                            return std::unexpected(unsupported("Logical negation requires a scalar operand"));
                        }
                        break;
                    }
                    default:
                        return std::unexpected(unsupported("Unsupported unary operator"));
                    }
                    if (expected && result->getType() != expected) {
                        if (result->getType()->isIntegerTy() && expected->isIntegerTy()) {
                            result = builder.CreateIntCast(result, expected, true, "int.cast");
                        } else {
                            return std::unexpected(unsupported("Unary expression type mismatch"));
                        }
                    }
                    return result;
                }
                if (ast.is<intermediate::AssignmentExpr>(id)) {
                    const auto& assignment = ast.get<intermediate::AssignmentExpr>(id);
                    auto location = emit_lvalue(assignment.target);
                    if (!location) {
                        return std::unexpected(location.error());
                    }
                    if (assignment.selected_function) {
                        const std::string* name = find_function_link_name(*assignment.selected_function);
                        const intermediate::FunctionDecl* declaration =
                            find_function_declaration(*assignment.selected_function);
                        llvm::Function* target = name ? module.getFunction(*name) : nullptr;
                        if (!target || !declaration || !declaration->has_object_parameter || target->arg_size() != 2) {
                            return std::unexpected(unsupported(std::string("Selected assignment operator has invalid call metadata: target=") +
                                                              (target ? "yes" : "no") + ", declaration=" +
                                                              (declaration ? "yes" : "no") + ", object=" +
                                                              (declaration && declaration->has_object_parameter ? "yes" : "no") +
                                                              ", arity=" + (target ? std::to_string(target->arg_size()) : "n/a")));
                        }
                        llvm::Value* right = nullptr;
                        if (ast.is<intermediate::IntegerExpr>(assignment.value)) {
                            llvm::Type* right_type = target->getFunctionType()->getParamType(1);
                            auto converted = emit_integer_conversion(assignment.value, declaration->parameters[1].type,
                                                                    right_type);
                            if (!converted) return std::unexpected(converted.error());
                            right = *converted;
                        } else {
                            auto emitted = emit(assignment.value, target->getFunctionType()->getParamType(1));
                            if (!emitted) return std::unexpected(emitted.error());
                            right = *emitted;
                        }
                        llvm::Value* result = builder.CreateCall(target, {location->first, right}, "assign.overload");
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Assignment operator result type mismatch"));
                        }
                        return result;
                    }
                    llvm::Type* type = lower_type(location->second, context, class_types);
                    core::Result<llvm::Value*> value = std::unexpected(unsupported("Could not lower assignment value"));
                    if (assignment.operation == frontend::Token::Kind::punc_equal ||
                        ast.is<intermediate::IntegerExpr>(assignment.value)) {
                        value = emit_integer_conversion(assignment.value, location->second, type);
                    } else {
                        value = emit(assignment.value, nullptr);
                    }
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    llvm::Value* stored_value = *value;
                    if (assignment.operation != frontend::Token::Kind::punc_equal) {
                        auto* current = builder.CreateLoad(type, location->first, "assign.current");
                        const auto integer_type = core::find_integer_type(location->second.builtin);
                        const bool signed_operation = integer_type && integer_type->is_signed;
                        using Kind = frontend::Token::Kind;
                        switch (assignment.operation) {
                        case Kind::punc_plusequal:
                            stored_value = builder.CreateAdd(current, *value, "add.assign", false, signed_operation);
                            break;
                        case Kind::punc_minusequal:
                            stored_value = builder.CreateSub(current, *value, "sub.assign", false, signed_operation);
                            break;
                        case Kind::punc_starequal:
                            stored_value = builder.CreateMul(current, *value, "mul.assign", false, signed_operation);
                            break;
                        case Kind::punc_slashequal:
                            stored_value = signed_operation ? builder.CreateSDiv(current, *value, "div.assign")
                                                            : builder.CreateUDiv(current, *value, "div.assign");
                            break;
                        case Kind::punc_percentequal:
                            stored_value = signed_operation ? builder.CreateSRem(current, *value, "rem.assign")
                                                            : builder.CreateURem(current, *value, "rem.assign");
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
                            stored_value = signed_operation ? builder.CreateAShr(current, *value, "shr.assign")
                                                            : builder.CreateLShr(current, *value, "shr.assign");
                            break;
                        default:
                            return std::unexpected(unsupported("Unsupported compound assignment"));
                        }
                    }
                    builder.CreateStore(stored_value, location->first);
                    if (expected && stored_value->getType() != expected) {
                        return std::unexpected(unsupported("Assignment result type mismatch"));
                    }
                    return stored_value;
                }
                if (ast.is<intermediate::ConditionalExpr>(id)) {
                    const auto& expression = ast.get<intermediate::ConditionalExpr>(id);
                    auto condition = emit(expression.condition, nullptr);
                    if (!condition) {
                        return std::unexpected(condition.error());
                    }
                    if (!(*condition)->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("A conditional expression requires an integer condition"));
                    }
                    llvm::Value* condition_value = *condition;
                    if (!condition_value->getType()->isIntegerTy(1)) {
                        auto* zero = llvm::ConstantInt::get(condition_value->getType(), 0);
                        condition_value = builder.CreateICmpNE(condition_value, zero, "condition");
                    }

                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* when_true_block = llvm::BasicBlock::Create(context, "conditional.true", parent);
                    auto* when_false_block = llvm::BasicBlock::Create(context, "conditional.false", parent);
                    auto* merge_block = llvm::BasicBlock::Create(context, "conditional.merge", parent);
                    builder.CreateCondBr(condition_value, when_true_block, when_false_block);

                    builder.SetInsertPoint(when_true_block);
                    auto when_true = emit(expression.when_true, expected);
                    if (!when_true) {
                        return std::unexpected(when_true.error());
                    }
                    llvm::Type* result_type = expected ? expected : (*when_true)->getType();
                    if ((*when_true)->getType() != result_type) {
                        return std::unexpected(unsupported("The true branch of a conditional has the wrong type"));
                    }
                    auto* true_end = builder.GetInsertBlock();
                    builder.CreateBr(merge_block);

                    builder.SetInsertPoint(when_false_block);
                    auto when_false = emit(expression.when_false, result_type);
                    if (!when_false) {
                        return std::unexpected(when_false.error());
                    }
                    if ((*when_false)->getType() != result_type) {
                        return std::unexpected(unsupported("The false branch of a conditional has the wrong type"));
                    }
                    auto* false_end = builder.GetInsertBlock();
                    builder.CreateBr(merge_block);

                    builder.SetInsertPoint(merge_block);
                    auto* result = builder.CreatePHI(result_type, 2, "conditional.result");
                    result->addIncoming(*when_true, true_end);
                    result->addIncoming(*when_false, false_end);
                    return result;
                }
                if (ast.is<intermediate::BinaryExpr>(id)) {
                    const auto& expression = ast.get<intermediate::BinaryExpr>(id);
                    const auto operation = expression.operation;
                    const auto matches_operator_operand = [&](intermediate::Expr::ID operand,
                                                              const intermediate::TypeSyntax& parameter_type,
                                                              bool requires_mutable) {
                        if (ast.is<intermediate::IntegerExpr>(operand)) {
                            const auto integer_type = core::find_integer_type(parameter_type.builtin);
                            return !requires_mutable && parameter_type.pointer_depth == 0 && integer_type &&
                                   integer_type->can_represent(ast.get<intermediate::IntegerExpr>(operand).value);
                        }
                        if (ast.is<intermediate::BooleanExpr>(operand)) {
                            return !requires_mutable && parameter_type.builtin == BuiltinType::bool_type &&
                                   parameter_type.pointer_depth == 0;
                        }
                        auto operand_type = type_of(operand);
                        const bool same = operand_type && operand_type->same_base_type(parameter_type) &&
                                          operand_type->pointer_depth == parameter_type.pointer_depth;
                        if (!same || !requires_mutable) {
                            return same;
                        }
                        const bool lvalue =
                            ast.is<intermediate::NameExpr>(operand) || ast.is<intermediate::MemberExpr>(operand) ||
                            ast.is<intermediate::SubscriptExpr>(operand) ||
                            (ast.is<intermediate::UnaryExpr>(operand) &&
                             ast.get<intermediate::UnaryExpr>(operand).operation == frontend::Token::Kind::punc_star);
                        return lvalue && operand_type->binding_constness != intermediate::BindingConstness::const_binding &&
                               !(operand_type->qualifiers.object_is_const() && operand_type->pointer_depth == 0);
                    };
                    const intermediate::FunctionDecl* selected_operator = nullptr;
                    if (expression.selected_function) {
                        selected_operator = find_function_declaration(*expression.selected_function);
                    }
                    if (selected_operator &&
                        (!selected_operator->operator_kind || *selected_operator->operator_kind != operation ||
                         selected_operator->parameters.size() != 2)) {
                        selected_operator = nullptr;
                    }
                    if (selected_operator) {
                        const intermediate::FunctionDecl& candidate = *selected_operator;
                        const bool left_mutable = candidate.has_object_parameter
                                                      ? candidate.object_is_mutable
                                                      : candidate.parameters[0].type.qualifiers.has_mutable_access();
                        if (!matches_operator_operand(expression.left, candidate.parameters[0].type, left_mutable) ||
                            !matches_operator_operand(expression.right, candidate.parameters[1].type,
                                                      candidate.parameters[1].type.qualifiers.has_mutable_access())) {
                            selected_operator = nullptr;
                        }
                    }
                    if (selected_operator) {
                        const std::string* selected_name = find_function_link_name(*expression.selected_function);
                        if (!selected_name) {
                            return std::unexpected(unsupported("Selected binary operator metadata is missing"));
                        }
                        const std::string& name = *selected_name;
                        llvm::Function* target = module.getFunction(name);
                        if (!target) {
                            return std::unexpected(unsupported("Missing binary operator function: " + name));
                        }
                        std::vector<llvm::Value*> arguments;
                        for (usize index = 0; index < 2; ++index) {
                            const intermediate::Expr::ID operand = index == 0 ? expression.left : expression.right;
                            llvm::Value* argument = nullptr;
                            if ((index == 0 && selected_operator->has_object_parameter) ||
                                (selected_operator->parameters[index].type.qualifiers.has_mutable_access() &&
                                 !selected_operator->parameters[index].type.qualifiers.is_slice())) {
                                auto location = emit_lvalue(operand);
                                if (!location) {
                                    return std::unexpected(location.error());
                                }
                                argument = location->first;
                            } else {
                                auto value = emit_integer_conversion(
                                    operand, selected_operator->parameters[index].type,
                                    target->getFunctionType()->getParamType(static_cast<unsigned>(index)));
                                if (!value) {
                                    return std::unexpected(value.error());
                                }
                                argument = *value;
                            }
                            arguments.push_back(argument);
                        }
                        const std::string call_name = target->getReturnType()->isVoidTy() ? "" : "operator.call";
                        llvm::Value* result = builder.CreateCall(target, arguments, call_name);
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Operator result type does not match its context"));
                        }
                        return result;
                    }
                    if (operation == frontend::Token::Kind::punc_comma) {
                        auto discarded = emit(expression.left, nullptr);
                        if (!discarded) {
                            return std::unexpected(discarded.error());
                        }
                        return emit(expression.right, expected);
                    }
                    if (operation == frontend::Token::Kind::punc_minus) {
                        const auto left_type = type_of(expression.left);
                        const auto right_type = type_of(expression.right);
                        if (left_type && right_type && left_type->pointer_depth > 0 && right_type->pointer_depth > 0) {
                            const bool same_pointer_type =
                                left_type->same_base_type(*right_type) &&
                                left_type->pointer_depth == right_type->pointer_depth &&
                                left_type->qualifiers.object_is_const() == right_type->qualifiers.object_is_const();
                            if (!same_pointer_type || left_type->builtin == BuiltinType::void_type) {
                                return std::unexpected(
                                    unsupported("Pointer subtraction requires matching pointers to an object type"));
                            }
                            auto left = emit(expression.left, nullptr);
                            if (!left) {
                                return std::unexpected(left.error());
                            }
                            auto right = emit(expression.right, nullptr);
                            if (!right) {
                                return std::unexpected(right.error());
                            }
                            intermediate::TypeSyntax element_type = *left_type;
                            --element_type.pointer_depth;
                            llvm::Type* element_llvm_type = lower_type(element_type, context, class_types);
                            if (!element_llvm_type || !element_llvm_type->isSized()) {
                                return std::unexpected(
                                    unsupported("Pointer subtraction requires a complete pointed-to type"));
                            }
                            const llvm::DataLayout& layout = module.getDataLayout();
                            const unsigned pointer_width = layout.getPointerSizeInBits(0);
                            llvm::Type* pointer_integer_type = llvm::IntegerType::get(context, pointer_width);
                            llvm::Value* left_address =
                                builder.CreatePtrToInt(*left, pointer_integer_type, "pointer.difference.left");
                            llvm::Value* right_address =
                                builder.CreatePtrToInt(*right, pointer_integer_type, "pointer.difference.right");
                            llvm::Value* byte_difference =
                                builder.CreateSub(left_address, right_address, "pointer.difference.bytes");
                            const llvm::TypeSize element_size = layout.getTypeAllocSize(element_llvm_type);
                            if (element_size.isScalable()) {
                                return std::unexpected(
                                    unsupported("Pointer subtraction does not support scalable element types"));
                            }
                            const u64 size = element_size.getFixedValue();
                            if (size == 0) {
                                return std::unexpected(unsupported("Pointer element type has zero size"));
                            }
                            llvm::Value* difference = byte_difference;
                            if (size != 1) {
                                llvm::Value* divisor = llvm::ConstantInt::get(pointer_integer_type, size);
                                difference = builder.CreateSDiv(byte_difference, divisor, "pointer.difference");
                            }
                            llvm::Type* result_type =
                                lower_type(intermediate::TypeSyntax{BuiltinType::ptrdiff}, context, class_types);
                            if (!result_type || !result_type->isIntegerTy()) {
                                return std::unexpected(unsupported("Unsupported ptrdiff representation"));
                            }
                            if (difference->getType() != result_type) {
                                difference =
                                    builder.CreateSExtOrTrunc(difference, result_type, "pointer.difference.converted");
                            }
                            if (expected && expected != result_type) {
                                return std::unexpected(unsupported("Pointer difference result type mismatch"));
                            }
                            return difference;
                        }
                    }
                    const bool logical = is_logical_operator(operation);
                    const bool comparison = is_comparison_operator(operation);
                    if (logical) {
                        auto left = emit(expression.left, nullptr);
                        if (!left) {
                            return std::unexpected(left.error());
                        }
                        llvm::Value* left_condition = nullptr;
                        if ((*left)->getType()->isIntegerTy()) {
                            left_condition = (*left)->getType()->isIntegerTy(1)
                                                 ? *left
                                                 : builder.CreateICmpNE(*left, llvm::ConstantInt::get((*left)->getType(), 0),
                                                                        "logical.lhs");
                        } else if ((*left)->getType()->isPointerTy()) {
                            left_condition = builder.CreateIsNotNull(*left, "logical.lhs");
                        } else {
                            return std::unexpected(unsupported("Logical operators require scalar operands"));
                        }

                        llvm::Function* parent = builder.GetInsertBlock()->getParent();
                        llvm::BasicBlock* left_end = builder.GetInsertBlock();
                        auto* right_block = llvm::BasicBlock::Create(context, "logical.rhs", parent);
                        auto* merge_block = llvm::BasicBlock::Create(context, "logical.end", parent);
                        const bool is_and = operation == frontend::Token::Kind::punc_ampersandampersand;
                        if (is_and) {
                            builder.CreateCondBr(left_condition, right_block, merge_block);
                        } else {
                            builder.CreateCondBr(left_condition, merge_block, right_block);
                        }

                        builder.SetInsertPoint(right_block);
                        auto right = emit(expression.right, nullptr);
                        if (!right) {
                            return std::unexpected(right.error());
                        }
                        llvm::Value* right_condition = nullptr;
                        if ((*right)->getType()->isIntegerTy()) {
                            right_condition =
                                (*right)->getType()->isIntegerTy(1)
                                    ? *right
                                    : builder.CreateICmpNE(*right, llvm::ConstantInt::get((*right)->getType(), 0),
                                                           "logical.rhs");
                        } else if ((*right)->getType()->isPointerTy()) {
                            right_condition = builder.CreateIsNotNull(*right, "logical.rhs");
                        } else {
                            return std::unexpected(unsupported("Logical operators require scalar operands"));
                        }
                        llvm::BasicBlock* right_end = builder.GetInsertBlock();
                        builder.CreateBr(merge_block);

                        builder.SetInsertPoint(merge_block);
                        auto* result = builder.CreatePHI(llvm::Type::getInt1Ty(context), 2, "logical.result");
                        result->addIncoming(llvm::ConstantInt::getBool(context, !is_and), left_end);
                        result->addIncoming(right_condition, right_end);
                        if (expected && expected != result->getType()) {
                            if (expected->isIntegerTy()) {
                                return builder.CreateIntCast(result, expected, false, "logical.cast");
                            }
                            return std::unexpected(unsupported("Logical expression type mismatch"));
                        }
                        return result;
                    }
                    auto left = emit(expression.left, nullptr);
                    if (!left) {
                        return std::unexpected(left.error());
                    }
                    if (!(*left)->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("Binary operators require integer operands"));
                    }
                    llvm::Type* right_expected =
                        ast.is<intermediate::IntegerExpr>(expression.right) ? (*left)->getType() : nullptr;
                    auto right = emit(expression.right, right_expected);
                    if (!right) {
                        return std::unexpected(right.error());
                    }
                    if ((*left)->getType() != (*right)->getType()) {
                        return std::unexpected(unsupported("Binary operands must have the same type"));
                    }

                    llvm::Value* result = nullptr;
                    bool signed_integer_operation = true;
                    if (const auto operand_type = type_of(expression.left)) {
                        if (const auto integer_type = core::find_integer_type(operand_type->builtin)) {
                            signed_integer_operation = integer_type->is_signed;
                        } else if (operand_type->builtin == BuiltinType::bool_type) {
                            signed_integer_operation = false;
                        }
                    }
                    using Kind = frontend::Token::Kind;
                    switch (operation) {
                    case Kind::punc_plus:
                        result = builder.CreateAdd(*left, *right, "add", false, signed_integer_operation);
                        break;
                    case Kind::punc_minus:
                        result = builder.CreateSub(*left, *right, "sub", false, signed_integer_operation);
                        break;
                    case Kind::punc_star:
                        result = builder.CreateMul(*left, *right, "mul", false, signed_integer_operation);
                        break;
                    case Kind::punc_slash:
                        result = signed_integer_operation ? builder.CreateSDiv(*left, *right, "div")
                                                          : builder.CreateUDiv(*left, *right, "div");
                        break;
                    case Kind::punc_percent:
                        result = signed_integer_operation ? builder.CreateSRem(*left, *right, "rem")
                                                          : builder.CreateURem(*left, *right, "rem");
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
                        result = signed_integer_operation ? builder.CreateAShr(*left, *right, "shr")
                                                          : builder.CreateLShr(*left, *right, "shr");
                        break;
                    case Kind::punc_equalequal:
                        result = builder.CreateICmpEQ(*left, *right, "eq");
                        break;
                    case Kind::punc_exclamationequal:
                        result = builder.CreateICmpNE(*left, *right, "ne");
                        break;
                    case Kind::punc_lchevron:
                        result = signed_integer_operation ? builder.CreateICmpSLT(*left, *right, "lt")
                                                          : builder.CreateICmpULT(*left, *right, "lt");
                        break;
                    case Kind::punc_rchevron:
                        result = signed_integer_operation ? builder.CreateICmpSGT(*left, *right, "gt")
                                                          : builder.CreateICmpUGT(*left, *right, "gt");
                        break;
                    case Kind::punc_lchevron_equal:
                        result = signed_integer_operation ? builder.CreateICmpSLE(*left, *right, "le")
                                                          : builder.CreateICmpULE(*left, *right, "le");
                        break;
                    case Kind::punc_rchevron_equal:
                        result = signed_integer_operation ? builder.CreateICmpSGE(*left, *right, "ge")
                                                          : builder.CreateICmpUGE(*left, *right, "ge");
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
                    if (call.selected_constructor_id) {
                        const intermediate::FunctionDecl* constructor =
                            find_function_declaration(*call.selected_constructor_id);
                        const std::string* selected_name = find_function_link_name(*call.selected_constructor_id);
                        llvm::Function* target = selected_name ? module.getFunction(*selected_name) : nullptr;
                        if (!constructor || !constructor->is_constructor || !constructor->has_object_parameter || !target) {
                            return std::unexpected(unsupported("Selected constructor metadata is missing"));
                        }
                        if (call.arguments.size() + 1 != target->arg_size() ||
                            call.mutable_arguments.size() != call.arguments.size() ||
                            constructor->parameters.size() != target->arg_size()) {
                            return std::unexpected(unsupported("Constructor argument metadata does not match its signature"));
                        }
                        if (!call.resolved_return_type) {
                            return std::unexpected(unsupported("Constructed class type is missing"));
                        }
                        llvm::Type* object_type = lower_type(*call.resolved_return_type, context, class_types);
                        if (!object_type || !object_type->isStructTy()) {
                            return std::unexpected(unsupported("Constructor call does not produce a class value"));
                        }
                        llvm::AllocaInst* object = create_entry_alloca(object_type, "constructor.result");
                        std::vector<llvm::Value*> arguments{object};
                        for (usize index = 0; index < call.arguments.size(); ++index) {
                            const usize parameter_index = index + 1;
                            const intermediate::TypeSyntax& parameter = constructor->parameters[parameter_index].type;
                            llvm::Type* llvm_parameter =
                                target->getFunctionType()->getParamType(static_cast<unsigned>(parameter_index));
                            if (parameter.qualifiers.has_mutable_access() && !parameter.qualifiers.is_slice()) {
                                auto location = emit_lvalue(call.arguments[index]);
                                if (!location) return std::unexpected(location.error());
                                arguments.push_back(location->first);
                            } else {
                                auto value = emit_integer_conversion(call.arguments[index], parameter, llvm_parameter);
                                if (!value) return std::unexpected(value.error());
                                arguments.push_back(*value);
                            }
                        }
                        builder.CreateCall(target, arguments);
                        llvm::Value* result = builder.CreateLoad(object_type, object, "constructor.value");
                        if (expected && result->getType() != expected) {
                            return std::unexpected(unsupported("Constructor result type does not match its context"));
                        }
                        return result;
                    }
                    if (!call.selected_function) {
                        return std::unexpected(unsupported("Function call has no selected overload"));
                    }
                    const std::string* selected_name = find_function_link_name(*call.selected_function);
                    if (!selected_name) {
                        return std::unexpected(unsupported("Selected function metadata is missing"));
                    }
                    const std::string& name = *selected_name;
                    llvm::Function* target = module.getFunction(name);
                    if (!target) {
                        return std::unexpected(unsupported("Selected function was not declared: " + name));
                    }
                    const intermediate::FunctionDecl* declaration = find_function_declaration(*call.selected_function);
                    if (!declaration) {
                        return std::unexpected(unsupported("Selected function metadata is missing: " + name));
                    }
                    const auto* signature = target->getFunctionType();
                    if (call.arguments.size() < signature->getNumParams() ||
                        (!signature->isVarArg() && call.arguments.size() != signature->getNumParams())) {
                        return std::unexpected(unsupported("Wrong number of arguments for function: " + name));
                    }
                    if (call.mutable_arguments.size() != call.arguments.size()) {
                        return std::unexpected(unsupported("Mutable-argument metadata is missing for: " + name));
                    }
                    std::vector<llvm::Value*> arguments;
                    for (usize index = 0; index < call.arguments.size(); ++index) {
                        llvm::Type* parameter_type = index < signature->getNumParams()
                                                         ? signature->getParamType(static_cast<unsigned>(index))
                                                         : nullptr;
                        if (index < declaration->parameters.size() &&
                            declaration->parameters[index].type.qualifiers.has_mutable_access() &&
                            !declaration->parameters[index].type.qualifiers.is_slice()) {
                            auto location = emit_lvalue(call.arguments[index]);
                            if (!location) {
                                return std::unexpected(location.error());
                            }
                            arguments.push_back(location->first);
                            continue;
                        }
                        core::Result<llvm::Value*> value =
                            std::unexpected(unsupported("Missing function parameter metadata: " + name));
                        if (index < declaration->parameters.size()) {
                            value = emit_integer_conversion(call.arguments[index], declaration->parameters[index].type,
                                                            parameter_type);
                        } else {
                            value = emit(call.arguments[index], parameter_type);
                        }
                        if (!value) {
                            return std::unexpected(value.error());
                        }
                        arguments.push_back(*value);
                    }
                    const std::string call_name = target->getReturnType()->isVoidTy() ? "" : "call." + name;
                    auto* result = builder.CreateCall(target, arguments, call_name);
                    if (expected && result->getType() != expected) {
                        return std::unexpected(unsupported("Function call result type mismatch: " + name));
                    }
                    return result;
                }
                if (ast.is<intermediate::MemberCallExpr>(id)) {
                    const auto& call = ast.get<intermediate::MemberCallExpr>(id);
                    const intermediate::FunctionDecl* method =
                        call.selected_function ? find_function_declaration(*call.selected_function) : nullptr;
                    if (!method) {
                        return std::unexpected(unsupported("Selected member overload is missing"));
                    }
                    const std::string* selected_name = find_function_link_name(*call.selected_function);
                    llvm::Function* target = selected_name ? module.getFunction(*selected_name) : nullptr;
                    if (!target) {
                        return std::unexpected(unsupported("Class method was not declared in the module"));
                    }

                    std::vector<llvm::Value*> arguments;
                    usize parameter_index = 0;
                    if (method->has_object_parameter) {
                        llvm::Value* receiver = nullptr;
                        if (call.through_pointer) {
                            auto pointer = emit(call.object, nullptr);
                            if (!pointer) {
                                return std::unexpected(pointer.error());
                            }
                            receiver = *pointer;
                        } else {
                            auto object = emit_lvalue(call.object);
                            if (!object) {
                                return std::unexpected(object.error());
                            }
                            receiver = object->first;
                        }
                        if (!call.receiver_base_path.empty()) {
                            auto receiver_type = type_of(call.object);
                            if (!receiver_type) return std::unexpected(receiver_type.error());
                            const intermediate::ClassDecl* current_decl = class_declaration(receiver_type->symbol);
                            auto current_type = class_types.find(receiver_type->symbol);
                            if (!current_decl || current_type == class_types.end()) {
                                return std::unexpected(unsupported("Missing derived class type for inherited call"));
                            }
                            for (usize base_index : call.receiver_base_path) {
                                if (base_index >= current_decl->base_classes.size()) {
                                    return std::unexpected(unsupported("Invalid inherited method receiver path"));
                                }
                                receiver = builder.CreateStructGEP(current_type->second, receiver,
                                                                   static_cast<unsigned>(base_index), "method.base");
                                current_decl = class_declaration(current_decl->base_classes[base_index].type.symbol);
                                if (!current_decl) {
                                    return std::unexpected(unsupported("Missing base class for inherited call"));
                                }
                                current_type = class_types.find(current_decl->symbol);
                                if (current_type == class_types.end()) {
                                    return std::unexpected(unsupported("Missing base class layout for inherited call"));
                                }
                            }
                        }
                        arguments.push_back(receiver);
                        ++parameter_index;
                    } else if (call.through_pointer) {
                        auto receiver = emit(call.object, nullptr);
                        if (!receiver) {
                            return std::unexpected(receiver.error());
                        }
                    } else {
                        auto receiver = emit_lvalue(call.object);
                        if (!receiver) {
                            return std::unexpected(receiver.error());
                        }
                    }

                    for (usize index = 0; index < call.arguments.size(); ++index) {
                        const intermediate::Expr::ID argument = call.arguments[index];
                        llvm::Type* parameter_type =
                            parameter_index < target->arg_size()
                                ? target->getFunctionType()->getParamType(static_cast<unsigned>(parameter_index))
                                : nullptr;
                        core::Result<llvm::Value*> value =
                            std::unexpected(unsupported("Selected member parameter metadata is missing"));
                        if (parameter_index >= method->parameters.size()) {
                            return std::unexpected(value.error());
                        }
                        const intermediate::TypeSyntax& parameter_syntax = method->parameters[parameter_index].type;
                        if (parameter_syntax.qualifiers.has_mutable_access() && !parameter_syntax.qualifiers.is_slice()) {
                            auto location = emit_lvalue(argument);
                            if (!location) {
                                return std::unexpected(location.error());
                            }
                            value = location->first;
                        } else {
                            value = emit_integer_conversion(argument, parameter_syntax, parameter_type);
                        }
                        if (!value) {
                            return std::unexpected(value.error());
                        }
                        arguments.push_back(*value);
                        ++parameter_index;
                    }

                    auto* result =
                        builder.CreateCall(target, arguments, target->getReturnType()->isVoidTy() ? "" : "member.call");
                    if (expected && result->getType() != expected) {
                        return std::unexpected(unsupported("Member call result type mismatch"));
                    }
                    return result;
                }
                return std::unexpected(unsupported("Unsupported expression"));
            };

            if (function.is_constructor && function.owner_class) {
                const intermediate::ClassDecl* declaration = class_declaration(*function.owner_class);
                const auto receiver = locals.find("this");
                if (!declaration || receiver == locals.end()) {
                    return std::unexpected(unsupported("Constructor is missing its class object"));
                }

                std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*,
                                                 std::optional<intermediate::Expr::ID>,
                                                 const std::optional<intermediate::FunctionDeclId>&,
                                                 const std::vector<intermediate::Expr::ID>&, const std::vector<bool>&)>
                    initialize_subobject;
                initialize_subobject = [&](const intermediate::TypeSyntax& type, llvm::Value* address,
                                           std::optional<intermediate::Expr::ID> initializer,
                                           const std::optional<intermediate::FunctionDeclId>& selected_constructor,
                                           const std::vector<intermediate::Expr::ID>& constructor_arguments,
                                           const std::vector<bool>& mutable_arguments) -> core::Result<void> {
                    if (!type.array_extents.empty()) {
                        if (initializer) {
                            return std::unexpected(unsupported("Array member initializers are not supported yet"));
                        }
                        if (memset_zero_representation(type)) {
                            return zero_initialize_array(type, address);
                        }
                        llvm::Type* array_type = lower_type(type, context, class_types);
                        if (!array_type || !array_type->isArrayTy()) {
                            return std::unexpected(unsupported("Invalid array member type"));
                        }
                        intermediate::TypeSyntax element_type = type;
                        const usize count = element_type.array_extents.front();
                        element_type.array_extents.erase(element_type.array_extents.begin());
                        for (usize index = 0; index < count; ++index) {
                            const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0),
                                                                      pointer_index_constant(module, context, index)};
                            llvm::Value* element_address =
                                builder.CreateInBoundsGEP(array_type, address, indices, "array.member.initialize");
                            auto initialized = initialize_subobject(element_type, element_address, std::nullopt,
                                                                    selected_constructor, {}, {});
                            if (!initialized) {
                                return std::unexpected(initialized.error());
                            }
                        }
                        return {};
                    }

                    if (type.pointer_depth == 0 && class_types.contains(type.symbol)) {
                        if (!selected_constructor) {
                            return std::unexpected(unsupported("Semantic analysis did not select a member constructor"));
                        }
                        const std::string* name = find_function_link_name(*selected_constructor);
                        llvm::Function* target = name ? module.getFunction(*name) : nullptr;
                        if (!target || target->arg_size() != constructor_arguments.size() + 1 ||
                            mutable_arguments.size() != constructor_arguments.size()) {
                            return std::unexpected(unsupported("Invalid member constructor plan"));
                        }
                        const intermediate::FunctionDecl* constructor = find_function_declaration(*selected_constructor);
                        if (!constructor || constructor->parameters.size() != constructor_arguments.size() + 1) {
                            return std::unexpected(unsupported("Member constructor parameter metadata is missing"));
                        }
                        std::vector<llvm::Value*> arguments;
                        arguments.reserve(constructor_arguments.size() + 1);
                        arguments.push_back(address);
                        for (usize index = 0; index < constructor_arguments.size(); ++index) {
                            const usize parameter_index = index + 1;
                            const intermediate::TypeSyntax& target_syntax = constructor->parameters[parameter_index].type;
                            if (target_syntax.qualifiers.has_mutable_access() && !target_syntax.qualifiers.is_slice()) {
                                if (!mutable_arguments[index]) {
                                    return std::unexpected(
                                        unsupported("Semantic analysis did not mark a mutable constructor argument"));
                                }
                                auto location = emit_lvalue(constructor_arguments[index]);
                                if (!location) {
                                    return std::unexpected(location.error());
                                }
                                arguments.push_back(location->first);
                            } else {
                                if (mutable_arguments[index]) {
                                    return std::unexpected(
                                        unsupported("Semantic analysis marked a read-only constructor argument mutable"));
                                }
                                auto value = emit_integer_conversion(
                                    constructor_arguments[index], target_syntax,
                                    target->getFunctionType()->getParamType(static_cast<unsigned>(parameter_index)));
                                if (!value) {
                                    return std::unexpected(value.error());
                                }
                                arguments.push_back(*value);
                            }
                        }
                        builder.CreateCall(target, arguments);
                        return {};
                    }
                    if (selected_constructor) {
                        return std::unexpected(
                            unsupported("Semantic analysis selected a constructor for a non-class member"));
                    }

                    llvm::Type* llvm_type = lower_type(type, context, class_types);
                    if (!llvm_type || llvm_type->isVoidTy()) {
                        return std::unexpected(unsupported("Invalid member type during initialization"));
                    }
                    llvm::Value* value = nullptr;
                    if (initializer) {
                        auto emitted = emit_integer_conversion(*initializer, type, llvm_type);
                        if (!emitted) {
                            return std::unexpected(emitted.error());
                        }
                        value = *emitted;
                    } else {
                        value = llvm::Constant::getNullValue(llvm_type);
                    }
                    builder.CreateStore(value, address);
                    return {};
                };

                llvm::StructType* class_type = class_types.at(*function.owner_class);
                for (usize base_index = 0; base_index < declaration->base_classes.size(); ++base_index) {
                    const intermediate::BaseClassDecl& base = declaration->base_classes[base_index];
                    const auto initialization =
                        std::find_if(function.base_initialization_plan.begin(), function.base_initialization_plan.end(),
                                     [&](const intermediate::BaseInitializationPlan& candidate) {
                                         return candidate.base == base.type.symbol;
                                     });
                    if (initialization == function.base_initialization_plan.end()) {
                        return std::unexpected(unsupported("Semantic analysis did not produce a base initialization plan"));
                    }
                    const std::array<llvm::Value*, 2> indices{
                        pointer_index_constant(module, context, 0),
                        llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), base_index)};
                    llvm::Value* base_address =
                        builder.CreateInBoundsGEP(class_type, receiver->second.slot, indices, "class.base.initialize");
                    auto initialized = initialize_subobject(base.type, base_address, std::nullopt,
                                                            initialization->selected_constructor_id,
                                                            initialization->constructor_arguments,
                                                            initialization->mutable_arguments);
                    if (!initialized) return std::unexpected(initialized.error());
                }
                for (const intermediate::DataMemberDecl& member : declaration->data_members) {
                    if (member.is_static) {
                        continue;
                    }
                    const auto field_index = member_index(*declaration, member.name, member.access);
                    if (!field_index) {
                        return std::unexpected(unsupported("Missing class member layout index"));
                    }
                    const std::array<llvm::Value*, 2> indices{
                        pointer_index_constant(module, context, 0),
                        llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), *field_index)};
                    llvm::Value* field_address =
                        builder.CreateInBoundsGEP(class_type, receiver->second.slot, indices, "class.member.initialize");
                    const auto initialization =
                        std::find_if(function.member_initialization_plan.begin(), function.member_initialization_plan.end(),
                                     [&](const intermediate::MemberInitializationPlan& candidate) {
                                         return interner.find(candidate.member) == interner.find(member.name) &&
                                                candidate.access == member.access;
                                     });
                    if (initialization == function.member_initialization_plan.end()) {
                        return std::unexpected(
                            unsupported("Semantic analysis did not produce a member initialization plan"));
                    }
                    auto initialized = initialize_subobject(
                        member.type, field_address, initialization->value, initialization->selected_constructor_id,
                        initialization->constructor_arguments, initialization->mutable_arguments);
                    if (!initialized) {
                        return std::unexpected(initialized.error());
                    }
                }
            }

            struct LoopTarget {
                llvm::BasicBlock* break_target;
                llvm::BasicBlock* continue_target;
                usize cleanup_depth;
            };
            std::vector<LoopTarget> loop_targets;
            std::function<core::Result<bool>(intermediate::Expr::ID)> emit_statement;
            emit_statement = [&](intermediate::Expr::ID id) -> core::Result<bool> {
                if (ast.is<intermediate::VariableDeclGroup>(id)) {
                    for (const intermediate::Expr::ID declaration :
                         ast.get<intermediate::VariableDeclGroup>(id).declarations) {
                        auto result = emit_statement(declaration);
                        if (!result) {
                            return std::unexpected(result.error());
                        }
                        if (*result) {
                            return true;
                        }
                    }
                    return false;
                }
                if (ast.is<intermediate::VariableDecl>(id)) {
                    const auto& declaration = ast.get<intermediate::VariableDecl>(id);
                    const std::string name(interner.find(declaration.name));
                    llvm::Type* type = lower_type(declaration.type, context, class_types);
                    if (!type || type->isVoidTy()) {
                        return std::unexpected(unsupported("Unsupported local type: " + declaration.type.name));
                    }
                    if (locals.contains(name)) {
                        return std::unexpected(unsupported("Duplicate local variable: " + name));
                    }
                    if (declaration.selected_constructor_id) {
                        const std::string* selected_name = find_function_link_name(*declaration.selected_constructor_id);
                        llvm::Function* target = selected_name ? module.getFunction(*selected_name) : nullptr;
                        if (!target || target->arg_size() == 0) {
                            return std::unexpected(unsupported("Selected constructor is missing its object parameter"));
                        }
                        const intermediate::FunctionDecl* constructor =
                            find_function_declaration(*declaration.selected_constructor_id);
                        if (!constructor || constructor->parameters.size() != target->arg_size()) {
                            return std::unexpected(unsupported("Selected constructor metadata is missing"));
                        }
                        auto* slot = builder.CreateAlloca(type, nullptr, name);
                        std::vector<llvm::Value*> arguments{slot};
                        std::vector<intermediate::Expr::ID> initializer_arguments;
                        if (declaration.initializer && ast.is<intermediate::InitializerListExpr>(*declaration.initializer)) {
                            initializer_arguments.push_back(*declaration.initializer);
                        } else if (declaration.initializer) {
                            initializer_arguments.push_back(*declaration.initializer);
                        } else {
                            initializer_arguments = declaration.direct_arguments;
                        }
                        for (usize index = 0; index < initializer_arguments.size(); ++index) {
                            if (index + 1 >= target->arg_size()) {
                                return std::unexpected(
                                    unsupported("Selected constructor arity changed after semantic analysis"));
                            }
                            const intermediate::Expr::ID initializer_argument = initializer_arguments[index];
                            const intermediate::TypeSyntax& parameter_syntax = constructor->parameters[index + 1].type;
                            llvm::Type* llvm_parameter_type =
                                target->getFunctionType()->getParamType(static_cast<unsigned>(index + 1));
                            if (ast.is<intermediate::InitializerListExpr>(initializer_argument)) {
                                auto value = emit_braced_intrinsic_argument(initializer_argument, parameter_syntax,
                                                                            llvm_parameter_type);
                                if (!value) {
                                    return std::unexpected(value.error());
                                }
                                arguments.push_back(*value);
                            } else {
                                auto value =
                                    emit_integer_conversion(initializer_argument, parameter_syntax, llvm_parameter_type);
                                if (!value) {
                                    return std::unexpected(value.error());
                                }
                                arguments.push_back(*value);
                            }
                        }
                        if (arguments.size() != target->arg_size()) {
                            return std::unexpected(
                                unsupported("Selected constructor arity changed after semantic analysis"));
                        }
                        builder.CreateCall(target, arguments);
                        locals.emplace(name, LocalValue{slot, declaration.type});
                        register_cleanup(declaration.type, slot);
                        return false;
                    }
                    if (declaration.selected_array_element_constructor_id) {
                        const std::string* selected_name =
                            find_function_link_name(*declaration.selected_array_element_constructor_id);
                        llvm::Function* target = selected_name ? module.getFunction(*selected_name) : nullptr;
                        if (!target || target->arg_size() != 1) {
                            return std::unexpected(
                                unsupported("Selected array-element constructor is missing its object parameter"));
                        }
                        auto* slot = builder.CreateAlloca(type, nullptr, name);
                        std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*)> construct_array;
                        construct_array = [&](const intermediate::TypeSyntax& array_syntax,
                                              llvm::Value* array_address) -> core::Result<void> {
                            if (array_syntax.array_extents.empty()) {
                                builder.CreateCall(target, {array_address});
                                return {};
                            }
                            llvm::Type* array_type = lower_type(array_syntax, context, class_types);
                            if (!array_type || !array_type->isArrayTy()) {
                                return std::unexpected(unsupported("Invalid fixed-array type during default construction"));
                            }
                            intermediate::TypeSyntax element_syntax = array_syntax;
                            const usize count = element_syntax.array_extents.front();
                            element_syntax.array_extents.erase(element_syntax.array_extents.begin());
                            for (usize index = 0; index < count; ++index) {
                                const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0),
                                                                          pointer_index_constant(module, context, index)};
                                llvm::Value* element_address =
                                    builder.CreateInBoundsGEP(array_type, array_address, indices, "array.default.element");
                                auto initialized = construct_array(element_syntax, element_address);
                                if (!initialized) {
                                    return std::unexpected(initialized.error());
                                }
                            }
                            return {};
                        };
                        auto initialized = construct_array(declaration.type, slot);
                        if (!initialized) {
                            return std::unexpected(initialized.error());
                        }
                        locals.emplace(name, LocalValue{slot, declaration.type});
                        register_cleanup(declaration.type, slot);
                        return false;
                    }
                    if (!declaration.array_element_initialization_plan.empty()) {
                        if (declaration.type.array_extents.empty() || !type->isArrayTy()) {
                            return std::unexpected(
                                unsupported("Invalid per-element constructor plan for fixed-array initialization"));
                        }
                        usize element_count = 1;
                        for (const usize extent : declaration.type.array_extents) {
                            if (extent > std::numeric_limits<usize>::max() / element_count) {
                                return std::unexpected(
                                    unsupported("Class-array element count exceeds the implementation limit"));
                            }
                            element_count *= extent;
                        }
                        if (declaration.array_element_initialization_plan.size() != element_count) {
                            return std::unexpected(
                                unsupported("Class-array initialization plan has the wrong number of elements"));
                        }
                        auto* slot = builder.CreateAlloca(type, nullptr, name);
                        usize plan_index = 0;
                        std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*)> construct_array;
                        construct_array = [&](const intermediate::TypeSyntax& array_syntax,
                                              llvm::Value* array_address) -> core::Result<void> {
                            if (array_syntax.array_extents.empty()) {
                                if (plan_index >= declaration.array_element_initialization_plan.size()) {
                                    return std::unexpected(
                                        unsupported("Class-array initialization consumed too many element plans"));
                                }
                                const intermediate::ArrayElementInitializationPlan& element_plan =
                                    declaration.array_element_initialization_plan[plan_index++];
                                const std::string* constructor_name = find_function_link_name(element_plan.constructor_id);
                                llvm::Function* target = constructor_name ? module.getFunction(*constructor_name) : nullptr;
                                if (!target || target->arg_size() != element_plan.arguments.size() + 1 ||
                                    element_plan.mutable_arguments.size() != element_plan.arguments.size()) {
                                    return std::unexpected(
                                        unsupported("Invalid selected constructor for class-array element"));
                                }
                                const intermediate::FunctionDecl* constructor =
                                    find_function_declaration(element_plan.constructor_id);
                                if (!constructor || constructor->parameters.size() != target->arg_size()) {
                                    return std::unexpected(
                                        unsupported("Selected class-array element constructor metadata is missing"));
                                }
                                std::vector<llvm::Value*> arguments{array_address};
                                for (usize argument_index = 0; argument_index < element_plan.arguments.size();
                                     ++argument_index) {
                                    const usize parameter_index = argument_index + 1;
                                    const intermediate::TypeSyntax& parameter_syntax =
                                        constructor->parameters[parameter_index].type;
                                    const intermediate::Expr::ID constructor_argument =
                                        element_plan.arguments[argument_index];
                                    if (ast.is<intermediate::InitializerListExpr>(constructor_argument)) {
                                        auto value = emit_braced_intrinsic_argument(
                                            constructor_argument, parameter_syntax,
                                            target->getFunctionType()->getParamType(static_cast<unsigned>(parameter_index)));
                                        if (!value) {
                                            return std::unexpected(value.error());
                                        }
                                        arguments.push_back(*value);
                                        continue;
                                    }
                                    if (parameter_syntax.intrinsic_type) {
                                        return std::unexpected(
                                            unsupported("An intrinsic constructor parameter requires its braced argument"));
                                    }
                                    if (parameter_syntax.qualifiers.has_mutable_access() &&
                                        !parameter_syntax.qualifiers.is_slice()) {
                                        if (!element_plan.mutable_arguments[argument_index]) {
                                            return std::unexpected(unsupported(
                                                "A mutable class-array constructor argument was not marked mutable"));
                                        }
                                        auto location = emit_lvalue(element_plan.arguments[argument_index]);
                                        if (!location) {
                                            return std::unexpected(location.error());
                                        }
                                        arguments.push_back(location->first);
                                    } else {
                                        if (element_plan.mutable_arguments[argument_index]) {
                                            return std::unexpected(unsupported(
                                                "A read-only class-array constructor argument was marked mutable"));
                                        }
                                        llvm::Type* parameter_type =
                                            target->getFunctionType()->getParamType(static_cast<unsigned>(parameter_index));
                                        auto value =
                                            emit_integer_conversion(constructor_argument, parameter_syntax, parameter_type);
                                        if (!value) {
                                            return std::unexpected(value.error());
                                        }
                                        arguments.push_back(*value);
                                    }
                                }
                                builder.CreateCall(target, arguments);
                                return {};
                            }

                            llvm::Type* array_type = lower_type(array_syntax, context, class_types);
                            if (!array_type || !array_type->isArrayTy()) {
                                return std::unexpected(
                                    unsupported("Invalid fixed-array type during class-element initialization"));
                            }
                            intermediate::TypeSyntax element_syntax = array_syntax;
                            const usize extent = element_syntax.array_extents.front();
                            element_syntax.array_extents.erase(element_syntax.array_extents.begin());
                            for (usize index = 0; index < extent; ++index) {
                                const std::array<llvm::Value*, 2> indices{pointer_index_constant(module, context, 0),
                                                                          pointer_index_constant(module, context, index)};
                                llvm::Value* element_address =
                                    builder.CreateInBoundsGEP(array_type, array_address, indices, "array.class.element");
                                auto initialized = construct_array(element_syntax, element_address);
                                if (!initialized) {
                                    return std::unexpected(initialized.error());
                                }
                            }
                            return {};
                        };
                        auto initialized = construct_array(declaration.type, slot);
                        if (!initialized) {
                            return std::unexpected(initialized.error());
                        }
                        if (plan_index != declaration.array_element_initialization_plan.size()) {
                            return std::unexpected(
                                unsupported("Class-array initialization did not consume every element plan"));
                        }
                        locals.emplace(name, LocalValue{slot, declaration.type});
                        register_cleanup(declaration.type, slot);
                        return false;
                    }
                    if (declaration.initializer && ast.is<intermediate::InitializerListExpr>(*declaration.initializer)) {
                        if (!declaration.type.array_extents.empty() && type->isArrayTy()) {
                            auto* slot = builder.CreateAlloca(type, nullptr, name);
                            auto zeroed = zero_initialize_array(declaration.type, slot);
                            if (!zeroed) {
                                return std::unexpected(zeroed.error());
                            }
                            std::function<core::Result<void>(const intermediate::TypeSyntax&, llvm::Value*,
                                                             intermediate::Expr::ID)>
                                initialize_array;
                            initialize_array = [&](const intermediate::TypeSyntax& array_syntax, llvm::Value* array_slot,
                                                   intermediate::Expr::ID initializer_id) -> core::Result<void> {
                                if (array_syntax.array_extents.empty() || array_syntax.qualifiers.is_slice() ||
                                    !ast.is<intermediate::InitializerListExpr>(initializer_id)) {
                                    return std::unexpected(unsupported("Invalid nested array initializer"));
                                }
                                llvm::Type* array_type = lower_type(array_syntax, context, class_types);
                                if (!array_type || !array_type->isArrayTy()) {
                                    return std::unexpected(unsupported("Invalid nested array type"));
                                }
                                intermediate::TypeSyntax element_syntax = array_syntax;
                                element_syntax.array_extents.erase(element_syntax.array_extents.begin());
                                const auto& initializer = ast.get<intermediate::InitializerListExpr>(initializer_id);
                                for (usize index = 0; index < initializer.elements.size(); ++index) {
                                    const std::array<llvm::Value*, 2> indices{
                                        pointer_index_constant(module, context, 0),
                                        pointer_index_constant(module, context, index)};
                                    llvm::Value* element_address = builder.CreateInBoundsGEP(array_type, array_slot, indices,
                                                                                             "array.initializer.element");
                                    const intermediate::Expr::ID element = initializer.elements[index];
                                    if (!element_syntax.array_extents.empty() &&
                                        ast.is<intermediate::InitializerListExpr>(element)) {
                                        auto nested = initialize_array(element_syntax, element_address, element);
                                        if (!nested) {
                                            return std::unexpected(nested.error());
                                        }
                                    } else {
                                        llvm::Type* element_type = lower_type(element_syntax, context, class_types);
                                        if (!element_type) {
                                            return std::unexpected(unsupported("Invalid array element type"));
                                        }
                                        auto value = emit_integer_conversion(element, element_syntax, element_type);
                                        if (!value) {
                                            return std::unexpected(value.error());
                                        }
                                        builder.CreateStore(*value, element_address);
                                    }
                                }
                                return {};
                            };
                            auto initialized = initialize_array(declaration.type, slot, *declaration.initializer);
                            if (!initialized) {
                                return std::unexpected(initialized.error());
                            }
                            locals.emplace(name, LocalValue{slot, declaration.type});
                            return false;
                        }
                        const auto& initializer = ast.get<intermediate::InitializerListExpr>(*declaration.initializer);
                        llvm::Value* initial_value = nullptr;
                        if (initializer.elements.empty()) {
                            initial_value = llvm::Constant::getNullValue(type);
                        } else if (initializer.elements.size() == 1) {
                            auto initial = emit_integer_conversion(initializer.elements.front(), declaration.type, type);
                            if (!initial) {
                                return std::unexpected(initial.error());
                            }
                            initial_value = *initial;
                        } else {
                            return std::unexpected(unsupported("A scalar initializer list accepts at most one element"));
                        }
                        auto* slot = builder.CreateAlloca(type, nullptr, name);
                        builder.CreateStore(initial_value, slot);
                        locals.emplace(name, LocalValue{slot, declaration.type});
                        return false;
                    }
                    llvm::Value* initial_value = nullptr;
                    if (declaration.has_direct_initializer && !declaration.direct_arguments.empty()) {
                        if (declaration.direct_arguments.size() != 1) {
                            return std::unexpected(
                                unsupported("Parenthesized initialization currently supports one scalar argument"));
                        }
                        auto initial = emit_integer_conversion(declaration.direct_arguments.front(), declaration.type, type);
                        if (!initial) {
                            return std::unexpected(initial.error());
                        }
                        initial_value = *initial;
                    }
                    if (declaration.initializer) {
                        auto initial = emit_integer_conversion(*declaration.initializer, declaration.type, type);
                        if (!initial) {
                            return std::unexpected(initial.error());
                        }
                        initial_value = *initial;
                    } else if (!initial_value) {
                        if (!declaration.type.array_extents.empty() && type->isArrayTy()) {
                            auto* slot = builder.CreateAlloca(type, nullptr, name);
                            auto initialized = zero_initialize_array(declaration.type, slot);
                            if (!initialized) {
                                return std::unexpected(initialized.error());
                            }
                            locals.emplace(name, LocalValue{slot, declaration.type});
                            register_cleanup(declaration.type, slot);
                            return false;
                        }
                        initial_value = llvm::Constant::getNullValue(type);
                    }
                    auto* slot = builder.CreateAlloca(type, nullptr, name);
                    builder.CreateStore(initial_value, slot);
                    locals.emplace(name, LocalValue{slot, declaration.type});
                    register_cleanup(declaration.type, slot);
                    return false;
                }
                if (ast.is<intermediate::BlockStmt>(id)) {
                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    bool terminated = false;
                    for (const intermediate::Expr::ID nested : ast.get<intermediate::BlockStmt>(id).statements) {
                        auto result = emit_statement(nested);
                        if (!result) {
                            return std::unexpected(result.error());
                        }
                        if (*result) {
                            terminated = true;
                            break;
                        }
                    }
                    if (!terminated) {
                        auto cleaned = emit_cleanups_to(saved_cleanups.size());
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                    }
                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    return terminated;
                }
                if (ast.is<intermediate::IfStmt>(id)) {
                    const auto& statement = ast.get<intermediate::IfStmt>(id);
                    auto condition = emit(statement.condition, nullptr);
                    if (!condition) {
                        return std::unexpected(condition.error());
                    }
                    if (!(*condition)->getType()->isIntegerTy(1)) {
                        return std::unexpected(unsupported("An if condition must have bool type"));
                    }

                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* then_block = llvm::BasicBlock::Create(context, "if.then", parent);
                    auto* else_block = llvm::BasicBlock::Create(context, "if.else", parent);
                    auto* merge_block = llvm::BasicBlock::Create(context, "if.end", parent);
                    builder.CreateCondBr(*condition, then_block, else_block);

                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    builder.SetInsertPoint(then_block);
                    auto then_terminated = emit_statement(statement.then_branch);
                    if (!then_terminated) {
                        return std::unexpected(then_terminated.error());
                    }
                    if (!*then_terminated) {
                        auto cleaned = emit_cleanups_to(saved_cleanups.size());
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(merge_block);
                    }

                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    builder.SetInsertPoint(else_block);
                    core::Result<bool> else_terminated = false;
                    if (statement.else_branch) {
                        else_terminated = emit_statement(*statement.else_branch);
                        if (!else_terminated) {
                            return std::unexpected(else_terminated.error());
                        }
                    }
                    if (!*else_terminated) {
                        auto cleaned = emit_cleanups_to(saved_cleanups.size());
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(merge_block);
                    }
                    locals = saved_locals;
                    cleanups = saved_cleanups;

                    builder.SetInsertPoint(merge_block);
                    if (*then_terminated && *else_terminated) {
                        builder.CreateUnreachable();
                        return true;
                    }
                    return false;
                }
                if (ast.is<intermediate::WhileStmt>(id)) {
                    const auto& statement = ast.get<intermediate::WhileStmt>(id);
                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* condition_block = llvm::BasicBlock::Create(context, "while.condition", parent);
                    auto* body_block = llvm::BasicBlock::Create(context, "while.body", parent);
                    auto* exit_block = llvm::BasicBlock::Create(context, "while.end", parent);
                    builder.CreateBr(condition_block);
                    builder.SetInsertPoint(condition_block);
                    auto condition = emit(statement.condition, nullptr);
                    if (!condition) {
                        return std::unexpected(condition.error());
                    }
                    if (!(*condition)->getType()->isIntegerTy(1)) {
                        return std::unexpected(unsupported("A while condition must have bool type"));
                    }
                    builder.CreateCondBr(*condition, body_block, exit_block);

                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    builder.SetInsertPoint(body_block);
                    loop_targets.push_back(LoopTarget{exit_block, condition_block, cleanups.size()});
                    auto body_terminated = emit_statement(statement.body);
                    loop_targets.pop_back();
                    if (!body_terminated) {
                        return std::unexpected(body_terminated.error());
                    }
                    if (!*body_terminated) {
                        auto cleaned = emit_cleanups_to(saved_cleanups.size());
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(condition_block);
                    }
                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    builder.SetInsertPoint(exit_block);
                    return false;
                }
                if (ast.is<intermediate::DoWhileStmt>(id)) {
                    const auto& statement = ast.get<intermediate::DoWhileStmt>(id);
                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* body_block = llvm::BasicBlock::Create(context, "do.body", parent);
                    auto* condition_block = llvm::BasicBlock::Create(context, "do.condition", parent);
                    auto* exit_block = llvm::BasicBlock::Create(context, "do.end", parent);
                    builder.CreateBr(body_block);
                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    builder.SetInsertPoint(body_block);
                    loop_targets.push_back(LoopTarget{exit_block, condition_block, cleanups.size()});
                    auto body_terminated = emit_statement(statement.body);
                    loop_targets.pop_back();
                    if (!body_terminated) {
                        return std::unexpected(body_terminated.error());
                    }
                    if (!*body_terminated) {
                        auto cleaned = emit_cleanups_to(saved_cleanups.size());
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(condition_block);
                    }
                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    builder.SetInsertPoint(condition_block);
                    auto condition = emit(statement.condition, nullptr);
                    if (!condition) {
                        return std::unexpected(condition.error());
                    }
                    if (!(*condition)->getType()->isIntegerTy(1)) {
                        return std::unexpected(unsupported("A do-while condition must have bool type"));
                    }
                    builder.CreateCondBr(*condition, body_block, exit_block);
                    builder.SetInsertPoint(exit_block);
                    return false;
                }
                if (ast.is<intermediate::ForStmt>(id)) {
                    const auto& statement = ast.get<intermediate::ForStmt>(id);
                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    if (statement.initializer) {
                        if (ast.is<intermediate::VariableDecl>(*statement.initializer) ||
                            ast.is<intermediate::VariableDeclGroup>(*statement.initializer)) {
                            auto initialized = emit_statement(*statement.initializer);
                            if (!initialized) {
                                return std::unexpected(initialized.error());
                            }
                        } else {
                            auto initialized = emit(*statement.initializer, nullptr);
                            if (!initialized) {
                                return std::unexpected(initialized.error());
                            }
                        }
                    }
                    const auto loop_locals = locals;
                    const usize loop_cleanup_depth = cleanups.size();
                    const auto loop_cleanups = cleanups;
                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* condition_block = llvm::BasicBlock::Create(context, "for.condition", parent);
                    auto* body_block = llvm::BasicBlock::Create(context, "for.body", parent);
                    auto* iteration_block = llvm::BasicBlock::Create(context, "for.iteration", parent);
                    auto* exit_block = llvm::BasicBlock::Create(context, "for.end", parent);
                    builder.CreateBr(condition_block);
                    builder.SetInsertPoint(condition_block);
                    if (statement.condition) {
                        auto condition = emit(*statement.condition, nullptr);
                        if (!condition) {
                            return std::unexpected(condition.error());
                        }
                        if (!(*condition)->getType()->isIntegerTy(1)) {
                            return std::unexpected(unsupported("A for condition must have bool type"));
                        }
                        builder.CreateCondBr(*condition, body_block, exit_block);
                    } else {
                        builder.CreateBr(body_block);
                    }
                    builder.SetInsertPoint(body_block);
                    loop_targets.push_back(LoopTarget{exit_block, iteration_block, loop_cleanup_depth});
                    auto body_terminated = emit_statement(statement.body);
                    loop_targets.pop_back();
                    if (!body_terminated) {
                        return std::unexpected(body_terminated.error());
                    }
                    if (!*body_terminated) {
                        auto cleaned = emit_cleanups_to(loop_cleanup_depth);
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(iteration_block);
                    }
                    locals = loop_locals;
                    cleanups = loop_cleanups;
                    builder.SetInsertPoint(iteration_block);
                    if (statement.iteration) {
                        auto iteration = emit(*statement.iteration, nullptr);
                        if (!iteration) {
                            return std::unexpected(iteration.error());
                        }
                    }
                    builder.CreateBr(condition_block);
                    builder.SetInsertPoint(exit_block);
                    auto cleaned = emit_cleanups_to(saved_cleanups.size());
                    if (!cleaned) {
                        return std::unexpected(cleaned.error());
                    }
                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    return false;
                }
                if (ast.is<intermediate::SwitchStmt>(id)) {
                    const auto& statement = ast.get<intermediate::SwitchStmt>(id);
                    auto condition = emit(statement.condition, nullptr);
                    if (!condition) {
                        return std::unexpected(condition.error());
                    }
                    if (!(*condition)->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("A switch condition must have an integer type"));
                    }

                    llvm::Function* parent = builder.GetInsertBlock()->getParent();
                    auto* exit_block = llvm::BasicBlock::Create(context, "switch.end", parent);
                    std::vector<llvm::BasicBlock*> clause_blocks;
                    clause_blocks.reserve(statement.clauses.size());
                    for (usize index = 0; index < statement.clauses.size(); ++index) {
                        clause_blocks.push_back(llvm::BasicBlock::Create(context, "switch.case", parent));
                    }

                    llvm::BasicBlock* default_block = exit_block;
                    for (usize index = 0; index < statement.clauses.size(); ++index) {
                        const auto& clause = statement.clauses[index];
                        if (!clause.value) {
                            default_block = clause_blocks[index];
                            continue;
                        }
                        if (!intermediate::evaluate_integer_constant(ast, *clause.value)) {
                            return std::unexpected(unsupported("Switch case label is not an integer constant expression"));
                        }
                    }

                    auto* dispatch =
                        builder.CreateSwitch(*condition, default_block, static_cast<unsigned>(statement.clauses.size()));
                    for (usize index = 0; index < statement.clauses.size(); ++index) {
                        const auto& clause = statement.clauses[index];
                        if (!clause.value) {
                            continue;
                        }
                        const i64 value = *intermediate::evaluate_integer_constant(ast, *clause.value);
                        auto* integer_type = llvm::cast<llvm::IntegerType>((*condition)->getType());
                        dispatch->addCase(llvm::ConstantInt::get(integer_type, static_cast<u64>(value), true),
                                          clause_blocks[index]);
                    }

                    const auto saved_locals = locals;
                    const auto saved_cleanups = cleanups;
                    loop_targets.push_back(LoopTarget{exit_block, nullptr, cleanups.size()});
                    for (usize index = 0; index < statement.clauses.size(); ++index) {
                        builder.SetInsertPoint(clause_blocks[index]);
                        bool terminated = false;
                        for (const intermediate::Expr::ID nested : statement.clauses[index].statements) {
                            auto result = emit_statement(nested);
                            if (!result) {
                                return std::unexpected(result.error());
                            }
                            if (*result) {
                                terminated = true;
                                break;
                            }
                        }
                        if (!terminated) {
                            builder.CreateBr(index + 1 < clause_blocks.size() ? clause_blocks[index + 1] : exit_block);
                        }
                    }
                    loop_targets.pop_back();
                    locals = saved_locals;
                    cleanups = saved_cleanups;
                    builder.SetInsertPoint(exit_block);
                    auto cleaned = emit_cleanups_to(saved_cleanups.size());
                    if (!cleaned) {
                        return std::unexpected(cleaned.error());
                    }
                    bool has_default = false;
                    bool every_clause_returns = true;
                    for (const intermediate::SwitchStmt::Clause& clause : statement.clauses) {
                        has_default = has_default || !clause.value.has_value();
                        every_clause_returns = every_clause_returns && !clause.statements.empty() &&
                                               ast.is<intermediate::ReturnStmt>(clause.statements.back());
                    }
                    if (has_default && every_clause_returns) {
                        builder.CreateUnreachable();
                        return true;
                    }
                    return false;
                }
                if (ast.is<intermediate::JumpStmt>(id)) {
                    if (loop_targets.empty()) {
                        return std::unexpected(unsupported("Loop jump outside a loop or switch"));
                    }
                    if (!ast.get<intermediate::JumpStmt>(id).is_continue) {
                        const LoopTarget target = loop_targets.back();
                        auto cleaned = emit_cleanups_to(target.cleanup_depth);
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(target.break_target);
                    } else {
                        const auto target =
                            std::find_if(loop_targets.rbegin(), loop_targets.rend(),
                                         [](const auto& candidate) { return candidate.continue_target != nullptr; });
                        if (target == loop_targets.rend()) {
                            return std::unexpected(unsupported("continue outside a loop"));
                        }
                        auto cleaned = emit_cleanups_to(target->cleanup_depth);
                        if (!cleaned) {
                            return std::unexpected(cleaned.error());
                        }
                        builder.CreateBr(target->continue_target);
                    }
                    return true;
                }
                if (ast.is<intermediate::DiscardStmt>(id)) {
                    const intermediate::DiscardStmt& discard = ast.get<intermediate::DiscardStmt>(id);
                    const intermediate::Expr::ID expression = discard.value;
                    if (discard.relocated_local) {
                        if (!ast.is<intermediate::NameExpr>(*discard.relocated_local)) {
                            return std::unexpected(unsupported("Discard semantic plan does not designate a local object"));
                        }
                        const std::string name(
                            interner.find(ast.get<intermediate::NameExpr>(*discard.relocated_local).name));
                        const auto local = locals.find(name);
                        if (local == locals.end() || local->second.type.pointer_depth != 0 ||
                            !local->second.type.array_extents.empty() || !class_types.contains(local->second.type.symbol)) {
                            return std::unexpected(unsupported("Discard relocation requires a local complete class object"));
                        }
                        const auto cleanup =
                            std::find_if(cleanups.rbegin(), cleanups.rend(), [&](const CleanupAction& candidate) {
                                return candidate.object == local->second.slot;
                            });
                        if (cleanup == cleanups.rend()) {
                            return std::unexpected(
                                unsupported("Relocated local object has no destruction responsibility to transfer"));
                        }
                        builder.CreateStore(llvm::ConstantInt::getFalse(context), cleanup->active);
                        auto destroyed = destroy_subobject(cleanup->type, cleanup->object);
                        if (!destroyed) {
                            return std::unexpected(destroyed.error());
                        }
                        return false;
                    }
                    if (ast.is<intermediate::UnaryExpr>(expression) &&
                        ast.get<intermediate::UnaryExpr>(expression).operation == frontend::Token::Kind::punc_dollar) {
                        const auto& relocation = ast.get<intermediate::UnaryExpr>(expression);
                        if (relocation.member_relocation) {
                            auto extracted = emit(expression, nullptr);
                            if (!extracted) {
                                return std::unexpected(extracted.error());
                            }
                            return false;
                        }
                        if (!ast.is<intermediate::UnaryExpr>(relocation.operand) ||
                            ast.get<intermediate::UnaryExpr>(relocation.operand).operation !=
                                frontend::Token::Kind::punc_star) {
                            return std::unexpected(
                                unsupported("Discard lowering only supports relocation through a tracked element pointer"));
                        }
                        auto object = emit_lvalue(relocation.operand);
                        if (!object) {
                            return std::unexpected(object.error());
                        }
                        auto destroyed = destroy_subobject(object->second, object->first);
                        if (!destroyed) {
                            return std::unexpected(destroyed.error());
                        }
                        return false;
                    }
                    auto value = emit(expression, nullptr);
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    return false;
                }
                if (ast.is<intermediate::AbandonStmt>(id)) {
                    const auto& statement = ast.get<intermediate::AbandonStmt>(id);
                    if (!ast.is<intermediate::UnaryExpr>(statement.value)) {
                        return std::unexpected(unsupported("Abandon lowering requires a direct object relocation"));
                    }
                    const auto& relocation = ast.get<intermediate::UnaryExpr>(statement.value);
                    if (relocation.operation != frontend::Token::Kind::punc_dollar ||
                        !ast.is<intermediate::NameExpr>(relocation.operand)) {
                        return std::unexpected(unsupported("Abandon lowering requires a direct object relocation"));
                    }
                    const std::string name(interner.find(ast.get<intermediate::NameExpr>(relocation.operand).name));
                    const auto local = locals.find(name);
                    if (local == locals.end()) {
                        return std::unexpected(unsupported("Unknown local object: " + name));
                    }
                    const auto cleanup =
                        std::find_if(cleanups.rbegin(), cleanups.rend(),
                                     [&](const CleanupAction& candidate) { return candidate.object == local->second.slot; });
                    if (cleanup != cleanups.rend()) {
                        builder.CreateStore(llvm::ConstantInt::getFalse(context), cleanup->active);
                    }
                    return false;
                }
                if (ast.is<intermediate::CallExpr>(id) || ast.is<intermediate::MemberCallExpr>(id) ||
                    ast.is<intermediate::OperatorCallExpr>(id) || ast.is<intermediate::AssignmentExpr>(id) ||
                    ast.is<intermediate::BinaryExpr>(id) || ast.is<intermediate::ConditionalExpr>(id) ||
                    ast.is<intermediate::UnaryExpr>(id) || ast.is<intermediate::MemberExpr>(id) ||
                    ast.is<intermediate::SubscriptExpr>(id) || ast.is<intermediate::NameExpr>(id) ||
                    ast.is<intermediate::IntegerExpr>(id) || ast.is<intermediate::BooleanExpr>(id) ||
                    ast.is<intermediate::StringExpr>(id) || ast.is<intermediate::CastExpr>(id)) {
                    auto result = emit(id, nullptr);
                    if (!result) {
                        return std::unexpected(result.error());
                    }
                    return false;
                }
                if (!ast.is<intermediate::ReturnStmt>(id)) {
                    return std::unexpected(unsupported("Unsupported statement"));
                }
                const auto& statement = ast.get<intermediate::ReturnStmt>(id);
                if (!statement.value) {
                    if (!return_type->isVoidTy()) {
                        return std::unexpected(unsupported("A non-void function must return a value"));
                    }
                    auto cleaned = emit_cleanups_to(0);
                    if (!cleaned) {
                        return std::unexpected(cleaned.error());
                    }
                    builder.CreateRetVoid();
                    return true;
                }
                if (return_type->isVoidTy()) {
                    auto value = emit(*statement.value, nullptr);
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    if (!(*value)->getType()->isVoidTy()) {
                        return std::unexpected(unsupported("A void function return operand must not supply a value"));
                    }
                    auto cleaned = emit_cleanups_to(0);
                    if (!cleaned) {
                        return std::unexpected(cleaned.error());
                    }
                    builder.CreateRetVoid();
                    return true;
                }
                auto value = emit_integer_conversion(*statement.value, function.return_type, return_type);
                if (!value) {
                    return std::unexpected(value.error());
                }
                if (!function.return_type.array_extents.empty() && function.return_type.pointer_depth == 0 &&
                    class_types.contains(function.return_type.symbol) && ast.is<intermediate::UnaryExpr>(*statement.value)) {
                    const auto& relocation = ast.get<intermediate::UnaryExpr>(*statement.value);
                    if (relocation.operation == frontend::Token::Kind::punc_dollar &&
                        ast.is<intermediate::NameExpr>(relocation.operand)) {
                        const std::string name(interner.find(ast.get<intermediate::NameExpr>(relocation.operand).name));
                        const auto local = locals.find(name);
                        if (local == locals.end()) {
                            return std::unexpected(
                                unsupported("Relocated return refers to an unknown local array: " + name));
                        }
                        const auto cleanup =
                            std::find_if(cleanups.rbegin(), cleanups.rend(), [&](const CleanupAction& candidate) {
                                return candidate.object == local->second.slot;
                            });
                        if (cleanup == cleanups.rend()) {
                            return std::unexpected(unsupported("Relocated class-array return has no cleanup action"));
                        }
                        builder.CreateStore(llvm::ConstantInt::getFalse(context), cleanup->active);
                    }
                }
                auto cleaned = emit_cleanups_to(0);
                if (!cleaned) {
                    return std::unexpected(cleaned.error());
                }
                builder.CreateRet(*value);
                return true;
            };

            for (intermediate::Expr::ID id : function.body) {
                if (has_return) {
                    return std::unexpected(unsupported("A statement cannot follow return"));
                }
                auto statement_result = emit_statement(id);
                if (!statement_result) {
                    return std::unexpected(statement_result.error());
                }
                has_return = *statement_result;
                if (has_return) {
                    break;
                }
            }
            if (!has_return) {
                if (return_type->isVoidTy()) {
                    auto cleaned = emit_cleanups_to(0);
                    if (!cleaned) {
                        return std::unexpected(cleaned.error());
                    }
                    builder.CreateRetVoid();
                } else {
                    return std::unexpected(unsupported("Every non-void function must return a value"));
                }
            }
        }

        return core::Result<void>();
    }

} // namespace backend
