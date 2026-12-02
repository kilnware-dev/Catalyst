
#include <algorithm>
#include <array>
#include <charconv>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <CLI/CLI.hpp>
#include <llvm-c/Analysis.h>
#include <llvm-c/Core.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
using i08 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using u08 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using usize = std::size_t;
using ptrdiff = std::ptrdiff_t;

class ArenaAllocator {
  public:
	explicit ArenaAllocator(usize block_size = 4096) : block_size(block_size) {}
	void* malloc(usize size, usize alignment = alignof(std::max_align_t)) {
		if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
			throw std::invalid_argument("arena alignment must be a nonzero power of two");
		}
		size = std::max(size, usize{ 1 });

		auto try_allocate = [size, alignment](Block& block) -> void* {
			void* start = block.data.get() + block.used;
			usize space = block.capacity - block.used;
			void* result = std::align(alignment, size, start, space);

			if (result) {
				block.used = block.capacity - space + size;
			}

			return result;
		};

		if (!blocks.empty()) {
			if (void* result = try_allocate(blocks.back())) {
				return result;
			}
		}

		if (size > std::numeric_limits<usize>::max() - (alignment - 1)) {
			throw std::bad_alloc();
		}
		const usize capacity = std::max(block_size, size + alignment - 1);
		blocks.push_back(Block{ std::make_unique<std::byte[]>(capacity), capacity });

		return try_allocate(blocks.back());
	}
	void reset() {
		blocks.clear();
	}

  private:
	struct Block {
		std::unique_ptr<std::byte[]> data;
		usize capacity = 0;
		usize used = 0;
	};
	std::vector<Block> blocks;
	usize block_size;
};

template<typename Tag, typename Value = u32> class identifier {
  public:
	constexpr identifier() = default;
	explicit constexpr identifier(Value value) : id(value) {}

	constexpr Value value() const noexcept {
		return id;
	}
	constexpr bool valid() const noexcept {
		return id != invalid_value;
	}
	constexpr auto operator<=>(const identifier&) const = default;

	static constexpr Value invalid_value = std::numeric_limits<Value>::max();

  private:
	Value id = invalid_value;
};

class StringInterner {
  public:
	using Symbol = identifier<StringInterner>;

	Symbol emplace(std::string_view text) {
		if (auto it = symbols.find(text); it != symbols.end()) {
			return it->second;
		}

		if (strings.size() >= Symbol::invalid_value) {
			throw std::length_error("too many interned strings");
		}

		// Store the bytes in the arena so map keys and returned views stay stable.
		auto* bytes = static_cast<char*>(allocator.malloc(text.size(), alignof(char)));

		if (!text.empty()) {
			std::memcpy(bytes, text.data(), text.size());
		}
		std::string_view stored = std::string_view(bytes, text.size());
		Symbol symbol = Symbol(static_cast<u32>(strings.size()));
		strings.push_back(stored);
		try {
			symbols.emplace(stored, symbol);
		} catch (...) {
			strings.pop_back();
			throw;
		}

		return symbol;
	}

	std::string_view lookup(Symbol symbol) const {
		return strings.at(symbol.value());
	}

  private:
	ArenaAllocator allocator;
	std::vector<std::string_view> strings;
	std::unordered_map<std::string_view, Symbol> symbols;
};

namespace frontend {
	namespace lex {

		constexpr u08 kFlagTerminal = 1u << 0;
		constexpr u32 kInvalidNode = std::numeric_limits<u32>::max();
		constexpr usize kByteAlphabetSize = 256;
		constexpr u08 kLinearScanThreshold = 4;

		struct Node {
			u16 first_edge{ 0 };
			u08 edge_count{ 0 };
			u08 flags{ 0 };
			u32 token_index{ kInvalidNode };

			[[nodiscard]] constexpr bool is_terminal() const noexcept {
				return (flags & kFlagTerminal) != 0;
			}
		};

		struct Edge {
			unsigned char character{ 0 };
			u32 target{ 0 };
		};

		struct MatchResult {
			u08 length{ 0 };
			bool matched{ false };
			u32 token_index{ kInvalidNode };

			explicit constexpr operator bool() const noexcept {
				return matched;
			}
		};

		struct Dimensions {
			usize nodes{ 0 };
			usize edges{ 0 };
			usize max_fanout{ 0 };
		};

		template<usize NodeCount, usize EdgeCount> struct Trie {
			static constexpr usize node_count = NodeCount;
			static constexpr usize edge_count = EdgeCount;

			std::array<Node, NodeCount> nodes{};
			std::array<Edge, EdgeCount> edges{};
			// Direct O(1) lookup from first byte (0..255) to level-1 target node index,
			// or kInvalidNode when no entry starts with that byte.
			std::array<u32, kByteAlphabetSize> root_jump{};

			[[nodiscard]] constexpr const Edge* find_edge(const Node& node, unsigned char ch) const noexcept {
				const Edge* begin = edges.data() + node.first_edge;
				const Edge* end = begin + node.edge_count;

				if (node.edge_count <= kLinearScanThreshold) {
					for (const Edge* it = begin; it != end; ++it) {
						if (it->character == ch) {
							return it;
						}

						if (it->character > ch) {
							break;
						}
					}

					return nullptr;
				}

				const Edge* it =
					std::lower_bound(begin, end, ch, [](const Edge& edge, unsigned char target_ch) noexcept {
						return edge.character < target_ch;
					});

				if (it != end && it->character == ch) {
					return it;
				}

				return nullptr;
			}

			// Longest-prefix match (maximal munch) starting from index 0 of input.
			[[nodiscard]] constexpr MatchResult lookup_longest(std::string_view input) const noexcept {
				if constexpr (NodeCount == 0) {
					return {};
				}

				u08 best_len = 0;
				bool found = false;
				u32 best_index = kInvalidNode;

				if (nodes[0].is_terminal()) {
					best_len = 0;
					found = true;
					best_index = nodes[0].token_index;
				}

				if (input.empty()) {
					return MatchResult{ .length = best_len, .matched = found, .token_index = best_index };
				}

				const auto first_byte = static_cast<unsigned char>(input[0]);
				u32 current_node = root_jump[first_byte];

				if (current_node == kInvalidNode) {
					return MatchResult{ .length = best_len, .matched = found, .token_index = best_index };
				}

				if (nodes[current_node].is_terminal()) {
					best_len = 1;
					found = true;
					best_index = nodes[current_node].token_index;
				}

				const usize max_scan = std::min<usize>(input.size(), std::numeric_limits<u08>::max());

				for (usize i = 1; i < max_scan; ++i) {
					const auto ch = static_cast<unsigned char>(input[i]);
					const Edge* edge = find_edge(nodes[current_node], ch);

					if (edge == nullptr) {
						break;
					}

					current_node = edge->target;

					if (nodes[current_node].is_terminal()) {
						best_len = static_cast<u08>(i + 1);
						found = true;
						best_index = nodes[current_node].token_index;
					}
				}

				return MatchResult{ .length = best_len, .matched = found, .token_index = best_index };
			}

			// Exact full-string match (useful for checking a scanned identifier against keywords).
			[[nodiscard]] constexpr bool contains_exact(std::string_view token) const noexcept {
				if constexpr (NodeCount == 0) {
					return false;
				}

				if (token.empty()) {
					return nodes[0].is_terminal();
				}

				const auto first_byte = static_cast<unsigned char>(token[0]);
				u32 current_node = root_jump[first_byte];

				if (current_node == kInvalidNode) {
					return false;
				}

				for (usize i = 1; i < token.size(); ++i) {
					const auto ch = static_cast<unsigned char>(token[i]);
					const Edge* edge = find_edge(nodes[current_node], ch);

					if (edge == nullptr) {
						return false;
					}
					current_node = edge->target;
				}

				return nodes[current_node].is_terminal();
			}
		};

		namespace detail {

			struct DraftEdge {
				unsigned char character{ 0 };
				u32 target{ 0 };
			};

			struct DraftNode {
				u08 flags{ 0 };
				u32 token_index{ kInvalidNode };
				std::vector<DraftEdge> outgoing{};
			};

			struct PackedGraph {
				std::vector<Node> nodes{};
				std::vector<Edge> edges{};
				std::array<u32, kByteAlphabetSize> root_jump{};
				usize max_fanout{ 0 };
			};

			constexpr u32 find_child(const DraftNode& node, unsigned char ch) noexcept {
				for (const auto& edge : node.outgoing) {
					if (edge.character == ch) {
						return edge.target;
					}
				}

				return kInvalidNode;
			}

			constexpr void insert_token(std::vector<DraftNode>& draft, std::string_view token, u32 token_index) {
				if (token.empty()) {
					draft[0].flags |= kFlagTerminal;
					draft[0].token_index = token_index;

					return;
				}

				u32 curr = 0;

				for (char raw_ch : token) {
					const auto ch = static_cast<unsigned char>(raw_ch);
					u32 next = find_child(draft[curr], ch);

					if (next == kInvalidNode) {
						next = static_cast<u32>(draft.size());
						draft.push_back(DraftNode{});
						draft[curr].outgoing.push_back(DraftEdge{ .character = ch, .target = next });
					}
					curr = next;
				}
				draft[curr].flags |= kFlagTerminal;
				draft[curr].token_index = token_index;
			}

			consteval PackedGraph build_packed_graph(std::span<const std::string_view> entries) {
				std::vector<DraftNode> draft;
				draft.push_back(DraftNode{}); // Root node at index 0

				for (usize i = 0; i < entries.size(); ++i) {
					insert_token(draft, entries[i], static_cast<u32>(i));
				}

				usize total_edges = 0;
				usize max_fanout = 0;

				for (auto& node : draft) {
					std::sort(
						node.outgoing.begin(), node.outgoing.end(),
						[](const DraftEdge& a, const DraftEdge& b) noexcept { return a.character < b.character; }
					);
					total_edges += node.outgoing.size();

					if (node.outgoing.size() > max_fanout) {
						max_fanout = node.outgoing.size();
					}
				}

				const usize n_nodes = draft.size();
				std::vector<u32> old_to_new(n_nodes, kInvalidNode);
				std::vector<u32> bfs_order;
				bfs_order.reserve(n_nodes);

				old_to_new[0] = 0;
				bfs_order.push_back(0);

				for (usize head = 0; head < bfs_order.size(); ++head) {
					const u32 old_idx = bfs_order[head];

					for (const auto& edge : draft[old_idx].outgoing) {
						if (old_to_new[edge.target] == kInvalidNode) {
							old_to_new[edge.target] = static_cast<u32>(bfs_order.size());
							bfs_order.push_back(edge.target);
						}
					}
				}

				PackedGraph packed{
					.nodes = std::vector<Node>(n_nodes),
					.edges = {},
					.root_jump = {},
					.max_fanout = max_fanout,
				};
				packed.edges.reserve(total_edges);
				packed.root_jump.fill(kInvalidNode);

				for (u32 new_idx = 0; new_idx < n_nodes; ++new_idx) {
					const u32 old_idx = bfs_order[new_idx];
					const auto& src = draft[old_idx];

					const auto first = static_cast<u16>(packed.edges.size());
					const auto count = static_cast<u08>(src.outgoing.size());

					for (const auto& edge : src.outgoing) {
						const u32 remapped_target = old_to_new[edge.target];
						packed.edges.push_back(Edge{
							.character = edge.character,
							.target = remapped_target,
						});

						if (new_idx == 0) {
							packed.root_jump[edge.character] = remapped_target;
						}
					}

					packed.nodes[new_idx] = Node{
						.first_edge = first,
						.edge_count = count,
						.flags = src.flags,
						.token_index = src.token_index,
					};
				}

				return packed;
			}

			template<usize NodeCount, usize EdgeCount, usize... Is, usize... Js>
			consteval Trie<NodeCount, EdgeCount>
			materialize_trie(const PackedGraph& packed, std::index_sequence<Is...>, std::index_sequence<Js...>) {
				return Trie<NodeCount, EdgeCount>{
					.nodes = std::array<Node, NodeCount>{ packed.nodes[Is]... },
					.edges = std::array<Edge, EdgeCount>{ packed.edges[Js]... },
					.root_jump = packed.root_jump,
				};
			}

		} // namespace detail

