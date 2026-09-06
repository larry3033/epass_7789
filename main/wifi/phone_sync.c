/*
 * phone_sync.c - 手机同步：WiFi 热点 + HTTP 内容管理
 *
 * 设备作为 HTTP 服务器（AP netif，端口 80）。手机连接 epass 热点后，
 * 通过浏览器或 app 上传动画 / 扩列图，修改设备名 / 简介。
 * 进入手机同步页时启动 server 并暂停周期扫描（保证 AP 稳定服务）。
 *
 * ─── 协议（HTTP，供手机 app 实现）───
 * 基础地址（固定）：http://192.168.4.1（所有设备 AP 固定此地址；热点 SSID = "epass-<设备名>"，开放网络）
 *
 * GET  /api/status
 *   响应 JSON：
 *     { "device_name":"alice", "bio":"...", "has_friend_raw":true,
 *       "sd_mounted":true, "sd_total_kb":N, "sd_free_kb":N,
 *       "animations":["开机默认","动画1",...] }
 *
 * POST /api/anim/<目录名>?intro=0|1
 *   body = AVI 容器原始字节（RIFF/AVI，MJPEG 编码）。
 *   写入 /sd/<目录名>/{loop,intro}.avi。目录名须 percent-encoded（支持 UTF-8）。
 *   intro=1 时写入 intro.avi，否则 loop.avi。上传后自动重新扫描动画列表。
 *   校验：文件需以 RIFF/AVI 开头，否则 400 并删除文件。
 *   响应：{"ok":true,"name":"..","intro":false}
 *
 * POST /api/boot.avi
 *   body = AVI 容器原始字节（RIFF/AVI，MJPEG 编码），替换开机动画。
 *   校验：RIFF/AVI 头 + 时长 ≥3s（avih dwTotalFrames / dwMicroSecPerFrame），
 *   不达标 400 并删除文件。写入 /sd/boot/boot.avi，下次开机生效。
 *   响应：{"ok":true,"frames":N,"fps":N,"ms":N}
 *
 * POST /api/friend.raw
 *   body = 240x320 RGB565 小端，必须恰好 153600 字节，写入 /sd/friend.raw。
 *   响应：{"ok":true}
 *
 * POST /api/meta
 *   body JSON：{"name":"新设备名","bio":"新简介"}（name 或 bio 至少一项）
 *   设备名只保留 [A-Za-z0-9._-]、截断 24 字符；bio 任意 UTF-8 截断 127 字符。
 *   写入 /sd/meta.json（保留其他字段）。设备名变更需重启生效（SSID 不变）。
 *   响应：{"ok":true,"need_reboot":true,"name":"..","bio":".."}
 *
 * POST /api/reboot
 *   重启设备（设备名修改后调用）。响应后立即重启。
 */
#include "phone_sync.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <errno.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "cJSON.h"
#include "sd_card.h"
#include "anim_source.h"
#include "wifi_discovery.h"
#include "esp_lvgl_port.h"
#include "menu.h"

static const char *TAG = "phone_sync";

#define PHONE_SYNC_PORT 80
#define RECV_CHUNK      4096
#define RAW_SIZE        153600   /* 240*320*2，见 ui/screen.h EPASS_RAW_SIZE */
#define META_BUF        1024
#define BOOT_MIN_MS     3000     /* 开机动画最短时长（保证加载时间，用户定案） */
#define BOOT_MAX_BYTES  (16 * 1024 * 1024)   /* 开机动画上传上限 */

static httpd_handle_t s_server = NULL;
static bool           s_inited = false;
static char           s_bio[128] = "";

/* ---------------- 工具 ---------------- */

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* percent 解码（支持 UTF-8 多字节） */
static bool urldecode(const char *in, char *out, size_t out_size)
{
    size_t j = 0;
    for (size_t i = 0; in[i] && j < out_size - 1; i++) {
        if (in[i] == '%') {
            if (!in[i + 1] || !in[i + 2]) return false;
            unsigned int v;
            if (sscanf(in + i + 1, "%2x", &v) != 1) return false;
            out[j++] = (char)v;
            i += 2;
        } else if (in[i] == '+') {
            out[j++] = ' ';
        } else {
            out[j++] = in[i];
        }
    }
    out[j] = '\0';
    return true;
}

/* 动画目录名合法性：非空、≤32 字符、无路径穿越/分隔符/控制字符（允许中文） */
static bool valid_anim_name(const char *n)
{
    size_t len = strlen(n);
    if (len < 1 || len > 32) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)n[i];
        if (c == '/' || c == '\\' || c < 0x20) return false;
    }
    return strstr(n, "..") == NULL;
}

