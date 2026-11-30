#include "types.hpp"

namespace frontend {
	Types::Types() {
		declare("void");
		declare("bool");
		declare("ch08");
		declare("ch16");
		declare("ch32");
		declare("i08");
		declare("i16");
		declare("i32");
		declare("i64");
		declare("u08");
		declare("u16");
		declare("u32");
		declare("u64");
		declare("f32");
		declare("f64");
	}

	Type::ID Types::declare(std::string_view name) {
		const auto existing = names.find(name);
		if (existing != names.end()) { return existing->second; }

		const auto id = Type::ID(types.size());
		types.push_back(Type(std::string(name)));
		names.emplace(types.back().name, id);

		return id;
	}

	std::optional<Type::ID> Types::find(std::string_view name) const {
		const auto found = names.find(name);
		if (found == names.end()) { return std::nullopt; }

		return found->second;
	}

	const Type& Types::get(Type::ID id) const {
		return types.at(id.value());
	}
}
