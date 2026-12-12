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
 * 本函数播放开机动画（/user/boot/boot.avi → /sd/boot/boot.avi → 内嵌默认，
 * 逐级回退，均含 ≥3s 校验）→ 播完返回，随后启动正式循环动画。
 * 播放期间锁死按键，返回时解锁。内部自管 LVGL 锁，勿在持锁状态调用。
 *
 * @param start_main_cb 播完时、撤除 boot 层之前调用的回调（传 player_start：
 *        主播放器在 boot img 之下起播，首帧呈现后再撤 boot 层，避免切换
 *        间隙渲染出白底帧闪烁）。NULL 则保持旧行为（返回后由调用方启动）。
 */
void boot_anim_play(void (*start_main_cb)(void));

#ifdef __cplusplus
}
#endif
