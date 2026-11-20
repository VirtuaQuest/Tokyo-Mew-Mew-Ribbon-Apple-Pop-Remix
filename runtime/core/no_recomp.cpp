// Linked when there is no recompiled code (a build before Setup has run): everything runs in the interpreter.
#include "exec.h"

extern "C" const psx::RecompModule* const g_recompModules[] = { nullptr };
extern "C" const unsigned g_recompModuleCount = 0;
