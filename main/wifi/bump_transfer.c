/*
 * bump_transfer.c - 碰一碰交友：WiFi 文件交换
 *
 * 单向推送：发起方 STA 连入对端 AP（epass-<对端名>），通过 TCP 推送
 * 自己的 friend.raw + meta.json（均 /user 优先，/sd 回退）；接收方监听 TCP
 * 接收并写入 /user/download/<对端名>/（/user 不可用回退 /sd）。
 * 互换需对向再发起一次。
 *
 * 线程：所有网络/SD 操作在独立 worker 任务内串行执行；UI 只能查询状态。
 * 协议（小端，TCP :8080）：
 *   header: magic"EPF1" | ver=1 | file_count=2 | reserved u16 | name_len u16 | 名字
 *   每个文件: flen u8 | 文件名 | size u32
 *   payload: friend.raw → meta.json
 *   结束: 发送方 shutdown(SHUT_WR)，接收方读到 recv()==0 后回 1 字节 ACK。
 */
#include "bump_transfer.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/param.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "lwip/sockets.h"
#include "cJSON.h"

#include "wifi_discovery.h"
#include "user_storage.h"

static const char *TAG = "bump";

#define BUMP_PORT         8080
#define PROTO_MAGIC       "EPF1"
#define PROTO_VERSION     1
#define FILE_RAW_NAME     "friend.raw"
#define FILE_META_NAME    "meta.json"
#define RAW_SIZE          153600       /* 240*320*2，见 ui/screen.h EPASS_RAW_SIZE */
#define MAX_META_SIZE     32768
#define MAX_UNKNOWN_FILE_SIZE (256 * 1024)   /* 未知文件跳过时的大小上限，防恶意对端 */
#define TX_STACK          8192
#define TX_PRIO           4
#define SOCK_TIMEOUT_MS   10000
#define CONNECT_TIMEOUT_S 10
#define ASSOC_RETRIES     3
#define MAX_META_READ     8192         /* 发送方读 meta.json 上限 */

/* 事件组位 */
#define BIT_GOT_IP        (1 << 0)
#define BIT_STA_DISC      (1 << 1)

/* worker 命令 */
typedef enum {
    CMD_START_LISTEN,
    CMD_STOP_LISTEN,
    CMD_START_SEND,
} cmd_type_t;

typedef struct {
    cmd_type_t type;
    char peer_name[32];
} cmd_t;

static QueueHandle_t     s_cmd_queue = NULL;
static EventGroupHandle_t s_evg      = NULL;
static SemaphoreHandle_t s_mutex     = NULL;
static bool              s_inited    = false;

static volatile bool     s_busy           = false;
static volatile bool     s_stop_requested = false;
static int               s_listen_fd      = -1;
static bool              s_listening      = false;

static bump_status_t     s_status;

/* ---- 状态（互斥保护） ---- */

static void set_status(bump_state_t st, bool is_rx, const char *peer, const char *msg)
{
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.state = st;
    s_status.is_receiver = is_rx;
    snprintf(s_status.peer_name, sizeof(s_status.peer_name), "%s", peer ? peer : "");
    snprintf(s_status.msg, sizeof(s_status.msg), "%s", msg ? msg : "");
    if (s_mutex) xSemaphoreGive(s_mutex);
}

bump_status_t bump_transfer_get_status(void)
{
    bump_status_t out = { .state = BUMP_STATE_IDLE, .peer_name = "", .msg = "" };
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    out = s_status;
    if (s_mutex) xSemaphoreGive(s_mutex);
    return out;
}

bool bump_transfer_busy(void)
{
    return s_busy;
}

/* ---- socket 辅助 ---- */

