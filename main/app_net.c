#include "app_net.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_http_client.h"

static const char *TAG = "NET";

typedef struct {
    char *buf;
    int   cap;
    int   len;
    FILE *fp;
} net_sink_t;

static esp_err_t net_http_event(esp_http_client_event_t *e)
{
    net_sink_t *s = (net_sink_t *)e->user_data;
    if (!s) return ESP_OK;

    if (e->event_id == HTTP_EVENT_ON_DATA) {
        if (s->fp) {
            fwrite(e->data, 1, e->data_len, s->fp);
        } else if (s->buf && s->len + e->data_len < s->cap) {
            memcpy(s->buf + s->len, e->data, e->data_len);
            s->len += e->data_len;
            s->buf[s->len] = '\0';
        } else if (s->buf) {
            s->len += e->data_len;   /* 溢出，只记长度 */
        }
    }
    return ESP_OK;
}

int app_net_get(const char *base_url, const char *path,
                char *buf, int cap, const char *save_path)
{
    char url[192];
    snprintf(url, sizeof(url), "%s%s", base_url, path);

    net_sink_t sink = { .buf = buf, .cap = cap, .len = 0, .fp = NULL };
    if (save_path) {
        sink.fp = fopen(save_path, "wb");
        if (!sink.fp) {
            ESP_LOGE(TAG, "open %s failed", save_path);
            return -1;
        }
    }

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = net_http_event,
        .user_data = &sink,
        .timeout_ms = 4000,
        .method = HTTP_METHOD_GET,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        if (sink.fp) fclose(sink.fp);
        return -1;
    }

    esp_err_t err = esp_http_client_perform(cli);
    int status = err == ESP_OK ? esp_http_client_get_status_code(cli) : -1;
    esp_http_client_cleanup(cli);
    if (sink.fp) fclose(sink.fp);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GET %s failed: %s", url, esp_err_to_name(err));
        return -1;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "GET %s -> HTTP %d", url, status);
    }
    return status;
}
