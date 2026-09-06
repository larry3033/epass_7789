/*
 * screen.h - 换屏后统一屏幕尺寸（ST7789 240×320）
 *
 * UI 层不依赖具体面板驱动（nv3007/st7789），统一从这里取逻辑分辨率，
 * 后续再换屏只改本文件 + 面板驱动。
 */
#pragma once

#define EPASS_SCREEN_W   240
#define EPASS_SCREEN_H   320

/* friend.raw（扩列图）尺寸：全屏 RGB565 小端 */
#define EPASS_RAW_SIZE   (EPASS_SCREEN_W * EPASS_SCREEN_H * 2)   /* 153600 */
