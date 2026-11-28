#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void app_reader_run(void);

#ifdef __cplusplus
}
#endif

#include <stddef.h>
void app_reader_describe_books(char *out, size_t cap);
