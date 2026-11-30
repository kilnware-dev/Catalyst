#pragma once

#include "core/types.hpp"
#include "identifier.hpp"

struct Source {
	using ID = frontend::identifier<Source, usize>;

	struct Position {
		ID source;
		usize offset;
	};
};
