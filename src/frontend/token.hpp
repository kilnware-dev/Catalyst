#pragma once

#include <vector>

namespace frontend {
	class Token {

	};

	class TokenBuffer {
		std::vector<Token> tokens;
		StringInterner interner;
	};
}