static bool send_all(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len > 0) {
        int n = send(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool read_exact(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len > 0) {
        if (s_stop_requested) return false;
        int n = recv(fd, p, len, 0);
        if (n == 0) return false;   /* 对端关闭 */
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

/* 非阻塞 connect + select 超时，成功后恢复阻塞并设收发超时 */
static int tcp_connect_timeout(uint32_t ip, uint16_t port, int timeout_s)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port   = htons(port),
        .sin_addr   = { .s_addr = ip },
    };

    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    int cr = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    int r  = cr;   /* cr=connect 立即结果；r=最终判定（select 结果或失败=-1） */
    if (cr < 0 && errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv = { .tv_sec = timeout_s, .tv_usec = 0 };
        r = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (r == 0) {
            /* select 超时 = 连接未完成。⚠️ 原先 r 被 select 覆盖后，超时(0)会漏过
             * 下面 if(r<0)，把半连接 socket 当成功返回 → 报错误导排查、worker 白等。 */
            ESP_LOGW(TAG, "tcp connect timed out after %ds", timeout_s);
            r = -1;
        } else if (r > 0) {
            int soerr = 0;
            socklen_t elen = sizeof(soerr);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &elen);
            if (soerr != 0) {
                ESP_LOGW(TAG, "tcp connect refused: %s", strerror(soerr));
                r = -1;
            }
        } else {
            ESP_LOGW(TAG, "tcp connect select err: %s", strerror(errno));
        }
    }
    if (r < 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fl);

    struct timeval to = { .tv_sec = SOCK_TIMEOUT_MS / 1000, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));
    return fd;
}

/* ---- STA 连接 / 清理 ---- */

static esp_err_t sta_connect(const char *peer)
{
    char ssid[33];
    snprintf(ssid, sizeof(ssid), "epass-%.26s", peer);

    wifi_config_t sta = { 0 };
    strncpy((char *)sta.sta.ssid, ssid, 31);
    /* authmode OPEN，password 空 */

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &sta);
    if (err != ESP_OK) return err;

    xEventGroupClearBits(s_evg, BIT_GOT_IP | BIT_STA_DISC);

    err = esp_wifi_connect();
    /* 扫描残留可能返回 ESP_ERR_WIFI_CONN，重试几次 */
    for (int i = 0; err == ESP_ERR_WIFI_CONN && i < ASSOC_RETRIES; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        err = esp_wifi_connect();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect to %s failed: %s", ssid, esp_err_to_name(err));
        return err;
    }

    EventBits_t bits = xEventGroupWaitBits(s_evg, BIT_GOT_IP | BIT_STA_DISC,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(10000));
    if (!(bits & BIT_GOT_IP)) {
        ESP_LOGW(TAG, "no IP from %s (bits=0x%x)", ssid, bits);
        return ESP_ERR_WIFI_NOT_CONNECT;
    }
    ESP_LOGI(TAG, "associated: %s", ssid);
    return ESP_OK;
}

static void sta_cleanup(void)
{
    esp_wifi_disconnect();
    wifi_config_t zero = { 0 };
    esp_wifi_set_config(WIFI_IF_STA, &zero);
}

/* ---- 事件（STA 连接状态） ---- */

static void bump_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupSetBits(s_evg, BIT_STA_DISC);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_evg, BIT_GOT_IP);
    }
}

/* ---- meta.json 构建（发送方） ---- */

static char *build_meta_json(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "name", wifi_discovery_get_my_name());
    cJSON_AddNumberToObject(root, "version", 1);

    /* 读自己的 meta.json（/user 优先，/sd 回退），原样并入 "meta" 对象
     * （缓冲区走堆，避免占栈） */
    cJSON *meta = cJSON_CreateObject();
    FILE *f = fopen("/user/meta.json", "rb");
    if (!f) f = fopen("/sd/meta.json", "rb");
    if (f) {
        char *buf = heap_caps_malloc(MAX_META_READ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            size_t n = fread(buf, 1, MAX_META_READ - 1, f);
            buf[n] = '\0';
            cJSON *m = cJSON_Parse(buf);
            if (m && cJSON_IsObject(m)) {
                cJSON_Delete(meta);
                meta = m;
            } else if (m) {
                cJSON_Delete(m);
            }
            free(buf);
        }
        fclose(f);
    }
    cJSON_AddItemToObject(root, "meta", meta);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/* ---- SD 写入（接收方） ---- */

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