		consteval Dimensions trie_dimensions(std::span<const std::string_view> entries) {
			const auto packed = detail::build_packed_graph(entries);

			return Dimensions{
				.nodes = packed.nodes.size(),
				.edges = packed.edges.size(),
				.max_fanout = packed.max_fanout,
			};
		}

		template<usize NodeCount, usize EdgeCount>
		consteval Trie<NodeCount, EdgeCount> make_trie(std::span<const std::string_view> entries) {
			const auto packed = detail::build_packed_graph(entries);

			return detail::materialize_trie<NodeCount, EdgeCount>(
				packed, std::make_index_sequence<NodeCount>{}, std::make_index_sequence<EdgeCount>{}
			);
		}

	} // namespace lex

	// clang-format off
	#define CINNABAR_TOKEN_KINDS(X) \
		X(none) \
		X(illegal) \
		X(eof) \
		X(identifier) \
		X(lit_integer) \
		X(lit_float) \
		X(lit_string) \
		X(lit_char) \
		X(kw_fn) \
		X(kw_var) \
		X(kw_implicit) \
		X(kw_abandon) \
		X(kw_return) \
		X(kw_if) \
		X(kw_else) \
		X(kw_while) \
		X(kw_for) \
		X(kw_break) \
		X(kw_continue) \
		X(kw_switch) \
		X(kw_case) \
		X(kw_default) \
		X(kw_class) \
		X(kw_struct) \
		X(kw_enum) \
		X(kw_union) \
		X(kw_import) \
		X(kw_export) \
		X(kw_const) \
		X(kw_static) \
		X(kw_extern) \
		X(kw_this) \
		X(kw_true) \
		X(kw_false) \
		X(kw_null) \
		X(kw_void) \
		X(kw_bool) \
		X(kw_i08) \
		X(kw_i16) \
		X(kw_i32) \
		X(kw_i64) \
		X(kw_u08) \
		X(kw_u16) \
		X(kw_u32) \
		X(kw_u64) \
		X(kw_f32) \
		X(kw_f64) \
		X(kw_char) \
		X(kw_wchar) \
		X(kw_wwchar) \
		X(kw_usize) \
		X(kw_ptrdiff) \
		X(punc_lparen) \
		X(punc_rparen) \
		X(punc_lbrace) \
		X(punc_rbrace) \
		X(punc_lbracket) \
		X(punc_rbracket) \
		X(punc_lchevron) \
		X(punc_rchevron) \
		X(punc_semicolon) \
		X(punc_colon) \
		X(punc_colon_colon) \
		X(punc_comma) \
		X(punc_dot) \
		X(punc_dot_dot_dot) \
		X(punc_arrow) \
		X(punc_question) \
		X(punc_at) \
		X(punc_hash) \
		X(punc_dollar) \
		X(op_assign) \
		X(op_colon_equal) \
		X(op_equal_equal) \
		X(op_exclaim_equal) \
		X(op_lchevron_equal) \
		X(op_rchevron_equal) \
		X(op_plus) \
		X(op_minus) \
		X(op_star) \
		X(op_slash) \
		X(op_percent) \
		X(op_plus_equal) \
		X(op_minus_equal) \
		X(op_star_equal) \
		X(op_slash_equal) \
		X(op_percent_equal) \
		X(op_plus_plus) \
		X(op_minus_minus) \
		X(op_ampersand) \
		X(op_ampersand_ampersand) \
		X(op_ampersand_equal) \
		X(op_pipe) \
		X(op_pipe_pipe) \
		X(op_pipe_equal) \
		X(op_caret) \
		X(op_caret_equal) \
		X(op_tilde) \
		X(op_exclaim) \
		X(op_lchevron_lchevron) \
		X(op_rchevron_rchevron) \
		X(op_lchevron_lchevron_equal) \
		X(op_rchevron_rchevron_equal)
	// clang-format on

	struct Token {
		enum class Kind : u08 {
#define DECLARE_TOKEN_KIND(name) name,
			CINNABAR_TOKEN_KINDS(DECLARE_TOKEN_KIND)
#undef DECLARE_TOKEN_KIND
		};

		Kind kind{};
		StringInterner::Symbol symbol = StringInterner::Symbol();
		usize offset = 0;
		usize length = 0;
	};
	struct TokenBuffer {
		std::vector<Token> tokens;
		StringInterner strings;
	};
	using Kind = Token::Kind;
	enum class ScanAction {
		emit,
		line_comment,
		block_comment,
		string_literal,
		multiline_string_literal,
		char_literal
	};

	struct Operator {
		std::string_view spelling;
		Kind kind;
		ScanAction action = ScanAction::emit;
	};

	// clang-format off
	static constexpr auto operators = std::to_array<Operator>({
		{ "(", Kind::punc_lparen },
		{ ")", Kind::punc_rparen },
		{ "{", Kind::punc_lbrace },
		{ "}", Kind::punc_rbrace },
		{ "[", Kind::punc_lbracket },
		{ "]", Kind::punc_rbracket },
		{ "<", Kind::punc_lchevron },
		{ ">", Kind::punc_rchevron },
		{ ";", Kind::punc_semicolon },
		{ ":", Kind::punc_colon },
		{ "::", Kind::punc_colon_colon },
		{ ":=", Kind::op_colon_equal },
		{ ",", Kind::punc_comma },
		{ ".", Kind::punc_dot },
		{ "...", Kind::punc_dot_dot_dot },
		{ "->", Kind::punc_arrow },
		{ "?", Kind::punc_question },
		{ "@", Kind::punc_at },
		{ "#", Kind::punc_hash },
		{ "$", Kind::punc_dollar },
		{ "=", Kind::op_assign },
		{ "==", Kind::op_equal_equal },
		{ "!=", Kind::op_exclaim_equal },
		{ "<=", Kind::op_lchevron_equal },
		{ ">=", Kind::op_rchevron_equal },
		{ "+", Kind::op_plus },
		{ "-", Kind::op_minus },
		{ "*", Kind::op_star },
		{ "/", Kind::op_slash },
		{ "//", Kind::none, ScanAction::line_comment },
		{ "/*", Kind::none, ScanAction::block_comment },
		{ "\"", Kind::none, ScanAction::string_literal },
		{ "\"\"\"", Kind::none, ScanAction::multiline_string_literal },
		{ "'", Kind::none, ScanAction::char_literal },
		{ "%", Kind::op_percent },
		{ "+=", Kind::op_plus_equal },
		{ "-=", Kind::op_minus_equal },
		{ "*=", Kind::op_star_equal },
		{ "/=", Kind::op_slash_equal },
		{ "%=", Kind::op_percent_equal },
		{ "++", Kind::op_plus_plus },
		{ "--", Kind::op_minus_minus },
		{ "&", Kind::op_ampersand },
		{ "&&", Kind::op_ampersand_ampersand },
		{ "&=", Kind::op_ampersand_equal },
		{ "|", Kind::op_pipe },
		{ "||", Kind::op_pipe_pipe },
		{ "|=", Kind::op_pipe_equal },
		{ "^", Kind::op_caret },
		{ "^=", Kind::op_caret_equal },
		{ "~", Kind::op_tilde },
		{ "!", Kind::op_exclaim },
		{ "<<", Kind::op_lchevron_lchevron },
		{ ">>", Kind::op_rchevron_rchevron },
		{ "<<=", Kind::op_lchevron_lchevron_equal },
		{ ">>=", Kind::op_rchevron_rchevron_equal },
	});
	// clang-format on

	static constexpr auto operator_trie = [] {
		constexpr auto spellings = [] {
			std::array<std::string_view, operators.size()> result = {};

			for (usize i = 0; i < operators.size(); ++i) {
				result[i] = operators[i].spelling;
			}

			return result;
		}();
		constexpr auto dimensions = lex::trie_dimensions(spellings);
		static_assert(dimensions.edges <= std::numeric_limits<u16>::max());
		static_assert(dimensions.max_fanout <= std::numeric_limits<u08>::max());

		return lex::make_trie<dimensions.nodes, dimensions.edges>(spellings);
	}();

	// clang-format off
	static const std::unordered_map<std::string_view, Kind> keywords = {
		{ "fn", Kind::kw_fn },
		{ "var", Kind::kw_var },
		{ "implicit", Kind::kw_implicit },
		{ "abandon", Kind::kw_abandon },
		{ "return", Kind::kw_return },
		{ "if", Kind::kw_if },
		{ "else", Kind::kw_else },
		{ "while", Kind::kw_while },
		{ "for", Kind::kw_for },
		{ "break", Kind::kw_break },
		{ "continue", Kind::kw_continue },
		{ "switch", Kind::kw_switch },
		{ "case", Kind::kw_case },
		{ "default", Kind::kw_default },
		{ "class", Kind::kw_class },
		{ "struct", Kind::kw_struct },
		{ "enum", Kind::kw_enum },
		{ "union", Kind::kw_union },
		{ "import", Kind::kw_import },
		{ "export", Kind::kw_export },
		{ "const", Kind::kw_const },
		{ "static", Kind::kw_static },
		{ "extern", Kind::kw_extern },
		{ "this", Kind::kw_this },
		{ "true", Kind::kw_true },
		{ "false", Kind::kw_false },
		{ "null", Kind::kw_null },
		{ "void", Kind::kw_void },
		{ "bool", Kind::kw_bool },
		{ "i08", Kind::kw_i08 },
		{ "i16", Kind::kw_i16 },
		{ "i32", Kind::kw_i32 },
		{ "i64", Kind::kw_i64 },
		{ "u08", Kind::kw_u08 },
		{ "u16", Kind::kw_u16 },
		{ "u32", Kind::kw_u32 },
		{ "u64", Kind::kw_u64 },
		{ "f32", Kind::kw_f32 },
		{ "f64", Kind::kw_f64 },
		{ "char", Kind::kw_char },
		{ "wchar", Kind::kw_wchar },
		{ "wwchar", Kind::kw_wwchar },
		{ "usize", Kind::kw_usize },
		{ "ptrdiff", Kind::kw_ptrdiff },
	};
	// clang-format on

	constexpr bool is_digit(char ch) {
		return ch >= '0' && ch <= '9';
	}
	constexpr bool is_identifier_start(char ch) {
		return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
	}
	constexpr bool is_identifier_continue(char ch) {
		return is_identifier_start(ch) || is_digit(ch);
	}
	constexpr bool is_space(char ch) {
		return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
	}

	class Lexer {
	  public:
		explicit Lexer(std::string_view source) : source(source) {}

		TokenBuffer scan() {
			while (pos < source.size()) {
				start = pos;
				char ch = source[pos];

				if (is_space(ch)) {
					++pos;
				}
				else if (is_identifier_start(ch)) {
					lex_identifier();
				}
				else if (is_digit(ch) || (ch == '.' && pos + 1 < source.size() && is_digit(source[pos + 1]))) {
					lex_number();
				}
				else {
					lex_punctuation();
				}
			}
			start = pos;
			emit(Kind::eof);

			return std::move(result);
		}

	  private:
		std::string_view source;
		usize pos = 0;
		usize start = 0;
		TokenBuffer result = TokenBuffer();

		void emit(Kind kind, StringInterner::Symbol symbol = StringInterner::Symbol()) {
			result.tokens.push_back(Token{ kind, symbol, start, pos - start });
		}

		void lex_identifier() {
			while (pos < source.size() && is_identifier_continue(source[pos])) {
				++pos;
			}
			std::string_view word = source.substr(start, pos - start);

			if (auto it = keywords.find(word); it != keywords.end()) {
				emit(it->second);
			}
			else {
				emit(Kind::identifier, result.strings.emplace(word));
			}
		}

		void lex_number() {
			lex_digits();
			Kind kind = Kind::lit_integer;

			if (pos < source.size() && source[pos] == '.') {
				kind = Kind::lit_float;
				++pos;
				lex_digits();
			}
			emit(kind, result.strings.emplace(source.substr(start, pos - start)));
		}

		void lex_digits() {
			while (pos < source.size() && is_digit(source[pos])) {
				++pos;

				if (pos + 1 < source.size() && source[pos] == '\'' && is_digit(source[pos + 1])) {
					++pos;
				}
			}
		}

