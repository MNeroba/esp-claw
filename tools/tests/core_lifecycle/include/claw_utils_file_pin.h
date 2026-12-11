#pragma once

/* Transient attachment-pin release used by the core request ownership code.
 * The host implementation only records released paths; the real pin contract
 * is covered by tools/tests/attachment_pins. */
int claw_utils_file_pin_release(const char *path);