static void sanitize_name(const char *in, char *out, size_t out_size)
{
    size_t j = 0;
    for (size_t i = 0; in[i] && j < out_size - 1; i++) {
        char c = in[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
            out[j++] = c;
        } else {
            out[j++] = '_';
        }
    }
    out[j] = '\0';
    if (j > 24) out[24] = '\0';
}

/* ---------------- meta.json 读写（name / bio） ---------------- */

static void meta_load_bio(void)
{
    s_bio[0] = '\0';
    FILE *f = fopen("/sd/meta.json", "rb");
    if (!f) return;
    char *buf = malloc(META_BUF);
    if (buf) {
        size_t n = fread(buf, 1, META_BUF - 1, f);
        buf[n] = '\0';
        cJSON *root = cJSON_Parse(buf);
        cJSON *bio = root ? cJSON_GetObjectItem(root, "bio") : NULL;
        if (bio && cJSON_IsString(bio) && bio->valuestring) {
            strncpy(s_bio, bio->valuestring, sizeof(s_bio) - 1);
        }
        if (root) cJSON_Delete(root);
        free(buf);
    }
    fclose(f);
}

static esp_err_t meta_save(const char *name, const char *bio)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;

    /* 读取现有 meta.json 合并（保留未知字段） */
    FILE *f = fopen("/sd/meta.json", "rb");
    if (f) {
        char *buf = malloc(META_BUF);
        if (buf) {
            size_t n = fread(buf, 1, META_BUF - 1, f);
            buf[n] = '\0';
            cJSON *old = cJSON_Parse(buf);
            if (old && cJSON_IsObject(old)) {
                cJSON_Delete(root);
                root = old;
            } else if (old) {
                cJSON_Delete(old);
            }
            free(buf);
        }
        fclose(f);
    }

    if (name && name[0]) {
        cJSON_DeleteItemFromObject(root, "name");
        cJSON_AddStringToObject(root, "name", name);
    }
    if (bio) {
        cJSON_DeleteItemFromObject(root, "bio");
        cJSON_AddStringToObject(root, "bio", bio);
    }

    char *out = cJSON_PrintUnformatted(root);
    if (!out) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    cJSON_Delete(root);

    esp_err_t err = ESP_OK;
    f = fopen("/sd/meta.json", "wb");
    if (!f) {
        err = ESP_FAIL;
    } else {
        size_t len = strlen(out);
        if (fwrite(out, 1, len, f) != len) err = ESP_FAIL;
        fclose(f);
    }
    free(out);
    return err;
}

/* ---------------- 开机动画 AVI 校验 ---------------- */

/* 读 AVI avih 主头取 fps 与总帧数（RIFF 顶层流式扫描，前 64KB 内）。
 * 返回 false = 不是合法 AVI 或找不到 avih。
 * 与 avi_source_sd.c 的解析逻辑等价，独立复制避免跨模块符号耦合。 */
static bool avi_probe(const char *path, uint32_t *fps, uint32_t *frames)
{
    *fps = 0;
    *frames = 0;

    FILE *f = fopen(path, "rb");
    if (!f) return false;

    uint8_t hdr[12];
    bool ok = false;
    if (fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
        memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "AVI ", 4) == 0) {
        uint32_t riff_sz = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) |
                           ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
        long file_end = (long)8 + (long)riff_sz;
        if (file_end <= 12) file_end = 1 << 30;

        long cur = 12;
        while (cur + 8 <= file_end && cur < 65536) {
            uint8_t ch[8];
            if (fseek(f, cur, SEEK_SET) != 0 || fread(ch, 1, 8, f) != 8) break;
            uint32_t csz = (uint32_t)ch[4] | ((uint32_t)ch[5] << 8) |
                           ((uint32_t)ch[6] << 16) | ((uint32_t)ch[7] << 24);
            long payload = cur + 8;
            long next = payload + csz;
            if (csz & 1) next++;

            if (memcmp(ch, "LIST", 4) == 0 && csz >= 4) {
                uint8_t type[4];
                if (fseek(f, payload, SEEK_SET) != 0 || fread(type, 1, 4, f) != 4) break;
                if (memcmp(type, "hdrl", 4) == 0 && csz >= 12) {
                    /* avih 是 hdrl 内首个 chunk：'avih' + size + MainAVIHeader。
                     * 读 28 字节覆盖到 dwTotalFrames（头内偏移 16） */
                    uint8_t avih[28];
                    if (fseek(f, payload + 4, SEEK_SET) == 0 &&
                        fread(avih, 1, sizeof(avih), f) == sizeof(avih) &&
                        memcmp(avih, "avih", 4) == 0) {
                        uint32_t sz = (uint32_t)avih[4] | ((uint32_t)avih[5] << 8) |
                                      ((uint32_t)avih[6] << 16) | ((uint32_t)avih[7] << 24);
                        if (sz >= 20) {
                            /* dwMicroSecPerFrame @0 → fps；dwTotalFrames @16 */
                            uint32_t us = (uint32_t)avih[8] | ((uint32_t)avih[9] << 8) |
                                          ((uint32_t)avih[10] << 16) | ((uint32_t)avih[11] << 24);
                            *frames = (uint32_t)avih[24] | ((uint32_t)avih[25] << 8) |
                                      ((uint32_t)avih[26] << 16) | ((uint32_t)avih[27] << 24);
                            if (us > 0) *fps = (1000000 + us / 2) / us;
                        }
                    }
                    break;   /* hdrl 只出现一次 */
                }
            }
            cur = next;
        }
        ok = true;
    }
    fclose(f);
    return ok;
}