		void lex_line_comment() {
			while (pos < source.size() && source[pos] != '\n' && source[pos] != '\r') {
				++pos;
			}
		}

		void lex_block_comment() {
			usize end = source.find("*/", pos);

			if (end == std::string_view::npos) {
				pos = source.size();
				emit(Kind::illegal);
			}
			else {
				pos = end + 2;
			}
		}

		// The accepted escapes and the single-byte character limit are provisional.
		// Only backslash and line-continuation behavior has been discussed so far.
		void lex_literal(char quote, bool multiline) {
			std::string value = std::string();
			bool closed = false;
			bool valid = true;

			while (pos < source.size()) {
				if (multiline && source.substr(pos, 3) == "\"\"\"") {
					pos += 3;
					closed = true;
					break;
				}

				if (!multiline && source[pos] == quote) {
					++pos;
					closed = true;
					break;
				}

				if (!multiline && (source[pos] == '\n' || source[pos] == '\r')) {
					break;
				}

				if (source[pos] != '\\') {
					value.push_back(source[pos++]);
					continue;
				}
				++pos;

				if (pos == source.size()) {
					valid = false;
					break;
				}
				char escaped = source[pos++];

				switch (escaped) {
				case '\n':
					break;
				case '\r':
					if (pos < source.size() && source[pos] == '\n') {
						++pos;
					}
					break;
				case '\\':
					value.push_back('\\');
					break;
				case '"':
					value.push_back('"');
					break;
				case '\'':
					value.push_back('\'');
					break;
				case '?':
					value.push_back('?');
					break;
				case 'a':
					value.push_back('\a');
					break;
				case 'b':
					value.push_back('\b');
					break;
				case 'f':
					value.push_back('\f');
					break;
				case 'n':
					value.push_back('\n');
					break;
				case 'r':
					value.push_back('\r');
					break;
				case 't':
					value.push_back('\t');
					break;
				case 'v':
					value.push_back('\v');
					break;
				case '0':
					value.push_back('\0');
					break;
				default:
					valid = false;
					break;
				}
			}

			if (!closed || !valid || (quote == '\'' && value.size() != 1)) {
				emit(Kind::illegal);
			}
			else {
				emit(quote == '\'' ? Kind::lit_char : Kind::lit_string, result.strings.emplace(value));
			}
		}

		void lex_punctuation() {
			auto match = operator_trie.lookup_longest(source.substr(pos));

			if (!match) {
				++pos;
				emit(Kind::illegal);

				return;
			}

			const Operator& op = operators[match.token_index];
			pos += match.length;

			switch (op.action) {
			case ScanAction::emit:
				emit(op.kind);
				break;
			case ScanAction::line_comment:
				lex_line_comment();
				break;
			case ScanAction::block_comment:
				lex_block_comment();
				break;
			case ScanAction::string_literal:
				lex_literal('"', false);
				break;
			case ScanAction::multiline_string_literal:
				lex_literal('"', true);
				break;
			case ScanAction::char_literal:
				lex_literal('\'', false);
				break;
			}
		}
	};

	TokenBuffer lex_source(std::string_view source) {
		std::string logical_source = std::string();
		std::vector<usize> starts = std::vector<usize>();
		std::vector<usize> ends = std::vector<usize>();

		for (usize pos = 0; pos < source.size();) {
			usize start = pos;

			if (source[pos] == '\\') {
				usize next = pos + 1;

				while (next < source.size() &&
					   (source[next] == ' ' || source[next] == '\t' || source[next] == '\v' || source[next] == '\f')) {
					++next;
				}

				if (next < source.size() && (source[next] == '\n' || source[next] == '\r')) {
					if (source[next] == '\r' && next + 1 < source.size() && source[next + 1] == '\n') {
						++next;
					}
					pos = next + 1;
					continue;
				}
			}
			char ch = source[pos++];

			if (ch == '\r') {
				if (pos < source.size() && source[pos] == '\n') {
					++pos;
				}
				ch = '\n';
			}
			logical_source.push_back(ch);
			starts.push_back(start);
			ends.push_back(pos);
		}

		Lexer lexer = Lexer(logical_source);
		TokenBuffer result = lexer.scan();

		for (Token& token : result.tokens) {
			if (token.length == 0) {
				token.offset = source.size();
				continue;
			}
			usize end = ends[token.offset + token.length - 1];
			token.offset = starts[token.offset];
			token.length = end - token.offset;
		}

		return result;
	}

	std::string_view token_kind_name(Kind kind) {
		switch (kind) {
#define TOKEN_KIND_NAME(name)                                                                                          \
	case Kind::name:                                                                                                   \
		return #name;
			CINNABAR_TOKEN_KINDS(TOKEN_KIND_NAME)
#undef TOKEN_KIND_NAME
		}

		return "unknown";
	}
#undef CINNABAR_TOKEN_KINDS

	void print_escaped(std::ostream& out, std::string_view text) {
		constexpr std::string_view hex = "0123456789abcdef";
		out << '"';

		for (unsigned char ch : text) {
			switch (ch) {
			case '\n':
				out << "\\n";
				break;
			case '\r':
				out << "\\r";
				break;
			case '\t':
				out << "\\t";
				break;
			case '\\':
				out << "\\\\";
				break;
			case '"':
				out << "\\\"";
				break;
			default:
				if (ch < 32 || ch == 127) {
					out << "\\x" << hex[ch >> 4] << hex[ch & 15];
				}
				else {
					out << static_cast<char>(ch);
				}
				break;
			}
		}
		out << '"';
	}

	bool print_tokens(const TokenBuffer& buffer, std::string_view source) {
		bool valid = true;

		for (const Token& token : buffer.tokens) {
			std::cout << token_kind_name(token.kind) << " at " << token.offset << ": ";
			print_escaped(std::cout, source.substr(token.offset, token.length));

			if (token.symbol.valid()) {
				std::cout << " = ";
				print_escaped(std::cout, buffer.strings.lookup(token.symbol));
			}
			std::cout << '\n';

			if (token.kind == Kind::illegal) {
				valid = false;
			}
		}

		return valid;
	}

} // namespace frontend

namespace syntax {
	using frontend::Kind;
	using NodeId = usize;

	enum class NodeKind {
		file,
		class_declaration,
		field,
		constructor,
		destructor,
		function,
		parameter,
		return_statement,
		expression_statement,
		variable_declaration,
		assignment_statement,
		abandon_statement,
		addition,
		parenthesized,
		call,
		name,
		member,
		relocation,
		integer,
		string,
		token
	};

	struct Node {
		NodeKind kind;
		usize token = 0;
		std::vector<NodeId> children = std::vector<NodeId>();
	};

	struct Tree {
		std::vector<Node> nodes = std::vector<Node>();
		NodeId root = 0;
	};

	class Parser {
	  public:
		explicit Parser(const frontend::TokenBuffer& tokens) : tokens(tokens) {}

		Tree parse() {
			tree.root = make_node(NodeKind::file);

			while (current().kind != Kind::eof) {
				if (current().kind == Kind::kw_class) {
					append(tree.root, parse_class());
				}
				else {
					append(tree.root, parse_function());
				}
			}
			append(tree.root, take(Kind::eof));

			return std::move(tree);
		}

	  private:
		const frontend::TokenBuffer& tokens;
		usize cursor = 0;
		Tree tree = Tree();

		const frontend::Token& current() const {
			return tokens.tokens.at(cursor);
		}

		NodeId make_node(NodeKind kind, usize token = 0) {
			NodeId id = tree.nodes.size();
			tree.nodes.push_back(Node{ kind, token });

			return id;
		}

		void append(NodeId parent, NodeId child) {
			tree.nodes[parent].children.push_back(child);
		}

		NodeId take(Kind expected) {
			if (current().kind != expected) {
				throw std::runtime_error(
					std::string("Expected ") + std::string(frontend::token_kind_name(expected)) + " at byte " +
					std::to_string(current().offset)
				);
			}
			NodeId node = make_node(NodeKind::token, cursor);
			++cursor;

			return node;
		}

		NodeId parse_class() {
			NodeId node = make_node(NodeKind::class_declaration);
			append(node, take(Kind::kw_class));
			append(node, take(Kind::identifier));
			append(node, take(Kind::punc_lbrace));

			while (current().kind != Kind::punc_rbrace && current().kind != Kind::eof) {
				bool class_field =
					current().kind == Kind::identifier && tokens.tokens.at(cursor + 1).kind == Kind::identifier;
				if (current().kind == Kind::kw_i32 || class_field) {
					append(node, parse_field());
				}
				else {
					append(node, parse_class_method());
				}
			}

			append(node, take(Kind::punc_rbrace));
			append(node, take(Kind::punc_semicolon));

			return node;
		}

		NodeId parse_field() {
			NodeId node = make_node(NodeKind::field);
			if (current().kind == Kind::kw_i32) {
				append(node, take(Kind::kw_i32));
			}
			else {
				append(node, take(Kind::identifier));
			}
			append(node, take(Kind::identifier));
			append(node, take(Kind::punc_semicolon));

			return node;
		}

		NodeId parse_class_method() {
			bool destructor = current().kind == Kind::op_tilde;
			NodeId node = make_node(destructor ? NodeKind::destructor : NodeKind::constructor);

			if (destructor) {
				append(node, take(Kind::op_tilde));
			}

			append(node, take(Kind::identifier));
			append(node, take(Kind::punc_lparen));
			append(node, take(Kind::kw_this));

			while (current().kind == Kind::punc_comma) {
				append(node, take(Kind::punc_comma));
				append(node, parse_parameter());
			}
			append(node, take(Kind::punc_rparen));

			if (current().kind == Kind::punc_colon) {
				append(node, take(Kind::punc_colon));
				append(node, take(Kind::kw_implicit));
			}
			parse_block(node);

			return node;
		}

		NodeId parse_function() {
			NodeId node = make_node(NodeKind::function);
			bool external = current().kind == Kind::kw_extern;

			if (external) {
				append(node, take(Kind::kw_extern));
			}

			append(node, take(Kind::kw_fn));
			append(node, take(Kind::identifier));
			append(node, take(Kind::punc_lparen));

			if (current().kind != Kind::punc_rparen) {
				for (;;) {
					append(node, parse_parameter());

					if (current().kind != Kind::punc_comma) {
						break;
					}
					append(node, take(Kind::punc_comma));
				}
			}
			append(node, take(Kind::punc_rparen));

			if (current().kind == Kind::punc_arrow) {
				append(node, take(Kind::punc_arrow));

				if (current().kind == Kind::kw_void) {
					append(node, take(Kind::kw_void));
				}
				else {
					append(node, take(Kind::kw_i32));
				}
			}
			if (external) {
				append(node, take(Kind::punc_semicolon));
			}
			else {
				parse_block(node);
			}

			return node;
		}

		NodeId parse_parameter() {
			NodeId parameter = make_node(NodeKind::parameter);

			if (current().kind == Kind::kw_const) {
				append(parameter, take(Kind::kw_const));
				append(parameter, take(Kind::kw_char));
				append(parameter, take(Kind::op_star));
			}
			else if (current().kind == Kind::kw_i32) {
				append(parameter, take(Kind::kw_i32));
			}
			else {
				append(parameter, take(Kind::identifier));
			}

			if (current().kind == Kind::op_ampersand_ampersand) {
				append(parameter, take(Kind::op_ampersand_ampersand));
			}

			append(parameter, take(Kind::identifier));
			return parameter;
		}

