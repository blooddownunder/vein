#pragma once
#include <CoreGraphics/CoreGraphics.h>
#include "wire.h"
void mac_input_start(void);
void mac_input_display(CGDirectDisplayID d);
void mac_input(const WireEvent *e);
void mac_input_release(void);
