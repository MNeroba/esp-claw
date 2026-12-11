#pragma once

/* Only the string helper used by the extracted request/response ownership
 * code is required. The implementation counts and tracks every allocation so
 * the teardown test can prove exactly-once frees. */
char *claw_utils_string_dup(const char *text);