		void parse_block(NodeId node) {
			append(node, take(Kind::punc_lbrace));

			while (current().kind != Kind::kw_return && current().kind != Kind::punc_rbrace &&
				   current().kind != Kind::eof) {
				if (current().kind == Kind::kw_abandon) {
					NodeId statement = make_node(NodeKind::abandon_statement);
					append(statement, take(Kind::kw_abandon));
					append(statement, parse_expression());
					append(statement, take(Kind::punc_semicolon));
					append(node, statement);
					continue;
				}

				bool variable = current().kind == Kind::kw_var || current().kind == Kind::kw_i32;
				NodeId statement =
					make_node(variable ? NodeKind::variable_declaration : NodeKind::expression_statement);

				if (variable) {
					bool inferred = current().kind == Kind::kw_var;
					append(statement, take(inferred ? Kind::kw_var : Kind::kw_i32));
					append(statement, take(Kind::identifier));
					if (current().kind == Kind::op_colon_equal) {
						append(statement, take(Kind::op_colon_equal));
						append(statement, parse_expression());
					}
					else if (inferred) {
						throw std::runtime_error("An inferred variable requires an initializer");
					}
				}
				else {
					append(statement, parse_expression());
					if (current().kind == Kind::op_assign) {
						tree.nodes[statement].kind = NodeKind::assignment_statement;
						append(statement, take(Kind::op_assign));
						append(statement, parse_expression());
					}
				}
				append(statement, take(Kind::punc_semicolon));
				append(node, statement);
			}

			if (current().kind == Kind::kw_return) {
				NodeId statement = make_node(NodeKind::return_statement);
				append(statement, take(Kind::kw_return));

				if (current().kind != Kind::punc_semicolon) {
					append(statement, parse_expression());
				}
				append(statement, take(Kind::punc_semicolon));
				append(node, statement);
			}
			append(node, take(Kind::punc_rbrace));
		}

		NodeId parse_expression() {
			NodeId left = parse_primary();

			while (current().kind == Kind::op_plus) {
				NodeId node = make_node(NodeKind::addition);
				append(node, left);
				append(node, take(Kind::op_plus));
				append(node, parse_primary());
				left = node;
			}

			return left;
		}

		NodeId parse_primary() {
			if (current().kind == Kind::punc_dollar) {
				NodeId node = make_node(NodeKind::relocation);
				append(node, take(Kind::punc_dollar));
				append(node, take(Kind::identifier));
				return node;
			}

			if (current().kind == Kind::kw_this) {
				NodeId node = make_node(NodeKind::member);
				append(node, take(Kind::kw_this));
				append(node, take(Kind::punc_dot));
				append(node, take(Kind::identifier));
				return node;
			}

			if (current().kind == Kind::lit_string) {
				NodeId node = make_node(NodeKind::string);
				append(node, take(Kind::lit_string));

				return node;
			}

			if (current().kind == Kind::lit_integer) {
				NodeId node = make_node(NodeKind::integer);
				append(node, take(Kind::lit_integer));

				return node;
			}

			if (current().kind == Kind::punc_lparen) {
				NodeId node = make_node(NodeKind::parenthesized);
				append(node, take(Kind::punc_lparen));
				append(node, parse_expression());
				append(node, take(Kind::punc_rparen));

				return node;
			}

			if (current().kind == Kind::identifier) {
				NodeId identifier = take(Kind::identifier);

				if (current().kind == Kind::punc_dot) {
					NodeId node = make_node(NodeKind::member);
					append(node, identifier);
					append(node, take(Kind::punc_dot));
					append(node, take(Kind::identifier));
					return node;
				}

				if (current().kind != Kind::punc_lparen) {
					NodeId node = make_node(NodeKind::name);
					append(node, identifier);

					return node;
				}
				NodeId node = make_node(NodeKind::call);
				append(node, identifier);
				append(node, take(Kind::punc_lparen));

				if (current().kind != Kind::punc_rparen) {
					for (;;) {
						append(node, parse_expression());

						if (current().kind != Kind::punc_comma) {
							break;
						}
						append(node, take(Kind::punc_comma));
					}
				}
				append(node, take(Kind::punc_rparen));

				return node;
			}
			throw std::runtime_error(std::string("Expected expression at byte ") + std::to_string(current().offset));
		}
	};
} // namespace syntax

namespace ast {
	using Symbol = StringInterner::Symbol;

	enum class ExpressionKind {
		integer,
		string,
		name,
		member,
		relocation,
		addition,
		call
	};

	struct ExpressionId {
		ExpressionKind kind;
		usize index;
	};

	struct IntegerExpression {
		i32 value;
		usize offset;
	};

	struct StringExpression {
		Symbol value;
		usize offset;
	};

	struct NameExpression {
		Symbol name;
		usize offset;
		usize resolved = 0;
		bool local = false;
	};

	struct MemberExpression {
		Symbol name;
		usize offset;
		Symbol base = Symbol();
		usize base_index = 0;
		usize class_index = 0;
		usize field_index = 0;
		bool local = false;
	};

	struct RelocationExpression {
		Symbol name;
		usize offset;
		usize resolved = 0;
		usize class_index = 0;
		bool local = false;
		bool is_i32 = false;
	};

	struct AdditionExpression {
		ExpressionId left;
		ExpressionId right;
		usize offset;
	};

	struct CallExpression {
		Symbol name;
		usize offset;
		usize resolved = 0;
		usize class_index = 0;
		bool constructs = false;
		std::vector<ExpressionId> arguments = std::vector<ExpressionId>();
	};

	enum class StatementKind {
		expression,
		variable,
		assignment,
		abandon,
		initialize_member,
		construct_member,
		destroy_member
	};

	struct StatementId {
		StatementKind kind;
		usize index;
	};

	struct Variable {
		Symbol name;
		usize offset;
		ExpressionId initializer;
		usize class_index = 0;
		bool explicit_i32 = false;
		bool is_i32 = false;
		bool destroy_at_exit = true;
	};

	struct Assignment {
		ExpressionId target;
		ExpressionId value;
	};

	struct MemberDestruction {
		usize field_index;
	};

	struct MemberConstruction {
		usize field_index;
	};

	struct MemberInitialization {
		usize field_index;
		ExpressionId value;
	};

	struct Parameter {
		Symbol name;
		usize offset;
		Symbol class_name = Symbol();
		usize class_index = 0;
		bool const_char_pointer = false;
		bool temporary_reference = false;
		bool destroy_at_exit = true;
	};

	struct Field {
		Symbol name;
		usize offset;
		Symbol class_name = Symbol();
		usize class_index = 0;
		ExpressionId default_value = ExpressionId();
	};

	struct Class {
		Symbol name;
		usize offset;
		std::vector<Field> fields = std::vector<Field>();
		std::vector<usize> constructors = std::vector<usize>();
		usize constructor = std::numeric_limits<usize>::max();
		usize destructor = std::numeric_limits<usize>::max();
	};

	struct Function {
		Symbol name;
		usize offset;
		std::vector<Parameter> parameters = std::vector<Parameter>();
		std::vector<StatementId> statements = std::vector<StatementId>();
		ExpressionId result = ExpressionId();
		bool has_result = false;
		bool returns_i32 = false;
		bool external = false;
		bool class_method = false;
		bool compiler_generated = false;
		bool implicit = false;
		usize class_index = 0;
	};

	struct Program {
		std::vector<Class> classes = std::vector<Class>();
		std::vector<Function> functions = std::vector<Function>();
		std::vector<IntegerExpression> integers = std::vector<IntegerExpression>();
		std::vector<StringExpression> strings = std::vector<StringExpression>();
		std::vector<NameExpression> names = std::vector<NameExpression>();
		std::vector<MemberExpression> members = std::vector<MemberExpression>();
		std::vector<RelocationExpression> relocations = std::vector<RelocationExpression>();
		std::vector<AdditionExpression> additions = std::vector<AdditionExpression>();
		std::vector<CallExpression> calls = std::vector<CallExpression>();
		std::vector<ExpressionId> expression_statements = std::vector<ExpressionId>();
		std::vector<Variable> variables = std::vector<Variable>();
		std::vector<Assignment> assignments = std::vector<Assignment>();
		std::vector<ExpressionId> abandonments = std::vector<ExpressionId>();
		std::vector<MemberDestruction> member_destructions = std::vector<MemberDestruction>();
		std::vector<MemberConstruction> member_constructions = std::vector<MemberConstruction>();
		std::vector<MemberInitialization> member_initializations = std::vector<MemberInitialization>();
	};

	class Builder {
	  public:
		Builder(const syntax::Tree& tree, const frontend::TokenBuffer& tokens) : tree(tree), tokens(tokens) {}

		Program build() {
			for (syntax::NodeId child : tree.nodes[tree.root].children) {
				if (tree.nodes[child].kind == syntax::NodeKind::function) {
					program.functions.push_back(build_function(child));
				}
				else if (tree.nodes[child].kind == syntax::NodeKind::class_declaration) {
					build_class(child);
				}
			}

			return std::move(program);
		}

	  private:
		const syntax::Tree& tree;
		const frontend::TokenBuffer& tokens;
		Program program = Program();

		const frontend::Token& token(syntax::NodeId id) const {
			return tokens.tokens.at(tree.nodes.at(id).token);
		}

		Function build_function(syntax::NodeId id) {
			const syntax::Node& node = tree.nodes.at(id);
			bool external = token(node.children.at(0)).kind == frontend::Kind::kw_extern;
			const frontend::Token& name = token(node.children.at(external ? 2 : 1));
			Function function = Function{ name.symbol, name.offset };
			function.external = external;
			function.returns_i32 = returns_i32(node);
			build_function_body(function, node);

			return function;
		}

		void build_class(syntax::NodeId id) {
			const syntax::Node& node = tree.nodes.at(id);
			const frontend::Token& name = token(node.children.at(1));
			Class object = Class{ name.symbol, name.offset };
			usize class_index = program.classes.size();

			for (syntax::NodeId child : node.children) {
				const syntax::Node& method = tree.nodes[child];

				if (method.kind == syntax::NodeKind::field) {
					const frontend::Token& type = token(method.children.at(0));
					const frontend::Token& field = token(method.children.at(1));
					Field data = Field{ field.symbol, field.offset };
					if (type.kind == frontend::Kind::identifier) {
						data.class_name = type.symbol;
					}
					else {
						usize index = program.integers.size();
						program.integers.push_back(IntegerExpression{ 0, field.offset });
						data.default_value = ExpressionId{ ExpressionKind::integer, index };
					}
					object.fields.push_back(data);
					continue;
				}

				bool is_constructor = method.kind == syntax::NodeKind::constructor;
				bool is_destructor = method.kind == syntax::NodeKind::destructor;

				if (!is_constructor && !is_destructor) {
					continue;
				}

				const frontend::Token& method_name = token(method.children.at(is_destructor ? 1 : 0));
				if (method_name.symbol != name.symbol) {
					throw std::runtime_error("Constructor or destructor name does not match its class");
				}

				Function function = Function{ method_name.symbol, method_name.offset };
				function.class_method = true;
				function.class_index = class_index;
				build_function_body(function, method);
				for (syntax::NodeId part : method.children) {
					if (tree.nodes[part].kind == syntax::NodeKind::token &&
						token(part).kind == frontend::Kind::kw_implicit) {
						function.implicit = true;
					}
				}
				if (is_destructor && !function.parameters.empty()) {
					throw std::runtime_error("A destructor cannot take additional parameters");
				}
				if (is_destructor && function.implicit) {
					throw std::runtime_error("A destructor cannot be implicit");
				}

				usize index = program.functions.size();
				if (is_constructor) {
					object.constructors.push_back(index);
					if (function.parameters.empty()) {
						if (object.constructor != std::numeric_limits<usize>::max()) {
							throw std::runtime_error("Duplicate default constructor");
						}
						object.constructor = index;
					}
				}
				else {
					if (object.destructor != std::numeric_limits<usize>::max()) {
						throw std::runtime_error("Duplicate destructor");
					}
					object.destructor = index;
				}
				program.functions.push_back(std::move(function));
			}

			if (object.constructors.empty()) {
				Function constructor = Function{ name.symbol, name.offset };
				constructor.class_method = true;
				constructor.compiler_generated = true;
				constructor.class_index = class_index;
				object.constructor = program.functions.size();
				object.constructors.push_back(object.constructor);
				program.functions.push_back(std::move(constructor));
			}

			if (object.destructor == std::numeric_limits<usize>::max()) {
				Function destructor = Function{ name.symbol, name.offset };
				destructor.class_method = true;
				destructor.compiler_generated = true;
				destructor.class_index = class_index;
				object.destructor = program.functions.size();
				program.functions.push_back(std::move(destructor));
			}

			program.classes.push_back(object);
		}

