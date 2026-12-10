#pragma once

/* Minimal cJSON surface for the host syntax check of claw_core_messages.c.
 * The response-dispatch functions only pass cJSON pointers through; the
 * attachment-pin release helper parses and walks the request description. */
typedef struct cJSON {
    struct cJSON *next;
    struct cJSON *child;
} cJSON;

cJSON *cJSON_Parse(const char *value);
void cJSON_Delete(cJSON *item);
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *object, const char *name);
char *cJSON_GetStringValue(const cJSON *item);

#define cJSON_ArrayForEach(element, array)                                    \
    for (element = (array != NULL) ? (array)->child : NULL;                   \
         element != NULL;                                                      \
         element = element->next)