static bool ensure_dir(const char *path)
{
    if (mkdir(path, 0755) == 0) return true;
    if (errno == EEXIST) return true;
    ESP_LOGW(TAG, "mkdir %s failed: %d", path, errno);
    return false;
}

static bool write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        ESP_LOGW(TAG, "fopen %s failed", path);
        return false;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    if (!ok) ESP_LOGW(TAG, "fwrite %s short", path);
    return ok;
}

/* ---- 发送方 ---- */

static bool send_header_and_desc(int fd, size_t meta_len)
{
    const char *name = wifi_discovery_get_my_name();
    size_t name_len = strlen(name);

    uint8_t hdr[10];
    memcpy(hdr, PROTO_MAGIC, 4);
    hdr[4] = PROTO_VERSION;
    hdr[5] = 2;                     /* friend.raw + meta.json */
    hdr[6] = 0; hdr[7] = 0;
    hdr[8] = (uint8_t)(name_len & 0xFF);
    hdr[9] = (uint8_t)((name_len >> 8) & 0xFF);
    if (!send_all(fd, hdr, sizeof(hdr))) return false;
    if (name_len && !send_all(fd, name, name_len)) return false;

    /* friend.raw 描述符 */
    uint8_t d1[1 + 10 + 4];
    d1[0] = 10;
    memcpy(d1 + 1, FILE_RAW_NAME, 10);
    uint32_t sz = RAW_SIZE;
    d1[11] = sz & 0xFF; d1[12] = (sz >> 8) & 0xFF;
    d1[13] = (sz >> 16) & 0xFF; d1[14] = (sz >> 24) & 0xFF;
    if (!send_all(fd, d1, sizeof(d1))) return false;

    /* meta.json 描述符 */
    uint8_t d2[1 + 9 + 4];
    d2[0] = 9;
    memcpy(d2 + 1, FILE_META_NAME, 9);
    uint32_t ms = (uint32_t)meta_len;
    d2[10] = ms & 0xFF; d2[11] = (ms >> 8) & 0xFF;
    d2[12] = (ms >> 16) & 0xFF; d2[13] = (ms >> 24) & 0xFF;
    if (!send_all(fd, d2, sizeof(d2))) return false;

    return true;
}

static bool send_file_stream(int fd, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[4096];
    bool ok = true;
    while (!feof(f) && ok) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n > 0 && !send_all(fd, buf, n)) ok = false;
    }
    fclose(f);
    return ok;
}

