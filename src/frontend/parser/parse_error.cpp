#include "parse_error.hpp"

namespace frontend {
	unexpected_token_error::unexpected_token_error(Source::ID source, Token::Type expected, Token found)
		: parse_error(source, static_cast<usize>(found.position())), expected(expected), found(found) {}
}
