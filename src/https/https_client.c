#include "https_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t write_callback(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t real_size = size * nmemb;
    https_response_t *resp = (https_response_t *)userp;

    if (resp->body_len + real_size + 1 > resp->body_size) {
        size_t new_size = resp->body_size ? resp->body_size * 2 : 1024;
        while (new_size < resp->body_len + real_size + 1) new_size *= 2;
        char *new_body = realloc(resp->body, new_size);
        if (!new_body) return 0;
        resp->body = new_body;
        resp->body_size = new_size;
    }

    memcpy(resp->body + resp->body_len, contents, real_size);
    resp->body_len += real_size;
    resp->body[resp->body_len] = '\0';

    return real_size;
}

cloud_uploader_t *cloud_uploader_create(https_config_t *config) {
    if (!config) return NULL;

    cloud_uploader_t *uploader = calloc(1, sizeof(cloud_uploader_t));
    if (!uploader) return NULL;

    memcpy(&uploader->config, config, sizeof(https_config_t));
    pthread_mutex_init(&uploader->lock, NULL);

    curl_global_init(CURL_GLOBAL_ALL);
    uploader->curl = curl_easy_init();
    if (!uploader->curl) {
        pthread_mutex_destroy(&uploader->lock);
        free(uploader);
        curl_global_cleanup();
        return NULL;
    }

    uploader->initialized = true;
    return uploader;
}

void cloud_uploader_destroy(cloud_uploader_t *uploader) {
    if (!uploader) return;

    if (uploader->curl) {
        curl_easy_cleanup(uploader->curl);
    }
    curl_global_cleanup();
    pthread_mutex_destroy(&uploader->lock);
    free(uploader);
}

static void setup_curl(cloud_uploader_t *uploader, const char *full_url,
    struct curl_slist **headers, https_response_t *response) {

    CURL *curl = uploader->curl;

    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, full_url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
        uploader->config.timeout_ms ? uploader->config.timeout_ms : 10000L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER,
        uploader->config.verify_peer ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST,
        uploader->config.verify_host ? 2L : 0L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "EdgeGateway/" EG_VERSION);

    if (uploader->config.ca_cert_path[0]) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, uploader->config.ca_cert_path);
    }
    if (uploader->config.client_cert_path[0]) {
        curl_easy_setopt(curl, CURLOPT_SSLCERT, uploader->config.client_cert_path);
    }
    if (uploader->config.client_key_path[0]) {
        curl_easy_setopt(curl, CURLOPT_SSLKEY, uploader->config.client_key_path);
    }

    *headers = NULL;
    *headers = curl_slist_append(*headers, "Content-Type: application/json");
    *headers = curl_slist_append(*headers, "Accept: application/json");

    if (uploader->config.device_id[0]) {
        char dev_header[256];
        snprintf(dev_header, sizeof(dev_header), "X-Device-ID: %s",
            uploader->config.device_id);
        *headers = curl_slist_append(*headers, dev_header);
    }

    if (uploader->config.auth_token[0]) {
        char auth_header[1024];
        snprintf(auth_header, sizeof(auth_header), "Authorization: Bearer %s",
            uploader->config.auth_token);
        *headers = curl_slist_append(*headers, auth_header);
    }

    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, *headers);
}

static int execute_request(cloud_uploader_t *uploader,
    struct curl_slist *headers, https_response_t *response) {

    CURLcode res = curl_easy_perform(uploader->curl);

    if (headers) {
        curl_slist_free_all(headers);
    }

    if (res != CURLE_OK) {
        snprintf(uploader->last_error, sizeof(uploader->last_error),
            "curl_easy_perform() failed: %s", curl_easy_strerror(res));
        if (response) {
            strncpy(response->error, uploader->last_error,
                sizeof(response->error) - 1);
        }
        return EG_ERROR;
    }

    curl_easy_getinfo(uploader->curl, CURLINFO_RESPONSE_CODE,
        &response->status_code);

    return EG_OK;
}

