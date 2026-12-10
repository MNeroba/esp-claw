#pragma once

/* Variadic no-op keeps log arguments "used" so the host build does not report
 * false unused-variable warnings from production log-only expressions. */
void host_log_noop(const char *tag, const char *format, ...);

#define ESP_LOGE(tag, ...) host_log_noop((tag), __VA_ARGS__)
#define ESP_LOGW(tag, ...) host_log_noop((tag), __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_log_noop((tag), __VA_ARGS__)
#define ESP_LOGD(tag, ...) host_log_noop((tag), __VA_ARGS__)
#define ESP_LOGV(tag, ...) host_log_noop((tag), __VA_ARGS__)
