#include "data_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

struct data_store {
    char db_path[512];
    sqlite3 *db;
    bool is_open;
    pthread_mutex_t lock;
};

static const char *CREATE_TABLE_SQL = 
    "CREATE TABLE IF NOT EXISTS pending_data ("
    "    id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "    data_type INTEGER NOT NULL,"
    "    device_id TEXT NOT NULL,"
    "    timestamp INTEGER NOT NULL,"
    "    tags_json TEXT NOT NULL,"
    "    alarm_level TEXT,"
    "    alarm_message TEXT,"
    "    status INTEGER DEFAULT 0,"
    "    retry_count INTEGER DEFAULT 0,"
    "    created_at INTEGER DEFAULT (strftime('%s','now'))"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_pending_status ON pending_data(status);"
    "CREATE INDEX IF NOT EXISTS idx_pending_timestamp ON pending_data(timestamp);"
    "CREATE INDEX IF NOT EXISTS idx_pending_device ON pending_data(device_id);";

data_store_t *data_store_create(const char *db_path) {
    data_store_t *store = calloc(1, sizeof(data_store_t));
    if (!store) return NULL;

    if (db_path) {
        strncpy(store->db_path, db_path, sizeof(store->db_path) - 1);
    } else {
        strncpy(store->db_path, DATA_STORE_DEFAULT_PATH, sizeof(store->db_path) - 1);
    }

    pthread_mutex_init(&store->lock, NULL);
    return store;
}

void data_store_destroy(data_store_t *store) {
    if (!store) return;
    
    data_store_close(store);
    pthread_mutex_destroy(&store->lock);
    free(store);
}

static void ensure_dir_exists(const char *path) {
    char *last_slash = strrchr(path, '/');
    if (!last_slash) {
        last_slash = strrchr(path, '\\');
    }
    if (!last_slash || last_slash == path) return;

    char dir[512];
    size_t len = last_slash - path;
    if (len >= sizeof(dir)) return;
    memcpy(dir, path, len);
    dir[len] = '\0';

    struct stat st = {0};
    if (stat(dir, &st) == -1) {
        mkdir(dir, 0755);
    }
}

int data_store_open(data_store_t *store) {
    if (!store) return EG_INVALID;
    if (store->is_open) return EG_OK;

    ensure_dir_exists(store->db_path);

    int rc = sqlite3_open(store->db_path, &store->db);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to open SQLite database: %s", sqlite3_errmsg(store->db));
        sqlite3_close(store->db);
        store->db = NULL;
        return EG_ERROR;
    }

    char *err_msg = NULL;
    rc = sqlite3_exec(store->db, CREATE_TABLE_SQL, NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to create tables: %s", err_msg);
        sqlite3_free(err_msg);
        sqlite3_close(store->db);
        store->db = NULL;
        return EG_ERROR;
    }

    sqlite3_exec(store->db, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    sqlite3_exec(store->db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);

    store->is_open = true;
    EG_LOG_INFO("SQLite data store opened: %s", store->db_path);
    return EG_OK;
}

void data_store_close(data_store_t *store) {
    if (!store || !store->is_open) return;

    if (store->db) {
        sqlite3_close(store->db);
        store->db = NULL;
    }
    store->is_open = false;
    EG_LOG_INFO("SQLite data store closed");
}

static char *tags_to_json(eg_device_data_t *data) {
    if (!data || data->tag_count <= 0) {
        return strdup("{}");
    }

    char *json = malloc(4096);
    if (!json) return NULL;

    size_t pos = 0;
    pos += snprintf(json + pos, 4096 - pos, "{");

    for (int i = 0; i < data->tag_count; i++) {
        if (i > 0) pos += snprintf(json + pos, 4096 - pos, ",");

        const char *val = data->tags[i].value;
        char *endptr;
        strtod(val, &endptr);
        bool is_number = (*endptr == '\0' && val[0] != '\0');
        bool is_bool = (strcmp(val, "true") == 0 || strcmp(val, "false") == 0);

        if (is_bool || is_number) {
            pos += snprintf(json + pos, 4096 - pos, "\"%s\":%s",
                data->tags[i].name, val);
        } else {
            pos += snprintf(json + pos, 4096 - pos, "\"%s\":\"%s\"",
                data->tags[i].name, val);
        }
    }

    pos += snprintf(json + pos, 4096 - pos, "}");
    return json;
}

int data_store_save_telemetry(data_store_t *store, eg_device_data_t *data) {
    if (!store || !store->is_open || !data) return EG_INVALID;

    pthread_mutex_lock(&store->lock);

    char *tags_json = tags_to_json(data);
    if (!tags_json) {
        pthread_mutex_unlock(&store->lock);
        return EG_NOMEM;
    }

    const char *sql = "INSERT INTO pending_data "
        "(data_type, device_id, timestamp, tags_json, status) "
        "VALUES (?, ?, ?, ?, ?);";

    sqlite3_stmt *stmt;
    int rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to prepare statement: %s", sqlite3_errmsg(store->db));
        free(tags_json);
        pthread_mutex_unlock(&store->lock);
        return EG_ERROR;
    }

    sqlite3_bind_int(stmt, 1, DATA_TYPE_TELEMETRY);
    sqlite3_bind_text(stmt, 2, data->device_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)data->timestamp);
    sqlite3_bind_text(stmt, 4, tags_json, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 5, UPLOAD_STATUS_PENDING);

    rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        EG_LOG_ERROR("Failed to insert telemetry: %s", sqlite3_errmsg(store->db));
        sqlite3_finalize(stmt);
        free(tags_json);
        pthread_mutex_unlock(&store->lock);
        return EG_ERROR;
    }

    sqlite3_finalize(stmt);
    free(tags_json);
    pthread_mutex_unlock(&store->lock);

    return EG_OK;
}

