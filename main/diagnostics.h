#pragma once
#include <stdbool.h>

/* Call once after the button, display and I2C drivers, before any game tasks. */
void diagnostics_boot(bool allow_key);
