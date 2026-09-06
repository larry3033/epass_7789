/*
 * settings_store.h - NVS 配置持久化
 *
 * 所有用户可修改的设置都通过此模块读写 NVS，
 * 确保断电重启后设置不丢失。
 *
 * 命名空间: "epass"  分区: nvs (24 KB at 0x9000)
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 开机调用一次，打开 NVS 句柄（NVS 已在 app_main 中初始化） */
void settings_store_init(void);

/* ---- 保存（每次设置变更立即调用，write-through） ---- */

void settings_save_anim_idx(int idx);
void settings_save_friend_style(int s);
void settings_save_friend_color(int c);
void settings_save_friend_dist(int d);
void settings_save_friend_enabled(bool en);
void settings_save_rf_enabled(bool en);       /* 无线射频电源开关，写入 "rf_enabled" */
void settings_save_brightness_pct(int pct);   /* 1-100，写入 "bl_pct" */
void settings_save_dbg_perf(bool on);
void settings_save_dbg_anim(bool on);
void settings_save_dbg_mem(bool on);

/* ---- 加载（开机调用一次，传入默认值） ---- */

int  settings_load_anim_idx(int default_val);
int  settings_load_friend_style(int default_val);
int  settings_load_friend_color(int default_val);
int  settings_load_friend_dist(int default_val);
bool settings_load_friend_enabled(bool default_val);
bool settings_load_rf_enabled(bool default_val);      /* 默认 true（首启动射频开启） */
int  settings_load_brightness_pct(int default_pct);   /* 1-100；兼容旧版档位索引自动迁移 */
bool settings_load_dbg_perf(bool default_val);
bool settings_load_dbg_anim(bool default_val);
bool settings_load_dbg_mem(bool default_val);

#ifdef __cplusplus
}
#endif
