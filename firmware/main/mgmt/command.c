#include "mgmt_command.h"

#include "app.h"
#include "ble_hid.h"
#include "core/vault.h"

#include "cJSON.h"
#include "mbedtls/base64.h"
#include "esp_log.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "pm_cmd";

#define MGMT_MAX_RECORD_FIELD_JSON 12288
/* 列表页上限。每条摘要需构造 cJSON 节点并序列化；50 条在 ESP32-C3 可用堆上
 * 会分配失败并返回 internal（实机导入后满页列表失败）。固定为 10 条以保留足够
 * 余量给解密、序列化和响应缓冲。 */
#define MGMT_LIST_LIMIT_DEFAULT 10
#define MGMT_LIST_LIMIT_MAX 10

static const char *err_code(vault_err_t err)
{
    switch (err) {
    case VAULT_OK: return "internal";
    case VAULT_ERR_FORMAT: return "format";
    case VAULT_ERR_AUTH: return "invalid_password";
    case VAULT_ERR_CRYPTO: return "crypto";
    case VAULT_ERR_IO: return "io";
    case VAULT_ERR_FULL: return "full";
    case VAULT_ERR_NOT_FOUND: return "not_found";
    case VAULT_ERR_INVALID: return "invalid_argument";
    case VAULT_ERR_LOCKED: return "locked";
    case VAULT_ERR_EXISTS: return "invalid_argument";
    case VAULT_ERR_STATE: return "invalid_argument";
    case VAULT_ERR_CORRUPT: return "corrupt";
    default: return "internal";
    }
}

static const char *err_message(vault_err_t err)
{
    switch (err) {
    case VAULT_ERR_FORMAT: return "保险库结构或备份格式无效";
    case VAULT_ERR_AUTH: return "主密码不正确";
    case VAULT_ERR_CRYPTO: return "加密操作失败";
    case VAULT_ERR_IO: return "Flash 读写失败";
    case VAULT_ERR_FULL: return "保险库空间不足，请整理存储或删除部分记录";
    case VAULT_ERR_NOT_FOUND: return "记录不存在";
    case VAULT_ERR_INVALID: return "字段无效或超过长度限制";
    case VAULT_ERR_LOCKED: return "保险库已锁定";
    case VAULT_ERR_EXISTS: return "对象已存在";
    case VAULT_ERR_STATE: return "当前状态不允许该操作";
    case VAULT_ERR_CORRUPT: return "记录校验失败，内容可能已损坏";
    default: return "内部错误";
    }
}

static void put_id(cJSON *root, const cJSON *req)
{
    const cJSON *id = req != NULL ? cJSON_GetObjectItemCaseSensitive(req, "id") : NULL;
    if (id != NULL && (cJSON_IsString(id) || cJSON_IsNumber(id))) {
        cJSON_AddItemToObject(root, "id", cJSON_Duplicate(id, 1));
    } else {
        cJSON_AddNullToObject(root, "id");
    }
}

static char *finish(cJSON *root)
{
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static char *make_error(const cJSON *req, const char *code, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    put_id(root, req);
    cJSON_AddBoolToObject(root, "ok", 0);
    cJSON_AddStringToObject(root, "error", code);
    cJSON_AddStringToObject(root, "message", message);
    return finish(root);
}

static char *make_ok(const cJSON *req, cJSON *data)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        cJSON_Delete(data);
        return NULL;
    }
    put_id(root, req);
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddItemToObject(root, "data", data != NULL ? data : cJSON_CreateObject());
    return finish(root);
}

static char *make_vault_error(const cJSON *req, vault_err_t err)
{
    return make_error(req, err_code(err), err_message(err));
}

static cJSON *record_to_json(const vault_record_t *rec)
{
    cJSON *obj = cJSON_CreateObject();
    if (obj == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(obj, "id", rec->id);
    cJSON_AddStringToObject(obj, "title", rec->title);
    cJSON_AddStringToObject(obj, "username", rec->username);
    cJSON_AddStringToObject(obj, "password", rec->password);
    cJSON_AddStringToObject(obj, "url", rec->url);
    cJSON_AddStringToObject(obj, "tags", rec->tags);
    cJSON_AddStringToObject(obj, "notes", rec->notes);
    cJSON_AddBoolToObject(obj, "favorite", rec->favorite);
    cJSON_AddNumberToObject(obj, "created", (double)rec->created);
    cJSON_AddNumberToObject(obj, "updated", (double)rec->updated);
    return obj;
}

static bool get_optional_string(const cJSON *obj, const char *name, char *dst, size_t cap, bool *present)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (present != NULL) {
        *present = it != NULL;
    }
    if (it == NULL) {
        dst[0] = 0;
        return true;
    }
    if (!cJSON_IsString(it) || it->valuestring == NULL) {
        return false;
    }
    size_t n = strlen(it->valuestring);
    if (n >= cap) {
        return false;
    }
    memcpy(dst, it->valuestring, n + 1);
    return true;
}

