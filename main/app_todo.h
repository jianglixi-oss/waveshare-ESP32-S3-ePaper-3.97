#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void app_todo_run(void);

#ifdef __cplusplus
}
#endif

#include <stdbool.h>
bool app_todo_add_local(const char *key, const char *text);

#include <stddef.h>
bool app_todo_describe_local(int offset,char *out,size_t cap);

bool app_todo_set_local_done(const char *key,bool done,char *out,size_t cap);

bool app_todo_delete_local(const char *key,char *out,size_t cap);
