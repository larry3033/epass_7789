/*
 * font_loader.h - 字体加载器
 *
 * 字体来源：SD 卡 /sd/fonts/ 下任一 .ttf 优先，否则 flash 内嵌 APHT.ttf。
 * 加载结果填充 app.c 的 s_font_small(16px) / s_font_big(24px) 包装。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 加载字体（SD 优先，flash 内嵌 APHT.ttf 兜底）
 *
 * 填充 app.c 的可变字体包装 s_font_small/s_font_big，之后
 * app_font_small()/app_font_big() 即可取用。可重复调用（幂等：重复
 * 创建两份 Tiny TTF，旧的随任务生命周期常驻，故实际只调一次）。
 *
 * @return true 成功；false 两档字号任一创建失败（UI 将退回 LVGL 默认字体）
 */
bool font_loader_init(void);

/** 当前字体来源描述（"flash:APHT.ttf" 或 SD 路径），日志/调试用 */
const char *font_loader_source(void);

#ifdef __cplusplus
}
#endif