static bool get_int64(const cJSON *obj, const char *name, int64_t *out)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (!cJSON_IsNumber(it)) {
        return false;
    }
    double d = it->valuedouble;
    if (d < (double)INT64_MIN || d > (double)INT64_MAX) {
        return false;
    }
    *out = (int64_t)d;
    return true;
}

static char *handle_hello(const cJSON *req, const mgmt_channel_t channel)
{
    app_info_t info;
    app_get_info(&info);
    cJSON *data = cJSON_CreateObject();
    if (data == NULL) {
        return make_error(req, "internal", "内存不足");
    }
    cJSON_AddNumberToObject(data, "protocol", 1);
    cJSON_AddStringToObject(data, "fw", info.fw_version);
    cJSON_AddStringToObject(data, "device_id", info.device_id);
    cJSON_AddStringToObject(data, "mode", channel == MGMT_CHANNEL_SERIAL ? "serial" : "web");
    cJSON_AddNumberToObject(data, "lock_timeout_s", info.lock_timeout_s);
    cJSON_AddNumberToObject(data, "idle_remaining_s", info.idle_remaining_s);
    cJSON_AddNumberToObject(data, "capacity_used", (double)info.capacity_used);
    cJSON_AddNumberToObject(data, "capacity_total", (double)info.capacity_total);
    cJSON_AddNumberToObject(data, "capacity_free", (double)(info.capacity_total >= info.capacity_used ? info.capacity_total - info.capacity_used : 0));
    return make_ok(req, data);
}

static char *handle_list(const cJSON *req)
{
    int64_t offset = 0;
    int64_t limit = MGMT_LIST_LIMIT_DEFAULT;
    const cJSON *joff = cJSON_GetObjectItemCaseSensitive(req, "offset");
    const cJSON *jlim = cJSON_GetObjectItemCaseSensitive(req, "limit");
    if (joff != NULL) {
        if (!get_int64(req, "offset", &offset) || offset < 0 || offset > 1000000) {
            return make_error(req, "invalid_argument", "offset 无效");
        }
    }
    if (jlim != NULL) {
        if (!get_int64(req, "limit", &limit) || limit < 1 || limit > MGMT_LIST_LIMIT_MAX) {
            return make_error(req, "invalid_argument", "limit 必须在 1 到 10 之间");
        }
    }
    size_t total = vault_count();
    cJSON *data = cJSON_CreateObject();
    cJSON *records = cJSON_CreateArray();
    if (data == NULL || records == NULL) {
        cJSON_Delete(data);
        cJSON_Delete(records);
        return make_error(req, "internal", "内存不足");
    }
    cJSON_AddNumberToObject(data, "total", (double)total);
    cJSON_AddNumberToObject(data, "capacity_used", (double)vault_capacity_used());
    cJSON_AddNumberToObject(data, "capacity_total", (double)vault_capacity_total());
    cJSON_AddNumberToObject(data, "capacity_free", (double)vault_capacity_free());
    cJSON_AddNumberToObject(data, "offset", (double)offset);
    cJSON_AddNumberToObject(data, "limit", (double)limit);
    cJSON_AddItemToObject(data, "records", records);
    for (size_t i = (size_t)offset; i < total && i < (size_t)(offset + limit); ++i) {
        vault_index_t idx;
        vault_err_t err = vault_index_get(i, &idx);
        if (err != VAULT_OK) {
            cJSON_Delete(data);
            return make_vault_error(req, err);
        }
        vault_record_t rec;
        memset(&rec, 0, sizeof(rec));
        err = vault_read_at(i, &rec);
        bool corrupt = (err == VAULT_ERR_CORRUPT);
        if (err != VAULT_OK && err != VAULT_ERR_CORRUPT) {
            cJSON_Delete(data);
            return make_vault_error(req, err);
        }
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            cJSON_Delete(data);
            return make_error(req, "internal", "内存不足");
        }
        cJSON_AddStringToObject(item, "id", idx.id);
        cJSON_AddStringToObject(item, "title", corrupt ? "" : rec.title);
        cJSON_AddStringToObject(item, "username", corrupt ? "" : rec.username);
        cJSON_AddBoolToObject(item, "favorite", idx.favorite);
        cJSON_AddNumberToObject(item, "updated", (double)idx.updated);
        cJSON_AddBoolToObject(item, "corrupt", corrupt);
        cJSON_AddItemToArray(records, item);
        memset(&rec, 0, sizeof(rec));
    }
    return make_ok(req, data);
}