static void handle_send(const char *peer)
{
    int fd = -1;
    char *meta = NULL;
    size_t meta_len = 0;
    bool scan_paused = false;
    bool sta_active = false;
    bool ap_changed = false;

    s_busy = true;
    s_stop_requested = false;
    set_status(BUMP_STATE_SENDING, false, peer, "发送中");

    /* 扩列图：/user 优先，/sd 回退（2026-09-07 迁移，无 SD 也能碰一碰） */
    const char *raw_path = NULL;
    struct stat st;
    if (stat("/user/friend.raw", &st) == 0 && st.st_size == (off_t)RAW_SIZE) {
        raw_path = "/user/friend.raw";
    } else if (stat("/sd/friend.raw", &st) == 0 && st.st_size == (off_t)RAW_SIZE) {
        raw_path = "/sd/friend.raw";
    }
    if (!raw_path) {
        set_status(BUMP_STATE_DONE_ERR, false, peer, "无扩列图");
        goto finish;
    }

    wifi_discovery_pause_scan();
    scan_paused = true;

    meta = build_meta_json();
    if (!meta) {
        set_status(BUMP_STATE_DONE_ERR, false, peer, "数据无效");
        goto finish;
    }
    meta_len = strlen(meta);

    if (sta_connect(peer) != ESP_OK) {
        set_status(BUMP_STATE_DONE_ERR, false, peer, "连接失败");
        goto finish;
    }
    sta_active = true;

    /* 固定子网 192.168.4.1 下，本机 AP 与对端同网段会让 lwip 把对端 IP
     * 路由回本机 AP（"发给自己"）。传输期间把本机 AP 临时改到备用子网，
     * 保证到对端 192.168.4.1 的流量走 STA；发送完恢复。 */
    wifi_discovery_ap_use_bump_subnet();
    ap_changed = true;

    esp_netif_t *sta = wifi_discovery_get_sta_netif();
    esp_netif_ip_info_t ip;
    if (!sta || esp_netif_get_ip_info(sta, &ip) != ESP_OK || ip.gw.addr == 0) {
        set_status(BUMP_STATE_DONE_ERR, false, peer, "连接失败");
        goto finish;
    }

    fd = tcp_connect_timeout(ip.gw.addr, BUMP_PORT, CONNECT_TIMEOUT_S);
    if (fd < 0) {
        set_status(BUMP_STATE_DONE_ERR, false, peer, "对方未开启碰一碰");
        goto finish;
    }
    ESP_LOGI(TAG, "tcp connected to %s (gw=%u.%u.%u.%u)",
             peer, (ip.gw.addr >> 0) & 0xFF, (ip.gw.addr >> 8) & 0xFF,
             (ip.gw.addr >> 16) & 0xFF, (ip.gw.addr >> 24) & 0xFF);

    if (!send_header_and_desc(fd, meta_len) ||
        !send_file_stream(fd, raw_path) ||
        !send_all(fd, meta, meta_len)) {
        ESP_LOGW(TAG, "tx send failed errno=%d", errno);
        set_status(BUMP_STATE_DONE_ERR, false, peer, "发送失败");
        goto finish;
    }
    ESP_LOGI(TAG, "tx sent header+raw+meta (meta=%u)", (unsigned)meta_len);

    shutdown(fd, SHUT_WR);

    uint8_t ack = 0xFF;
    if (read_exact(fd, &ack, 1)) {
        ESP_LOGI(TAG, "tx ack=%u", ack);
        if (ack == 0x00)      set_status(BUMP_STATE_DONE_OK,  false, peer, "发送成功");
        else if (ack == 0x01) set_status(BUMP_STATE_DONE_ERR, false, peer, "对方写入失败");
        else                  set_status(BUMP_STATE_DONE_ERR, false, peer, "对方校验失败");
    } else {
        /* ACK 丢失但数据已送达 */
        ESP_LOGW(TAG, "tx ack read failed errno=%d", errno);
        set_status(BUMP_STATE_DONE_OK, false, peer, "发送成功(未确认)");
    }

finish:
    if (fd >= 0) close(fd);
    if (meta) free(meta);
    if (sta_active) sta_cleanup();
    if (ap_changed) wifi_discovery_ap_restore_subnet();
    if (scan_paused) wifi_discovery_resume_scan();
    s_busy = false;
}

/* ---- 接收方 ---- */

