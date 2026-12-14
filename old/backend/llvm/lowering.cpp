#include "lowering.hpp"
#include "string_literals.hpp"
#include "types.hpp"

#include "core/integer_type.hpp"

#include <llvm/IR/BasicBlock.h>
#include <llvm/ADT/APInt.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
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
#include <format>
#include <limits>
#include <string>
#include <string_view>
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

    } // namespace

    core::Result<void> lower_to_llvm(const intermediate::ir::Program& program, llvm::Module& module) {
        auto& context = module.getContext();
        llvm::IRBuilder<> builder(context);
        std::vector<llvm::StructType*> class_layouts(program.classes.size(), nullptr);
        for (const intermediate::ir::Class& declaration : program.classes) {
            const std::string name = std::format("{}.__cinnabar_{}", declaration.name, declaration.id.index() + 1);
            class_layouts[declaration.id.index()] = llvm::StructType::create(context, name);
        }
        for (const intermediate::ir::Class& declaration : program.classes) {
            if (!declaration.is_complete) {
                continue;
            }

            const std::string& name = declaration.name;
            llvm::StructType* class_type = class_layouts.at(declaration.id.index());
            if (!class_type->isOpaque()) {
                return std::unexpected(unsupported("Duplicate class definition: " + name));
            }

            std::vector<llvm::Type*> fields;
            fields.reserve(declaration.bases.size() + declaration.fields.size());
            for (const intermediate::ir::ClassBase& base : declaration.bases) {
                if (!base.class_type || base.class_type.index() >= class_layouts.size() ||
                    class_layouts[base.class_type.index()] == nullptr) {
                    return std::unexpected(unsupported("Base class layout is incomplete in " + name));
                }
                fields.push_back(class_layouts[base.class_type.index()]);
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

        const auto validate_array_addressability = [&](llvm::Type* array_type, u64 last_index, std::string_view description) -> core::Result<void> {
            if (last_index > maximum_pointer_index(module)) {
                return std::unexpected(unsupported(std::string(description) + " has an index outside the target pointer-index range"));
            }
            const llvm::TypeSize allocation_size = module.getDataLayout().getTypeAllocSize(array_type);
            if (allocation_size.isScalable() || allocation_size.getFixedValue() > maximum_pointer_index(module)) {
                return std::unexpected(unsupported(std::string(description) + " exceeds the target pointer-index range"));
            }
            return {};
        };
        const auto validate_array_type = [&](const intermediate::ir::Type& type) -> core::Result<void> {
            if (type.array_extents.empty()) {
                return {};
            }
            llvm::Type* array_type = lower_type(type, program, context, class_layouts);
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
        struct CallableABI {
            llvm::FunctionType* function_type = nullptr;
            std::vector<llvm::Type*> parameter_types;
            llvm::Type* result_storage_type = nullptr;
        };
        const auto derive_callable_abi = [&](const intermediate::ir::FunctionContract& contract,
                                             const std::vector<intermediate::ir::Parameter>& parameters, bool is_variadic,
                                             bool c_linkage, std::string_view name) -> core::Result<CallableABI> {
            llvm::Type* result_type = nullptr;
            if (const auto* ordinary = std::get_if<intermediate::ir::OrdinaryResultContract>(&contract)) {
                const intermediate::ir::Type* logical_result = program.find_type(ordinary->type);
                if (logical_result == nullptr) {
                    return std::unexpected(unsupported("Function signature has an invalid ordinary-result TypeId"));
                }
                if (logical_result->kind == intermediate::ir::TypeKind::tagged_result) {
                    if (c_linkage) {
                        return std::unexpected(unsupported("C-linkage functions cannot use the internal tagged-result ABI: " +
                                                            std::string(name)));
                    }
                    result_type = llvm::Type::getVoidTy(context);
                } else {
                    result_type = lower_type(*logical_result, program, context, class_layouts);
                }
            } else if (const auto* constructor = std::get_if<intermediate::ir::ConstructorContract>(&contract)) {
                if (!constructor->direct_failures.empty()) {
                    return std::unexpected(unsupported("Constructor failure ABI is not available for " + std::string(name)));
                }
                result_type = llvm::Type::getVoidTy(context);
            }
            if (result_type == nullptr) {
                return std::unexpected(unsupported("Unsupported return type in " + std::string(name)));
            }

            CallableABI abi;
            if (const auto* ordinary = std::get_if<intermediate::ir::OrdinaryResultContract>(&contract)) {
                const intermediate::ir::Type* logical_result = program.find_type(ordinary->type);
                if (logical_result != nullptr && logical_result->kind == intermediate::ir::TypeKind::tagged_result) {
                    abi.result_storage_type = lower_type(*logical_result, program, context, class_layouts);
                    if (abi.result_storage_type == nullptr || abi.result_storage_type->isVoidTy()) {
                        return std::unexpected(unsupported("Tagged-result storage type is unavailable for " + std::string(name)));
                    }
                }
            }
            abi.parameter_types.reserve(parameters.size());
            for (const intermediate::ir::Parameter& parameter : parameters) {
                const intermediate::ir::Type* logical_parameter = program.find_type(parameter.type);
                if (logical_parameter == nullptr) {
                    return std::unexpected(unsupported("Function signature has an invalid parameter TypeId"));
                }
                llvm::Type* physical_parameter = parameter.is_object_parameter || parameter.requires_mutable_access
                                                     ? llvm::PointerType::get(context, 0)
                                                     : lower_type(*logical_parameter, program, context, class_layouts);
                if (physical_parameter == nullptr || physical_parameter->isVoidTy()) {
                    return std::unexpected(unsupported("Unsupported parameter type in " + std::string(name)));
                }
                abi.parameter_types.push_back(physical_parameter);
            }
            std::vector<llvm::Type*> physical_parameters;
            physical_parameters.reserve(abi.parameter_types.size() + (abi.result_storage_type != nullptr ? 1 : 0));
            if (abi.result_storage_type != nullptr) {
                physical_parameters.push_back(llvm::PointerType::get(context, 0));
            }
            physical_parameters.insert(physical_parameters.end(), abi.parameter_types.begin(), abi.parameter_types.end());
            abi.function_type = llvm::FunctionType::get(result_type, physical_parameters, is_variadic);
            return abi;
        };
        const auto apply_callable_attributes = [&](llvm::Function& function, const CallableABI& abi) {
            if (abi.result_storage_type != nullptr) {
                function.addParamAttr(0, llvm::Attribute::getWithStructRetType(context, abi.result_storage_type));
            }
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
            if (const auto* result = std::get_if<intermediate::ir::OrdinaryResultContract>(&declaration.contract)) {
                const intermediate::ir::Type* return_type = program.find_type(result->type);
                if (!return_type) {
                    return std::unexpected(unsupported("Function has an invalid ordinary-result TypeId"));
                }
                auto valid_return = validate_array_type(*return_type);
                if (!valid_return) {
                    return std::unexpected(valid_return.error());
                }
            } else if (const auto* constructor = std::get_if<intermediate::ir::ConstructorContract>(&declaration.contract)) {
                if (!constructor->direct_failures.empty()) {
                    return std::unexpected(unsupported("Constructor failure ABI is not available for " + declaration.link_name));
                }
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
        for (const intermediate::ir::Function& declaration : program.functions) {
            if (declaration.is_template) {
                continue;
            }
            const std::string& name = declaration.link_name;
            auto abi = derive_callable_abi(declaration.contract, declaration.parameters, declaration.is_variadic,
                                           declaration.c_linkage, name);
            if (!abi) {
                return std::unexpected(abi.error());
            }
            llvm::Function* target = module.getFunction(name);
            if (target && target->getFunctionType() != abi->function_type) {
                return std::unexpected(unsupported("Conflicting declarations for function: " + name));
            }

            if (!target) {
                target = llvm::Function::Create(abi->function_type, llvm::GlobalValue::ExternalLinkage, name, module);
            }
            apply_callable_attributes(*target, *abi);
        }

        for (const intermediate::ir::FunctionInstance& instance : program.function_instances) {
            if (!instance.signature || instance.link_name.empty()) {
                continue;
            }
            auto abi = derive_callable_abi(instance.signature->contract, instance.signature->parameters,
                                           instance.signature->is_variadic, instance.signature->c_linkage, instance.link_name);
            if (!abi) {
                return std::unexpected(abi.error());
            }
            llvm::Function* target = module.getFunction(instance.link_name);
            if (target != nullptr && target->getFunctionType() != abi->function_type) {
                return std::unexpected(unsupported("Conflicting LLVM declarations for function instance: " + instance.link_name));
            }
            if (target == nullptr) {
                target = llvm::Function::Create(abi->function_type, llvm::GlobalValue::ExternalLinkage, instance.link_name, module);
            }
            apply_callable_attributes(*target, *abi);
        }

        // Emit verified monomorphic scalar-return CFGs directly from IR. This
        // path also handles function-template instances whose source declaration
        // remains the original, unsubstituted syntax node.
        for (const intermediate::ir::FunctionInstance& instance : program.function_instances) {
            const intermediate::ir::FunctionBody* body = instance.body();
            if (instance.state != intermediate::ir::FunctionInstance::State::complete || body == nullptr ||
                instance.link_name.empty()) {
                continue;
            }
            if (body->blocks.empty()) {
                return std::unexpected(unsupported("Verified IR function body has no blocks"));
            }
            llvm::Function* target = module.getFunction(instance.link_name);
            if (target == nullptr) {
                return std::unexpected(unsupported("IR function instance has no declared LLVM target: " + instance.link_name));
            }
            if (!instance.signature) {
                return std::unexpected(unsupported("IR function instance has no logical signature: " + instance.link_name));
            }
            auto instance_abi = derive_callable_abi(instance.signature->contract, instance.signature->parameters,
                                                    instance.signature->is_variadic, instance.signature->c_linkage,
                                                    instance.link_name);
            if (!instance_abi || target->getFunctionType() != instance_abi->function_type) {
                return std::unexpected(instance_abi ? unsupported("IR function definition does not match its derived callable ABI")
                                                    : instance_abi.error());
            }
            if (!target->empty()) {
                return std::unexpected(unsupported("Duplicate IR function-instance definition: " + instance.link_name));
            }
            const auto entry_record = std::find_if(body->blocks.begin(), body->blocks.end(), [&](const auto& block) {
                return block.id == body->entry;
            });
            if (entry_record == body->blocks.end() || !entry_record->arguments.empty() ||
                body->parameter_bindings.size() != instance_abi->parameter_types.size() ||
                body->parameter_bindings.size() + (instance_abi->result_storage_type != nullptr ? 1 : 0) != target->arg_size()) {
                return std::unexpected(unsupported("IR parameter bindings do not match the function signature: " + instance.link_name));
            }
            std::vector<llvm::BasicBlock*> llvm_blocks(body->blocks.size(), nullptr);
            for (const intermediate::ir::BasicBlock& source : body->blocks) {
                llvm_blocks.at(source.id.index()) = llvm::BasicBlock::Create(context, "bb", target);
            }
            std::vector<llvm::Value*> values(body->values.size(), nullptr);
            std::vector<llvm::Value*> storage_addresses(body->storages.size(), nullptr);
            for (const intermediate::ir::BasicBlock& source : body->blocks) {
                if (source.id == body->entry) {
                    continue;
                }
                builder.SetInsertPoint(llvm_blocks.at(source.id.index()));
                for (const intermediate::ir::Value::ID argument_id : source.arguments) {
                    if (!argument_id || argument_id.index() >= values.size()) {
                        return std::unexpected(unsupported("IR block contains an invalid argument value"));
                    }
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(argument_id.index()).type);
                    llvm::Type* type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (type == nullptr || type->isVoidTy()) {
                        return std::unexpected(unsupported("IR block argument has an unsupported LLVM type"));
                    }
                    values[argument_id.index()] = builder.CreatePHI(type, 2, "phi");
                }
            }

            auto* entry = llvm_blocks.at(body->entry.index());
            builder.SetInsertPoint(entry);
            auto argument = target->arg_begin();
            llvm::Value* result_storage = nullptr;
            if (instance_abi->result_storage_type != nullptr) {
                result_storage = &*argument;
                ++argument;
                if (!result_storage->getType()->isPointerTy()) {
                    return std::unexpected(unsupported("Tagged-result hidden storage parameter has an invalid LLVM type"));
                }
                if (!body->result_storage || body->result_storage->index() >= body->places.size()) {
                    return std::unexpected(unsupported("Tagged-result function body has no designated result destination"));
                }
                const intermediate::ir::Place& result_place = body->places.at(body->result_storage->index());
                if (!result_place.storage || result_place.storage.index() >= body->storages.size() ||
                    !body->storages.at(result_place.storage.index()).is_result_storage) {
                    return std::unexpected(unsupported("Tagged-result destination is not rooted in hidden result storage"));
                }
                storage_addresses[result_place.storage.index()] = result_storage;
            } else if (body->result_storage) {
                return std::unexpected(unsupported("A non-tagged function body declares hidden result storage"));
            }
            std::vector<llvm::Argument*> incoming_parameters;
            incoming_parameters.reserve(body->parameter_bindings.size());
            for (usize index = 0; index < body->parameter_bindings.size(); ++index, ++argument) {
                const intermediate::ir::Parameter& parameter = instance.signature->parameters[index];
                const bool address_bound = parameter.is_object_parameter || parameter.requires_mutable_access;
                incoming_parameters.push_back(&*argument);
                if (auto* value_id = std::get_if<intermediate::ir::Value::ID>(&body->parameter_bindings[index])) {
                    if (address_bound || !*value_id || value_id->index() >= values.size()) {
                        return std::unexpected(unsupported("IR by-value parameter binding does not match its callable ABI mode"));
                    }
                    const intermediate::ir::Type* logical_type = program.find_type(body->values.at(value_id->index()).type);
                    llvm::Type* lowered_logical_type = logical_type == nullptr
                                                           ? nullptr
                                                           : lower_type(*logical_type, program, context, class_layouts);
                    if (argument->getType() != instance_abi->parameter_types[index] ||
                        lowered_logical_type != argument->getType() || body->values.at(value_id->index()).type != parameter.type) {
                        return std::unexpected(unsupported("IR by-value parameter binding does not match the callable ABI"));
                    }
                    values[value_id->index()] = &*argument;
                } else {
                    const intermediate::ir::Place::ID place_id = std::get<intermediate::ir::Place::ID>(body->parameter_bindings[index]);
                    if (!address_bound || !place_id || place_id.index() >= body->places.size() || !argument->getType()->isPointerTy()) {
                        return std::unexpected(unsupported("IR address-passed parameter binding does not match the callable ABI"));
                    }
                    const intermediate::ir::Place& parameter_place = body->places.at(place_id.index());
                    if (parameter_place.type != parameter.type || !parameter_place.storage ||
                        parameter_place.storage.index() >= body->storages.size() ||
                        body->storages.at(parameter_place.storage.index()).parameter_index != std::optional<usize>{index}) {
                        return std::unexpected(unsupported("IR parameter place is not rooted in its incoming ABI address"));
                    }
                    storage_addresses[parameter_place.storage.index()] = &*argument;
                }
                argument->setName(instance.signature->parameters[index].source_name);
            }

            for (const intermediate::ir::Storage& storage : body->storages) {
                if (storage.is_result_storage) {
                    if (storage_addresses[storage.id.index()] == nullptr || storage_addresses[storage.id.index()] != result_storage) {
                        return std::unexpected(unsupported("Hidden result storage has no matching internal ABI argument"));
                    }
                    continue;
                }
                if (storage.parameter_index) {
                    if (*storage.parameter_index >= incoming_parameters.size() ||
                        storage_addresses[storage.id.index()] != incoming_parameters[*storage.parameter_index]) {
                        return std::unexpected(unsupported("Borrowed parameter storage has no matching incoming ABI address"));
                    }
                    continue;
                }
                const intermediate::ir::Type* semantic_type = program.find_type(storage.type);
                llvm::Type* type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                if (type == nullptr || type->isVoidTy()) {
                    return std::unexpected(unsupported("IR storage has an unsupported LLVM type"));
                }
                storage_addresses[storage.id.index()] = builder.CreateAlloca(type, nullptr, "local");
            }

            const auto place_address = [&](intermediate::ir::Place::ID place_id) -> llvm::Value* {
                if (!place_id || place_id.index() >= body->places.size()) {
                    return nullptr;
                }
                const intermediate::ir::Place& place = body->places[place_id.index()];
                const intermediate::ir::Type* root_semantic_type = nullptr;
                llvm::Value* address = nullptr;
                if (place.slice_value_root) {
                    if (place.slice_value_root->index() >= body->values.size() || values[place.slice_value_root->index()] == nullptr ||
                        place.projections.empty()) {
                        return nullptr;
                    }
                    root_semantic_type = program.find_type(body->values[place.slice_value_root->index()].type);
                } else {
                    if (!place.storage || place.storage.index() >= storage_addresses.size()) {
                        return nullptr;
                    }
                    const intermediate::ir::Storage& root_storage = body->storages.at(place.storage.index());
                    root_semantic_type = program.find_type(root_storage.type);
                    address = storage_addresses[place.storage.index()];
                }
                if (root_semantic_type == nullptr || (!place.slice_value_root && address == nullptr)) {
                    return nullptr;
                }
                intermediate::ir::Type current_semantic_type = *root_semantic_type;
                for (const intermediate::ir::Place::Projection& projection : place.projections) {
                    if (const auto* payload_projection =
                            std::get_if<intermediate::ir::Place::TaggedPayloadProjection>(&projection)) {
                        if (current_semantic_type.kind != intermediate::ir::TypeKind::tagged_result ||
                            payload_projection->alternative_index >= current_semantic_type.result_alternatives.size()) {
                            return nullptr;
                        }
                        llvm::Type* result_type = lower_type(current_semantic_type, program, context, class_layouts);
                        auto* aggregate_type = llvm::dyn_cast_or_null<llvm::StructType>(result_type);
                        const intermediate::ir::Type* payload_type =
                            program.find_type(current_semantic_type.result_alternatives[payload_projection->alternative_index]);
                        if (aggregate_type == nullptr || payload_type == nullptr ||
                            payload_projection->alternative_index + 1 >= aggregate_type->getNumElements()) {
                            return nullptr;
                        }
                        address = builder.CreateStructGEP(aggregate_type, address,
                                                          static_cast<unsigned>(payload_projection->alternative_index + 1),
                                                          "result.payload.addr");
                        current_semantic_type = *payload_type;
                    } else if (const auto* field_projection = std::get_if<intermediate::ir::Place::FieldProjection>(&projection)) {
                        if (current_semantic_type.kind != intermediate::ir::TypeKind::class_type || !current_semantic_type.class_type) {
                            return nullptr;
                        }
                        const intermediate::ir::Class* class_record = program.find_class(*current_semantic_type.class_type);
                        llvm::StructType* class_layout = class_record == nullptr ? nullptr : class_layouts.at(class_record->id.index());
                        if (class_record == nullptr || class_layout == nullptr || field_projection->field_index >= class_record->fields.size()) {
                            return nullptr;
                        }
                        const intermediate::ir::ClassField& field = class_record->fields[field_projection->field_index];
                        if (field.is_static) {
                            return nullptr;
                        }
                        address = builder.CreateStructGEP(class_layout, address,
                                                          static_cast<unsigned>(class_record->bases.size() + field_projection->field_index),
                                                          "field.addr");
                        const intermediate::ir::Type* field_type = program.find_type(field.type);
                        if (field_type == nullptr) {
                            return nullptr;
                        }
                        current_semantic_type = *field_type;
                    } else if (const auto* base_projection = std::get_if<intermediate::ir::Place::BaseProjection>(&projection)) {
                        if (current_semantic_type.kind != intermediate::ir::TypeKind::class_type || !current_semantic_type.class_type) {
                            return nullptr;
                        }
                        const intermediate::ir::Class* class_record = program.find_class(*current_semantic_type.class_type);
                        if (class_record == nullptr || base_projection->base_index >= class_record->bases.size()) {
                            return nullptr;
                        }
                        const intermediate::ir::ClassBase& base = class_record->bases[base_projection->base_index];
                        const intermediate::ir::Class* base_record = program.find_class(base.class_type);
                        if (base_record == nullptr) {
                            return nullptr;
                        }
                        address = builder.CreateStructGEP(class_layouts.at(class_record->id.index()), address,
                                                          static_cast<unsigned>(base_projection->base_index), "base.addr");
                        current_semantic_type.class_type = base.class_type;
                    } else if (std::holds_alternative<intermediate::ir::Place::DereferenceProjection>(projection)) {
                        if (current_semantic_type.pointer_depth != 0) {
                            --current_semantic_type.pointer_depth;
                        } else if (current_semantic_type.reference_kind != intermediate::ReferenceKind::none) {
                            current_semantic_type.reference_kind = intermediate::ReferenceKind::none;
                        } else {
                            return nullptr;
                        }
                        address = builder.CreateLoad(llvm::PointerType::get(context, 0), address, "deref.ptr");
                    } else if (const auto* index_projection = std::get_if<intermediate::ir::Place::IndexProjection>(&projection)) {
                        if (!index_projection->index || index_projection->index.index() >= values.size() ||
                            values[index_projection->index.index()] == nullptr) {
                            return nullptr;
                        }
                        if (current_semantic_type.qualifiers.is_slice()) {
                            if (!place.slice_value_root || place.projections.empty() || &projection != &place.projections.front()) {
                                return nullptr;
                            }
                            intermediate::ir::Type element_semantic_type = current_semantic_type;
                            element_semantic_type.qualifiers.shape = intermediate::TypeShape::scalar_or_array;
                            llvm::Type* element_type = lower_type(element_semantic_type, program, context, class_layouts);
                            llvm::Value* descriptor = values[place.slice_value_root->index()];
                            if (element_type == nullptr || element_type->isVoidTy() || descriptor == nullptr ||
                                !descriptor->getType()->isStructTy()) {
                                return nullptr;
                            }
                            llvm::Value* data = builder.CreateExtractValue(descriptor, 0, "slice.data");
                            address = builder.CreateInBoundsGEP(element_type, data, values[index_projection->index.index()], "slice.index.addr");
                            current_semantic_type = std::move(element_semantic_type);
                        } else if (current_semantic_type.pointer_depth != 0 ||
                                   current_semantic_type.reference_kind != intermediate::ReferenceKind::none) {
                            if (current_semantic_type.pointer_depth != 0) {
                                --current_semantic_type.pointer_depth;
                            } else {
                                current_semantic_type.reference_kind = intermediate::ReferenceKind::none;
                            }
                            llvm::Type* element_type = lower_type(current_semantic_type, program, context, class_layouts);
                            if (element_type == nullptr || element_type->isVoidTy()) {
                                return nullptr;
                            }
                            llvm::Value* pointer = builder.CreateLoad(llvm::PointerType::get(context, 0), address, "index.ptr");
                            address = builder.CreateInBoundsGEP(element_type, pointer, values[index_projection->index.index()], "index.addr");
                        } else if (!current_semantic_type.array_extents.empty()) {
                            llvm::Type* array_type = lower_type(current_semantic_type, program, context, class_layouts);
                            current_semantic_type.array_extents.erase(current_semantic_type.array_extents.begin());
                            // The projection's semantic type determines the element layout; the current type after
                            // removing one extent is the GEP element type.
                            llvm::Type* element_type = lower_type(current_semantic_type, program, context, class_layouts);
                            if (array_type == nullptr || element_type == nullptr || !array_type->isArrayTy()) {
                                return nullptr;
                            }
                            llvm::Value* indices[] = {llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 0),
                                                      values[index_projection->index.index()]};
                            address = builder.CreateInBoundsGEP(array_type, address, indices, "index.addr");
                        } else {
                            return nullptr;
                        }
                    }
                }
                const intermediate::ir::Type* expected_type = program.find_type(place.type);
                if (expected_type == nullptr) {
                    return nullptr;
                }
                current_semantic_type.id = {};
                intermediate::ir::Type expected_semantic_type = *expected_type;
                expected_semantic_type.id = {};
                current_semantic_type.qualifiers = {};
                expected_semantic_type.qualifiers = {};
                return intermediate::ir::TypeEqual{}(current_semantic_type, expected_semantic_type) ? address : nullptr;
            };
            struct PendingEdge {
                intermediate::ir::BasicBlock::ID target;
                std::vector<intermediate::ir::Value::ID> arguments;
                llvm::BasicBlock* source;
            };
            std::vector<PendingEdge> pending_edges;
            for (const intermediate::ir::BasicBlock& source_block : body->blocks) {
                builder.SetInsertPoint(llvm_blocks.at(source_block.id.index()));
                for (const intermediate::ir::BasicBlock::Instruction& instruction : source_block.instructions) {
                if (const auto* constant = std::get_if<intermediate::ir::BasicBlock::Instruction::Constant>(&instruction.operation)) {
                    if (!constant->result || constant->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR constant has an invalid result value"));
                    }
                    const intermediate::ir::Value& value = body->values.at(constant->result.index());
                    const intermediate::ir::Type* semantic_type = program.find_type(value.type);
                    llvm::Type* lowered_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    auto* integer_type = llvm::dyn_cast_or_null<llvm::IntegerType>(lowered_type);
                    const bool is_boolean = semantic_type != nullptr && semantic_type->kind == intermediate::ir::TypeKind::builtin &&
                                            semantic_type->builtin == BuiltinType::bool_type;
                    if (integer_type == nullptr ||
                        (is_boolean ? (integer_type->getBitWidth() != 1 || constant->representation.size() != 1 ||
                                       constant->representation.front() > 1)
                                    : constant->representation.size() * 8 != integer_type->getBitWidth())) {
                        return std::unexpected(unsupported("IR integer constant has an invalid LLVM type or width"));
                    }
                    llvm::APInt bits(integer_type->getBitWidth(), 0);
                    for (usize byte = 0; byte < constant->representation.size(); ++byte) {
                        bits |= llvm::APInt(integer_type->getBitWidth(), constant->representation[byte]) << (byte * 8);
                    }
                    values[constant->result.index()] = llvm::ConstantInt::get(integer_type, bits);
                } else if (const auto* zero = std::get_if<intermediate::ir::BasicBlock::Instruction::ZeroValue>(&instruction.operation)) {
                    if (!zero->result || zero->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR scalar zero value has an invalid result"));
                    }
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(zero->result.index()).type);
                    llvm::Type* lowered_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (lowered_type == nullptr || lowered_type->isVoidTy() ||
                        (!lowered_type->isIntegerTy() && !lowered_type->isFloatingPointTy() && !lowered_type->isPointerTy())) {
                        return std::unexpected(unsupported("Verified scalar zero value has an unsupported LLVM type"));
                    }
                    values[zero->result.index()] = llvm::Constant::getNullValue(lowered_type);
                } else if (const auto* null_pointer =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::NullPointerConstant>(&instruction.operation)) {
                    if (!null_pointer->result || null_pointer->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR null-pointer constant has an invalid result value"));
                    }
                    const intermediate::ir::Value& value = body->values.at(null_pointer->result.index());
                    const intermediate::ir::Type* semantic_type = program.find_type(value.type);
                    llvm::Type* lowered_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (semantic_type == nullptr || semantic_type->kind != intermediate::ir::TypeKind::null_pointer ||
                        semantic_type->pointer_depth != 0 ||
                        semantic_type->reference_kind != intermediate::ReferenceKind::none || lowered_type == nullptr ||
                        !lowered_type->isPointerTy()) {
                        return std::unexpected(unsupported("IR null-pointer constant has an unsupported semantic type"));
                    }
                    values[null_pointer->result.index()] = llvm::Constant::getNullValue(lowered_type);
                } else if (const auto* string = std::get_if<intermediate::ir::BasicBlock::Instruction::StringConstant>(&instruction.operation)) {
                    if (!string->result || string->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR string literal has an invalid result value"));
                    }
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(string->result.index()).type);
                    llvm::Type* lowered_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    llvm::Value* literal = lower_string(string->bytes, module);
                    if (semantic_type == nullptr || semantic_type->kind != intermediate::ir::TypeKind::builtin ||
                        semantic_type->builtin != BuiltinType::char_type || semantic_type->pointer_depth != 1 ||
                        semantic_type->reference_kind != intermediate::ReferenceKind::none || lowered_type == nullptr ||
                        !lowered_type->isPointerTy() || literal == nullptr) {
                        return std::unexpected(unsupported("Verified string literal has an unsupported pointer type or payload"));
                    }
                    values[string->result.index()] = literal;
                } else if (const auto* cast = std::get_if<intermediate::ir::BasicBlock::Instruction::Cast>(&instruction.operation)) {
                    if (!cast->result || cast->result.index() >= values.size() || !cast->operand || cast->operand.index() >= values.size() ||
                        values[cast->operand.index()] == nullptr) {
                        return std::unexpected(unsupported("IR cast references an invalid value"));
                    }
                    llvm::Value* operand = values[cast->operand.index()];
                    const intermediate::ir::Type* operand_type = program.find_type(body->values.at(cast->operand.index()).type);
                    const intermediate::ir::Type* result_type = program.find_type(body->values.at(cast->result.index()).type);
                    llvm::Type* expected_type = result_type == nullptr ? nullptr : lower_type(*result_type, program, context, class_layouts);
                    if (expected_type == nullptr) {
                        return std::unexpected(unsupported("Verified cast has an unsupported LLVM type"));
                    }
                    llvm::Value* result = operand;
                    if (operand->getType()->isPointerTy() && expected_type->isPointerTy()) {
                        // LLVM uses opaque pointers, so supported pointer reinterpretations need no instruction.
                    } else if (operand->getType()->isPointerTy() && expected_type->isIntegerTy()) {
                        result = builder.CreatePtrToInt(operand, expected_type, "cast.ptrtoint");
                    } else if (operand->getType()->isIntegerTy() && expected_type->isPointerTy()) {
                        result = builder.CreateIntToPtr(operand, expected_type, "cast.inttoptr");
                    } else if (operand->getType()->isIntegerTy() && expected_type->isIntegerTy()) {
                        const bool to_boolean = result_type->kind == intermediate::ir::TypeKind::builtin &&
                                                result_type->builtin == BuiltinType::bool_type;
                        if (to_boolean) {
                            result = builder.CreateICmpNE(operand, llvm::ConstantInt::get(operand->getType(), 0), "cast.bool");
                        } else if (operand->getType() != expected_type) {
                        const auto source_integer = operand_type != nullptr && operand_type->kind == intermediate::ir::TypeKind::builtin
                                                        ? core::find_integer_type(operand_type->builtin)
                                                        : std::nullopt;
                        result = builder.CreateIntCast(operand, expected_type, source_integer && source_integer->is_signed, "cast.int");
                        }
                    } else {
                        return std::unexpected(unsupported("Verified cast has incompatible LLVM source and result types"));
                    }
                    values[cast->result.index()] = result;
                } else if (const auto* binary = std::get_if<intermediate::ir::BasicBlock::Instruction::Binary>(&instruction.operation)) {
                    if (!binary->result || binary->result.index() >= values.size() || !binary->left || !binary->right ||
                        binary->left.index() >= values.size() || binary->right.index() >= values.size() ||
                        values[binary->left.index()] == nullptr || values[binary->right.index()] == nullptr) {
                        return std::unexpected(unsupported("IR binary operation references an invalid value"));
                    }
                    llvm::Value* left = values[binary->left.index()];
                    llvm::Value* right = values[binary->right.index()];
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(binary->left.index()).type);
                    const intermediate::ir::Type* right_semantic_type = program.find_type(body->values.at(binary->right.index()).type);
                    const bool equality = binary->operation == frontend::Token::Kind::punc_equalequal ||
                                          binary->operation == frontend::Token::Kind::punc_exclamationequal;
                    const auto is_pointer_or_null = [](const intermediate::ir::Type* type) {
                        return type != nullptr &&
                               (type->kind == intermediate::ir::TypeKind::null_pointer || type->pointer_depth != 0);
                    };
                    const bool pointer_equality = equality && left->getType()->isPointerTy() && right->getType()->isPointerTy() &&
                                                  left->getType() == right->getType() && is_pointer_or_null(semantic_type) &&
                                                  is_pointer_or_null(right_semantic_type);
                    if (left->getType() != right->getType() || (!left->getType()->isIntegerTy() && !pointer_equality)) {
                        return std::unexpected(unsupported("IR binary operands must have the same integer type, or matching pointers for equality"));
                    }
                    const auto integer = semantic_type == nullptr ? std::nullopt : core::find_integer_type(semantic_type->builtin);
                    const bool is_signed = integer ? integer->is_signed : false;
                    llvm::Value* result = nullptr;
                    using Kind = frontend::Token::Kind;
                    switch (binary->operation) {
                    case Kind::punc_plus: result = builder.CreateAdd(left, right, "add"); break;
                    case Kind::punc_minus: result = builder.CreateSub(left, right, "sub"); break;
                    case Kind::punc_star: result = builder.CreateMul(left, right, "mul"); break;
                    case Kind::punc_slash: result = is_signed ? builder.CreateSDiv(left, right, "div") : builder.CreateUDiv(left, right, "div"); break;
                    case Kind::punc_percent: result = is_signed ? builder.CreateSRem(left, right, "rem") : builder.CreateURem(left, right, "rem"); break;
                    case Kind::punc_ampersand: result = builder.CreateAnd(left, right, "and"); break;
                    case Kind::punc_pipe: result = builder.CreateOr(left, right, "or"); break;
                    case Kind::punc_caret: result = builder.CreateXor(left, right, "xor"); break;
                    case Kind::punc_lchevron_lchevron: result = builder.CreateShl(left, right, "shl"); break;
                    case Kind::punc_rchevron_rchevron: result = is_signed ? builder.CreateAShr(left, right, "shr") : builder.CreateLShr(left, right, "shr"); break;
                    case Kind::punc_equalequal: result = builder.CreateICmpEQ(left, right, "eq"); break;
                    case Kind::punc_exclamationequal: result = builder.CreateICmpNE(left, right, "ne"); break;
                    case Kind::punc_lchevron: result = is_signed ? builder.CreateICmpSLT(left, right, "lt") : builder.CreateICmpULT(left, right, "lt"); break;
                    case Kind::punc_rchevron: result = is_signed ? builder.CreateICmpSGT(left, right, "gt") : builder.CreateICmpUGT(left, right, "gt"); break;
                    case Kind::punc_lchevron_equal: result = is_signed ? builder.CreateICmpSLE(left, right, "le") : builder.CreateICmpULE(left, right, "le"); break;
                    case Kind::punc_rchevron_equal: result = is_signed ? builder.CreateICmpSGE(left, right, "ge") : builder.CreateICmpUGE(left, right, "ge"); break;
                    default: return std::unexpected(unsupported("Unsupported binary operation in verified IR"));
                    }
                    const intermediate::ir::Type* result_semantic_type = program.find_type(body->values.at(binary->result.index()).type);
                    llvm::Type* expected_type = result_semantic_type == nullptr ? nullptr : lower_type(*result_semantic_type, program, context, class_layouts);
                    if (expected_type == nullptr || result->getType() != expected_type) {
                        return std::unexpected(unsupported("IR binary result type does not match the operation result"));
                    }
                    values[binary->result.index()] = result;
                } else if (const auto* pointer_offset = std::get_if<intermediate::ir::BasicBlock::Instruction::PointerOffset>(&instruction.operation)) {
                    if (!pointer_offset->result || pointer_offset->result.index() >= values.size() || !pointer_offset->pointer ||
                        pointer_offset->pointer.index() >= values.size() || !pointer_offset->offset ||
                        pointer_offset->offset.index() >= values.size() || values[pointer_offset->pointer.index()] == nullptr ||
                        values[pointer_offset->offset.index()] == nullptr || !values[pointer_offset->pointer.index()]->getType()->isPointerTy() ||
                        !values[pointer_offset->offset.index()]->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("IR pointer offset references an invalid pointer or integer offset"));
                    }
                    const intermediate::ir::Type* pointer_type = program.find_type(body->values.at(pointer_offset->pointer.index()).type);
                    const intermediate::ir::Type* offset_type = program.find_type(body->values.at(pointer_offset->offset.index()).type);
                    const intermediate::ir::Type* result_type = program.find_type(body->values.at(pointer_offset->result.index()).type);
                    if (pointer_type == nullptr || offset_type == nullptr || result_type == nullptr ||
                        pointer_type->pointer_depth == 0 || result_type->id != pointer_type->id) {
                        return std::unexpected(unsupported("IR pointer offset semantic types are inconsistent"));
                    }
                    intermediate::ir::Type pointee_type = *pointer_type;
                    --pointee_type.pointer_depth;
                    llvm::Type* llvm_pointee = lower_type(pointee_type, program, context, class_layouts);
                    llvm::Value* index = values[pointer_offset->offset.index()];
                    const auto integer = core::find_integer_type(offset_type->builtin);
                    const unsigned pointer_width = pointer_index_type(module, context)->getBitWidth();
                    if (llvm_pointee == nullptr || llvm_pointee->isVoidTy() || llvm_pointee->isFunctionTy() || !integer || pointer_width == 0 ||
                        !module.getDataLayout().getTypeAllocSize(llvm_pointee).isScalable() &&
                            module.getDataLayout().getTypeAllocSize(llvm_pointee).getFixedValue() == 0) {
                        return std::unexpected(unsupported("IR pointer offset has no supported sized pointee or integer index"));
                    }
                    index = builder.CreateIntCast(index, pointer_index_type(module, context), integer->is_signed, "ptr.index");
                    llvm::Value* result = builder.CreateGEP(llvm_pointee, values[pointer_offset->pointer.index()], index, "ptr.offset");
                    if (result->getType() != values[pointer_offset->pointer.index()]->getType()) {
                        return std::unexpected(unsupported("IR pointer offset result changed its pointer representation"));
                    }
                    values[pointer_offset->result.index()] = result;
                } else if (const auto* unary = std::get_if<intermediate::ir::BasicBlock::Instruction::Unary>(&instruction.operation)) {
                    if (!unary->result || unary->result.index() >= values.size() || !unary->operand || unary->operand.index() >= values.size() ||
                        values[unary->operand.index()] == nullptr || !values[unary->operand.index()]->getType()->isIntegerTy()) {
                        return std::unexpected(unsupported("IR unary operation references an invalid integer value"));
                    }
                    llvm::Value* operand = values[unary->operand.index()];
                    llvm::Value* result = nullptr;
                    switch (unary->operation) {
                    case frontend::Token::Kind::punc_plus: result = operand; break;
                    case frontend::Token::Kind::punc_minus: result = builder.CreateNeg(operand, "neg"); break;
                    case frontend::Token::Kind::punc_tilde: result = builder.CreateNot(operand, "not"); break;
                    case frontend::Token::Kind::punc_exclamation:
                        result = builder.CreateICmpEQ(operand, llvm::ConstantInt::get(operand->getType(), 0), "logical.not");
                        break;
                    default: return std::unexpected(unsupported("Unsupported unary operator in verified IR"));
                    }
                    const intermediate::ir::Value& semantic_result = body->values.at(unary->result.index());
                    const intermediate::ir::Type* semantic_type = program.find_type(semantic_result.type);
                    llvm::Type* expected_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (expected_type == nullptr) {
                        return std::unexpected(unsupported("IR unary operation has an unsupported result type"));
                    }
                    if (result->getType() != expected_type) {
                        if (result->getType()->isIntegerTy() && expected_type->isIntegerTy()) {
                            const intermediate::ir::Type* operand_type = program.find_type(body->values.at(unary->operand.index()).type);
                            const auto integer = operand_type == nullptr ? std::nullopt : core::find_integer_type(operand_type->builtin);
                            result = builder.CreateIntCast(result, expected_type, integer && integer->is_signed, "unary.cast");
                        } else {
                            return std::unexpected(unsupported("IR unary result type does not match the operation result"));
                        }
                    }
                    values[unary->result.index()] = result;
                } else if (const auto* live = std::get_if<intermediate::ir::BasicBlock::Instruction::StorageLive>(&instruction.operation)) {
                    if (!live->storage || live->storage.index() >= storage_addresses.size()) {
                        return std::unexpected(unsupported("IR storage-live operation references invalid storage"));
                    }
                } else if (const auto* dead = std::get_if<intermediate::ir::BasicBlock::Instruction::StorageDead>(&instruction.operation)) {
                    if (!dead->storage || dead->storage.index() >= storage_addresses.size()) {
                        return std::unexpected(unsupported("IR storage-dead operation references invalid storage"));
                    }
                } else if (const auto* initialize =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::DefaultInitialize>(&instruction.operation)) {
                    llvm::Value* object_address = place_address(initialize->object);
                    const intermediate::ir::Place& object_place = body->places.at(initialize->object.index());
                    const intermediate::ir::Type* object_type = program.find_type(object_place.type);
                    const intermediate::ir::Class* class_record = object_type != nullptr && object_type->class_type
                                                                       ? program.find_class(*object_type->class_type)
                                                                       : nullptr;
                    llvm::StructType* class_layout = class_record == nullptr ? nullptr : class_layouts.at(class_record->id.index());
                    if (object_address == nullptr || class_record == nullptr || class_layout == nullptr) {
                        return std::unexpected(unsupported("IR DefaultInitialize references an unsupported class place"));
                    }
                    for (const intermediate::ir::DefaultInitializationAction& action : initialize->actions) {
                        if (action.field_path.size() != 1 || action.field_path.front() >= class_record->fields.size()) {
                            return std::unexpected(unsupported("IR DefaultInitialize has an unsupported field path"));
                        }
                        const intermediate::ir::ClassField& field = class_record->fields[action.field_path.front()];
                        const unsigned layout_index = static_cast<unsigned>(class_record->bases.size() + action.field_path.front());
                        if (field.is_static || field.type != action.type || layout_index >= class_layout->getNumElements()) {
                            return std::unexpected(unsupported("IR DefaultInitialize action does not match the class layout"));
                        }
                        const intermediate::ir::Type* field_semantic_type = program.find_type(action.type);
                        llvm::Type* field_type = field_semantic_type == nullptr
                                                      ? nullptr
                                                      : lower_type(*field_semantic_type, program, context, class_layouts);
                        if (field_type == nullptr || field_type->isVoidTy()) {
                            return std::unexpected(unsupported("IR DefaultInitialize field has no LLVM scalar type"));
                        }
                        llvm::Value* field_address = builder.CreateStructGEP(class_layout, object_address, layout_index, "default.field.addr");
                        builder.CreateStore(llvm::Constant::getNullValue(field_type), field_address);
                    }
                } else if (const auto* end_lifetime = std::get_if<intermediate::ir::BasicBlock::Instruction::Destroy>(&instruction.operation)) {
                    if (!end_lifetime->relocation_source_kind && place_address(end_lifetime->object) == nullptr) {
                        return std::unexpected(unsupported("IR object-lifetime end references an unsupported place"));
                    }
                } else if (const auto* end_result_lifetime =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::DestroyTaggedResult>(&instruction.operation)) {
                    if (place_address(end_result_lifetime->result) == nullptr) {
                        return std::unexpected(unsupported("IR tagged-result lifetime end references an unsupported place"));
                    }
                } else if (const auto* address = std::get_if<intermediate::ir::BasicBlock::Instruction::AddressOf>(&instruction.operation)) {
                    llvm::Value* source = place_address(address->source);
                    if (source == nullptr || !address->result || address->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR address-of operation references an unsupported place or result"));
                    }
                    values[address->result.index()] = source;
                } else if (const auto* reference = std::get_if<intermediate::ir::BasicBlock::Instruction::ReferenceFromPointer>(&instruction.operation)) {
                    if (!reference->result || reference->result.index() >= values.size() || !reference->pointer ||
                        reference->pointer.index() >= values.size() || values[reference->pointer.index()] == nullptr ||
                        !values[reference->pointer.index()]->getType()->isPointerTy()) {
                        return std::unexpected(unsupported("IR reference binding has an invalid pointer or result"));
                    }
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(reference->result.index()).type);
                    llvm::Type* expected_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (expected_type == nullptr || !expected_type->isPointerTy()) {
                        return std::unexpected(unsupported("Verified reference binding has an unsupported reference type"));
                    }
                    values[reference->result.index()] = values[reference->pointer.index()];
                } else if (const auto* relocation =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::RelocateTemporaryReference>(
                                   &instruction.operation)) {
                    if (relocation->source_kind != intermediate::ir::RelocationSourceKind::ordinary_indirect_designation ||
                        !std::holds_alternative<intermediate::ir::Place::ID>(relocation->source) || !relocation->result ||
                        relocation->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR temporary-reference relocation has an unsupported source category"));
                    }
                    llvm::Value* source = place_address(std::get<intermediate::ir::Place::ID>(relocation->source));
                    const intermediate::ir::Type* semantic_type =
                        program.find_type(body->values.at(relocation->result.index()).type);
                    llvm::Type* result_type = semantic_type == nullptr
                                                  ? nullptr
                                                  : lower_type(*semantic_type, program, context, class_layouts);
                    if (source == nullptr || result_type == nullptr || !result_type->isPointerTy()) {
                        return std::unexpected(unsupported("IR temporary-reference relocation has an unsupported place or type"));
                    }
                    values[relocation->result.index()] = source;
                } else if (const auto* expiry =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::ExpireTemporaryReference>(
                                   &instruction.operation)) {
                    if (expiry->source_kind != intermediate::ir::RelocationSourceKind::ordinary_indirect_designation ||
                        !expiry->reference || expiry->reference.index() >= values.size() ||
                        values[expiry->reference.index()] == nullptr) {
                        return std::unexpected(unsupported("IR temporary-reference expiry has no ordinary relocation result"));
                    }
                } else if (const auto* indirect_load = std::get_if<intermediate::ir::BasicBlock::Instruction::LoadIndirect>(&instruction.operation)) {
                    if (!indirect_load->pointer || indirect_load->pointer.index() >= values.size() ||
                        values[indirect_load->pointer.index()] == nullptr || !values[indirect_load->pointer.index()]->getType()->isPointerTy() ||
                        !indirect_load->result || indirect_load->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR indirect load references an invalid pointer or result"));
                    }
                    const intermediate::ir::Type* semantic_type = program.find_type(body->values.at(indirect_load->result.index()).type);
                    llvm::Type* loaded_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (loaded_type == nullptr || loaded_type->isVoidTy()) {
                        return std::unexpected(unsupported("IR indirect load has an unsupported result type"));
                    }
                    values[indirect_load->result.index()] = builder.CreateLoad(loaded_type, values[indirect_load->pointer.index()], "indirect.load");
                } else if (const auto* indirect_store = std::get_if<intermediate::ir::BasicBlock::Instruction::StoreIndirect>(&instruction.operation)) {
                    if (!indirect_store->pointer || indirect_store->pointer.index() >= values.size() ||
                        values[indirect_store->pointer.index()] == nullptr || !values[indirect_store->pointer.index()]->getType()->isPointerTy() ||
                        !indirect_store->value || indirect_store->value.index() >= values.size() ||
                        values[indirect_store->value.index()] == nullptr) {
                        return std::unexpected(unsupported("IR indirect store references an invalid pointer or value"));
                    }
                    builder.CreateStore(values[indirect_store->value.index()], values[indirect_store->pointer.index()]);
                } else if (const auto* load = std::get_if<intermediate::ir::BasicBlock::Instruction::Load>(&instruction.operation)) {
                    llvm::Value* address = place_address(load->source);
                    if (address == nullptr || !load->result || load->result.index() >= values.size()) {
                        return std::unexpected(unsupported("IR load references an unsupported place or result"));
                    }
                    const intermediate::ir::Value& value = body->values.at(load->result.index());
                    const intermediate::ir::Type* semantic_type = program.find_type(value.type);
                    llvm::Type* lowered_type = semantic_type == nullptr ? nullptr : lower_type(*semantic_type, program, context, class_layouts);
                    if (lowered_type == nullptr) {
                        return std::unexpected(unsupported("IR load has an unsupported result type"));
                    }
                    values[load->result.index()] = builder.CreateLoad(lowered_type, address, "load");
                } else if (const auto* store = std::get_if<intermediate::ir::BasicBlock::Instruction::Store>(&instruction.operation)) {
                    llvm::Value* address = place_address(store->destination);
                    if (address == nullptr || !store->value || store->value.index() >= values.size() || values[store->value.index()] == nullptr) {
                        return std::unexpected(unsupported("IR store references an unsupported place or value"));
                    }
                    builder.CreateStore(values[store->value.index()], address);
                } else if (const auto* call = std::get_if<intermediate::ir::BasicBlock::Instruction::Call>(&instruction.operation)) {
                    const intermediate::ir::FunctionInstance* callee = program.find_function_instance(call->callee);
                    llvm::Function* llvm_callee = callee == nullptr ? nullptr : module.getFunction(callee->link_name);
                    if (callee == nullptr || !callee->signature || llvm_callee == nullptr) {
                        return std::unexpected(unsupported("IR call references a function instance without an LLVM declaration"));
                    }
                    auto callee_abi = derive_callable_abi(callee->signature->contract, callee->signature->parameters,
                                                          callee->signature->is_variadic, callee->signature->c_linkage,
                                                          callee->link_name);
                    if (!callee_abi || llvm_callee->getFunctionType() != callee_abi->function_type) {
                        return std::unexpected(callee_abi ? unsupported("IR call target does not match its derived callable ABI")
                                                          : callee_abi.error());
                    }
                    std::vector<llvm::Value*> arguments;
                    llvm::Value* result_destination = nullptr;
                    if (callee_abi->result_storage_type != nullptr) {
                        if (!call->result_destination) {
                            return std::unexpected(unsupported("Tagged-result call has no destination place"));
                        }
                        result_destination = place_address(*call->result_destination);
                        if (result_destination == nullptr) {
                            return std::unexpected(unsupported("Tagged-result call destination has no LLVM address"));
                        }
                        arguments.push_back(result_destination);
                    } else if (call->result_destination) {
                        return std::unexpected(unsupported("A scalar call cannot provide tagged-result storage"));
                    }
                    const auto append_argument = [&](const intermediate::ir::CallArgument& item) -> bool {
                        if (const auto* value = std::get_if<intermediate::ir::Value::ID>(&item)) {
                            if (!*value || value->index() >= values.size() || values[value->index()] == nullptr) {
                                return false;
                            }
                            arguments.push_back(values[value->index()]);
                        } else {
                            llvm::Value* address = place_address(std::get<intermediate::ir::PlaceArgument>(item).place);
                            if (address == nullptr) {
                                return false;
                            }
                            arguments.push_back(address);
                        }
                        return true;
                    };
                    if (call->receiver && !append_argument(*call->receiver)) {
                        return std::unexpected(unsupported("IR call receiver cannot be lowered"));
                    }
                    for (const intermediate::ir::CallArgument& item : call->arguments) {
                        if (!append_argument(item)) {
                            return std::unexpected(unsupported("IR call argument cannot be lowered"));
                        }
                    }
                    const usize hidden_argument_count = callee_abi->result_storage_type != nullptr ? 1 : 0;
                    if (arguments.size() < callee_abi->parameter_types.size() + hidden_argument_count ||
                        (!callee->signature->is_variadic &&
                         arguments.size() != callee_abi->parameter_types.size() + hidden_argument_count) ||
                        (hidden_argument_count != 0 && !arguments.front()->getType()->isPointerTy())) {
                        return std::unexpected(unsupported("IR call argument count does not match its callable ABI"));
                    }
                    for (usize index = 0; index < callee_abi->parameter_types.size(); ++index) {
                        if (arguments[index + hidden_argument_count]->getType() != callee_abi->parameter_types[index]) {
                            return std::unexpected(unsupported("IR call argument type does not match its callable ABI"));
                        }
                    }
                    llvm::CallInst* emitted = builder.CreateCall(llvm_callee, arguments);
                    if (call->result) {
                        if (call->result->index() >= values.size() || callee_abi->result_storage_type != nullptr) {
                            return std::unexpected(unsupported("IR call result does not match the callee signature"));
                        }
                        const intermediate::ir::Type* logical_result =
                            program.find_type(body->values.at(call->result->index()).type);
                        llvm::Type* physical_result = logical_result == nullptr
                                                           ? nullptr
                                                           : lower_type(*logical_result, program, context, class_layouts);
                        if (physical_result == nullptr || emitted->getType() != physical_result) {
                            return std::unexpected(unsupported("IR call result type does not match its logical result contract"));
                        }
                        values[call->result->index()] = emitted;
                    } else if (callee_abi->result_storage_type != nullptr &&
                               (result_destination == nullptr || !emitted->getType()->isVoidTy())) {
                        return std::unexpected(unsupported("Tagged-result call did not initialize its destination through the sret ABI"));
                    }
                } else if (const auto* make_result =
                               std::get_if<intermediate::ir::BasicBlock::Instruction::MakeResultAlternative>(&instruction.operation)) {
                    if (!make_result->result || make_result->result.index() >= values.size()) {
                        return std::unexpected(unsupported("Tagged-result construction has an invalid result value"));
                    }
                    const intermediate::ir::Value& result_record = body->values.at(make_result->result.index());
                    const intermediate::ir::Type* semantic_result = program.find_type(result_record.type);
                    llvm::Type* physical_result = semantic_result == nullptr ? nullptr
                                                                            : lower_type(*semantic_result, program, context, class_layouts);
                    auto* aggregate_type = llvm::dyn_cast_or_null<llvm::StructType>(physical_result);
                    if (aggregate_type == nullptr || make_result->alternative_index + 1 >= aggregate_type->getNumElements()) {
                        return std::unexpected(unsupported("Tagged-result construction has no matching LLVM aggregate field"));
                    }
                    llvm::Value* aggregate = llvm::UndefValue::get(aggregate_type);
                    llvm::Value* tag = llvm::ConstantInt::get(aggregate_type->getElementType(0), make_result->alternative_index);
                    aggregate = builder.CreateInsertValue(aggregate, tag, {0}, "result.tag");
                    if (make_result->payload) {
                        const intermediate::ir::Value::ID payload_id = *make_result->payload;
                        if (!payload_id || payload_id.index() >= values.size() || values[payload_id.index()] == nullptr ||
                            values[payload_id.index()]->getType() != aggregate_type->getElementType(make_result->alternative_index + 1)) {
                            return std::unexpected(unsupported("Tagged-result payload does not match its LLVM alternative field"));
                        }
                        aggregate = builder.CreateInsertValue(aggregate, values[payload_id.index()],
                                                              {static_cast<unsigned>(make_result->alternative_index + 1)},
                                                              "result.payload");
                    }
                    values[make_result->result.index()] = aggregate;
                } else if (const auto* commit = std::get_if<intermediate::ir::BasicBlock::Instruction::CommitTaggedResultAlternative>(
                               &instruction.operation)) {
                    llvm::Value* owner_address = place_address(commit->result);
                    const intermediate::ir::Place* owner_place = commit->result && commit->result.index() < body->places.size()
                                                                     ? &body->places[commit->result.index()]
                                                                     : nullptr;
                    const intermediate::ir::Type* semantic_owner =
                        owner_place == nullptr ? nullptr : program.find_type(owner_place->type);
                    llvm::Type* physical_owner = semantic_owner == nullptr
                                                     ? nullptr
                                                     : lower_type(*semantic_owner, program, context, class_layouts);
                    auto* aggregate_type = llvm::dyn_cast_or_null<llvm::StructType>(physical_owner);
                    if (owner_address == nullptr || aggregate_type == nullptr ||
                        commit->alternative_index >= semantic_owner->result_alternatives.size() ||
                        commit->alternative_index + 1 >= aggregate_type->getNumElements()) {
                        return std::unexpected(unsupported("Tagged-result tag commit references an unsupported owner or alternative"));
                    }
                    llvm::Value* tag_address = builder.CreateStructGEP(aggregate_type, owner_address, 0, "result.tag.addr");
                    builder.CreateStore(llvm::ConstantInt::get(aggregate_type->getElementType(0), commit->alternative_index),
                                        tag_address);
                } else {
                    return std::unexpected(unsupported("Unsupported operation in a verified scalar-return IR body"));
                }
            }

                if (!source_block.terminator.control) {
                    return std::unexpected(unsupported("Verified IR block has no terminator"));
                }
                core::Result<void> terminator_result;
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::Return>) {
                            if (!control.value) {
                                const bool sret_return = target->getReturnType()->isVoidTy() && instance_abi->result_storage_type != nullptr &&
                                                         body->result_storage.has_value() && result_storage != nullptr;
                                if ((!target->getReturnType()->isVoidTy() || instance_abi->result_storage_type != nullptr) && !sret_return) {
                                    terminator_result = std::unexpected(unsupported("IR void return does not match the LLVM function signature"));
                                } else {
                                    builder.CreateRetVoid();
                                }
                            } else {
                                const intermediate::ir::Value::ID value_id = *control.value;
                                if (!value_id || value_id.index() >= values.size() || values[value_id.index()] == nullptr ||
                                    (instance_abi->result_storage_type != nullptr
                                         ? values[value_id.index()]->getType() != instance_abi->result_storage_type || result_storage == nullptr
                                         : values[value_id.index()]->getType() != target->getReturnType())) {
                                    terminator_result = std::unexpected(unsupported("IR return value does not match the LLVM function signature"));
                                } else {
                                    if (instance_abi->result_storage_type != nullptr) {
                                        builder.CreateStore(values[value_id.index()], result_storage);
                                        builder.CreateRetVoid();
                                    } else {
                                        builder.CreateRet(values[value_id.index()]);
                                    }
                                }
                            }
                        } else if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::Branch>) {
                            if (!control.target || control.target.index() >= llvm_blocks.size()) {
                                terminator_result = std::unexpected(unsupported("IR branch targets an invalid block"));
                            } else {
                                builder.CreateBr(llvm_blocks[control.target.index()]);
                                pending_edges.push_back(PendingEdge{control.target, control.arguments, llvm_blocks[source_block.id.index()]});
                            }
                        } else if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::ConditionalBranch>) {
                            if (!control.condition || control.condition.index() >= values.size() || values[control.condition.index()] == nullptr ||
                                !values[control.condition.index()]->getType()->isIntegerTy(1) || !control.true_target || !control.false_target ||
                                control.true_target.index() >= llvm_blocks.size() || control.false_target.index() >= llvm_blocks.size()) {
                                terminator_result = std::unexpected(unsupported("IR conditional branch has an invalid condition or target"));
                            } else {
                                builder.CreateCondBr(values[control.condition.index()], llvm_blocks[control.true_target.index()],
                                                     llvm_blocks[control.false_target.index()]);
                                pending_edges.push_back(PendingEdge{control.true_target, control.true_arguments,
                                                                    llvm_blocks[source_block.id.index()]});
                                pending_edges.push_back(PendingEdge{control.false_target, control.false_arguments,
                                                                    llvm_blocks[source_block.id.index()]});
                            }
                        } else if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::ResultSwitch>) {
                            llvm::Value* result_address = place_address(control.result);
                            if (result_address == nullptr || !control.result || control.result.index() >= body->places.size()) {
                                terminator_result = std::unexpected(unsupported("ResultSwitch references an unavailable tagged result"));
                                return;
                            }
                            const intermediate::ir::Type* semantic_result = program.find_type(body->places[control.result.index()].type);
                            llvm::Type* lowered_result = semantic_result == nullptr
                                                              ? nullptr
                                                              : lower_type(*semantic_result, program, context, class_layouts);
                            auto* aggregate_type = llvm::dyn_cast_or_null<llvm::StructType>(lowered_result);
                            if (aggregate_type == nullptr || aggregate_type->getNumElements() != control.cases.size() + 1) {
                                terminator_result = std::unexpected(unsupported("ResultSwitch value has an unsupported LLVM representation"));
                                return;
                            }
                            llvm::Value* tag_address = builder.CreateStructGEP(aggregate_type, result_address, 0, "result.tag.addr");
                            llvm::Value* tag = builder.CreateLoad(aggregate_type->getElementType(0), tag_address, "result.tag");
                            auto* invalid_tag = llvm::BasicBlock::Create(context, "invalid.result.tag", target);
                            llvm::IRBuilder<> invalid_builder(invalid_tag);
                            invalid_builder.CreateUnreachable();
                            builder.SetInsertPoint(llvm_blocks[source_block.id.index()]);
                            auto* switch_instruction = builder.CreateSwitch(tag, invalid_tag, control.cases.size());
                            for (usize case_index = 0; case_index < control.cases.size(); ++case_index) {
                                const auto& result_case = control.cases[case_index];
                                if (!result_case.target || result_case.target.index() >= llvm_blocks.size()) {
                                    terminator_result = std::unexpected(unsupported("ResultSwitch case targets an invalid LLVM block"));
                                    return;
                                }
                                if (result_case.payload_place && place_address(*result_case.payload_place) == nullptr) {
                                    terminator_result = std::unexpected(unsupported("ResultSwitch payload projection has no LLVM address"));
                                    return;
                                }
                                auto* case_tag_type = llvm::cast<llvm::IntegerType>(aggregate_type->getElementType(0));
                                auto* case_tag = llvm::ConstantInt::get(case_tag_type, result_case.alternative_index);
                                switch_instruction->addCase(case_tag, llvm_blocks[result_case.target.index()]);
                            }
                        } else if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::ConstructorInvoke>) {
                            const intermediate::ir::FunctionInstance* constructor = program.find_function_instance(control.constructor);
                            llvm::Value* destination = place_address(control.destination);
                            if (constructor == nullptr || !constructor->signature || constructor->link_name.empty() || destination == nullptr ||
                                control.failure_target || control.failure_payload || !control.completed_target ||
                                control.completed_target.index() >= llvm_blocks.size()) {
                                terminator_result = std::unexpected(unsupported("Only proven no-failure constructor invocation is supported by LLVM lowering"));
                                return;
                            }
                            auto constructor_abi = derive_callable_abi(constructor->signature->contract, constructor->signature->parameters,
                                                                      constructor->signature->is_variadic,
                                                                      constructor->signature->c_linkage, constructor->link_name);
                            llvm::Function* llvm_constructor = module.getFunction(constructor->link_name);
                            if (!constructor_abi || llvm_constructor == nullptr || llvm_constructor->getFunctionType() != constructor_abi->function_type) {
                                terminator_result = std::unexpected(constructor_abi
                                                                        ? unsupported("Constructor LLVM declaration does not match its callable ABI")
                                                                        : constructor_abi.error());
                                return;
                            }
                            std::vector<llvm::Value*> arguments;
                            arguments.reserve(control.arguments.size() + 1);
                            arguments.push_back(destination);
                            for (const intermediate::ir::CallArgument& item : control.arguments) {
                                if (const auto* value = std::get_if<intermediate::ir::Value::ID>(&item)) {
                                    if (!*value || value->index() >= values.size() || values[value->index()] == nullptr) {
                                        terminator_result = std::unexpected(unsupported("Constructor invocation references an unavailable argument value"));
                                        return;
                                    }
                                    arguments.push_back(values[value->index()]);
                                } else {
                                    llvm::Value* address = place_address(std::get<intermediate::ir::PlaceArgument>(item).place);
                                    if (address == nullptr) {
                                        terminator_result = std::unexpected(unsupported("Constructor invocation references an unavailable argument place"));
                                        return;
                                    }
                                    arguments.push_back(address);
                                }
                            }
                            if (arguments.size() != constructor_abi->parameter_types.size()) {
                                terminator_result = std::unexpected(unsupported("Constructor invocation arguments do not match its callable ABI"));
                                return;
                            }
                            for (usize index = 0; index < arguments.size(); ++index) {
                                if (arguments[index]->getType() != constructor_abi->parameter_types[index]) {
                                    terminator_result = std::unexpected(unsupported("Constructor invocation argument type does not match its callable ABI"));
                                    return;
                                }
                            }
                            llvm::CallInst* emitted = builder.CreateCall(llvm_constructor, arguments);
                            if (!emitted->getType()->isVoidTy()) {
                                terminator_result = std::unexpected(unsupported("Constructor invocation unexpectedly returned a value"));
                                return;
                            }
                            builder.CreateBr(llvm_blocks[control.completed_target.index()]);
                        } else if constexpr (std::is_same_v<Control, intermediate::ir::BasicBlock::Terminator::Unreachable>) {
                            builder.CreateUnreachable();
                        } else {
                            terminator_result = std::unexpected(unsupported("LLVM lowering for this IR terminator is not implemented"));
                        }
                    },
                    *source_block.terminator.control);
                if (!terminator_result) {
                    return std::unexpected(terminator_result.error());
                }
            }

            for (const PendingEdge& edge : pending_edges) {
                if (!edge.target || edge.target.index() >= body->blocks.size()) {
                    return std::unexpected(unsupported("IR edge argument list targets an invalid block"));
                }
                const intermediate::ir::BasicBlock& destination = body->blocks[edge.target.index()];
                if (edge.arguments.size() != destination.arguments.size()) {
                    return std::unexpected(unsupported("IR branch argument count does not match destination PHIs"));
                }
                for (usize index = 0; index < edge.arguments.size(); ++index) {
                    const intermediate::ir::Value::ID phi_id = destination.arguments[index];
                    const intermediate::ir::Value::ID argument_id = edge.arguments[index];
                    if (!phi_id || phi_id.index() >= values.size() || !argument_id || argument_id.index() >= values.size() ||
                        values[phi_id.index()] == nullptr || values[argument_id.index()] == nullptr) {
                        return std::unexpected(unsupported("IR edge contains an unavailable PHI or source value"));
                    }
                    auto* phi = llvm::dyn_cast<llvm::PHINode>(values[phi_id.index()]);
                    if (phi == nullptr || phi->getType() != values[argument_id.index()]->getType()) {
                        return std::unexpected(unsupported("IR edge value type does not match its PHI"));
                    }
                    phi->addIncoming(values[argument_id.index()], edge.source);
                }
            }
        }

        for (const intermediate::ir::FunctionInstance& instance : program.function_instances) {
            if (instance.state != intermediate::ir::FunctionInstance::State::semantically_validated &&
                instance.state != intermediate::ir::FunctionInstance::State::body_lowering) {
                continue;
            }
            if (instance.state != intermediate::ir::FunctionInstance::State::complete || instance.body() == nullptr ||
                module.getFunction(instance.link_name) == nullptr || module.getFunction(instance.link_name)->empty()) {
                return std::unexpected(unsupported("LLVM code generation requires a verified CFG body for " + instance.link_name));
            }
        }

        for (const intermediate::ir::Function& function : program.functions) {
            if (!function.is_definition || function.is_template) {
                continue;
            }
            const bool has_body = std::any_of(program.function_instances.begin(), program.function_instances.end(), [&](const auto& instance) {
                return instance.link_name == function.link_name && instance.state == intermediate::ir::FunctionInstance::State::complete &&
                       instance.body() != nullptr;
            });
            if (!has_body) {
                return std::unexpected(unsupported("LLVM code generation requires a verified CFG body for " + function.link_name));
            }
        }

        return core::Result<void>();
    }

} // namespace backend
