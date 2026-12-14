#pragma once

#include "intermediate/ir/declarations.hpp"
#include "core/integer_type.hpp"

#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate::ir {

    struct FunctionBody;

    using FunctionInstanceKey = CanonicalFunctionInstanceKey;

    struct FunctionInstance {
        using ID = identifier<FunctionInstance>;

        enum class State : unsigned char { declared, semantic_analysis, semantically_validated, body_lowering, complete, failed };

        ID id;
        FunctionInstanceKey key;
        FunctionDecl::ID source_declaration;
        std::string link_name;
        State state = State::declared;

        // Available independently of the executable body, including while a
        // recursive specialization is being analyzed.
        struct Signature {
            FunctionContract contract;
            std::vector<Parameter> parameters;
            bool is_variadic = false;
            bool c_linkage = false;
        };
        std::optional<Signature> signature;

        // The instance is inserted in the program before lowering starts, so recursive calls
        // can resolve its identity while its body is still absent.
        const FunctionBody* body() const noexcept { return _body.get(); }
        void set_body(std::shared_ptr<FunctionBody> body) noexcept { _body = std::move(body); }

      private:
        std::shared_ptr<FunctionBody> _body;
    };

    inline bool is_ir_cast_representable(const Type& result, const Type& operand) {
        const auto is_pointer = [](const Type& type) {
            return type.pointer_depth != 0 || type.reference_kind != ReferenceKind::none;
        };
        if (operand.kind == TypeKind::null_pointer || result.kind == TypeKind::null_pointer) {
            return operand.kind == TypeKind::null_pointer && result.pointer_depth != 0 &&
                   result.reference_kind == ReferenceKind::none && result.array_extents.empty() && !result.qualifiers.is_slice();
        }
        const auto is_integer_or_boolean = [](const Type& type) {
            return type.kind == TypeKind::builtin &&
                   (core::find_integer_type(type.builtin).has_value() || type.builtin == core::BuiltinType::bool_type);
        };
        if (is_pointer(result) || is_pointer(operand)) {
            const bool safe_qualification = !operand.qualifiers.object_is_const() || result.qualifiers.object_is_const();
            Type result_representation = result;
            Type operand_representation = operand;
            result_representation.id = {};
            operand_representation.id = {};
            result_representation.unresolved_name = {};
            operand_representation.unresolved_name = {};
            result_representation.qualifiers = {};
            operand_representation.qualifiers = {};
            const bool same_pointer_representation = TypeEqual{}(result_representation, operand_representation);
            const auto is_void_pointer = [](const Type& type) {
                return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::void_type && type.pointer_depth == 1 &&
                       type.reference_kind == ReferenceKind::none && type.array_extents.empty() && !type.qualifiers.is_slice();
            };
            const bool simple_pointer_types = result.pointer_depth == 1 && operand.pointer_depth == 1 &&
                                              result.reference_kind == ReferenceKind::none && operand.reference_kind == ReferenceKind::none &&
                                              result.array_extents.empty() && operand.array_extents.empty() &&
                                              !result.qualifiers.is_slice() && !operand.qualifiers.is_slice();
            const bool pointer_to_usize = is_pointer(operand) && result.kind == TypeKind::builtin &&
                                          result.builtin == core::BuiltinType::usize && result.pointer_depth == 0;
            const bool usize_to_pointer = is_pointer(result) && operand.kind == TypeKind::builtin &&
                                          operand.builtin == core::BuiltinType::usize && operand.pointer_depth == 0;
            return (is_pointer(result) && is_pointer(operand) &&
                    ((same_pointer_representation && safe_qualification) ||
                     (simple_pointer_types && (is_void_pointer(result) || is_void_pointer(operand)) && safe_qualification))) ||
                   pointer_to_usize || usize_to_pointer;
        }
        if (result.kind == TypeKind::builtin && operand.kind == TypeKind::builtin) {
            const bool same_scalar_type = result.builtin == operand.builtin && result.builtin != core::BuiltinType::void_type &&
                                          result.pointer_depth == 0 && operand.pointer_depth == 0 &&
                                          result.reference_kind == ReferenceKind::none && operand.reference_kind == ReferenceKind::none &&
                                          result.array_extents.empty() && operand.array_extents.empty();
            const bool safe_qualification = result.qualifiers.shape == operand.qualifiers.shape &&
                                            (!operand.qualifiers.object_is_const() || result.qualifiers.object_is_const()) &&
                                            (operand.qualifiers.has_mutable_access() || !result.qualifiers.has_mutable_access());
            return same_scalar_type && safe_qualification;
        }
        return is_integer_or_boolean(result) && is_integer_or_boolean(operand);
    }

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
        // Set only for a non-owning place bound directly to an incoming
        // address-passed parameter. The backend maps it through CallableABI.
        std::optional<usize> parameter_index;
        // The hidden destination used by the internal tagged-result ABI.
        bool is_result_storage = false;
    };

    struct Place {
        using ID = identifier<Place>;

        struct FieldProjection {
            usize field_index = 0;
            bool operator==(const FieldProjection&) const = default;
        };

        struct IndexProjection {
            Value::ID index;
            bool operator==(const IndexProjection&) const = default;
        };

        struct BaseProjection {
            usize base_index = 0;
            bool operator==(const BaseProjection&) const = default;
        };

        struct TaggedPayloadProjection {
            usize alternative_index = 0;
            bool operator==(const TaggedPayloadProjection&) const = default;
        };

        struct DereferenceProjection {
            bool operator==(const DereferenceProjection&) const = default;
        };

        using Projection = std::variant<FieldProjection, IndexProjection, BaseProjection, DereferenceProjection,
                                        TaggedPayloadProjection>;

        ID id;
        Storage::ID storage;
        Type::ID type;
        std::vector<Projection> projections;
        core::SourceSpan source_span{};
        // A slice descriptor is an SSA value, but indexing it designates an
        // element through the descriptor's data pointer. Such places have no
        // storage root; the verifier requires exactly one valid root form.
        std::optional<Value::ID> slice_value_root;
    };

    enum class PlaceArgumentAccess : unsigned char { read_only, mutable_access };

    enum class RelocationSourceKind : unsigned char { ordinary_indirect_designation };

    struct PlaceArgument {
        Place::ID place;
        PlaceArgumentAccess access = PlaceArgumentAccess::read_only;
    };

    using CallArgument = std::variant<Value::ID, PlaceArgument>;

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

            // A language null pointer value is a typed semantic constant, not
            // an integer representation or a target memory byte pattern.
            struct NullPointerConstant {
                Value::ID result;
            };

            // A decoded, NUL-terminated string literal value. Embedded zero
            // bytes are preserved; the final byte is the literal terminator.
            struct StringConstant {
                Value::ID result;
                std::vector<u08> bytes;
            };

            struct Unary {
                Value::ID result;
                frontend::Token::Kind operation;
                Value::ID operand;
            };

            struct Cast {
                Value::ID result;
                Value::ID operand;
            };

            struct AddressOf {
                Value::ID result;
                Place::ID source;
            };

            struct ReferenceFromPointer {
                Value::ID result;
                Value::ID pointer;
            };

            struct LoadIndirect {
                Value::ID result;
                Value::ID pointer;
            };

            struct StoreIndirect {
                Value::ID pointer;
                Value::ID value;
            };

            struct Binary {
                Value::ID result;
                frontend::Token::Kind operation;
                Value::ID left;
                Value::ID right;
            };

            struct PointerOffset {
                Value::ID result;
                Value::ID pointer;
                Value::ID offset;
            };

            struct StorageLive {
                Storage::ID storage;
            };

            struct StorageDead {
                Storage::ID storage;
            };

            // Initializes a class from semantic default-initialization actions.
            // The object enters its lifetime only after all no-fail scalar actions complete.
            struct DefaultInitialize {
                Place::ID object;
                std::vector<DefaultInitializationAction> actions;
            };

            // Produces the type's specified scalar zero value in SSA form.
            struct ZeroValue {
                Value::ID result;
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
                std::optional<Place::ID> result_destination;
                FunctionInstance::ID callee;
                std::optional<CallArgument> receiver;
                std::vector<CallArgument> arguments;
            };

            // Builds an ordinary tagged function result. Constructor failures
            // use ConstructorInvoke's separate failure edge.
            struct MakeResultAlternative {
                Value::ID result;
                usize alternative_index = 0;
                std::optional<Value::ID> payload;
            };

            // Commits the active alternative tag after its payload has been
            // initialized in the corresponding TaggedPayloadProjection.
            struct CommitTaggedResultAlternative {
                Place::ID result;
                usize alternative_index = 0;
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
                RelocationSourceKind source_kind = RelocationSourceKind::ordinary_indirect_designation;
            };

            // Ends the full-expression responsibility acquired by a matching
            // ordinary-indirect relocation after its object lifetime ends.
            struct ExpireTemporaryReference {
                Value::ID reference;
                Place::ID object;
                RelocationSourceKind source_kind = RelocationSourceKind::ordinary_indirect_designation;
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

            // Marks object lifetime end after destructor and subobject calls; storage remains live.
            struct Destroy {
                Place::ID object;
                std::optional<RelocationSourceKind> relocation_source_kind;
            };

            // Ends an active tagged-result owner after destroying only its selected object payload.
            struct DestroyTaggedResult {
                Place::ID result;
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
                    std::variant<Constant, NullPointerConstant, StringConstant, Unary, Cast, AddressOf, ReferenceFromPointer, LoadIndirect, StoreIndirect, Binary, PointerOffset, StorageLive, StorageDead, DefaultInitialize, Load, Store, Call,
                             ZeroValue, MakeResultAlternative, CommitTaggedResultAlternative, BorrowTemporaryReference,
                             RelocateTemporaryReference, ExpireTemporaryReference, TransferResponsibility, MoveConstruct, Destroy,
                             DestroyTaggedResult, Abandon, RegisterCleanup, CancelCleanup>;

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

            struct ResultSwitch {
                struct Case {
                    usize alternative_index = 0;
                    ID target;
                    std::optional<Place::ID> payload_place;
                };

                Place::ID result;
                std::vector<Case> cases;
            };

            struct ConstructorInvoke {
                Place::ID destination;
                FunctionInstance::ID constructor;
                std::vector<CallArgument> arguments;
                ID completed_target;
                std::optional<ID> failure_target;
                // Present only with a failure edge. A failed destination is not live and is not destroyed.
                std::optional<Value::ID> failure_payload;
            };

            struct Return {
                std::optional<Value::ID> value;
            };

            struct Raise {
                Value::ID payload;
            };

            struct Unreachable {};

            using Control = std::variant<Branch, ConditionalBranch, ResultSwitch, ConstructorInvoke, Return, Raise, Unreachable>;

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

        using ParameterBinding = std::variant<Value::ID, Place::ID>;

        FunctionInstance::ID function;
        BasicBlock::ID entry;
        core::SourceSpan source_span{};
        Stage stage = Stage::source_lowered;
        // One binding per logical signature parameter. Address-passed
        // parameters bind to borrowed places, never copied local objects.
        std::vector<ParameterBinding> parameter_bindings;
        // Addressable destination for an alternative-returning function. This
        // is separate from logical parameters because the sret pointer is an
        // internal ABI parameter, not a Cinnabar source parameter.
        std::optional<Place::ID> result_storage;
        std::vector<Value> values;
        std::vector<Storage> storages;
        std::vector<Place> places;
        std::vector<CleanupScope> cleanup_scopes;
        std::vector<CleanupBoundary> cleanup_boundaries;
        std::vector<CleanupObligation> cleanup_obligations;
        std::vector<BasicBlock> blocks;
    };

} // namespace intermediate::ir
