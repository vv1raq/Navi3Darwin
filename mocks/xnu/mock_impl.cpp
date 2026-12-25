#include "IOKit/OSBoolean.h"
#include "mach/mach_types.h"
static OSBoolean sTrue(true);
static OSBoolean sFalse(false);
OSBoolean* const kOSBooleanTrue = &sTrue;
OSBoolean* const kOSBooleanFalse = &sFalse;
task_t kernel_task = nullptr;
