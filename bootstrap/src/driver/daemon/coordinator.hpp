#pragma once
#include "driver/compilation_session.hpp"
#include "driver/daemon/protocol.hpp"

namespace driver::daemon {
// Serialized revision coordinator, independent of the platform transport.
class Coordinator {
public:
    Coordinator(ArtifactEmitter emitter, std::filesystem::path artifact_directory, std::filesystem::path installed_provider={},
                core::DiagnosticOptions options={core::DiagnosticFormat::json});
    ~Coordinator();
    bool shutdown() const;
    void tick(std::string_view target = {});
    Message handle(const Message& request);
    std::unique_ptr<CompilationSession> editor_session(std::string_view target) const;
private:
    class Impl;
    std::unique_ptr<Impl> impl;
};
}
