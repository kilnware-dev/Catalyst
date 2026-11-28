#pragma once

#include "manager.hpp"
#include "core/diagnostic.hpp"

#include <thread>
#include <filesystem>
#include <vector>
#include <stop_token>

class CompilationJob {
  public:
	explicit CompilationJob(const Config::Target& target);

	inline void wait() {
		if (thread.joinable()) { thread.join(); }
	}
	inline void cancel() { thread.request_stop(); }

  private:
	void compile(std::stop_token stop);
	Config::Target target;
	std::jthread thread;
};