/* ---------------- HTTP handlers ---------------- */

static esp_err_t resp_json(httpd_req_t *req, cJSON *root)
{
    char *json = cJSON_PrintUnformatted(root);
    if (!json) return ESP_ERR_NO_MEM;
    httpd_resp_set_type(req, "application/json");
    esp_err_t r = httpd_resp_sendstr(req, json);
    free(json);
    return r;
}

static esp_err_t h_status(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;

    cJSON_AddStringToObject(root, "device_name", wifi_discovery_get_my_name());
    cJSON_AddStringToObject(root, "bio", s_bio);
    cJSON_AddBoolToObject(root, "has_friend_raw", file_exists("/sd/friend.raw"));
    cJSON_AddBoolToObject(root, "sd_mounted", sd_card_is_mounted());

    cJSON *anims = cJSON_CreateArray();
    int n = anim_source_get_count();
    for (int i = 0; i < n; i++) {
        cJSON_AddItemToArray(anims, cJSON_CreateString(anim_source_get_name(i)));
    }
    cJSON_AddItemToObject(root, "animations", anims);

    sd_card_space_t sp;
    if (sd_card_get_space(&sp)) {
        cJSON_AddNumberToObject(root, "sd_total_kb", (double)sp.total_kb);
        cJSON_AddNumberToObject(root, "sd_free_kb", (double)sp.free_kb);
    }

    esp_err_t r = resp_json(req, root);
    cJSON_Delete(root);
    return r;
}

static esp_err_t h_upload_anim(httpd_req_t *req)
{
    const char *prefix = "/api/anim/";
    const char *p = req->uri + strlen(prefix);
    const char *q = strchr(p, '?');
    size_t plen = q ? (size_t)(q - p) : strlen(p);

    char enc[64];
    if (plen == 0 || plen >= sizeof(enc)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad anim name");
        return ESP_FAIL;
    }
    memcpy(enc, p, plen);
    enc[plen] = '\0';

    char name[40];
    if (!urldecode(enc, name, sizeof(name)) || !valid_anim_name(name)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad anim name");
        return ESP_FAIL;
    }

    bool intro = false;
    char query[64];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        if (strstr(query, "intro=1") != NULL) intro = true;
    }

    if (req->content_len <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
        return ESP_FAIL;
    }

    char dir_path[96];
    snprintf(dir_path, sizeof(dir_path), "/sd/%s", name);
    if (mkdir(dir_path, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s failed: %d", dir_path, errno);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "mkdir failed");
        return ESP_FAIL;
    }
    char file_path[128];
    snprintf(file_path, sizeof(file_path), "%s/%s",
             dir_path, intro ? "intro.avi" : "loop.avi");

    FILE *f = fopen(file_path, "wb");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    char buf[RECV_CHUNK];
    int remain = req->content_len;
    while (remain > 0) {
        int n = httpd_req_recv(req, buf,
                               (size_t)remain < sizeof(buf) ? (size_t)remain : sizeof(buf));
        if (n <= 0) break;
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) break;
        remain -= n;
    }
    fclose(f);
    if (remain > 0) {
        remove(file_path);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv/write failed");
        return ESP_FAIL;
    }

    /* 校验 AVI 头：RIFF + 'AVI ' 类型，否则删除 */
    uint8_t hdr[12] = {0};
    f = fopen(file_path, "rb");
    if (f) {
        size_t rd = fread(hdr, 1, sizeof(hdr), f);
        fclose(f);
        if (rd < sizeof(hdr)) memset(hdr, 0, sizeof(hdr));  /* 文件过短，视为无效 */
    }
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "AVI ", 4) != 0) {
        remove(file_path);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a valid AVI (MJPEG) file");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "anim uploaded: %s (%s, %d B)", name, intro ? "intro" : "loop", req->content_len);

    /* 重新扫描动画列表（LVGL 锁内与 LVGL 任务互斥）并标记菜单重建 */
    lvgl_port_lock(0);
    anim_source_rescan();
    lvgl_port_unlock();
    menu_mark_anims_dirty();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddBoolToObject(root, "intro", intro);
    esp_err_t r = resp_json(req, root);
    cJSON_Delete(root);
    return r;
}

