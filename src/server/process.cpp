#include "process.hpp"

#include <format>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#endif

void launch_in_terminal(const std::filesystem::path& executable) {
#ifdef _WIN32
	const auto path = executable.wstring();
	auto command = std::wstring(L"\"") + path + L"\"";
	auto startup = STARTUPINFOW();
	startup.cb = sizeof(startup);
	auto process = PROCESS_INFORMATION();

	if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &startup, &process)) {
		const auto error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
		throw std::runtime_error(std::format("Could not start '{}': {}", executable.string(), error.message()));
	}

	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
#else
	throw std::runtime_error("Opening a new terminal is not implemented on this platform");
#endif
}