		void build_function_body(Function& function, const syntax::Node& node) {

			for (syntax::NodeId child : node.children) {
				const syntax::Node& part = tree.nodes[child];

				if (part.kind == syntax::NodeKind::parameter) {
					function.parameters.push_back(build_parameter(part));
				}
				else if (part.kind == syntax::NodeKind::expression_statement) {
					usize index = program.expression_statements.size();
					program.expression_statements.push_back(build_expression(part.children.at(0)));
					function.statements.push_back(StatementId{ StatementKind::expression, index });
				}
				else if (part.kind == syntax::NodeKind::variable_declaration) {
					const frontend::Token& type = token(part.children.at(0));
					const frontend::Token& name = token(part.children.at(1));
					ExpressionId initializer = ExpressionId();
					if (part.children.size() == 5) {
						initializer = build_expression(part.children.at(3));
					}
					else {
						usize zero = program.integers.size();
						program.integers.push_back(IntegerExpression{ 0, name.offset });
						initializer = ExpressionId{ ExpressionKind::integer, zero };
					}
					usize index = program.variables.size();
					Variable variable = Variable{ name.symbol, name.offset, initializer };
					variable.explicit_i32 = type.kind == frontend::Kind::kw_i32;
					program.variables.push_back(variable);
					function.statements.push_back(StatementId{ StatementKind::variable, index });
				}
				else if (part.kind == syntax::NodeKind::assignment_statement) {
					ExpressionId target = build_expression(part.children.at(0));
					ExpressionId value = build_expression(part.children.at(2));
					usize index = program.assignments.size();
					program.assignments.push_back(Assignment{ target, value });
					function.statements.push_back(StatementId{ StatementKind::assignment, index });
				}
				else if (part.kind == syntax::NodeKind::abandon_statement) {
					ExpressionId value = build_expression(part.children.at(1));
					usize index = program.abandonments.size();
					program.abandonments.push_back(value);
					function.statements.push_back(StatementId{ StatementKind::abandon, index });
				}
				else if (part.kind == syntax::NodeKind::return_statement && part.children.size() == 3) {
					function.result = build_expression(part.children.at(1));
					function.has_result = true;
				}
			}
		}

		bool returns_i32(const syntax::Node& function) const {
			for (usize i = 0; i + 1 < function.children.size(); ++i) {
				const syntax::Node& part = tree.nodes[function.children[i]];

				if (part.kind == syntax::NodeKind::token &&
					token(function.children[i]).kind == frontend::Kind::punc_arrow) {
					return token(function.children[i + 1]).kind == frontend::Kind::kw_i32;
				}
			}

			return false;
		}

		Parameter build_parameter(const syntax::Node& node) const {
			const frontend::Token& type = token(node.children.at(0));
			const frontend::Token& name = token(node.children.back());
			Parameter parameter = Parameter{ name.symbol, name.offset };
			for (syntax::NodeId child : node.children) {
				if (token(child).kind == frontend::Kind::op_ampersand_ampersand) {
					parameter.temporary_reference = true;
				}
			}

			if (type.kind == frontend::Kind::identifier) {
				parameter.class_name = type.symbol;
			}
			else if (type.kind == frontend::Kind::kw_const) {
				parameter.const_char_pointer = true;
			}

			return parameter;
		}

		ExpressionId build_expression(syntax::NodeId id) {
			const syntax::Node& node = tree.nodes.at(id);

			switch (node.kind) {
			case syntax::NodeKind::parenthesized:
				return build_expression(node.children.at(1));
			case syntax::NodeKind::integer:
				return build_integer(node);
			case syntax::NodeKind::string:
				return build_string(node);
			case syntax::NodeKind::name:
				return build_name(node);
			case syntax::NodeKind::member:
				return build_member(node);
			case syntax::NodeKind::relocation:
				return build_relocation(node);
			case syntax::NodeKind::addition:
				return build_addition(node);
			case syntax::NodeKind::call:
				return build_call(node);
			default:
				throw std::logic_error("Unexpected parse-tree expression");
			}
		}

		ExpressionId build_integer(const syntax::Node& node) {
			const frontend::Token& literal = token(node.children.at(0));
			std::string value = std::string(tokens.strings.lookup(literal.symbol));
			std::erase(value, '\'');

			if (value.size() > 1 && value[0] == '0') {
				throw std::runtime_error(
					std::string("Non-decimal integer literals are not supported at byte ") +
					std::to_string(literal.offset)
				);
			}

			i32 number = 0;
			auto conversion = std::from_chars(value.data(), value.data() + value.size(), number);

			if (conversion.ec != std::errc() || conversion.ptr != value.data() + value.size()) {
				throw std::runtime_error(std::string("Invalid i32 literal at byte ") + std::to_string(literal.offset));
			}

			usize index = program.integers.size();
			program.integers.push_back(IntegerExpression{ number, literal.offset });

			return ExpressionId{ ExpressionKind::integer, index };
		}

		ExpressionId build_name(const syntax::Node& node) {
			const frontend::Token& name = token(node.children.at(0));
			usize index = program.names.size();
			program.names.push_back(NameExpression{ name.symbol, name.offset });

			return ExpressionId{ ExpressionKind::name, index };
		}

		ExpressionId build_string(const syntax::Node& node) {
			const frontend::Token& literal = token(node.children.at(0));
			usize index = program.strings.size();
			program.strings.push_back(StringExpression{ literal.symbol, literal.offset });

			return ExpressionId{ ExpressionKind::string, index };
		}

		ExpressionId build_member(const syntax::Node& node) {
			const frontend::Token& name = token(node.children.at(2));
			usize index = program.members.size();
			MemberExpression member = MemberExpression{ name.symbol, name.offset };
			const frontend::Token& base = token(node.children.at(0));
			if (base.kind == frontend::Kind::identifier) {
				member.base = base.symbol;
			}
			program.members.push_back(member);

			return ExpressionId{ ExpressionKind::member, index };
		}

		ExpressionId build_relocation(const syntax::Node& node) {
			const frontend::Token& name = token(node.children.at(1));
			usize index = program.relocations.size();
			program.relocations.push_back(RelocationExpression{ name.symbol, name.offset });

			return ExpressionId{ ExpressionKind::relocation, index };
		}

		ExpressionId build_addition(const syntax::Node& node) {
			ExpressionId left = build_expression(node.children.at(0));
			ExpressionId right = build_expression(node.children.at(2));
			usize index = program.additions.size();

			program.additions.push_back(AdditionExpression{ left, right, token(node.children.at(1)).offset });
			return ExpressionId{ ExpressionKind::addition, index };
		}

		ExpressionId build_call(const syntax::Node& node) {
			const frontend::Token& name = token(node.children.at(0));
			CallExpression call = CallExpression{ name.symbol, name.offset };

			for (usize i = 2; i + 1 < node.children.size(); ++i) {
				syntax::NodeId argument = node.children[i];

				if (tree.nodes[argument].kind != syntax::NodeKind::token) {
					call.arguments.push_back(build_expression(argument));
				}
			}

			usize index = program.calls.size();
			program.calls.push_back(std::move(call));

			return ExpressionId{ ExpressionKind::call, index };
		}
	};
} // namespace ast

namespace semantic {
	enum class ValueType {
		i32,
		string,
		class_value,
		temporary_reference,
		void_type
	};

	struct OwnershipState {
		std::vector<u08> locals;
		std::vector<u08> parameters;
	};

	bool is_temporary_value(ast::ExpressionId id) {
		return id.kind == ast::ExpressionKind::integer || id.kind == ast::ExpressionKind::addition ||
			   id.kind == ast::ExpressionKind::call;
	}

	bool argument_matches(
		const ast::Parameter& parameter, ast::ExpressionId argument, ValueType type, const ast::Program& program
	) {
		if (parameter.class_name.valid()) {
			if (type == ValueType::class_value && argument.kind == ast::ExpressionKind::call) {
				const ast::CallExpression& construction = program.calls.at(argument.index);
				return construction.constructs && construction.class_index == parameter.class_index;
			}
			if (parameter.temporary_reference && type == ValueType::temporary_reference &&
				argument.kind == ast::ExpressionKind::relocation) {
				const ast::RelocationExpression& relocation = program.relocations.at(argument.index);
				return !relocation.is_i32 && relocation.class_index == parameter.class_index;
			}
			return false;
		}

		if (parameter.temporary_reference) {
			bool relocated = type == ValueType::temporary_reference &&
							 argument.kind == ast::ExpressionKind::relocation &&
							 program.relocations.at(argument.index).is_i32;
			return relocated || (type == ValueType::i32 && is_temporary_value(argument));
		}

		return type == (parameter.const_char_pointer ? ValueType::string : ValueType::i32);
	}

	bool arguments_match(
		const ast::Function& function, const ast::CallExpression& call, std::span<const ValueType> types,
		const ast::Program& program
	) {
		if (function.parameters.size() != call.arguments.size()) {
			return false;
		}
		for (usize i = 0; i < call.arguments.size(); ++i) {
			if (!argument_matches(function.parameters[i], call.arguments[i], types[i], program)) {
				return false;
			}
		}
		return true;
	}