int https_post_json(cloud_uploader_t *uploader, const char *path,
    const char *json_body, https_response_t *response) {

    if (!uploader || !path || !json_body || !response) return EG_INVALID;

    memset(response, 0, sizeof(*response));

    pthread_mutex_lock(&uploader->lock);

    char full_url[2048];
    if (path[0] == '/') {
        snprintf(full_url, sizeof(full_url), "%s%s",
            uploader->config.url, path);
    } else {
        snprintf(full_url, sizeof(full_url), "%s/%s",
            uploader->config.url, path);
    }

    struct curl_slist *headers = NULL;
    setup_curl(uploader, full_url, &headers, response);

    curl_easy_setopt(uploader->curl, CURLOPT_POST, 1L);
    curl_easy_setopt(uploader->curl, CURLOPT_POSTFIELDS, json_body);
    curl_easy_setopt(uploader->curl, CURLOPT_POSTFIELDSIZE,
        (long)strlen(json_body));

    int ret = execute_request(uploader, headers, response);

    pthread_mutex_unlock(&uploader->lock);

    return ret;
}

int https_get(cloud_uploader_t *uploader, const char *path,
    https_response_t *response) {

    if (!uploader || !path || !response) return EG_INVALID;

    memset(response, 0, sizeof(*response));

    pthread_mutex_lock(&uploader->lock);

    char full_url[2048];
    if (path[0] == '/') {
        snprintf(full_url, sizeof(full_url), "%s%s",
            uploader->config.url, path);
    } else {
        snprintf(full_url, sizeof(full_url), "%s/%s",
            uploader->config.url, path);
    }

    struct curl_slist *headers = NULL;
    setup_curl(uploader, full_url, &headers, response);

    int ret = execute_request(uploader, headers, response);

    pthread_mutex_unlock(&uploader->lock);

    return ret;
}

char *device_data_to_json(eg_device_data_t *data) {
    if (!data) return NULL;

    char *json = malloc(8192);
    if (!json) return NULL;

    size_t pos = 0;
    pos += snprintf(json + pos, 8192 - pos, "{\"device_id\":\"%s\",",
        data->device_id);
    pos += snprintf(json + pos, 8192 - pos, "\"timestamp\":%llu,",
        (unsigned long long)data->timestamp);
    pos += snprintf(json + pos, 8192 - pos, "\"tags\":{");

    for (int i = 0; i < data->tag_count; i++) {
        if (i > 0) pos += snprintf(json + pos, 8192 - pos, ",");

        const char *val = data->tags[i].value;
        char *endptr;
        double num = strtod(val, &endptr);
        bool is_number = (*endptr == '\0' && val[0] != '\0');
        bool is_bool = (strcmp(val, "true") == 0 || strcmp(val, "false") == 0);

        if (is_bool) {
            pos += snprintf(json + pos, 8192 - pos, "\"%s\":%s",
                data->tags[i].name, val);
        } else if (is_number) {
            pos += snprintf(json + pos, 8192 - pos, "\"%s\":%s",
                data->tags[i].name, val);
        } else {
            pos += snprintf(json + pos, 8192 - pos, "\"%s\":\"%s\"",
                data->tags[i].name, val);
        }
    }

    pos += snprintf(json + pos, 8192 - pos, "}}");

    return json;
}

int cloud_upload_device_data(cloud_uploader_t *uploader,
    eg_device_data_t *data) {

    if (!uploader || !data) return EG_INVALID;

    char *json = device_data_to_json(data);
    if (!json) return EG_NOMEM;

    https_response_t resp;
    int ret = https_post_json(uploader, "/api/telemetry", json, &resp);

    if (ret == EG_OK && resp.status_code >= 200 && resp.status_code < 300) {
        EG_LOG_INFO("Uploaded device data: %s (HTTP %d)",
            data->device_id, resp.status_code);
        ret = EG_OK;
    } else {
        EG_LOG_ERROR("Failed to upload data: %s",
            resp.error[0] ? resp.error : "unknown error");
        ret = EG_ERROR;
    }

    https_response_free(&resp);
    free(json);

    return ret;
}