int data_store_save_alarm(data_store_t *store, const char *level, 
    const char *message, eg_device_data_t *data) {

    if (!store || !store->is_open || !level || !message) return EG_INVALID;

    pthread_mutex_lock(&store->lock);

    char *tags_json = data ? tags_to_json(data) : strdup("{}");
    if (!tags_json) {
        pthread_mutex_unlock(&store->lock);
        return EG_NOMEM;
    }

    const char *sql = "INSERT INTO pending_data "
        "(data_type, device_id, timestamp, tags_json, alarm_level, alarm_message, status) "
        "VALUES (?, ?, ?, ?, ?, ?, ?);";

    sqlite3_stmt *stmt;
    int rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to prepare statement: %s", sqlite3_errmsg(store->db));
        free(tags_json);
        pthread_mutex_unlock(&store->lock);
        return EG_ERROR;
    }

    sqlite3_bind_int(stmt, 1, DATA_TYPE_ALARM);
    sqlite3_bind_text(stmt, 2, data ? data->device_id : "system", -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 3, data ? (sqlite3_int64)data->timestamp : (sqlite3_int64)eg_get_timestamp_ms());
    sqlite3_bind_text(stmt, 4, tags_json, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, level, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 6, message, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 7, UPLOAD_STATUS_PENDING);

    rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        EG_LOG_ERROR("Failed to insert alarm: %s", sqlite3_errmsg(store->db));
        sqlite3_finalize(stmt);
        free(tags_json);
        pthread_mutex_unlock(&store->lock);
        return EG_ERROR;
    }

    sqlite3_finalize(stmt);
    free(tags_json);
    pthread_mutex_unlock(&store->lock);

    return EG_OK;
}

int data_store_get_pending_count(data_store_t *store) {
    if (!store || !store->is_open) return 0;

    pthread_mutex_lock(&store->lock);

    const char *sql = "SELECT COUNT(*) FROM pending_data WHERE status = 0;";
    sqlite3_stmt *stmt;
    int count = 0;

    int rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            count = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }

    pthread_mutex_unlock(&store->lock);
    return count;
}

static void parse_tags_json(const char *json, eg_device_data_t *data) {
    data->tag_count = 0;
    if (!json || json[0] != '{') return;

    const char *p = json + 1;
    while (*p && *p != '}' && data->tag_count < 16) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '"') {
            p++;
            const char *name_start = p;
            while (*p && *p != '"') p++;
            size_t name_len = p - name_start;
            p++;

            while (*p == ' ' || *p == '\t' || *p == ':') p++;

            const char *val_start = p;
            if (*p == '"') {
                p++;
                val_start = p;
                while (*p && *p != '"') p++;
                size_t val_len = p - val_start;
                p++;
                if (val_len < 256 && name_len < 64) {
                    memcpy(data->tags[data->tag_count].name, name_start, name_len);
                    data->tags[data->tag_count].name[name_len] = '\0';
                    memcpy(data->tags[data->tag_count].value, val_start, val_len);
                    data->tags[data->tag_count].value[val_len] = '\0';
                    data->tag_count++;
                }
            } else {
                while (*p && *p != ',' && *p != '}') p++;
                size_t val_len = p - val_start;
                if (val_len < 256 && name_len < 64) {
                    memcpy(data->tags[data->tag_count].name, name_start, name_len);
                    data->tags[data->tag_count].name[name_len] = '\0';
                    memcpy(data->tags[data->tag_count].value, val_start, val_len);
                    data->tags[data->tag_count].value[val_len] = '\0';
                    data->tag_count++;
                }
            }
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        } else {
            break;
        }
    }
}

int data_store_get_oldest_pending(data_store_t *store, 
    eg_device_data_t *data_array, int max_count, 
    bool *is_alarm, int64_t *row_ids) {

    if (!store || !store->is_open || !data_array || max_count <= 0) return 0;

    pthread_mutex_lock(&store->lock);

    char sql[512];
    snprintf(sql, sizeof(sql),
        "SELECT id, data_type, device_id, timestamp, tags_json, alarm_level, alarm_message "
        "FROM pending_data WHERE status = %d ORDER BY timestamp ASC LIMIT %d;",
        UPLOAD_STATUS_PENDING, max_count);

    sqlite3_stmt *stmt;
    int count = 0;

    int rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to prepare query: %s", sqlite3_errmsg(store->db));
        pthread_mutex_unlock(&store->lock);
        return 0;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_count) {
        row_ids[count] = sqlite3_column_int64(stmt, 0);
        is_alarm[count] = (sqlite3_column_int(stmt, 1) == DATA_TYPE_ALARM);

        const char *device_id = (const char *)sqlite3_column_text(stmt, 2);
        if (device_id) {
            strncpy(data_array[count].device_id, device_id, 
                sizeof(data_array[count].device_id) - 1);
        }

        data_array[count].timestamp = (uint64_t)sqlite3_column_int64(stmt, 3);

        const char *tags_json = (const char *)sqlite3_column_text(stmt, 4);
        parse_tags_json(tags_json, &data_array[count]);

        count++;
    }

    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&store->lock);

    return count;
}