	ValueType analyze_expression(
		ast::ExpressionId id, const ast::Function& function, ast::Program& program, const StringInterner& strings,
		std::span<const usize> active_locals, OwnershipState& ownership
	) {
		switch (id.kind) {
		case ast::ExpressionKind::integer:
			return ValueType::i32;

		case ast::ExpressionKind::string:
			return ValueType::string;

		case ast::ExpressionKind::member: {
			ast::MemberExpression& member = program.members.at(id.index);
			bool found_base = false;

			if (!member.base.valid()) {
				if (!function.class_method) {
					throw std::runtime_error("this can only be used inside a class method");
				}
				member.class_index = function.class_index;
				found_base = true;
			}
			else {
				for (usize index : active_locals) {
					const ast::Variable& variable = program.variables.at(index);
					if (variable.name != member.base) {
						continue;
					}
					if (!ownership.locals.at(index)) {
						throw std::runtime_error("Cannot use a relocated identity");
					}
					if (variable.is_i32) {
						throw std::runtime_error("Member access requires a class object");
					}
					member.local = true;
					member.base_index = index;
					member.class_index = variable.class_index;
					found_base = true;
					break;
				}

				if (!found_base) {
					for (usize i = 0; i < function.parameters.size(); ++i) {
						const ast::Parameter& parameter = function.parameters[i];
						if (parameter.name != member.base) {
							continue;
						}
						if (!ownership.parameters.at(i)) {
							throw std::runtime_error("Cannot use a relocated identity");
						}
						if (!parameter.class_name.valid()) {
							throw std::runtime_error("Member access requires a class object");
						}
						member.local = false;
						member.base_index = i;
						member.class_index = parameter.class_index;
						found_base = true;
						break;
					}
				}
			}

			if (!found_base) {
				throw std::runtime_error("Unknown object in member access");
			}

			const ast::Class& object = program.classes.at(member.class_index);

			for (usize i = 0; i < object.fields.size(); ++i) {
				if (object.fields[i].name == member.name) {
					if (object.fields[i].class_name.valid()) {
						throw std::runtime_error("Class-valued member expressions are not yet supported");
					}
					member.field_index = i;
					return ValueType::i32;
				}
			}

			throw std::runtime_error(std::string("Unknown member '") + std::string(strings.lookup(member.name)) + "'");
		}

		case ast::ExpressionKind::relocation: {
			ast::RelocationExpression& relocation = program.relocations.at(id.index);

			for (usize index : active_locals) {
				const ast::Variable& variable = program.variables.at(index);
				if (variable.name != relocation.name) {
					continue;
				}
				if (!ownership.locals.at(index)) {
					throw std::runtime_error("Cannot use a relocated identity");
				}
				ownership.locals[index] = 0;
				relocation.local = true;
				relocation.resolved = index;
				relocation.class_index = variable.class_index;
				relocation.is_i32 = variable.is_i32;
				return ValueType::temporary_reference;
			}

			for (usize i = 0; i < function.parameters.size(); ++i) {
				const ast::Parameter& parameter = function.parameters[i];
				if (parameter.name != relocation.name) {
					continue;
				}
				if (parameter.const_char_pointer) {
					throw std::runtime_error("Relocation of this parameter type is not yet supported");
				}
				if (!ownership.parameters.at(i)) {
					throw std::runtime_error("Cannot use a relocated identity");
				}
				ownership.parameters[i] = 0;
				relocation.local = false;
				relocation.resolved = i;
				relocation.class_index = parameter.class_index;
				relocation.is_i32 = !parameter.class_name.valid();
				return ValueType::temporary_reference;
			}

			throw std::runtime_error(
				std::string("Unknown identity '") + std::string(strings.lookup(relocation.name)) + "'"
			);
		}

		case ast::ExpressionKind::addition: {
			const ast::AdditionExpression& addition = program.additions.at(id.index);
			ValueType left = analyze_expression(addition.left, function, program, strings, active_locals, ownership);
			ValueType right = analyze_expression(addition.right, function, program, strings, active_locals, ownership);

			if (left != ValueType::i32 || right != ValueType::i32) {
				throw std::runtime_error("Addition requires i32 operands");
			}

			return ValueType::i32;
		}

		case ast::ExpressionKind::name: {
			ast::NameExpression& name = program.names.at(id.index);

			for (usize index : active_locals) {
				const ast::Variable& variable = program.variables.at(index);
				if (variable.name == name.name) {
					if (!ownership.locals.at(index)) {
						throw std::runtime_error("Cannot use a relocated identity");
					}
					if (!variable.is_i32) {
						throw std::runtime_error("Class values in expressions are not yet supported");
					}
					name.local = true;
					name.resolved = index;
					return ValueType::i32;
				}
			}

			for (usize i = 0; i < function.parameters.size(); ++i) {
				if (function.parameters[i].name == name.name) {
					if (!ownership.parameters.at(i)) {
						throw std::runtime_error("Cannot use a relocated identity");
					}
					if (function.parameters[i].class_name.valid()) {
						throw std::runtime_error("Class values in expressions are not yet supported");
					}
					name.resolved = i;
					return function.parameters[i].const_char_pointer ? ValueType::string : ValueType::i32;
				}
			}
			throw std::runtime_error(
				std::string("Unknown name '") + std::string(strings.lookup(name.name)) + "' at byte " +
				std::to_string(name.offset)
			);
		}

		case ast::ExpressionKind::call: {
			ast::CallExpression& call = program.calls.at(id.index);
			std::vector<ValueType> argument_types = std::vector<ValueType>();

			for (ast::ExpressionId argument : call.arguments) {
				argument_types.push_back(
					analyze_expression(argument, function, program, strings, active_locals, ownership)
				);
			}

			usize selected_function = std::numeric_limits<usize>::max();
			usize selected_class = std::numeric_limits<usize>::max();
			usize selected_constructor = std::numeric_limits<usize>::max();
			bool found_name = false;

			for (usize i = 0; i < program.functions.size(); ++i) {
				const ast::Function& candidate = program.functions[i];
				if (candidate.class_method || candidate.name != call.name) {
					continue;
				}
				found_name = true;
				if (arguments_match(candidate, call, argument_types, program)) {
					selected_function = i;
				}
			}

			for (usize i = 0; i < program.classes.size(); ++i) {
				if (program.classes[i].name != call.name) {
					continue;
				}
				found_name = true;
				for (usize index : program.classes[i].constructors) {
					const ast::Function& constructor = program.functions.at(index);
					if (!arguments_match(constructor, call, argument_types, program)) {
						continue;
					}
					if (selected_constructor != std::numeric_limits<usize>::max()) {
						throw std::runtime_error("Ambiguous constructor call");
					}
					selected_class = i;
					selected_constructor = index;
				}
			}

			usize invalid = std::numeric_limits<usize>::max();
			if (selected_function != invalid && selected_class != invalid) {
				throw std::runtime_error("Ambiguous function call and class construction");
			}
			if (selected_class != invalid) {
				call.constructs = true;
				call.class_index = selected_class;
				call.resolved = selected_constructor;
				return ValueType::class_value;
			}
			if (selected_function != invalid) {
				call.constructs = false;
				call.resolved = selected_function;
				return program.functions[selected_function].returns_i32 ? ValueType::i32 : ValueType::void_type;
			}
			if (found_name) {
				throw std::runtime_error("No matching function or constructor for the arguments");
			}
			throw std::runtime_error(
				std::string("Unknown function or class '") + std::string(strings.lookup(call.name)) + "' at byte " +
				std::to_string(call.offset)
			);
		}
		}
		throw std::logic_error("Unexpected AST expression");
	}

	void check_class_layout(usize index, const ast::Program& program, std::vector<u08>& state) {
		if (state[index] == 1) {
			throw std::runtime_error("Class fields cannot contain a class recursively by value");
		}
		if (state[index] == 2) {
			return;
		}

		state[index] = 1;
		for (const ast::Field& field : program.classes[index].fields) {
			if (field.class_name.valid()) {
				check_class_layout(field.class_index, program, state);
			}
		}
		state[index] = 2;
	}

	void resolve_class_fields(ast::Program& program, const StringInterner& strings) {
		for (ast::Class& object : program.classes) {
			for (ast::Field& field : object.fields) {
				if (!field.class_name.valid()) {
					continue;
				}

				bool found = false;
				for (usize i = 0; i < program.classes.size(); ++i) {
					if (program.classes[i].name == field.class_name) {
						field.class_index = i;
						found = true;
						break;
					}
				}
				if (!found) {
					throw std::runtime_error(
						std::string("Unknown field type '") + std::string(strings.lookup(field.class_name)) + "'"
					);
				}
			}
		}

		std::vector<u08> state = std::vector<u08>(program.classes.size(), 0);
		for (usize i = 0; i < program.classes.size(); ++i) {
			check_class_layout(i, program, state);
		}
	}

	void add_member_lifetimes(ast::Program& program) {
		program.member_constructions.clear();
		program.member_initializations.clear();
		program.member_destructions.clear();

		for (const ast::Class& object : program.classes) {
			ast::Function& destructor = program.functions.at(object.destructor);
			for (usize index : object.constructors) {
				ast::Function& constructor = program.functions.at(index);
				std::erase_if(constructor.statements, [](ast::StatementId id) {
					return id.kind == ast::StatementKind::construct_member ||
						   id.kind == ast::StatementKind::initialize_member;
				});
			}
			std::erase_if(destructor.statements, [](ast::StatementId id) {
				return id.kind == ast::StatementKind::destroy_member;
			});

			std::vector<ast::StatementId> initializers = std::vector<ast::StatementId>();
			for (usize i = 0; i < object.fields.size(); ++i) {
				const ast::Field& field = object.fields[i];
				if (!field.class_name.valid()) {
					usize index = program.member_initializations.size();
					program.member_initializations.push_back(ast::MemberInitialization{ i, field.default_value });
					initializers.push_back(ast::StatementId{ ast::StatementKind::initialize_member, index });
					continue;
				}
				const ast::Class& member = program.classes.at(field.class_index);
				if (member.constructor == std::numeric_limits<usize>::max()) {
					throw std::runtime_error("A class member requires a default constructor");
				}
				const ast::Function& member_constructor = program.functions.at(member.constructor);
				if (!member_constructor.parameters.empty()) {
					throw std::runtime_error("A class member requires a default constructor");
				}
				usize index = program.member_constructions.size();
				program.member_constructions.push_back(ast::MemberConstruction{ i });
				initializers.push_back(ast::StatementId{ ast::StatementKind::construct_member, index });
			}
			for (usize index : object.constructors) {
				ast::Function& constructor = program.functions.at(index);
				constructor.statements.insert(constructor.statements.begin(), initializers.begin(), initializers.end());
			}

			for (usize i = object.fields.size(); i > 0; --i) {
				if (object.fields[i - 1].class_name.valid()) {
					usize index = program.member_destructions.size();
					program.member_destructions.push_back(ast::MemberDestruction{ i - 1 });
					destructor.statements.push_back(ast::StatementId{ ast::StatementKind::destroy_member, index });
				}
			}
		}
	}

	void analyze_variable(
		ast::Variable& variable, const ast::Function& function, ast::Program& program, const StringInterner& strings,
		std::span<const usize> active_locals, OwnershipState& ownership
	) {
		for (const ast::Parameter& parameter : function.parameters) {
			if (parameter.name == variable.name) {
				throw std::runtime_error("A local variable duplicates a parameter");
			}
		}
		for (usize index : active_locals) {
			if (program.variables[index].name == variable.name) {
				throw std::runtime_error("Duplicate local variable");
			}
		}

		ValueType type = analyze_expression(variable.initializer, function, program, strings, active_locals, ownership);
		if (type == ValueType::i32) {
			variable.is_i32 = true;
			return;
		}

		if (!variable.explicit_i32 && type == ValueType::class_value &&
			variable.initializer.kind == ast::ExpressionKind::call) {
			const ast::CallExpression& construction = program.calls.at(variable.initializer.index);
			variable.class_index = construction.class_index;
			variable.is_i32 = false;
			return;
		}

		if (!variable.explicit_i32 && type == ValueType::temporary_reference &&
			variable.initializer.kind == ast::ExpressionKind::relocation) {
			const ast::RelocationExpression& source = program.relocations.at(variable.initializer.index);
			if (source.is_i32) {
				throw std::runtime_error("Implicit construction from an i32 temporary reference is not yet supported");
			}

			const ast::Class& object = program.classes.at(source.class_index);
			ast::CallExpression construction = ast::CallExpression{ object.name, variable.offset };
			construction.arguments.push_back(variable.initializer);
			std::array<ValueType, 1> types = { ValueType::temporary_reference };
			usize selected = std::numeric_limits<usize>::max();

			for (usize index : object.constructors) {
				const ast::Function& constructor = program.functions.at(index);
				if (!constructor.implicit || !arguments_match(constructor, construction, types, program)) {
					continue;
				}
				if (selected != std::numeric_limits<usize>::max()) {
					throw std::runtime_error("Ambiguous implicit construction");
				}
				selected = index;
			}

			if (selected == std::numeric_limits<usize>::max()) {
				throw std::runtime_error("No matching implicit constructor for the temporary reference");
			}

			construction.constructs = true;
			construction.class_index = source.class_index;
			construction.resolved = selected;
			usize index = program.calls.size();
			program.calls.push_back(std::move(construction));
			variable.initializer = ast::ExpressionId{ ast::ExpressionKind::call, index };
			variable.class_index = source.class_index;
			variable.is_i32 = false;
			return;
		}

		throw std::runtime_error("Only i32 and class local variables are supported");
	}