int cloud_upload_alarm(cloud_uploader_t *uploader,
    const char *level, const char *message, eg_device_data_t *data) {

    if (!uploader || !level || !message) return EG_INVALID;

    char json[8192];
    size_t pos = 0;

    pos += snprintf(json + pos, sizeof(json) - pos, "{");
    pos += snprintf(json + pos, sizeof(json) - pos, "\"device_id\":\"%s\",",
        data ? data->device_id : "unknown");
    pos += snprintf(json + pos, sizeof(json) - pos, "\"timestamp\":%llu,",
        (unsigned long long)eg_get_timestamp_ms());
    pos += snprintf(json + pos, sizeof(json) - pos, "\"level\":\"%s\",",
        level);
    pos += snprintf(json + pos, sizeof(json) - pos, "\"message\":\"%s\"",
        message);

    if (data && data->tag_count > 0) {
        pos += snprintf(json + pos, sizeof(json) - pos, ",\"tags\":{");
        for (int i = 0; i < data->tag_count; i++) {
            if (i > 0) pos += snprintf(json + pos, sizeof(json) - pos, ",");
            pos += snprintf(json + pos, sizeof(json) - pos, "\"%s\":\"%s\"",
                data->tags[i].name, data->tags[i].value);
        }
        pos += snprintf(json + pos, sizeof(json) - pos, "}");
    }

    pos += snprintf(json + pos, sizeof(json) - pos, "}");

    https_response_t resp;
    int ret = https_post_json(uploader, "/api/alarm", json, &resp);

    if (ret == EG_OK && resp.status_code >= 200 && resp.status_code < 300) {
        EG_LOG_INFO("Uploaded alarm [%s]: %s", level, message);
        ret = EG_OK;
    } else {
        EG_LOG_ERROR("Failed to upload alarm: %s",
            resp.error[0] ? resp.error : "unknown error");
        ret = EG_ERROR;
    }

    https_response_free(&resp);
    return ret;
}

char *device_data_batch_to_json(eg_device_data_t *data_array, int count) {
    if (!data_array || count <= 0) return NULL;

    size_t estimated_size = 4096 + count * 1024;
    char *json = malloc(estimated_size);
    if (!json) return NULL;

    size_t pos = 0;
    pos += snprintf(json + pos, estimated_size - pos, "[");

    for (int i = 0; i < count; i++) {
        eg_device_data_t *data = &data_array[i];
        if (i > 0) pos += snprintf(json + pos, estimated_size - pos, ",");

        pos += snprintf(json + pos, estimated_size - pos, "{\"device_id\":\"%s\",",
            data->device_id);
        pos += snprintf(json + pos, estimated_size - pos, "\"timestamp\":%llu,",
            (unsigned long long)data->timestamp);
        pos += snprintf(json + pos, estimated_size - pos, "\"tags\":{");

        for (int j = 0; j < data->tag_count; j++) {
            if (j > 0) pos += snprintf(json + pos, estimated_size - pos, ",");

            const char *val = data->tags[j].value;
            char *endptr;
            double num = strtod(val, &endptr);
            bool is_number = (*endptr == '\0' && val[0] != '\0');
            bool is_bool = (strcmp(val, "true") == 0 || strcmp(val, "false") == 0);

            if (is_bool) {
                pos += snprintf(json + pos, estimated_size - pos, "\"%s\":%s",
                    data->tags[j].name, val);
            } else if (is_number) {
                pos += snprintf(json + pos, estimated_size - pos, "\"%s\":%s",
                    data->tags[j].name, val);
            } else {
                pos += snprintf(json + pos, estimated_size - pos, "\"%s\":\"%s\"",
                    data->tags[j].name, val);
            }
        }

        pos += snprintf(json + pos, estimated_size - pos, "}}");

        if (pos >= estimated_size - 256) {
            estimated_size *= 2;
            char *new_json = realloc(json, estimated_size);
            if (!new_json) {
                free(json);
                return NULL;
            }
            json = new_json;
        }
    }

    pos += snprintf(json + pos, estimated_size - pos, "]");
    return json;
}