static char *handle_get(const cJSON *req)
{
    const cJSON *jid = cJSON_GetObjectItemCaseSensitive(req, "id");
    if (!cJSON_IsString(jid) || jid->valuestring == NULL || strlen(jid->valuestring) != VAULT_ID_MAX) {
        return make_error(req, "invalid_argument", "id 必须是 32 位十六进制字符串");
    }
    vault_record_t rec;
    memset(&rec, 0, sizeof(rec));
    vault_err_t err = vault_get(jid->valuestring, &rec);
    if (err != VAULT_OK) {
        return make_vault_error(req, err);
    }
    cJSON *data = record_to_json(&rec);
    memset(&rec, 0, sizeof(rec));
    if (data == NULL) {
        return make_error(req, "internal", "内存不足");
    }
    return make_ok(req, data);
}

static char *handle_save(const cJSON *req)
{
    const cJSON *jrec = cJSON_GetObjectItemCaseSensitive(req, "record");
    if (!cJSON_IsObject(jrec)) {
        return make_error(req, "invalid_argument", "缺少 record 对象");
    }
    vault_record_t rec;
    vault_record_t existing;
    memset(&rec, 0, sizeof(rec));
    memset(&existing, 0, sizeof(existing));

    bool has_id = false;
    bool has_favorite = false;
    const cJSON *jid = cJSON_GetObjectItemCaseSensitive(jrec, "id");
    if (jid != NULL) {
        if (!cJSON_IsString(jid) || jid->valuestring == NULL) {
            return make_error(req, "invalid_argument", "id 无效");
        }
        size_t idlen = strlen(jid->valuestring);
        if (idlen != 0 && idlen != VAULT_ID_MAX) {
            return make_error(req, "invalid_argument", "id 必须是 32 位十六进制字符串");
        }
        if (idlen == VAULT_ID_MAX) {
            memcpy(rec.id, jid->valuestring, VAULT_ID_MAX + 1);
            has_id = true;
        }
    }
    if (has_id) {
        vault_err_t gerr = vault_get(rec.id, &existing);
        if (gerr == VAULT_ERR_CORRUPT) {
            return make_error(req, "corrupt", "该记录已损坏，不能直接覆盖保存；请删除后重新新建");
        }
        if (gerr != VAULT_OK) {
            return make_vault_error(req, gerr);
        }
    }
    bool present = false;
    if (!get_optional_string(jrec, "title", rec.title, sizeof(rec.title), &present) ||
        !get_optional_string(jrec, "username", rec.username, sizeof(rec.username), NULL) ||
        !get_optional_string(jrec, "password", rec.password, sizeof(rec.password), NULL) ||
        !get_optional_string(jrec, "url", rec.url, sizeof(rec.url), NULL) ||
        !get_optional_string(jrec, "tags", rec.tags, sizeof(rec.tags), NULL) ||
        !get_optional_string(jrec, "notes", rec.notes, sizeof(rec.notes), NULL)) {
        return make_error(req, "invalid_argument", "字段必须是字符串且不能超过长度限制");
    }
    if (!present) {
        return make_error(req, "invalid_argument", "缺少 title 字段");
    }
    const cJSON *jfav = cJSON_GetObjectItemCaseSensitive(jrec, "favorite");
    if (jfav != NULL) {
        if (!cJSON_IsBool(jfav)) {
            return make_error(req, "invalid_argument", "favorite 必须是布尔值");
        }
        has_favorite = true;
    }
    if (has_id) {
        rec.created = existing.created;
        rec.favorite = has_favorite ? cJSON_IsTrue(jfav) : existing.favorite;
    } else {
        rec.favorite = has_favorite ? cJSON_IsTrue(jfav) : false;
    }
    vault_err_t err = vault_put(&rec);
    memset(&existing, 0, sizeof(existing));
    if (err != VAULT_OK) {
        memset(&rec, 0, sizeof(rec));
        return make_vault_error(req, err);
    }
    cJSON *data = record_to_json(&rec);
    memset(&rec, 0, sizeof(rec));
    if (data == NULL) {
        return make_error(req, "internal", "内存不足");
    }
    return make_ok(req, data);
}

