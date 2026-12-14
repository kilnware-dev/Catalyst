#include "frontend/parser/parser.hpp"
#include "frontend/parser/engine.hpp"

namespace frontend::parser {

    parse_result parser::parse(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start) const {
        return engine(grammar, tokens, start).run(start_rule, start);
    }

} // namespace frontend::parser