int cloud_upload_batch(cloud_uploader_t *uploader,
    eg_device_data_t *data_array, int data_count) {

    if (!uploader || !data_array || data_count <= 0) return EG_INVALID;

    char *json = device_data_batch_to_json(data_array, data_count);
    if (!json) return EG_NOMEM;

    https_response_t resp;
    int ret = https_post_json(uploader, "/api/telemetry/batch", json, &resp);

    if (ret == EG_OK && resp.status_code >= 200 && resp.status_code < 300) {
        EG_LOG_DEBUG("Uploaded batch of %d device data", data_count);
        ret = EG_OK;
    } else {
        EG_LOG_ERROR("Failed to upload batch (%d items): %s",
            data_count, resp.error[0] ? resp.error : "unknown error");
        ret = EG_ERROR;
    }

    https_response_free(&resp);
    free(json);

    return ret;
}

int cloud_upload_alarms_batch(cloud_uploader_t *uploader,
    const char **levels, const char **messages,
    eg_device_data_t *data_array, int count) {

    if (!uploader || !levels || !messages || count <= 0) return EG_INVALID;

    size_t estimated_size = 4096 + count * 1024;
    char *json = malloc(estimated_size);
    if (!json) return EG_NOMEM;

    size_t pos = 0;
    pos += snprintf(json + pos, estimated_size - pos, "[");

    for (int i = 0; i < count; i++) {
        if (i > 0) pos += snprintf(json + pos, estimated_size - pos, ",");

        eg_device_data_t *data = data_array ? &data_array[i] : NULL;
        pos += snprintf(json + pos, estimated_size - pos, "{");
        pos += snprintf(json + pos, estimated_size - pos, "\"device_id\":\"%s\",",
            data ? data->device_id : "unknown");
        pos += snprintf(json + pos, estimated_size - pos, "\"timestamp\":%llu,",
            (unsigned long long)(data ? data->timestamp : eg_get_timestamp_ms()));
        pos += snprintf(json + pos, estimated_size - pos, "\"level\":\"%s\",",
            levels[i]);
        pos += snprintf(json + pos, estimated_size - pos, "\"message\":\"%s\"",
            messages[i]);

        if (data && data->tag_count > 0) {
            pos += snprintf(json + pos, estimated_size - pos, ",\"tags\":{");
            for (int j = 0; j < data->tag_count; j++) {
                if (j > 0) pos += snprintf(json + pos, estimated_size - pos, ",");
                pos += snprintf(json + pos, estimated_size - pos, "\"%s\":\"%s\"",
                    data->tags[j].name, data->tags[j].value);
            }
            pos += snprintf(json + pos, estimated_size - pos, "}");
        }

        pos += snprintf(json + pos, estimated_size - pos, "}");

        if (pos >= estimated_size - 256) {
            estimated_size *= 2;
            char *new_json = realloc(json, estimated_size);
            if (!new_json) {
                free(json);
                return EG_NOMEM;
            }
            json = new_json;
        }
    }

    pos += snprintf(json + pos, estimated_size - pos, "]");

    https_response_t resp;
    int ret = https_post_json(uploader, "/api/alarm/batch", json, &resp);

    if (ret == EG_OK && resp.status_code >= 200 && resp.status_code < 300) {
        EG_LOG_DEBUG("Uploaded batch of %d alarms", count);
        ret = EG_OK;
    } else {
        EG_LOG_ERROR("Failed to upload alarm batch (%d items): %s",
            count, resp.error[0] ? resp.error : "unknown error");
        ret = EG_ERROR;
    }

    https_response_free(&resp);
    free(json);

    return ret;
}

void https_response_free(https_response_t *resp) {
    if (!resp) return;
    if (resp->body) {
        free(resp->body);
        resp->body = NULL;
    }
    resp->body_len = 0;
    resp->body_size = 0;
}
