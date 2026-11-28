#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 共用的 HTTP GET 客户端。
 * 结果写内存 buf（cap 字节，最多存 cap-1 字节 + '\0'），
 * 或 save_path 非空时直接写文件。
 * 返回 HTTP 状态码，<0 表示失败。
 */
int app_net_get(const char *base_url, const char *path,
                char *buf, int cap, const char *save_path);

#ifdef __cplusplus
}
#endif