static esp_err_t h_upload_boot(httpd_req_t *req)
{
    /* 开机动画：写 /sd/boot/boot.avi，校验 RIFF/AVI + 时长 ≥3s（用户定案：
     * 开机动画必须够长以掩盖字库/UI 加载）。通过后下次开机生效。 */
    if (!sd_card_is_mounted()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SD card not mounted");
        return ESP_FAIL;
    }
    if (req->content_len <= 12 || req->content_len > BOOT_MAX_BYTES) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad boot.avi size");
        return ESP_FAIL;
    }

    if (mkdir("/sd/boot", 0755) != 0 && errno != EEXIST) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "mkdir failed");
        return ESP_FAIL;
    }

    const char *file_path = "/sd/boot/boot.avi";
    FILE *f = fopen(file_path, "wb");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    char buf[RECV_CHUNK];
    int remain = req->content_len;
    while (remain > 0) {
        int n = httpd_req_recv(req, buf,
                               (size_t)remain < sizeof(buf) ? (size_t)remain : sizeof(buf));
        if (n <= 0) break;
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) break;
        remain -= n;
    }
    fclose(f);
    if (remain > 0) {
        remove(file_path);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv/write failed");
        return ESP_FAIL;
    }

    /* 校验：RIFF/AVI 头 + 时长 ≥3s，不达标删除并拒绝 */
    uint32_t fps = 0, frames = 0;
    if (!avi_probe(file_path, &fps, &frames)) {
        remove(file_path);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a valid AVI (MJPEG) file");
        return ESP_FAIL;
    }
    uint32_t eff_fps = fps ? fps : 24;
    uint32_t ms = frames > 0 ? (uint32_t)((uint64_t)frames * 1000 / eff_fps) : 0;
    if (ms < BOOT_MIN_MS) {
        remove(file_path);
        char msg[96];
        snprintf(msg, sizeof(msg), "boot anim too short: %u ms (need >= %d)",
                 (unsigned)ms, BOOT_MIN_MS);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, msg);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "boot.avi uploaded: %d B, %u frames @ %u fps = %u ms (next boot)",
             req->content_len, frames, eff_fps, ms);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "frames", frames);
    cJSON_AddNumberToObject(root, "fps", eff_fps);
    cJSON_AddNumberToObject(root, "ms", ms);
    esp_err_t r = resp_json(req, root);
    cJSON_Delete(root);
    return r;
}

static esp_err_t h_upload_friend(httpd_req_t *req)
{
    if (req->content_len != RAW_SIZE) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "friend.raw must be 153600 bytes");
        return ESP_FAIL;
    }

    FILE *f = fopen("/sd/friend.raw", "wb");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    char buf[RECV_CHUNK];
    int remain = req->content_len;
    while (remain > 0) {
        int n = httpd_req_recv(req, buf,
                               (size_t)remain < sizeof(buf) ? (size_t)remain : sizeof(buf));
        if (n <= 0) break;
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) break;
        remain -= n;
    }
    fclose(f);
    if (remain > 0) {
        remove("/sd/friend.raw");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv/write failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "friend.raw uploaded (%d B)", req->content_len);
    menu_mark_friend_dirty();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    esp_err_t r = resp_json(req, root);
    cJSON_Delete(root);
    return r;
}

