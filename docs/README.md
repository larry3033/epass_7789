# EPASS 固件技术文档

本目录是 EPASS ESP32-S3 固件的技术手册。文档以当前 `main/` 源码、`main/CMakeLists.txt`、`sdkconfig.defaults` 和 `partitions.csv` 为准，描述实际实现，而不是早期设计或旧格式。

## 文档入口

- [完整索引](index.md)：按章节、任务场景、源码文件、协议、数据文件、硬件参数和故障类型导航。
- [固件技术手册](firmware-technical-manual.md)：完整系统说明、模块实现、数据流、协议、构建、调试和风险边界。
- [模块与 API 速查](module-reference.md)：按源文件索引职责、公开接口、调用关系和维护注意事项。

## 当前基线

- 芯片：ESP32-S3
- Flash：16 MB
- PSRAM：8 MB Octal，80 MHz
- 屏幕：NV3007，逻辑分辨率 142x428，RGB565
- 框架：ESP-IDF 6.0.2、LVGL 9.5、esp_lvgl_port 2.8、esp_new_jpeg 1.0.2
- 动画格式：标准 RIFF/AVI 容器，MJPEG 视频流，文件名为 `loop.avi` / `intro.avi`
- SD 挂载点：`/sd`
- 手机同步地址：`http://192.168.4.1`
- 碰一碰端口：TCP `8080`

## 阅读约定

文档中的“必须”表示固件或硬件的实际约束；“当前实现”表示代码已经如此工作，但不一定是理想设计；“风险”表示维护或安全边界，不代表该问题已经修复。

仓库中仍有部分旧文档使用 `.mjpeg` 和自定义“帧数 + JPEG”容器。那些内容是历史资料，不能作为当前 SD 文件布局或手机上传格式的依据。当前格式以 [AVI/MJPEG 章节](firmware-technical-manual.md#6-avimjpeg-动画格式与播放源) 为准。