	void analyze(ast::Program& program, const StringInterner& strings) {
		for (usize i = 0; i < program.classes.size(); ++i) {
			for (usize j = 0; j < i; ++j) {
				if (program.classes[i].name == program.classes[j].name) {
					throw std::runtime_error(
						std::string("Duplicate class at byte ") + std::to_string(program.classes[i].offset)
					);
				}
			}
			for (usize j = 0; j < program.classes[i].fields.size(); ++j) {
				for (usize k = 0; k < j; ++k) {
					if (program.classes[i].fields[j].name == program.classes[i].fields[k].name) {
						throw std::runtime_error("Duplicate class field");
					}
				}
			}
		}

		resolve_class_fields(program, strings);
		add_member_lifetimes(program);

		for (usize i = 0; i < program.functions.size(); ++i) {
			ast::Function& function = program.functions[i];

			if (!function.external && function.returns_i32 != function.has_result) {
				throw std::runtime_error(
					std::string("Return does not match function type at byte ") + std::to_string(function.offset)
				);
			}

			for (usize j = 0; j < i; ++j) {
				if (!function.class_method && !program.functions[j].class_method &&
					program.functions[j].name == function.name) {
					throw std::runtime_error(
						std::string("Duplicate function at byte ") + std::to_string(function.offset)
					);
				}
			}

			for (usize j = 0; j < function.parameters.size(); ++j) {
				ast::Parameter& parameter = function.parameters[j];
				if (parameter.temporary_reference && parameter.const_char_pointer) {
					throw std::runtime_error("Temporary references to this type are not yet supported");
				}

				if (parameter.class_name.valid()) {
					if (function.external) {
						throw std::runtime_error("External class parameter ABI is not yet specified");
					}
					bool found = false;

					for (usize k = 0; k < program.classes.size(); ++k) {
						if (program.classes[k].name == parameter.class_name) {
							parameter.class_index = k;
							found = true;
							break;
						}
					}

					if (!found) {
						throw std::runtime_error(
							std::string("Unknown class '") + std::string(strings.lookup(parameter.class_name)) + "'"
						);
					}
				}

				for (usize k = 0; k < j; ++k) {
					if (function.parameters[j].name == function.parameters[k].name) {
						throw std::runtime_error(
							std::string("Duplicate parameter at byte ") + std::to_string(function.parameters[j].offset)
						);
					}
				}
			}
		}

		for (ast::Function& function : program.functions) {
			if (function.external) {
				continue;
			}
			std::vector<usize> active_locals = std::vector<usize>();
			OwnershipState ownership = OwnershipState{ std::vector<u08>(program.variables.size(), 0),
													   std::vector<u08>(function.parameters.size(), 1) };

			for (ast::StatementId statement : function.statements) {
				if (statement.kind == ast::StatementKind::initialize_member ||
					statement.kind == ast::StatementKind::construct_member ||
					statement.kind == ast::StatementKind::destroy_member) {
					continue;
				}

				if (statement.kind == ast::StatementKind::expression) {
					ValueType value = analyze_expression(
						program.expression_statements.at(statement.index), function, program, strings, active_locals,
						ownership
					);
					if (value == ValueType::class_value || value == ValueType::temporary_reference) {
						throw std::runtime_error(
							"Destruction boundaries for discarded temporaries are not yet specified"
						);
					}
					continue;
				}

				if (statement.kind == ast::StatementKind::abandon) {
					ast::ExpressionId value = program.abandonments.at(statement.index);
					ValueType type = analyze_expression(value, function, program, strings, active_locals, ownership);
					bool temporary_value =
						type == ValueType::class_value || (type == ValueType::i32 && is_temporary_value(value));
					if (type != ValueType::temporary_reference && !temporary_value) {
						throw std::runtime_error("abandon requires a temporary");
					}
					continue;
				}

				if (statement.kind == ast::StatementKind::assignment) {
					const ast::Assignment& assignment = program.assignments.at(statement.index);
					if (assignment.target.kind != ast::ExpressionKind::member &&
						assignment.target.kind != ast::ExpressionKind::name) {
						throw std::runtime_error("Expected a mutable place on the left of assignment");
					}
					if (analyze_expression(assignment.target, function, program, strings, active_locals, ownership) !=
							ValueType::i32 ||
						analyze_expression(assignment.value, function, program, strings, active_locals, ownership) !=
							ValueType::i32) {
						throw std::runtime_error("Expected i32 assignment operands");
					}
					continue;
				}

				ast::Variable& variable = program.variables.at(statement.index);
				analyze_variable(variable, function, program, strings, active_locals, ownership);
				active_locals.push_back(statement.index);
				ownership.locals[statement.index] = 1;
			}

			if (function.has_result &&
				analyze_expression(function.result, function, program, strings, active_locals, ownership) !=
					ValueType::i32) {
				throw std::runtime_error("Expected an i32 return value");
			}

			usize destruction_count = 0;
			for (usize i = 0; i < function.parameters.size(); ++i) {
				ast::Parameter& parameter = function.parameters[i];
				parameter.destroy_at_exit = ownership.parameters[i] != 0;
				if (parameter.class_name.valid() && parameter.destroy_at_exit) {
					++destruction_count;
				}
			}
			for (usize index : active_locals) {
				ast::Variable& variable = program.variables[index];
				variable.destroy_at_exit = ownership.locals[index] != 0;
				if (!variable.is_i32 && variable.destroy_at_exit) {
					++destruction_count;
				}
			}
			if (destruction_count > 1) {
				throw std::runtime_error("Destruction order for multiple objects is not specified yet");
			}
		}
	}
} // namespace semantic

namespace backend {
	using Context = std::unique_ptr<LLVMOpaqueContext, decltype(&LLVMContextDispose)>;
	using Module = std::unique_ptr<LLVMOpaqueModule, decltype(&LLVMDisposeModule)>;
	using Builder = std::unique_ptr<LLVMOpaqueBuilder, decltype(&LLVMDisposeBuilder)>;
	using TargetMachine = std::unique_ptr<LLVMOpaqueTargetMachine, decltype(&LLVMDisposeTargetMachine)>;
	using TargetData = std::unique_ptr<LLVMOpaqueTargetData, decltype(&LLVMDisposeTargetData)>;
	using Message = std::unique_ptr<char, decltype(&LLVMDisposeMessage)>;

	class Emitter {
	  public:
		Emitter(const ast::Program& program, const StringInterner& strings)
			: program(program),
			  strings(strings),
			  context(LLVMContextCreate(), LLVMContextDispose),
			  module(LLVMModuleCreateWithNameInContext("cinnabar", context.get()), LLVMDisposeModule),
			  builder(LLVMCreateBuilderInContext(context.get()), LLVMDisposeBuilder) {}

		void emit(std::string_view output_path) {
			if (LLVMInitializeNativeTarget() || LLVMInitializeNativeAsmPrinter()) {
				throw std::runtime_error("Failed to initialize the native LLVM target");
			}
			Message triple = Message(LLVMGetDefaultTargetTriple(), LLVMDisposeMessage);
			LLVMSetTarget(module.get(), triple.get());
			LLVMTargetRef target = nullptr;
			char* error = nullptr;

			if (LLVMGetTargetFromTriple(triple.get(), &target, &error)) {
				Message message = Message(error, LLVMDisposeMessage);
				throw std::runtime_error(std::string("LLVM target: ") + message.get());
			}
			TargetMachine machine = TargetMachine(
				LLVMCreateTargetMachine(
					target, triple.get(), "generic", "", LLVMCodeGenLevelDefault, LLVMRelocDefault, LLVMCodeModelDefault
				),
				LLVMDisposeTargetMachine
			);

			if (!machine) {
				throw std::runtime_error("Failed to create an LLVM target machine");
			}
			TargetData layout = TargetData(LLVMCreateTargetDataLayout(machine.get()), LLVMDisposeTargetData);
			LLVMSetModuleDataLayout(module.get(), layout.get());
			declare_classes();
			declare_functions();
			declare_destructors();

			for (usize i = 0; i < program.functions.size(); ++i) {
				if (!program.functions[i].external) {
					emit_function(i);
				}
			}

			if (LLVMVerifyModule(module.get(), LLVMReturnStatusAction, &error)) {
				Message message = Message(error, LLVMDisposeMessage);
				throw std::runtime_error(std::string("LLVM verification: ") + message.get());
			}
			LLVMDisposeMessage(error);
			std::string filename = std::string(output_path);
			error = nullptr;

			if (LLVMTargetMachineEmitToFile(machine.get(), module.get(), filename.data(), LLVMObjectFile, &error)) {
				Message message = Message(error, LLVMDisposeMessage);
				throw std::runtime_error(std::string("LLVM object emission: ") + message.get());
			}
		}

	  private:
		const ast::Program& program;
		const StringInterner& strings;
		Context context;
		Module module;
		Builder builder;
		std::vector<LLVMValueRef> functions = std::vector<LLVMValueRef>();
		std::vector<LLVMTypeRef> function_types = std::vector<LLVMTypeRef>();
		std::vector<LLVMTypeRef> class_types = std::vector<LLVMTypeRef>();
		std::vector<LLVMValueRef> destructors = std::vector<LLVMValueRef>();
		std::vector<LLVMTypeRef> destructor_types = std::vector<LLVMTypeRef>();
		std::vector<LLVMValueRef> local_storage = std::vector<LLVMValueRef>();
		std::vector<LLVMValueRef> parameter_storage = std::vector<LLVMValueRef>();
		std::vector<LLVMValueRef> parameter_objects = std::vector<LLVMValueRef>();
		usize current_class = 0;
		usize parameter_offset = 0;

		void declare_classes() {
			for (const ast::Class& object : program.classes) {
				std::string name = std::string(strings.lookup(object.name));
				LLVMTypeRef type = LLVMStructCreateNamed(context.get(), name.c_str());
				class_types.push_back(type);
			}

			for (usize i = 0; i < program.classes.size(); ++i) {
				std::vector<LLVMTypeRef> fields = std::vector<LLVMTypeRef>();
				for (const ast::Field& field : program.classes[i].fields) {
					fields.push_back(
						field.class_name.valid() ? class_types.at(field.class_index)
												 : LLVMInt32TypeInContext(context.get())
					);
				}
				LLVMStructSetBody(class_types[i], fields.data(), static_cast<unsigned>(fields.size()), false);
			}
		}

		void declare_destructors() {
			for (const ast::Class& object : program.classes) {
				destructors.push_back(functions.at(object.destructor));
				destructor_types.push_back(function_types.at(object.destructor));
			}
		}

		void declare_functions() {
			LLVMTypeRef i32_type = LLVMInt32TypeInContext(context.get());

			for (usize i = 0; i < program.functions.size(); ++i) {
				const ast::Function& function = program.functions[i];
				std::vector<LLVMTypeRef> parameters = std::vector<LLVMTypeRef>();

				if (function.class_method) {
					parameters.push_back(LLVMPointerType(class_types.at(function.class_index), 0));
				}

				for (const ast::Parameter& parameter : function.parameters) {
					if (parameter.class_name.valid()) {
						LLVMTypeRef type = class_types.at(parameter.class_index);
						parameters.push_back(LLVMPointerType(type, 0));
					}
					else if (parameter.const_char_pointer) {
						parameters.push_back(LLVMPointerType(LLVMInt8TypeInContext(context.get()), 0));
					}
					else if (parameter.temporary_reference) {
						parameters.push_back(LLVMPointerType(i32_type, 0));
					}
					else {
						parameters.push_back(i32_type);
					}
				}
				LLVMTypeRef result_type = function.returns_i32 ? i32_type : LLVMVoidTypeInContext(context.get());
				LLVMTypeRef type =
					LLVMFunctionType(result_type, parameters.data(), static_cast<unsigned>(parameters.size()), false);
				std::string name = std::string(strings.lookup(function.name));
				if (function.class_method) {
					bool is_destructor = program.classes.at(function.class_index).destructor == i;
					name = (is_destructor ? "__cinnabar_destructor." : "__cinnabar_constructor.") + name;
				}

				LLVMValueRef value = LLVMAddFunction(module.get(), name.c_str(), type);
				if (function.class_method) {
					LLVMSetLinkage(value, LLVMInternalLinkage);
				}
				functions.push_back(value);
				function_types.push_back(type);
			}
		}

