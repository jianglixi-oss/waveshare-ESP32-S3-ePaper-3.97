# 墨芽 ePaper Desk

面向 Waveshare ESP32-S3-ePaper-3.97（800×480）的独立固件：小智语音、录音、本地待办、书籍阅读及待机名片。

## 界面展示

以下两张为界面设计预览，非实机照片；具体布局和功能以当前固件为准。

![待机名片、待办、录音和阅读界面设计预览](docs/images/interface-concept.png)

![小智语音对话界面设计预览](docs/images/xiaozhi-concept.png)

下图为连接实际设备后截取的 Web 管理页面，已避开设备标识与个人信息。

![设备 Web 管理页面：音量、显示方向和配置备份](docs/images/web-device-settings.png)

## 当前功能

- 小智 WSS + Opus 连续对话、后台预连接、分任务采集/网络/播放。
- 本地 MCP：待办新增、分页查询、完成/恢复、删除，以及音量和页面操作。
- SD 卡录音，以开始时间命名、倒序排列、列表内回放与进度。
- TXT 阅读，支持 UTF-8/GBK/UTF-16，独立阅读历史与自动续读。
- 本地名片：姓名、公司、职位、联系方式、插画和微信二维码。
- 设备自带 Web 管理：配网、名片、文件管理、设备设置及配置备份。
- Web 优先使用家庭 Wi-Fi 局域网地址，失败时回退热点；管理 API 需要设备屏幕显示的配对码。
- 标准版本不依赖 Docker/NAS 配置服务。

## 构建

当前验证环境：ESP-IDF 5.5.4，ESP32-S3，16 MB Flash，8 MB PSRAM。

```sh
idf.py set-target esp32s3
idf.py build
idf.py -p YOUR_PORT flash monitor
```

Windows 下如源码目录含中文导致工具链问题，可将源码复制到英文路径再构建。

## SD 卡数据

书籍、录音、待办及名片图片保存在设备存储。个人录音、待办、名片和配置备份不应提交到仓库。小配置和阅读历史使用 NVS。

运行时字体可放在 SD 卡 `fonts/` 中，具体字体文件名请参阅 BSP 字体加载代码。未包含用户的 SD 卡数据或 NVS 镜像。

## Web 页面维护

源页面为 `main/web_portal.html`；修改后须同步生成 `web_portal_html.h` 与 `web_portal_gzip.h`。页面无需外部 CDN；图片在浏览器中处理后上传 1bpp 数据。

## 状态与验证范围

这是持续开发中的硬件项目。当前源码经过 ESP-IDF 编译与设备烧录；最新音频上行抖动处理、长回复逐页显示仍需实机回归。构建成功不等于所有运行路径已经通过测试。

## 来源与许可证

上层由 ink-sprout-epaper 项目定制演进；保留现有第三方组件及其许可证。第三方组件的授权范围以各目录内 LICENSE/COPYING 文件为准，本仓库不替这些组件重新授权。
