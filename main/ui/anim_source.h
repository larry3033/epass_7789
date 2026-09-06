/*
 * 动画组数据源抽象
 *
 * 实机：扫描 flash 内嵌 MJPEG 文件（或 SD 卡目录），每个条目 = 一个动画组。
 *       intro 和 loop 分两段：intro 播 1 次 → loop 无限循环。
 * UI 层（menu.c/player.c）通过本接口获取动画列表，不关心底层存储。
 */
#pragma once

#include <stdbool.h>

void anim_source_init(void);

/* 重新扫描 SD 卡动画目录（手机同步上传动画后调用；释放旧条目再扫）。
 * 需在 LVGL 锁内调用（与菜单读取互斥）。 */
void anim_source_rescan(void);

int         anim_source_get_count(void);      /* 组总数 */
const char *anim_source_get_name(int idx);    /* 组名 */
bool        anim_source_has_intro(int idx);   /* 该组是否有入场动画 */
const char *anim_source_get_path(int idx);    /* 组循环动画文件路径；NULL=无媒体 */
const char *anim_source_get_intro_path(int idx); /* 组入场动画文件路径；NULL=无入场 */