static void handle_receive(int fd)
{
    bool scan_paused = false;
    uint8_t ack = 0x02;               /* 默认：数据无效 */
    char peer[32] = "";
    uint8_t *raw_buf = NULL;
    uint8_t *meta_buf = NULL;
    uint32_t meta_len = 0;

    s_busy = true;
    s_stop_requested = false;
    set_status(BUMP_STATE_RECEIVING, true, "", "接收中");

    /* 接收期间锁 radio（AP 稳定服务），暂停扫描 */
    wifi_discovery_pause_scan();
    scan_paused = true;

    struct timeval to = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof(to));
    /* ⚠️ 发送也要超时：结尾 1 字节 ACK 是阻塞 send，若对端窗口填满不再读、
     * 无 SNDTIMEO 会永久阻塞 → 挂死唯一 worker 任务（碰一碰此后全程"忙碌中"）。 */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));

    uint8_t hdr[10];
    if (!read_exact(fd, hdr, sizeof(hdr))) { ESP_LOGW(TAG, "rx fail@hdr errno=%d", errno); goto out; }
    if (memcmp(hdr, PROTO_MAGIC, 4) != 0 || hdr[4] != PROTO_VERSION) {
        ESP_LOGW(TAG, "rx bad magic");
        set_status(BUMP_STATE_DONE_ERR, true, "", "协议错误");
        goto out;
    }
    uint8_t file_count = hdr[5];
    if (file_count == 0 || file_count > 4) { ESP_LOGW(TAG, "rx bad file_count=%u", file_count); goto out; }
    uint16_t name_len = (uint16_t)(hdr[8] | ((uint16_t)hdr[9] << 8));
    if (name_len >= sizeof(peer)) { ESP_LOGW(TAG, "rx bad name_len=%u", name_len); goto out; }
    if (name_len && !read_exact(fd, peer, name_len)) { ESP_LOGW(TAG, "rx fail@peer errno=%d", errno); goto out; }
    peer[name_len] = '\0';
    ESP_LOGI(TAG, "rx header ok from=%s count=%u", peer, file_count);

    bool raw_found = false, meta_found = false;
    uint32_t raw_size = 0;

    /* 协议布局：发送方先发全部文件描述符（flen|文件名|size），再按序发各文件 payload。
     * 之前这里按"描述符+payload 交替"解析，与发送方"描述符×2 后跟 payload×2"错位：
     * 读 friend.raw payload 时把 d2(meta 描述符) 吞成了 raw 开头，随后把像素数据
     * 当 flen 读 → ack=2。必须先收完所有描述符，再收 payload。 */
    struct {
        char     name[32];
        uint32_t size;
    } descs[4];

    for (int i = 0; i < file_count; i++) {
        uint8_t flen;
        if (!read_exact(fd, &flen, 1)) { ESP_LOGW(TAG, "rx fail@flen errno=%d", errno); goto out; }
        if (flen >= sizeof(descs[i].name)) { ESP_LOGW(TAG, "rx bad fname len %u", flen); goto out; }
        if (!read_exact(fd, descs[i].name, flen)) { ESP_LOGW(TAG, "rx fail@fname errno=%d", errno); goto out; }
        descs[i].name[flen] = '\0';

        uint8_t szb[4];
        if (!read_exact(fd, szb, 4)) { ESP_LOGW(TAG, "rx fail@szb errno=%d", errno); goto out; }
        descs[i].size = (uint32_t)(szb[0] | ((uint32_t)szb[1] << 8) |
                                   ((uint32_t)szb[2] << 16) | ((uint32_t)szb[3] << 24));

        ESP_LOGI(TAG, "rx desc \"%s\" size=%u", descs[i].name, (unsigned)descs[i].size);

        if (strcmp(descs[i].name, FILE_RAW_NAME) == 0) {
            raw_found = true;
            raw_size  = descs[i].size;
        } else if (strcmp(descs[i].name, FILE_META_NAME) == 0) {
            meta_found = true;
            meta_len   = descs[i].size;
        }
    }

    /* 描述符收完后，按发送顺序读取各文件 payload。
     * ⚠️ 每个文件 size 必须在 malloc 前校验上限，否则恶意对端可声明超大 size
     * 触发大 malloc + 阻塞读，挂死唯一 worker 任务（碰一碰此后全程"忙碌中"）。 */
    for (int i = 0; i < file_count; i++) {
        const char *fname = descs[i].name;
        uint32_t fsize = descs[i].size;

        if (strcmp(fname, FILE_RAW_NAME) == 0) {
            /* friend.raw 必须恰好 RAW_SIZE，提前校验避免无意义的大 malloc */
            if (fsize != RAW_SIZE) {
                ESP_LOGW(TAG, "rx bad raw size %u (expect %u)", (unsigned)fsize, (unsigned)RAW_SIZE);
                set_status(BUMP_STATE_DONE_ERR, true, peer, "数据无效");
                goto out;
            }
            raw_buf = heap_caps_malloc(fsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!raw_buf) { ESP_LOGW(TAG, "rx raw malloc fail size=%u", (unsigned)fsize); goto out; }
            if (!read_exact(fd, raw_buf, fsize)) { ESP_LOGW(TAG, "rx fail@raw errno=%d", errno); goto out; }
            ESP_LOGI(TAG, "rx raw read %u ok", (unsigned)fsize);
        } else if (strcmp(fname, FILE_META_NAME) == 0) {
            if (fsize > MAX_META_SIZE) { ESP_LOGW(TAG, "rx meta too big %u", (unsigned)fsize); goto out; }
            meta_buf = heap_caps_malloc(fsize ? fsize : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!meta_buf) { ESP_LOGW(TAG, "rx meta malloc fail"); goto out; }
            if (!read_exact(fd, meta_buf, fsize)) { ESP_LOGW(TAG, "rx fail@meta errno=%d", errno); goto out; }
            ESP_LOGI(TAG, "rx meta read %u ok", (unsigned)fsize);
        } else {
            /* 未知文件：跳过，但限制大小防恶意对端 */
            if (fsize > MAX_UNKNOWN_FILE_SIZE) {
                ESP_LOGW(TAG, "rx unknown file too big %u", (unsigned)fsize);
                goto out;
            }
            uint8_t *tmp = malloc(fsize ? fsize : 1);
            if (!tmp) { ESP_LOGW(TAG, "rx skip malloc fail"); goto out; }
            if (!read_exact(fd, tmp, fsize)) { ESP_LOGW(TAG, "rx fail@skip errno=%d", errno); free(tmp); goto out; }
            free(tmp);
        }
    }

    /* 校验 */
    if (!raw_found || raw_size != RAW_SIZE) {
        ESP_LOGW(TAG, "rx bad raw: found=%d size=%u", raw_found, (unsigned)raw_size);
        set_status(BUMP_STATE_DONE_ERR, true, peer, "数据无效");
        goto out;
    }
    if (meta_found) {
        cJSON *j = cJSON_ParseWithLength((const char *)meta_buf, meta_len);
        if (!j) {
            ESP_LOGW(TAG, "rx bad meta json");
            set_status(BUMP_STATE_DONE_ERR, true, peer, "数据无效");
            goto out;
        }
        cJSON_Delete(j);
    }

    /* 写入 /user/download/<sanitized>/（/user 不可用回退 /sd） */
    char sanitized[32];
    sanitize_name(peer, sanitized, sizeof(sanitized));
    const char *dl_root = user_storage_is_mounted() ? "/user/download" : "/sd/download";
    char dir_path[96];
    snprintf(dir_path, sizeof(dir_path), "%s", dl_root);
    if (!ensure_dir(dir_path)) {
        set_status(BUMP_STATE_DONE_ERR, true, peer, "写入失败");
        goto out;
    }
    snprintf(dir_path, sizeof(dir_path), "%s/%s", dl_root, sanitized);
    if (!ensure_dir(dir_path)) {
        set_status(BUMP_STATE_DONE_ERR, true, peer, "写入失败");
        goto out;
    }

    char file_path[128];
    snprintf(file_path, sizeof(file_path), "%s/%s/%s", dl_root, sanitized, FILE_RAW_NAME);
    if (!write_file(file_path, raw_buf, RAW_SIZE)) {
        set_status(BUMP_STATE_DONE_ERR, true, peer, "写入失败");
        goto out;
    }
    if (meta_found) {
        snprintf(file_path, sizeof(file_path), "%s/%s/%s", dl_root, sanitized, FILE_META_NAME);
        if (!write_file(file_path, meta_buf, meta_len)) {
            ESP_LOGW(TAG, "meta.json 写入失败，但 friend.raw 已保存");
        }
    }

    ack = 0x00;
    set_status(BUMP_STATE_DONE_OK, true, peer, "已收到");
    ESP_LOGI(TAG, "received from %s -> %s/%s/", peer, dl_root, sanitized);

