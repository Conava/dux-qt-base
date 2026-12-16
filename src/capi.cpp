#include <dux-qt-runtime/dux_qt_runtime.h>

#include "build.hpp"
#include "launch/main.hpp"

extern "C" {

int dqr_main(int argc, char** argv) { return qs::launch::main(argc, argv); }

const char* dqr_version(void) { return QS_VERSION; }

const char* dqr_git_revision(void) { return GIT_REVISION; }
}
