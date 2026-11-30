#include "llvm.hpp"

#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace backend {
	void emit_ir(const std::filesystem::path& path, std::span<const frontend::FunctionDefinition> functions, const frontend::Types& types, const LexedSources& sources, const Config::BuildConfiguration& configuration) {
		auto context = llvm::LLVMContext();
		auto module = llvm::Module("cinnabar", context);
		auto builder = llvm::IRBuilder<>(context);
		auto debug = std::unique_ptr<llvm::DIBuilder>();
		auto* debug_type = static_cast<llvm::DISubroutineType*>(nullptr);

		if (configuration.debug_info && !functions.empty()) {
			module.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
#ifdef _WIN32
			module.addModuleFlag(llvm::Module::Warning, "CodeView", 1);
#endif
			debug = std::make_unique<llvm::DIBuilder>(module);

			const auto source_path = std::filesystem::path(sources.paths.at(functions.front().declaration.position.source.value()));
			auto* file = debug->createFile(source_path.filename().string(), source_path.parent_path().string());
			debug->createCompileUnit(llvm::dwarf::DW_LANG_C, file, "Cinnabar", true, "", 0);

			auto* i32_type = debug->createBasicType("i32", 32, llvm::dwarf::DW_ATE_signed);
			auto parameters = std::array<llvm::Metadata*, 1>();
			parameters[0] = i32_type;
			debug_type = debug->createSubroutineType(debug->getOrCreateTypeArray(parameters));
		}

		for (const auto& definition : functions) {
			const auto& function = definition.declaration;
			if (types.get(function.return_type).name != "i32") { throw std::runtime_error("Only i32 return types are supported"); }

			auto* type = llvm::FunctionType::get(builder.getInt32Ty(), false);
			auto* output = llvm::Function::Create(type, llvm::Function::ExternalLinkage, function.name, module);
			auto* entry = llvm::BasicBlock::Create(context, "entry", output);
			builder.SetInsertPoint(entry);

			if (debug) {
				const auto id = function.position.source;
				const auto source = std::ranges::find_if(sources.sources, [&](const LexedSource& file) { return file.id.value() == id.value(); });
				if (source == sources.sources.end()) { throw std::logic_error("Function source was not lexed"); }

				const auto source_path = std::filesystem::path(sources.paths.at(id.value()));
				auto* file = debug->createFile(source_path.filename().string(), source_path.parent_path().string());
				const auto function_line = static_cast<unsigned>(std::ranges::lower_bound(source->tokens.newlines, function.position.offset) - source->tokens.newlines.begin()) + 1;
				const auto statement_newline = std::ranges::lower_bound(source->tokens.newlines, definition.body.position.offset);
				const auto statement_line = static_cast<unsigned>(statement_newline - source->tokens.newlines.begin()) + 1;
				const auto line_start = statement_newline == source->tokens.newlines.begin() ? 0 : *(statement_newline - 1) + 1;
				const auto statement_column = static_cast<unsigned>(definition.body.position.offset - line_start) + 1;
				auto* scope = debug->createFunction(file, function.name, function.name, file, function_line, debug_type, function_line, llvm::DINode::FlagPrototyped, llvm::DISubprogram::SPFlagDefinition);

				output->setSubprogram(scope);
				builder.SetCurrentDebugLocation(llvm::DILocation::get(context, statement_line, statement_column, scope));
			}

			builder.CreateRet(llvm::ConstantInt::getSigned(builder.getInt32Ty(), definition.body.value));
			builder.SetCurrentDebugLocation(llvm::DebugLoc());
		}

		if (debug) { debug->finalize(); }

		if (llvm::verifyModule(module, &llvm::errs())) { throw std::runtime_error("Generated invalid LLVM IR"); }

		auto error = std::error_code();
		auto output = llvm::raw_fd_ostream(path.string(), error);
		if (error) { throw std::runtime_error(std::format("Could not write '{}': {}", path.string(), error.message())); }

		module.print(output, nullptr);
		output.close();
		if (output.has_error()) { throw std::runtime_error(std::format("Could not write '{}'", path.string())); }
	}

	void link_executable(const std::filesystem::path& ir, const std::filesystem::path& executable, const Config::BuildConfiguration& configuration) {
		const auto clang = std::string_view(CATALYST_CLANG_EXECUTABLE);

		const auto input = ir.string();
		const auto output = executable.string();
		auto optimization = std::string_view();
		switch (configuration.optimization) {
		case Config::BuildConfiguration::Optimization::O1: optimization = "-O1"; break;
		case Config::BuildConfiguration::Optimization::O2: optimization = "-O2"; break;
		case Config::BuildConfiguration::Optimization::O3: optimization = "-O3"; break;
		}

		auto arguments = std::vector<llvm::StringRef>();
		arguments.push_back(clang);
		arguments.push_back("-x");
		arguments.push_back("ir");
		arguments.push_back("-Wno-override-module");
		arguments.push_back(input);
		arguments.push_back(optimization);
		arguments.push_back("-o");
		arguments.push_back(output);

		if (configuration.debug_info) { arguments.push_back("-g"); }

		auto message = std::string();
		const auto status = llvm::sys::ExecuteAndWait(clang, arguments, std::nullopt, {}, 0, 0, &message);
		if (status != 0) { throw std::runtime_error(std::format("Clang failed with status {}: {}", status, message)); }
	}
}