out:
    if (ack != 0x00) ESP_LOGW(TAG, "rx abort ack=%u errno=%d", ack, errno);
    if (raw_buf)  heap_caps_free(raw_buf);
    if (meta_buf) heap_caps_free(meta_buf);
    /* 中途异常且未设明确错误时给通用提示 */
    if (ack != 0x00) {
        bump_status_t cur = bump_transfer_get_status();
        if (cur.state == BUMP_STATE_RECEIVING) {
            set_status(BUMP_STATE_DONE_ERR, true, peer, "接收失败");
        }
    }
    if (fd >= 0) {
        uint8_t snd = ack;
        send(fd, &snd, 1, 0);
        close(fd);
    }
    if (scan_paused) wifi_discovery_resume_scan();
    s_busy = false;
}

/* ---- 监听 ---- */

static void start_listener(void)
{
    if (s_listening) return;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port   = htons(BUMP_PORT),
        .sin_addr   = { .s_addr = htonl(INADDR_ANY) },
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 4) != 0) {
        ESP_LOGW(TAG, "listen :%d failed", BUMP_PORT);
        close(fd);
        return;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    s_listen_fd = fd;
    s_listening = true;
    set_status(BUMP_STATE_IDLE, true, "", "监听中");
    ESP_LOGI(TAG, "listening on :%d", BUMP_PORT);
}