static char *handle_delete(const cJSON *req)
{
    const cJSON *jid = cJSON_GetObjectItemCaseSensitive(req, "id");
    if (!cJSON_IsString(jid) || jid->valuestring == NULL || strlen(jid->valuestring) != VAULT_ID_MAX) {
        return make_error(req, "invalid_argument", "id 必须是 32 位十六进制字符串");
    }
    vault_err_t err = vault_delete(jid->valuestring);
    if (err != VAULT_OK) {
        return make_vault_error(req, err);
    }
    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "deleted", 1);
    return make_ok(req, data);
}

static char *handle_backup_begin(const cJSON *req)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "total", (double)vault_backup_size());
    return make_ok(req, data);
}

static char *handle_backup_chunk(const cJSON *req)
{
    int64_t offset = -1;
    int64_t len = -1;
    if (!get_int64(req, "offset", &offset) || offset < 0 ||
        !get_int64(req, "len", &len) || len < 1 || len > 768) {
        return make_error(req, "invalid_argument", "offset/len 无效（len 必须在 1 到 768 之间）");
    }
    size_t total = vault_backup_size();
    if ((uint64_t)offset + (uint64_t)len > (uint64_t)total) {
        return make_error(req, "invalid_argument", "备份范围超出总长度");
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (buf == NULL) {
        return make_error(req, "internal", "内存不足");
    }
    size_t out_len = 0;
    vault_err_t err = vault_backup_read((size_t)offset, buf, (size_t)len, &out_len);
    if (err != VAULT_OK) {
        free(buf);
        return make_vault_error(req, err);
    }
    size_t b64cap = 4 * (((size_t)len + 2) / 3) + 4;
    unsigned char *b64 = (unsigned char *)malloc(b64cap);
    if (b64 == NULL) {
        free(buf);
        return make_error(req, "internal", "内存不足");
    }
    size_t olen = 0;
    int rc = mbedtls_base64_encode(b64, b64cap, &olen, buf, out_len);
    free(buf);
    if (rc != 0) {
        free(b64);
        return make_error(req, "internal", "BASE64 编码失败");
    }
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "offset", (double)offset);
    cJSON_AddNumberToObject(data, "len", (double)out_len);
    cJSON_AddStringToObject(data, "b64", (const char *)b64);
    free(b64);
    return make_ok(req, data);
}

static char *handle_restore_begin(const cJSON *req)
{
    int64_t total = 0;
    if (!get_int64(req, "total", &total) || total < 0) {
        return make_error(req, "invalid_argument", "total 无效");
    }
    vault_err_t err = vault_restore_begin((size_t)total);
    if (err != VAULT_OK) {
        return make_vault_error(req, err);
    }
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "total", (double)total);
    return make_ok(req, data);
}

static char *handle_restore_chunk(const cJSON *req)
{
    int64_t offset = -1;
    int64_t len = -1;
    const cJSON *jb64 = cJSON_GetObjectItemCaseSensitive(req, "b64");
    if (!get_int64(req, "offset", &offset) || offset < 0 ||
        !get_int64(req, "len", &len) || len < 1 || len > 768 ||
        !cJSON_IsString(jb64) || jb64->valuestring == NULL) {
        return make_error(req, "invalid_argument", "offset/len/b64 无效");
    }
    size_t b64len = strlen(jb64->valuestring);
    if (b64len > 2048) {
        return make_error(req, "invalid_argument", "base64 数据过长");
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (buf == NULL) {
        return make_error(req, "internal", "内存不足");
    }
    size_t olen = 0;
    int rc = mbedtls_base64_decode(buf, (size_t)len, &olen,
                                   (const unsigned char *)jb64->valuestring, b64len);
    if (rc != 0 || olen != (size_t)len) {
        free(buf);
        return make_error(req, "invalid_argument", "base64 解码失败或长度不匹配");
    }
    vault_err_t err = vault_restore_write((size_t)offset, buf, (size_t)len);
    free(buf);
    if (err != VAULT_OK) {
        return make_vault_error(req, err);
    }
    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "received", (double)(offset + len));
    return make_ok(req, data);
}