		void emit_function(usize index) {
			LLVMValueRef function = functions[index];
			const ast::Function& definition = program.functions[index];
			current_class = definition.class_index;
			parameter_offset = definition.class_method ? 1 : 0;
			LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(context.get(), function, "entry");
			LLVMPositionBuilderAtEnd(builder.get(), entry);
			parameter_objects = std::vector<LLVMValueRef>(definition.parameters.size(), nullptr);
			local_storage = std::vector<LLVMValueRef>(program.variables.size(), nullptr);
			parameter_storage = std::vector<LLVMValueRef>(definition.parameters.size(), nullptr);

			for (usize i = 0; i < definition.parameters.size(); ++i) {
				const ast::Parameter& parameter = definition.parameters[i];
				LLVMValueRef incoming = LLVMGetParam(function, static_cast<unsigned>(i + parameter_offset));

				if (parameter.class_name.valid()) {
					parameter_objects[i] = incoming;
				}
				else if (!parameter.const_char_pointer) {
					if (parameter.temporary_reference) {
						parameter_storage[i] = incoming;
					}
					else {
						parameter_storage[i] =
							LLVMBuildAlloca(builder.get(), LLVMInt32TypeInContext(context.get()), "parameter");
						LLVMBuildStore(builder.get(), incoming, parameter_storage[i]);
					}
				}
			}
			std::vector<usize> local_classes = std::vector<usize>();
			std::vector<usize> local_ids = std::vector<usize>();
			std::vector<LLVMValueRef> local_objects = std::vector<LLVMValueRef>();
			for (ast::StatementId statement : definition.statements) {
				if (statement.kind == ast::StatementKind::initialize_member) {
					const ast::MemberInitialization& initialization =
						program.member_initializations.at(statement.index);
					LLVMValueRef address = emit_field_address(function, initialization.field_index);
					LLVMValueRef value = emit_expression(initialization.value, function);
					LLVMBuildStore(builder.get(), value, address);
					continue;
				}
				if (statement.kind == ast::StatementKind::construct_member) {
					usize field_index = program.member_constructions.at(statement.index).field_index;
					emit_member_lifetime(function, field_index, true);
					continue;
				}
				if (statement.kind == ast::StatementKind::destroy_member) {
					usize field_index = program.member_destructions.at(statement.index).field_index;
					emit_member_lifetime(function, field_index, false);
					continue;
				}
				if (statement.kind == ast::StatementKind::expression) {
					emit_expression(program.expression_statements.at(statement.index), function);
					continue;
				}
				if (statement.kind == ast::StatementKind::abandon) {
					emit_expression(program.abandonments.at(statement.index), function);
					continue;
				}
				if (statement.kind == ast::StatementKind::assignment) {
					const ast::Assignment& assignment = program.assignments.at(statement.index);
					LLVMValueRef address = emit_place_address(assignment.target, function);
					LLVMValueRef value = emit_expression(assignment.value, function);
					LLVMBuildStore(builder.get(), value, address);
					continue;
				}

				const ast::Variable& variable = program.variables.at(statement.index);
				if (variable.is_i32) {
					LLVMValueRef storage =
						LLVMBuildAlloca(builder.get(), LLVMInt32TypeInContext(context.get()), "local");
					LLVMValueRef value = emit_expression(variable.initializer, function);
					LLVMBuildStore(builder.get(), value, storage);
					local_storage[statement.index] = storage;
					continue;
				}

				const ast::CallExpression& initializer = program.calls.at(variable.initializer.index);
				LLVMValueRef object = emit_construction(initializer, function);
				local_classes.push_back(variable.class_index);
				local_ids.push_back(statement.index);
				local_objects.push_back(object);
				local_storage[statement.index] = object;
			}

			LLVMValueRef result = nullptr;

			if (definition.has_result) {
				result = emit_expression(definition.result, function);
			}

			for (usize i = local_objects.size(); i > 0; --i) {
				if (!program.variables.at(local_ids[i - 1]).destroy_at_exit) {
					continue;
				}
				usize class_index = local_classes[i - 1];
				LLVMValueRef object = local_objects[i - 1];
				LLVMBuildCall2(
					builder.get(), destructor_types.at(class_index), destructors.at(class_index), &object, 1, ""
				);
			}

			for (usize i = definition.parameters.size(); i > 0; --i) {
				const ast::Parameter& parameter = definition.parameters[i - 1];

				if (parameter.class_name.valid() && parameter.destroy_at_exit) {
					LLVMValueRef object = parameter_objects[i - 1];
					LLVMBuildCall2(
						builder.get(), destructor_types.at(parameter.class_index),
						destructors.at(parameter.class_index), &object, 1, ""
					);
				}
			}

			if (definition.returns_i32) {
				LLVMBuildRet(builder.get(), result);
			}
			else {
				LLVMBuildRetVoid(builder.get());
			}
		}

		LLVMValueRef emit_expression(ast::ExpressionId id, LLVMValueRef function) {
			switch (id.kind) {
			case ast::ExpressionKind::relocation: {
				const ast::RelocationExpression& relocation = program.relocations.at(id.index);
				if (relocation.local) {
					return local_storage.at(relocation.resolved);
				}
				return relocation.is_i32 ? parameter_storage.at(relocation.resolved)
										 : parameter_objects.at(relocation.resolved);
			}
			case ast::ExpressionKind::member: {
				LLVMValueRef address = emit_member_address(id, function);
				return LLVMBuildLoad2(builder.get(), LLVMInt32TypeInContext(context.get()), address, "field");
			}
			case ast::ExpressionKind::string: {
				const ast::StringExpression& literal = program.strings.at(id.index);
				std::string_view value = strings.lookup(literal.value);

				if (value.size() >= std::numeric_limits<unsigned>::max()) {
					throw std::runtime_error("String literal is too large");
				}

				LLVMValueRef data =
					LLVMConstStringInContext(context.get(), value.data(), static_cast<unsigned>(value.size()), false);
				LLVMTypeRef array_type = LLVMTypeOf(data);
				LLVMValueRef global = LLVMAddGlobal(module.get(), array_type, ".string");
				LLVMSetLinkage(global, LLVMPrivateLinkage);
				LLVMSetGlobalConstant(global, true);
				LLVMSetInitializer(global, data);

				LLVMValueRef zero = LLVMConstInt(LLVMInt32TypeInContext(context.get()), 0, false);
				LLVMValueRef indices[] = { zero, zero };
				return LLVMConstInBoundsGEP2(array_type, global, indices, 2);
			}

			case ast::ExpressionKind::integer: {
				const ast::IntegerExpression& integer = program.integers.at(id.index);

				return LLVMConstInt(
					LLVMInt32TypeInContext(context.get()), static_cast<unsigned long long>(integer.value), true
				);
			}
			case ast::ExpressionKind::name: {
				const ast::NameExpression& name = program.names.at(id.index);
				if (name.local) {
					return LLVMBuildLoad2(
						builder.get(), LLVMInt32TypeInContext(context.get()), local_storage.at(name.resolved), "local"
					);
				}
				if (parameter_storage.at(name.resolved)) {
					return LLVMBuildLoad2(
						builder.get(), LLVMInt32TypeInContext(context.get()), parameter_storage.at(name.resolved),
						"parameter"
					);
				}
				return LLVMGetParam(function, static_cast<unsigned>(name.resolved + parameter_offset));
			}
			case ast::ExpressionKind::addition: {
				const ast::AdditionExpression& addition = program.additions.at(id.index);
				LLVMValueRef left = emit_expression(addition.left, function);
				LLVMValueRef right = emit_expression(addition.right, function);

				return LLVMBuildAdd(builder.get(), left, right, "sum");
			}
			case ast::ExpressionKind::call: {
				const ast::CallExpression& call = program.calls.at(id.index);
				if (call.constructs) {
					return emit_construction(call, function);
				}
				std::vector<LLVMValueRef> arguments = std::vector<LLVMValueRef>();

				for (usize i = 0; i < call.arguments.size(); ++i) {
					arguments.push_back(
						emit_argument(call.arguments[i], program.functions.at(call.resolved).parameters[i], function)
					);
				}

				const char* result_name = program.functions.at(call.resolved).returns_i32 ? "call" : "";
				return LLVMBuildCall2(
					builder.get(), function_types[call.resolved], functions[call.resolved], arguments.data(),
					static_cast<unsigned>(arguments.size()), result_name
				);
			}
			}
			throw std::logic_error("Unexpected AST expression");
		}

		LLVMValueRef emit_construction(const ast::CallExpression& construction, LLVMValueRef function) {
			usize constructor = construction.resolved;
			LLVMValueRef object = LLVMBuildAlloca(builder.get(), class_types.at(construction.class_index), "object");
			std::vector<LLVMValueRef> arguments = std::vector<LLVMValueRef>();
			arguments.push_back(object);

			for (usize i = 0; i < construction.arguments.size(); ++i) {
				arguments.push_back(
					emit_argument(construction.arguments[i], program.functions.at(constructor).parameters[i], function)
				);
			}

			LLVMBuildCall2(
				builder.get(), function_types.at(constructor), functions.at(constructor), arguments.data(),
				static_cast<unsigned>(arguments.size()), ""
			);
			return object;
		}

		LLVMValueRef emit_argument(ast::ExpressionId id, const ast::Parameter& parameter, LLVMValueRef function) {
			LLVMValueRef value = emit_expression(id, function);
			if (!parameter.temporary_reference || parameter.class_name.valid() ||
				id.kind == ast::ExpressionKind::relocation) {
				return value;
			}

			LLVMValueRef storage = LLVMBuildAlloca(builder.get(), LLVMInt32TypeInContext(context.get()), "temporary");
			LLVMBuildStore(builder.get(), value, storage);
			return storage;
		}

		LLVMValueRef emit_place_address(ast::ExpressionId id, LLVMValueRef function) {
			if (id.kind == ast::ExpressionKind::name) {
				const ast::NameExpression& name = program.names.at(id.index);
				return name.local ? local_storage.at(name.resolved) : parameter_storage.at(name.resolved);
			}
			return emit_member_address(id, function);
		}

		LLVMValueRef emit_member_address(ast::ExpressionId id, LLVMValueRef function) {
			const ast::MemberExpression& member = program.members.at(id.index);
			LLVMValueRef object = nullptr;
			if (!member.base.valid()) {
				object = LLVMGetParam(function, 0);
			}
			else if (member.local) {
				object = local_storage.at(member.base_index);
			}
			else {
				object = parameter_objects.at(member.base_index);
			}

			return LLVMBuildStructGEP2(
				builder.get(), class_types.at(member.class_index), object, static_cast<unsigned>(member.field_index),
				"member"
			);
		}

		LLVMValueRef emit_field_address(LLVMValueRef function, usize field_index) {
			LLVMValueRef object = LLVMGetParam(function, 0);
			return LLVMBuildStructGEP2(
				builder.get(), class_types.at(current_class), object, static_cast<unsigned>(field_index), "member"
			);
		}

		void emit_member_lifetime(LLVMValueRef function, usize field_index, bool construction) {
			const ast::Field& field = program.classes.at(current_class).fields.at(field_index);
			LLVMValueRef member = emit_field_address(function, field_index);
			const ast::Class& member_type = program.classes.at(field.class_index);
			usize method = construction ? member_type.constructor : member_type.destructor;
			LLVMBuildCall2(builder.get(), function_types.at(method), functions.at(method), &member, 1, "");
		}
	};
} // namespace backend

namespace driver {
	std::string read_source(std::string_view path) {
		std::ifstream input = std::ifstream(std::filesystem::path(path), std::ios::binary);
		if (!input) {
			throw std::runtime_error(std::string("Could not open source file: ") + std::string(path));
		}

		std::string source = std::string();
		std::array<char, 4096> buffer = {};
		while (input) {
			input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			source.append(buffer.data(), static_cast<usize>(input.gcount()));
		}

		if (!input.eof()) {
			throw std::runtime_error(std::string("Could not read source file: ") + std::string(path));
		}
		return source;
	}

	int compile(std::string_view source, std::string_view output) {
		frontend::TokenBuffer tokens = frontend::lex_source(source);
		if (!frontend::print_tokens(tokens, source)) {
			return 1;
		}

		syntax::Parser parser = syntax::Parser(tokens);
		syntax::Tree tree = parser.parse();
		ast::Builder builder = ast::Builder(tree, tokens);
		ast::Program program = builder.build();
		semantic::analyze(program, tokens.strings);

		backend::Emitter emitter = backend::Emitter(program, tokens.strings);
		emitter.emit(output);
		return 0;
	}
} // namespace driver

int main(int argc, char* argv[]) {
	std::string source_file = std::string();
	std::string output_file = std::string(".local/bootstrap.obj");
	CLI::App app = CLI::App("Cinnabar bootstrap compiler");
	app.add_option("source", source_file, "Cinnabar source file")->check(CLI::ExistingFile);
	app.add_option("-o,--output", output_file, "Output object file");
	CLI11_PARSE(app, argc, argv);

	std::string_view example = R"(

extern fn puts(const char* text) -> i32;

class Foo {
	Foo(this) {
		puts("hello from foo");
	}

	~Foo(this) {
		puts("goodbye from foo");
	}

};

fn answer(Foo foo) {
}

fn main() -> i32 {
	var foo := Foo();
	puts("Hello from Cinnabar!");
	return 0;
}

)";
	try {
		std::string source = source_file.empty() ? std::string(example) : driver::read_source(source_file);
		if (output_file == ".local/bootstrap.obj") {
			std::filesystem::create_directories(".local");
		}
		return driver::compile(source, output_file);
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
