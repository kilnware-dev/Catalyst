#pragma once
#include "driver/compilation_session.hpp"

namespace driver::daemon {
// The only public process entry point: Catalyst [cinnabar.yaml].
int dispatch(int argc, char** argv, ArtifactEmitter emitter);
}
