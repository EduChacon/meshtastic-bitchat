#pragma once
// The firmware's restart and deep-sleep notices (src/sleep.h), without its board headers.
#include "Observer.h"

extern Observable<void *> notifyDeepSleep;
extern Observable<void *> notifyReboot;