static char *handle_restore_commit(const cJSON *req, bool *post_lock)
{
    vault_err_t err = vault_restore_commit();
    if (err != VAULT_OK) {
        return make_vault_error(req, err);
    }
    *post_lock = true;
    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "restored", 1);
    cJSON_AddBoolToObject(data, "locked", 1);
    return make_ok(req, data);
}

static char *handle_restore_abort(const cJSON *req)
{
    vault_restore_abort();
    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "aborted", 1);
    return make_ok(req, data);
}

char *mgmt_command_handle(mgmt_channel_t channel, const char *line, size_t len, bool *post_lock)
{
    if (post_lock == NULL) {
        return NULL;
    }
    *post_lock = false;
    if (line == NULL || len == 0 || len > MGMT_MAX_RECORD_FIELD_JSON) {
        return make_error(NULL, "invalid_argument", "请求为空或过长");
    }
    cJSON *req = cJSON_ParseWithLength(line, len);
    if (req == NULL || !cJSON_IsObject(req)) {
        cJSON_Delete(req);
        return make_error(NULL, "invalid_argument", "JSON 格式无效");
    }
    const cJSON *jcmd = cJSON_GetObjectItemCaseSensitive(req, "cmd");
    if (!cJSON_IsString(jcmd) || jcmd->valuestring == NULL) {
        char *out = make_error(req, "invalid_argument", "缺少 cmd 字段");
        cJSON_Delete(req);
        return out;
    }
    const char *cmd = jcmd->valuestring;
    app_mgmt_t need = channel == MGMT_CHANNEL_SERIAL ? APP_MGMT_SERIAL : APP_MGMT_WEB;
    if (!app_mgmt_active(need) || !vault_is_unlocked()) {
        char *out = make_error(req, "management_closed", "管理会话已结束，请回到设备解锁并重新开启管理入口");
        cJSON_Delete(req);
        return out;
    }

    bool active_cmd = strcmp(cmd, "hello") != 0 && strcmp(cmd, "ping") != 0;
    if (active_cmd) {
        (void)app_touch();
    }

    char *out = NULL;
    cJSON *data = NULL;
    if (strcmp(cmd, "hello") == 0) {
        out = handle_hello(req, channel);
    } else if (strcmp(cmd, "ping") == 0) {
        data = cJSON_CreateObject();
        cJSON_AddBoolToObject(data, "pong", 1);
        out = make_ok(req, data);
    } else if (strcmp(cmd, "list") == 0) {
        out = handle_list(req);
    } else if (strcmp(cmd, "get") == 0) {
        out = handle_get(req);
    } else if (strcmp(cmd, "save") == 0) {
        out = handle_save(req);
    } else if (strcmp(cmd, "delete") == 0) {
        out = handle_delete(req);
    } else if (strcmp(cmd, "backup_begin") == 0) {
        out = handle_backup_begin(req);
    } else if (strcmp(cmd, "backup_chunk") == 0) {
        out = handle_backup_chunk(req);
    } else if (strcmp(cmd, "restore_begin") == 0) {
        out = handle_restore_begin(req);
    } else if (strcmp(cmd, "restore_chunk") == 0) {
        out = handle_restore_chunk(req);
    } else if (strcmp(cmd, "restore_commit") == 0) {
        out = handle_restore_commit(req, post_lock);
    } else if (strcmp(cmd, "restore_abort") == 0) {
        out = handle_restore_abort(req);
    } else {
        out = make_error(req, "not_supported", "不支持该命令");
    }
    if (out == NULL) {
        out = make_error(req, "internal", "内存不足");
    }
    cJSON_Delete(req);
    if (out == NULL) {
        ESP_LOGE(TAG, "无法生成管理响应（内存不足）");
    }
    return out;
}

void mgmt_command_free(char *response)
{
    if (response != NULL) {
        cJSON_free(response);
    }
}
