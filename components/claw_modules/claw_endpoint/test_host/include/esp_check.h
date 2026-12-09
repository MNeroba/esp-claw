#pragma once

/* Preserve the production argument/error checks; only device logging is omitted. */
#define ESP_RETURN_ON_FALSE(condition, error, tag, ...) \
    do { \
        (void)(tag); \
        if (!(condition)) return (error); \
    } while (0)