int data_store_mark_uploaded(data_store_t *store, int64_t *row_ids, int count) {
    if (!store || !store->is_open || !row_ids || count <= 0) return EG_INVALID;

    pthread_mutex_lock(&store->lock);

    data_store_begin_transaction(store);

    for (int i = 0; i < count; i++) {
        char sql[256];
        snprintf(sql, sizeof(sql),
            "DELETE FROM pending_data WHERE id = %lld;",
            (long long)row_ids[i]);
        
        char *err_msg = NULL;
        sqlite3_exec(store->db, sql, NULL, NULL, &err_msg);
        if (err_msg) {
            EG_LOG_ERROR("Failed to delete record: %s", err_msg);
            sqlite3_free(err_msg);
        }
    }

    data_store_commit_transaction(store);
    pthread_mutex_unlock(&store->lock);

    return EG_OK;
}

int data_store_mark_failed(data_store_t *store, int64_t *row_ids, int count) {
    if (!store || !store->is_open || !row_ids || count <= 0) return EG_INVALID;

    pthread_mutex_lock(&store->lock);

    data_store_begin_transaction(store);

    for (int i = 0; i < count; i++) {
        char sql[256];
        snprintf(sql, sizeof(sql),
            "UPDATE pending_data SET status = %d, retry_count = retry_count + 1 "
            "WHERE id = %lld AND retry_count < %d;",
            UPLOAD_STATUS_PENDING, (long long)row_ids[i], DATA_STORE_MAX_RETRY_COUNT);
        
        char *err_msg = NULL;
        sqlite3_exec(store->db, sql, NULL, NULL, &err_msg);
        if (err_msg) {
            EG_LOG_ERROR("Failed to update record: %s", err_msg);
            sqlite3_free(err_msg);
        }
    }

    char *err_msg = NULL;
    sqlite3_exec(store->db, 
        "DELETE FROM pending_data WHERE retry_count >= 3 AND status = 0;",
        NULL, NULL, &err_msg);
    if (err_msg) sqlite3_free(err_msg);

    data_store_commit_transaction(store);
    pthread_mutex_unlock(&store->lock);

    return EG_OK;
}

int data_store_cleanup_old(data_store_t *store, int max_age_days) {
    if (!store || !store->is_open) return EG_INVALID;

    pthread_mutex_lock(&store->lock);

    char sql[256];
    snprintf(sql, sizeof(sql),
        "DELETE FROM pending_data WHERE created_at < strftime('%%s','now') - %d * 86400;",
        max_age_days);

    char *err_msg = NULL;
    int rc = sqlite3_exec(store->db, sql, NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        EG_LOG_ERROR("Failed to cleanup old data: %s", err_msg);
        sqlite3_free(err_msg);
        pthread_mutex_unlock(&store->lock);
        return EG_ERROR;
    }

    sqlite3_exec(store->db, "VACUUM;", NULL, NULL, NULL);

    pthread_mutex_unlock(&store->lock);
    return EG_OK;
}

int data_store_get_total_count(data_store_t *store) {
    if (!store || !store->is_open) return 0;

    pthread_mutex_lock(&store->lock);

    const char *sql = "SELECT COUNT(*) FROM pending_data;";
    sqlite3_stmt *stmt;
    int count = 0;

    int rc = sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            count = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }

    pthread_mutex_unlock(&store->lock);
    return count;
}

int data_store_begin_transaction(data_store_t *store) {
    if (!store || !store->is_open) return EG_INVALID;
    char *err_msg = NULL;
    sqlite3_exec(store->db, "BEGIN TRANSACTION;", NULL, NULL, &err_msg);
    if (err_msg) {
        sqlite3_free(err_msg);
        return EG_ERROR;
    }
    return EG_OK;
}

int data_store_commit_transaction(data_store_t *store) {
    if (!store || !store->is_open) return EG_INVALID;
    char *err_msg = NULL;
    sqlite3_exec(store->db, "COMMIT;", NULL, NULL, &err_msg);
    if (err_msg) {
        sqlite3_free(err_msg);
        return EG_ERROR;
    }
    return EG_OK;
}

int data_store_rollback_transaction(data_store_t *store) {
    if (!store || !store->is_open) return EG_INVALID;
    char *err_msg = NULL;
    sqlite3_exec(store->db, "ROLLBACK;", NULL, NULL, &err_msg);
    if (err_msg) {
        sqlite3_free(err_msg);
        return EG_ERROR;
    }
    return EG_OK;
}
