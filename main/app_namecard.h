#pragma once
#include <stdbool.h>
/* Device-local namecard configuration; images are stored on SD. */
int app_namecard_get_tz_offset(void);
void app_namecard_standby(void);
char *app_namecard_web_get(void);
bool app_namecard_web_save(const char *json);
