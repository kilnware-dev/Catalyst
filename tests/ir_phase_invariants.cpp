#include "intermediate/ir/body_verifier.hpp"

#include <iostream>
#include <string_view>

namespace {

    bool has_issue(const intermediate::ir::FunctionBodyVerificationReport& report, std::string_view expected) {
        for (const auto& issue : report.issues) {
            if (issue.message.find(expected) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

} // namespace

int main() {
    using namespace intermediate::ir;

    Program program;
    FunctionBody body;
    body.stage = FunctionBody::Stage::cleanup_elaborated;
    body.cleanup_obligations.push_back(CleanupObligation{
        .id = CleanupObligation::ID{1},
        .scope = CleanupScope::ID{1},
        .action = CleanupObligation::ExpireTemporaryReference{Value::ID{1}},
    });

    const FunctionBodyVerificationReport report = verify_function_body_structure(program, body);
    if (!has_issue(report, "still contains pending cleanup obligations")) {
        std::cerr << "cleanup-elaborated IR must not retain pending cleanup obligations\n";
        return 1;
    }
    return 0;
}