static esp_err_t h_meta(httpd_req_t *req)
{
    char body[512];
    int n = req->content_len;
    if (n <= 0 || n >= (int)sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad meta payload");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < n) {
        int r = httpd_req_recv(req, body + got, (size_t)(n - got));
        if (r <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "read body failed");
            return ESP_FAIL;
        }
        got += r;
    }
    body[n] = '\0';

    cJSON *j = cJSON_Parse(body);
    if (!j) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad json");
        return ESP_FAIL;
    }
    char name[32] = "";
    char bio[128] = "";
    bool bio_present = false;
    cJSON *it = cJSON_GetObjectItem(j, "name");
    if (it && cJSON_IsString(it) && it->valuestring) {
        strncpy(name, it->valuestring, sizeof(name) - 1);
    }
    it = cJSON_GetObjectItem(j, "bio");
    if (it && cJSON_IsString(it) && it->valuestring) {
        strncpy(bio, it->valuestring, sizeof(bio) - 1);
        bio_present = true;
    }
    cJSON_Delete(j);

    if (!name[0] && !bio_present) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "need name or bio");
        return ESP_FAIL;
    }

    bool name_changed = false;
    if (name[0]) {
        sanitize_name(name, name, sizeof(name));
        if (strcmp(name, wifi_discovery_get_my_name()) != 0) name_changed = true;
    }

    if (meta_save(name[0] ? name : NULL, bio_present ? bio : NULL) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "meta save failed");
        return ESP_FAIL;
    }
    if (bio_present) {
        /* 同步更新内存缓存，包括传入空字符串清空 bio */
        strncpy(s_bio, bio, sizeof(s_bio) - 1);
        s_bio[sizeof(s_bio) - 1] = '\0';
    }
    ESP_LOGI(TAG, "meta updated: name=%s bio=%s (reboot=%d)", name, bio, name_changed);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "need_reboot", name_changed);
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddStringToObject(root, "bio", s_bio);
    esp_err_t r = resp_json(req, root);
    cJSON_Delete(root);
    return r;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "{\"ok\":true,\"msg\":\"rebooting\"}");
    esp_restart();
    return ESP_OK;
}

/* ---------------- server 生命周期 ---------------- */

static esp_err_t register_handlers(httpd_handle_t server)
{
    /* 动画目录名走通配符匹配：/api/anim/ 下的任意子路径（esp_http_server 支持 '*'） */
    static const httpd_uri_t hs[] = {
        { .uri = "/api/status",     .method = HTTP_GET,  .handler = h_status },
        { .uri = "/api/anim/*",     .method = HTTP_POST, .handler = h_upload_anim },
        { .uri = "/api/boot.avi",   .method = HTTP_POST, .handler = h_upload_boot },
        { .uri = "/api/friend.raw", .method = HTTP_POST, .handler = h_upload_friend },
        { .uri = "/api/meta",       .method = HTTP_POST, .handler = h_meta },
        { .uri = "/api/reboot",     .method = HTTP_POST, .handler = h_reboot },
    };
    for (size_t i = 0; i < sizeof(hs) / sizeof(hs[0]); i++) {
        if (httpd_register_uri_handler(server, &hs[i]) != ESP_OK) {
            ESP_LOGE(TAG, "register handler %s failed", hs[i].uri);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t phone_sync_init(void)
{
    if (s_inited) return ESP_OK;
    meta_load_bio();
    s_inited = true;
    ESP_LOGI(TAG, "init done (bio=\"%s\")", s_bio);
    return ESP_OK;
}

esp_err_t phone_sync_start(void)
{
    if (s_server) return ESP_OK;
    if (!wifi_discovery_radio_is_enabled()) {
        ESP_LOGW(TAG, "radio off, cannot start server");
        return ESP_ERR_INVALID_STATE;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = PHONE_SYNC_PORT;
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 8;
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        s_server = NULL;
        return ESP_FAIL;
    }
    if (register_handlers(s_server) != ESP_OK) {
        httpd_stop(s_server);
        s_server = NULL;
        return ESP_FAIL;
    }

    /* 手机同步期间暂停周期扫描，保证 AP 稳定服务手机 */
    wifi_discovery_pause_scan();
    ESP_LOGI(TAG, "phone sync listening on :%d", PHONE_SYNC_PORT);
    return ESP_OK;
}

esp_err_t phone_sync_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    wifi_discovery_resume_scan();
    ESP_LOGI(TAG, "phone sync stopped");
    return ESP_OK;
}

bool phone_sync_is_running(void)
{
    return s_server != NULL;
}

int phone_sync_client_count(void)
{
    wifi_sta_list_t lst = { 0 };
    if (esp_wifi_ap_get_sta_list(&lst) == ESP_OK) {
        return lst.num;
    }
    return 0;
}

void phone_sync_get_ssid(char *buf, size_t sz)
{
    snprintf(buf, sz, "epass-%s", wifi_discovery_get_my_name());
}

void phone_sync_get_url(char *buf, size_t sz)
{
    snprintf(buf, sz, "http://192.168.4.1");   /* 固定 AP 地址 */
}

const char *phone_sync_get_bio(void)
{
    return s_bio;
}
