/*
 * boot_anim.h - 开机动画（系统加载完成后播放）
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 播放开机动画（阻塞直到播完）
 *
 * 在 app_init 完成全部加载（字体/UI 构建）之后调用：白屏等待加载 →
 * 本函数播放开机动画（SD /sd/boot/boot.avi 优先，含 ≥3s 校验，
 * 否则 flash 默认）→ 播完返回，随后启动正式循环动画。
 * 播放期间锁死按键，返回时解锁。内部自管 LVGL 锁，勿在持锁状态调用。
 */
void boot_anim_play(void);

#ifdef __cplusplus
}
#endif
