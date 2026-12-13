#pragma once

#include "intermediate/ir/declarations.hpp"

#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate::ir {

    struct FunctionBody;

    struct FunctionInstanceKey {
        FunctionEntity::ID entity;
        ClassEntity::ID primary_class;
        std::vector<Type::ID> class_arguments;
        std::vector<Type::ID> template_arguments;
        LookupPoint definition_lookup;

        bool operator==(const FunctionInstanceKey&) const = default;
    };

    struct FunctionInstanceKeyHash {
        usize operator()(const FunctionInstanceKey& key) const noexcept {
            usize result = FunctionEntity::ID::Hash{}(key.entity);
            combine(result, ClassEntity::ID::Hash{}(key.primary_class));
            combine(result, identifier<frontend::SourceFile>::Hash{}(key.definition_lookup.file));
            combine(result, key.definition_lookup.offset);
            for (const Type::ID argument : key.class_arguments) {
                combine(result, Type::ID::Hash{}(argument));
            }
            for (const Type::ID argument : key.template_arguments) {
                combine(result, Type::ID::Hash{}(argument));
            }
            combine(result, key.class_arguments.size());
            combine(result, key.template_arguments.size());
            return result;
        }

      private:
        static void combine(usize& seed, usize value) noexcept { seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2); }
    };

    struct FunctionInstance {
        using ID = identifier<FunctionInstance>;

        enum class State : unsigned char { declared, semantic_analysis, semantically_validated, body_lowering, complete, failed };

        ID id;
        FunctionInstanceKey key;
        FunctionDecl::ID source_declaration;
        State state = State::declared;

        // Available independently of the executable body, including while a
        // recursive specialization is being analyzed.
        struct Signature {
            FunctionContract contract;
            std::vector<Parameter> parameters;
            bool is_variadic = false;
        };
        std::optional<Signature> signature;

        // The instance is inserted in the program before lowering starts, so recursive calls
        // can resolve its identity while its body is still absent.
        const FunctionBody* body() const noexcept { return _body.get(); }
        void set_body(std::shared_ptr<FunctionBody> body) noexcept { _body = std::move(body); }

      private:
        std::shared_ptr<FunctionBody> _body;
    };

    struct Value {
        using ID = identifier<Value>;

        ID id;
        Type::ID type;
        core::SourceSpan source_span{};
    };

    struct Storage {
        using ID = identifier<Storage>;

        ID id;
        Type::ID type;
        core::SourceSpan source_span{};
    };

    struct Place {
        using ID = identifier<Place>;

        struct FieldProjection {
            usize field_index = 0;
        };

        struct IndexProjection {
            Value::ID index;
        };

        struct DereferenceProjection {};

        using Projection = std::variant<FieldProjection, IndexProjection, DereferenceProjection>;

        ID id;
        Storage::ID storage;
        Type::ID type;
        std::vector<Projection> projections;
        core::SourceSpan source_span{};
    };

    struct MutablePlaceArgument {
        Place::ID place;
    };

    using CallArgument = std::variant<Value::ID, MutablePlaceArgument>;

    struct CleanupScope {
        using ID = identifier<CleanupScope>;

        ID id;
        std::optional<ID> parent;
        core::SourceSpan source_span{};
    };

    using CleanupBlockID = identifier<struct BasicBlock>;

    struct CleanupProgramPoint {
        CleanupBlockID block;
        // Zero is before the first instruction; N is after instruction N and
        // before the terminator for a block with N instructions.
        usize instruction_position = 0;
        bool operator==(const CleanupProgramPoint&) const = default;
    };

    struct CleanupBoundary {
        using ID = identifier<CleanupBoundary>;

        enum class Kind : unsigned char { scope_exit, full_expression_completion, call_completion, constructor_failure };

        ID id;
        Kind kind = Kind::full_expression_completion;
        std::optional<CleanupScope::ID> scope;
        CleanupProgramPoint entry;
        std::vector<CleanupProgramPoint> exits;
        core::SourceSpan source_span{};
    };

    enum class CleanupOrderingGroup : unsigned char {
        scope_initialization,
        temporary_reference_creation,
        temporary_object_responsibility_lifetime,
        temporary_reference_parameter_binding,
        constructor_subobject_construction
    };

    struct CleanupOrderingEvent {
        CleanupOrderingGroup group = CleanupOrderingGroup::scope_initialization;
        CleanupProgramPoint successful_event;
    };

    struct CleanupObligation {
        using ID = identifier<CleanupObligation>;

        struct IdentityResponsibilityBearer {
            Place::ID object;
        };

        struct TemporaryReferenceResponsibilityBearer {
            Value::ID reference;
        };

        using ResponsibilityBearer = std::variant<IdentityResponsibilityBearer, TemporaryReferenceResponsibilityBearer>;

        struct ActiveAtBoundaryExit {};

        struct ResponsibilityStillBorne {
            ResponsibilityBearer bearer;
        };

        struct SuccessfulSubobjectStillLive {
            Place::ID object;
            CleanupBoundary::ID construction_attempt;
        };

        using DueCondition = std::variant<ActiveAtBoundaryExit, ResponsibilityStillBorne, SuccessfulSubobjectStillLive>;

        struct DestroyObject {
            Place::ID object;
        };

        struct ExpireTemporaryReference {
            Value::ID reference;
        };

        using Action = std::variant<DestroyObject, ExpireTemporaryReference>;

        ID id;
        CleanupBoundary::ID boundary;
        DueCondition due_condition = ActiveAtBoundaryExit{};
        Action action;
        CleanupOrderingEvent ordering;
        core::SourceSpan source_span{};
    };

    struct BasicBlock {
        using ID = identifier<BasicBlock>;

        struct Instruction {
            struct Constant {
                Value::ID result;
                // V1 uses this only for fixed-width, byte-aligned integers. Bytes
                // are the canonical value bit pattern, least-significant first;
                // signed values use the Cinnabar two's-complement width. This is
                // not a target memory image. Producers validate type and width.
                std::vector<u08> representation;
            };

            struct Unary {
                Value::ID result;
                frontend::Token::Kind operation;
                Value::ID operand;
            };

            struct Binary {
                Value::ID result;
                frontend::Token::Kind operation;
                Value::ID left;
                Value::ID right;
            };

            struct StorageLive {
                Storage::ID storage;
            };

            struct StorageDead {
                Storage::ID storage;
            };

            struct Load {
                Value::ID result;
                Place::ID source;
            };

            struct Store {
                Place::ID destination;
                Value::ID value;
            };

            struct Call {
                std::optional<Value::ID> result;
                FunctionInstance::ID callee;
                std::optional<CallArgument> receiver;
                std::vector<CallArgument> arguments;
            };

            struct BorrowTemporaryReference {
                Value::ID result;
                Place::ID source;
            };

            // Relocation creates a responsibility-bearing temporary reference. The object
            // remains alive; reference transfer and physical move construction are separate ops.
            struct RelocateTemporaryReference {
                Value::ID result;
                std::variant<Place::ID, Value::ID> source;
            };

            // This changes only the bearer. It does not consume either reference or end the object lifetime.
            struct TransferResponsibility {
                Value::ID source_reference;
                Value::ID destination_reference;
            };

            struct MoveConstruct {
                Place::ID destination;
                Value::ID source_reference;
                FunctionInstance::ID constructor;
            };

            // Destroy invokes the destructor and ends object lifetime; storage remains live.
            struct Destroy {
                Place::ID object;
            };

            // Abandon ends occupancy and discharges responsibility without invoking a destructor.
            struct Abandon {
                Place::ID object;
            };

            struct RegisterCleanup {
                CleanupObligation::ID obligation;
            };

            struct CancelCleanup {
                CleanupObligation::ID obligation;
            };

            using Operation =
                std::variant<Constant, Unary, Binary, StorageLive, StorageDead, Load, Store, Call, BorrowTemporaryReference,
                             RelocateTemporaryReference, TransferResponsibility, MoveConstruct, Destroy, Abandon, RegisterCleanup, CancelCleanup>;

            core::SourceSpan source_span{};
            Operation operation;
        };

        struct Terminator {
            struct Branch {
                ID target;
                std::vector<Value::ID> arguments;
            };

            struct ConditionalBranch {
                Value::ID condition;
                ID true_target;
                std::vector<Value::ID> true_arguments;
                ID false_target;
                std::vector<Value::ID> false_arguments;
            };

            struct ConstructorInvoke {
                Place::ID destination;
                FunctionInstance::ID constructor;
                std::vector<CallArgument> arguments;
                ID completed_target;
                ID failure_target;
                // Defined only on the failure edge. A failed destination is not live and is not destroyed.
                Value::ID failure_payload;
            };

            struct Return {
                std::optional<Value::ID> value;
            };

            struct Raise {
                Value::ID payload;
            };

            struct Unreachable {};

            using Control = std::variant<Branch, ConditionalBranch, ConstructorInvoke, Return, Raise, Unreachable>;

            core::SourceSpan source_span{};
            std::optional<Control> control;
        };

        ID id;
        std::vector<Value::ID> arguments;
        std::vector<Instruction> instructions;
        Terminator terminator;
        std::optional<CleanupScope::ID> cleanup_scope;
        core::SourceSpan source_span{};
    };

    struct FunctionBody {
        enum class Stage : unsigned char { source_lowered, cleanup_elaborated };

        FunctionInstance::ID function;
        BasicBlock::ID entry;
        Stage stage = Stage::source_lowered;
        std::vector<Value> values;
        std::vector<Storage> storages;
        std::vector<Place> places;
        std::vector<CleanupScope> cleanup_scopes;
        std::vector<CleanupBoundary> cleanup_boundaries;
        std::vector<CleanupObligation> cleanup_obligations;
        std::vector<BasicBlock> blocks;
    };

} // namespace intermediate::ir
