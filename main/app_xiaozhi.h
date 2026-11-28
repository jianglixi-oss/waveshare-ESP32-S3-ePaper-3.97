#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* WSS + Opus voice; MCP local book list, reader/todo UI and volume tools.
 * Opening reader means displaying its bookshelf, not offline speech synthesis. */
void app_xiaozhi_run(void);
void app_xiaozhi_preconnect_start(void);
void app_xiaozhi_preconnect_stop(void);
#ifdef __cplusplus
}
#endif