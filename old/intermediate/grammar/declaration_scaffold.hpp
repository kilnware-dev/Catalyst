#pragma once

#include "intermediate/grammar/catalog.hpp"

namespace intermediate::grammar {

    inline constexpr ProductionId type_alias_declaration_production{0x20001};
    inline constexpr ProductionId concept_declaration_production{0x20002};
    inline constexpr ProductionId function_declaration_production{0x20003};
    inline constexpr ProductionId class_declaration_production{0x20004};
    inline constexpr ProductionId class_member_production{0x20005};

    // The returned catalog is inspectable but currently rejects selection of
    // every declaration whose reachable grammar dependencies are unresolved.
    GrammarCatalog make_declaration_scaffold_catalog();

} // namespace intermediate::grammar