static void stop_listener(void)
{
    if (s_listen_fd >= 0) {
        close(s_listen_fd);
        s_listen_fd = -1;
    }
    s_listening = false;
    if (!s_busy) {
        set_status(BUMP_STATE_IDLE, false, "", "就绪");
    }
}

/* ---- worker 任务 ---- */

static void worker_task(void *arg)
{
    (void)arg;
    cmd_t cmd;
    while (1) {
        if (xQueueReceive(s_cmd_queue, &cmd, pdMS_TO_TICKS(100)) == pdTRUE) {
            switch (cmd.type) {
            case CMD_START_LISTEN:
                s_stop_requested = false;
                start_listener();
                break;
            case CMD_STOP_LISTEN:
                stop_listener();
                break;
            case CMD_START_SEND:
                if (!s_busy) {
                    s_stop_requested = false;
                    handle_send(cmd.peer_name);
                }
                break;
            }
        }
        /* 监听中且空闲：接受新连接 */
        if (s_listening && !s_busy && s_listen_fd >= 0) {
            int cfd = accept(s_listen_fd, NULL, NULL);
            if (cfd >= 0) {
                s_stop_requested = false;
                handle_receive(cfd);
            }
        }
    }
}

/* ---- 公开 API ---- */

esp_err_t bump_transfer_init(void)
{
    if (s_inited) return ESP_OK;

    s_cmd_queue = xQueueCreate(4, sizeof(cmd_t));
    s_evg = xEventGroupCreate();
    s_mutex = xSemaphoreCreateMutex();
    if (!s_cmd_queue || !s_evg || !s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                               bump_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                               bump_event_handler, NULL);

    if (xTaskCreate(worker_task, "bump", TX_STACK, NULL, TX_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_inited = true;
    set_status(BUMP_STATE_IDLE, false, "", "就绪");
    return ESP_OK;
}

void bump_transfer_start_listen(void)
{
    if (!s_inited) return;
    cmd_t c = { .type = CMD_START_LISTEN };
    xQueueSend(s_cmd_queue, &c, 0);
}

void bump_transfer_stop_listen(void)
{
    if (!s_inited) return;
    s_stop_requested = true;
    cmd_t c = { .type = CMD_STOP_LISTEN };
    xQueueSend(s_cmd_queue, &c, 0);
}

esp_err_t bump_transfer_start_send(const char *peer_name)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (s_busy) return ESP_ERR_INVALID_STATE;

    cmd_t c = { .type = CMD_START_SEND };
    strncpy(c.peer_name, peer_name, sizeof(c.peer_name) - 1);
    c.peer_name[sizeof(c.peer_name) - 1] = '\0';
    if (xQueueSend(s_cmd_queue, &c, 0) != pdTRUE) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
