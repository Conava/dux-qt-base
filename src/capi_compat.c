#include <dux-qt-runtime/dux_qt_runtime.h>

int dqb_main(int argc, char** argv) { return dqr_main(argc, argv); }

const char* dqb_version(void) { return dqr_version(); }

const char* dqb_git_revision(void) { return dqr_git_revision(); }
