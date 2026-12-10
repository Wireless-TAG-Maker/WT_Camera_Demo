# Wireless-Tag TINY 工厂固件

每块板有独立的 ESP-IDF 工程、配置和固件。本仓库包含三个板型的引脚定义、外设驱动和媒体处理源码。安装 ESP-IDF v6.1 后即可从本仓库编译。

| 工程目录 | 固件运行芯片 | 默认功能 |
| --- | --- | --- |
| `WT9932P4-TINY/` | ESP32-P4 v1.x，最低 v1.0 | SC2336 实时预览、拍照、录像与延时摄影、SD 文件与图片浏览、ST7102 显示、ST7123 触摸、RGB 调色 |
| `WT9932P4C61-TINY/` | ESP32-P4，最低 v3.1 | P4 外设测试，加板载 ESP32-C61 的 Wi-Fi 配网、连接状态和网络时间 |
| `WT9932S31-TINY/` | ESP32-S31 | GC2145 采集、SD 卡检测、SW2 与 RGB 诊断、J1 的 MJPEG UVC 和 CDC ACM |

## 编译固件

### 1. 准备 ESP-IDF

以下命令使用 WSL 或 Linux 的 Bash，起始目录为本仓库根目录 `wt_factory/`。先安装 ESP-IDF v6.1 及其工具链。每次打开新终端后，载入本机安装目录中的 `export.sh` 并确认版本。下例使用本项目的 WSL 安装路径。

```bash
source "$HOME/.espressif/v6.1.0/esp-idf/export.sh"
idf.py --version
```

### 2. 选择板型并编译

从仓库根目录选择对应的一行执行。`-C` 指向该板的独立工程，构建系统根据仓库内的板型定义选择芯片目标。WT9932P4C61-TINY 构建的是 P4 主控固件，ESP32-S31 在 IDF v6.1 中需要 `--preview`。

```bash
idf.py -C WT9932P4-TINY build
idf.py -C WT9932P4C61-TINY build
idf.py --preview -C WT9932S31-TINY build
```

首次构建时，ESP-IDF 组件管理器会按该板的 `dependencies.lock` 解析依赖，从乐鑫组件仓库获取所需的组件（如 `esp_video`、LVGL、TinyUSB 或 ESP-Hosted）。缺少本地缓存时需要联网。

默认配置即可编译。需要切换相机模式或启用 S31 录像时，将对应命令末尾的 `build` 换成 `menuconfig`，保存退出后再执行原构建命令。修改只写入所选板型的 `sdkconfig`。

### 3. 找到编译产物

| 工程 | 应用固件（相对仓库根目录） |
| --- | --- |
| WT9932P4-TINY | `WT9932P4-TINY/build/wt9932p4_tiny_factory.bin` |
| WT9932P4C61-TINY | `WT9932P4C61-TINY/build/wt9932p4c61_tiny_factory.bin` |
| WT9932S31-TINY | `WT9932S31-TINY/build/wt9932s31_tiny_factory.bin` |

每块板的 `build/flasher_args.json` 列出 bootloader、分区表和应用镜像的文件与烧录地址。三个工程均使用 16 MiB Flash 和 4 MiB factory 应用分区。两款 P4 支持的芯片修订范围不同，烧录时使用同一板型目录下的一套镜像。

## 工程目录解析

```text
wt_factory/
├── WT9932P4-TINY/         P4 工程，main/ 启动共用的 P4 工厂界面
├── WT9932P4C61-TINY/      P4 主控工程，main/ 增加 C61 配网、DNS、HTTP 和配网页
├── WT9932S31-TINY/        S31 工程，main/ 管理 DVP 采集、可选录像和 USB CDC 命令
├── components/
│   ├── wt_bsp/            板级支持。boards/ 定义三块板的引脚和外设，features/ 提供对应驱动
│   ├── factory_io/        三板共用的 SD 卡挂载、容量查询和 RGB 灯控制
│   ├── factory_p4/        两款 P4 的显示、触摸、相机预览、PPA 缩放和界面资源
│   ├── factory_video/     S31 和启用 UVC 的 P4 使用的 JPEG 编码与 USB 视频接口
│   ├── media_jpeg_encoder/ 硬件 JPEG 编码
│   ├── media_avi/         两款 P4 和 S31 共用的 MJPEG AVI 封装
│   └── wt_pipeline/       编码和封装组件共用的媒体帧及处理接口
└── cmake/                 共用构建入口、默认配置和 Flash 分区表
```

**单板工程入口。** 每个板型目录的 `CMakeLists.txt` 指定板型并加载 `cmake/factory.cmake`，应用从该板 `main/main.c` 的 `app_main()` 启动。修改 P4 共用界面从 `components/factory_p4/` 入手，修改手机配网页编辑 `WT9932P4C61-TINY/main/portal.html`，修改 S31 录像逻辑编辑 `WT9932S31-TINY/main/recorder.c`。

**默认配置。** 首次生成一块板的 `sdkconfig` 时，构建系统依次加载 `components/wt_bsp/boards/<板型>/sdkconfig.defaults`、`cmake/sdkconfig.common`、两款 P4 专用的 `cmake/sdkconfig.p4`，最后加载该工程自己的 `sdkconfig.defaults`。三板共用的分区表在 `cmake/partitions.csv`。

**USB 视频。** `factory_video` 借用相机 DMA 帧进行硬件 JPEG 编码，USB 异步传输使用独立缓冲区。USB VID/PID 在 `menuconfig` 的 `Factory USB device` 中配置，默认使用 TinyUSB 开发标识。S31 启用录像后会编入仓库内的 `media_avi` 组件。

**构建生成目录。** 每个工程各自生成 `sdkconfig`、`managed_components/` 和 `build/`，分别保存本地配置、下载的组件和构建产物。复制到其他工作目录时，保持板型目录、`components/` 和 `cmake/` 的相对位置即可。

## 两款 P4

两款 P4 开机时先在白底中央显示启明云端 Logo，同时探测 SD 卡和触摸。Logo 按屏宽的约 62% 等比显示，原色至少停留 1 秒，再用 400 ms 变暗、650 ms 淡出，随后进入厂测首页。启动图跟随本机保存的语言，英文模式使用 Wireless-Tag 英文图稿。两份启动图均来自 Carplay-P4X-TINY 项目提供的品牌原图，固件直接从 Flash 读取本仓库的像素资源。

首页右上角的语言按钮显示可切换的语言。点 **EN** 切换到英文，点 **中文** 切回简体中文。首页、全屏相机、SD 文件浏览和无线详情共用此设置，选择会立即生效并保存到 NVS。首次启动默认用中文；可在 `menuconfig → Component config → P4 factory → Use English as the initial display language` 修改出厂默认值。

**视觉监控（Vision monitor）** 默认从 SC2336 的 1920×1080 画幅中截取最大的居中 4∶3 窗口。保留完整 1080 行，左右各裁 240 列。首页取景框为 360×270，右下角的「全屏」以白色扩展图标和轻透底色叠在实时画面上。点取景框任意位置，将相同构图顺时针旋转，铺满 480×640 屏幕。全屏时用底部模式栏切换拍照、录像和延时摄影。待机取景时，点一次左上角返回键即可回到厂测首页。首页左上角使用启明云端官网的透明标志。[公司标志来源](https://www.wireless-tag.com/p-about.html)

| 屏幕预览档位 | 传感器输出 | 进入缩放的窗口 |
| --- | --- | --- |
| 两款 P4 默认 | 1920×1080 RAW8，30 FPS | 1440×1080 |
| WT9932P4C61-TINY 可选高速档 | 1280×720 RAW10，60 FPS；传感器中央取景 | 960×720 |

WT9932P4C61-TINY 在 ISP 输出 RGB565 缓冲前完成裁剪；WT9932P4-TINY 由 PPA 从整帧选取相同窗口。PPA 将该窗口缩至首页取景框尺寸。全屏使用两级缩放以适应 PPA 的 1/16 比例步长。PPA 先生成 540×405 中间图，再将左右两半各自旋转并铺到上下两个 480×320 区域，无需拉伸画面或额外裁去边缘。LVGL 负责触摸和界面更新，三个屏幕缓冲按 DPI 帧完成事件轮换。首页 FPS 统计屏幕实际显示的新相机帧，USB 视频配置下则统计采集帧。串口的 `Preview dashboard` 和 `Preview fullscreen` 同时记录显示 FPS、CSI 取帧率和 DPI 扫描频率。

WT9932P4C61-TINY 可在 `menuconfig → Component config → P4 factory` 启用 `WT_FACTORY_P4_PREVIEW_720P60`，切换到视野较窄的高速档。高速档沿用 Geekheart 的 SC2336 720p60 时序，初始曝光限制为 744 行，随后使用自动曝光。该档位的屏幕像素时钟为 32 MHz。

**RGB 调色（RGB mixer）** 的三个滑块分别控制 0 至 255 的通道亮度，色块、十六进制颜色和通道数值随成功写入的灯色同步。**存储卡（Storage）** 以十进制 GB 显示 SD 卡总容量和可用容量，保留一位小数（1 GB = 1,000,000,000 字节）。进度条显示已用比例。SD 挂载失败时保留卡上数据。启动时分别探测 DSI 屏、触摸、相机和 SD 卡。为避免空屏座阻塞其余检测，ST7102 的 DSI 读 ID 在 200 ms 后超时。

| 启动检测 | RGB |
| --- | --- |
| 屏、相机、SD 均可用 | P4-TINY 熄灭，P4C61-TINY 绿色 |
| 三者均不可用 | 红色 |
| 屏幕缺失 | 粉色 |
| 摄像头缺失或持续无帧 | 蓝色 |
| SD 卡缺失 | 黄色 |

多项故障按表中顺序显示。在对应工程的 `menuconfig → Component config → P4 factory` 中启用 `WT_FACTORY_P4_UVC`，可通过 HUSB 输出全视野的 1920×1080 MJPEG 视频。此时屏幕保留诊断和调色界面，CSI 由 USB 视频路径独占。

### 全屏相机和 SD 文件浏览

点首页取景框进入 480×640 全屏相机，首次进入拍照模式。底栏可点选或左右滑动切换模式。右上角齿轮打开当前模式的参数，点选即生效并存入该板的 NVS，重启后按模式恢复。

| 模式 | 开始倒计时 | 拍摄时长 | 帧间隔 |
| --- | --- | --- | --- |
| 拍照 | **关**、3、5、10 秒 | — | — |
| 录像 | **关**、3、5、10 秒 | **不限**、30 秒、1 分、5 分 | — |
| 延时摄影 | **关**、3、5、10 秒 | **不限**、5 分、15 分、30 分 | 1、**2**、5、10 秒 |

粗体是出厂默认值。选择开始倒计时后，点快门开始倒数，倒数期间再点快门或返回均可取消。

- **拍照**时屏幕全黑，至少持续 120 ms，JPEG 完成写卡后恢复取景并提示结果。照片保留全屏取景的构图和显示方向，默认档为 1440×1080，高速档为 960×720。
- **录像**将实际相机帧编码为无音轨的 MJPEG AVI，视频沿用传感器的 4∶3 横向像素排列。左上角显示已录时长，点红色方块结束，或等设定时长到期自动保存。文件播放速率按实际采集时间计算，写卡速度会影响录得的帧率。
- **延时摄影**按选定间隔采样，以 10 FPS 播放。在默认的 2 秒间隔下，现场拍摄 5 分钟应生成 150 帧，回放约 15 秒。圆盘顺时针指示当前采样周期，下方显示距下一帧的秒数，顶部显示已接收帧数。采集延迟时，圆盘在终点等待实际采帧。
- 两种录像在取景中持续显示现场画面。录制时点左上角返回会询问是否结束。选择「继续拍摄」回到取景，选择「结束并保存」会在写卡成功后直接回到厂测首页，保存失败时留在相机中提示错误。文件达到约 64 MiB 或 3600 帧时自动分段。取卡前请等候保存提示。
- 从首页点 **存储卡（Storage）** 进入文件列表。顶栏显示当前目录，每页最多六项。文件夹和可打开的照片带琥珀色图标和右箭头；底部箭头用于翻页，左上返回键回到上一级。
- 点 JPEG 或 PNG 可全屏看图。初始按比例显示整张照片，顶栏显示文件名、格式和按照片方向计算的原始尺寸。双指开合可在整图的 1–3 倍之间缩放。整图时双击某处会以该处为中心放大到 2 倍，放大后双击可恢复整图。放大时单指拖动查看细节，整图时左右滑动可翻页。
- 也可以随时点屏幕左右两侧中线的箭头切换同目录照片，每张照片打开时都会恢复整图。轻点照片可隐藏或显示控件，左上返回键回到当前照片所在的列表页。图库支持基线 JPEG（最多 16 兆像素）和最高 8 位的 PNG（最多 2 兆像素、4 MiB）。
- 拍摄文件存放在 `/sdcard/DCIM/`，文件名形如 `IMG00001.JPG`、`VID00002.AVI`。AVI 可复制到电脑播放。

相机代码在 `components/factory_p4/`。界面布局及双语文案在 `panel_camera_view.c`，导航和倒计时在 `panel_shutter.c`，可选参数和 NVS 存取在 `panel_camera_prefs.c`。采集排程与后台编码在 `panel_capture.c`，SD 文件命名、分段和封装在 `panel_capture_file.c`。全屏时 `panel_scanout.c` 用 PPA 将 LVGL 的透明控件与旋转后的实时图像合成到 LCD 缓冲。

开机后才插卡时，点首页存储卡上的 **重试（Retry）** 重新识别。两款 P4 通过 4 线 SDMMC 与卡协商，支持 High Speed 的卡最高使用 40 MHz。启动串口会输出实际总线频率和卡容量。

### P4C61 无线配网

P4 通过 SDIO slot 1 使用板载 C61，CLK、CMD 和 D0 至 D3 分别接 GPIO18、19 和 14 至 17。C61_EN 根据 V1.0 底板原理图接 GPIO52。SD 卡使用 slot 0。无线功能需要 C61 已运行兼容的 ESP-Hosted SDIO 从机固件，构建使用的版本为 2.12.12。配套从机工程在该板构建后的 `managed_components/espressif__esp_hosted/slave/`。

首次启动没有已保存网络时，固件创建配置热点。之后长按 BOOT 约一秒也可进入配网。点按首页右下角 **配网热点（Setup AP）** 打开电波面板。手机用系统相机扫描面板右上角 **扫码加入（Scan to join）** 的 Wi-Fi 二维码，确认后即可加入本次配置热点，也可手动输入下方的热点名称和随机 WPA2 密码。手机加入后，开发板通过 DHCP 下发本机 DNS，将系统的 HTTP 联网探测重定向到中文配网页。支持登录提示的手机会弹窗或显示「登录网络」通知，也可用浏览器打开屏幕上的地址（默认 `http://192.168.4.1`）。页面可刷新附近的 Wi-Fi 列表，或手动输入隐藏网络的名称，再提交密码。网页在板上运行。[配网页面参考](https://github.com/78/esp-wifi-connect)

退出热点模式后，面板自动切换为连接状态和诊断信息。点 **主界面（Monitor）** 返回首页。触摸未接或读取失败时，短按 BOOT 可在首页和无线详情之间切换。获得 IP 后才将配置写入 P4 的 NVS，并通过 SNTP 同步 UTC 时间。配网、连接中、已连接、连接失败分别显示紫、蓝、绿、红灯。

### P4C61 实板验证

实测板为 ESP32-P4 v3.2，默认档 ISP 窗口从 (240, 0) 起，尺寸为 1440×1080。可选高速档在此前的预览固件上测得 960×720 窗口、首页约 60 FPS、全屏约 59 FPS。

本版使用 31.9 GB microSD 卡、四线 40 MHz 实测。默认 2 秒间隔连续采集 5 分钟，写入 150 帧，最后一帧在第 298 秒采到，AVI 索引有效，回放 15 秒。录制期间全屏取景平均约 30 FPS。普通录像以 1440×1080 录制 30 秒，实测写入 334 帧（11.1 FPS），读回的 AVI 播放时长为 30.0 秒；同时打开停止确认时，屏幕预览约 23 FPS。普通录像帧率随拍摄场景和 SD 卡写入速度变化。

此板使用 200 MHz PSRAM 和 64 字节 L2 缓存行。实测将缓存行改为 128 字节会导致 PSRAM 写回异常并在显示启动时重启。板载 C61 已完成 SDIO 握手并启动 WPA2 热点，P4 上的 DHCP 服务也已启动。手机端完整配网和联网校时仍待验证。

## S31 采集、录像与 CDC

J2 提供供电、烧录和日志，J1 提供 UVC Bulk 摄像头和 CDC 诊断串口。默认使用 Geekheart 的 GC2145 1280×720、标称 30 FPS 模式。可在 `menuconfig → S31 factory` 选择 OV3660，使用 640×480、标称 10 FPS 的 DVP 模式，经硬件 JPEG 编码后输出。USB 描述符和 AVI 头使用所选传感器的尺寸。实际帧率需要上板测量。

默认关闭 `WT_FACTORY_ENABLE_SD_RECORDING`。离线时持续检查采集和卡状态，卡上不会创建录像目录或文件。启用录像后，按以下方式操作。

- 离线采集写入 `/sdcard/recordings/rec_000001.avi` 等编号文件。默认每 60 秒或 64 MiB 分段。文件编号从已有完整与中断分段的最大编号递增。
- SW2 每次按下都切换 RGB 亮灭。启用录像且离线时，同时暂停或恢复录像。
- J1 完成 USB 枚举后结束当前分段，再开放 CDC 文件读取。写入中的文件保留 `.avi.part` 后缀，索引和最终头部写入、同步、关闭成功后才改为 `.avi`。
- USB 模式保持至复位。恢复离线采集时，保留 J2 供电，拔下 J1，再按 EN。启用录像时，取卡前先暂停，等待当前分段打印 `Saved` 后断电。

| S31 RGB | 含义 |
| --- | --- |
| 绿色 | SD、摄像头、按键和诊断接口正常 |
| 红色 | SD 异常，摄像头正常 |
| 蓝色 | 摄像头异常，SD 正常 |
| 黄色 | SD 和摄像头均异常 |
| 白色 | SD 和摄像头正常，按键或诊断接口异常 |
| 熄灭 | SW2 手动熄灯，检测继续进行 |

打开 J1 的 CDC 串口并置 DTR，以换行结束每条命令。J2 日志独立输出。

| 命令 | 响应 |
| --- | --- |
| `ping` | `pong` |
| `status` | 一行 JSON，包含模式、录像开关、暂停状态、相机和 SD 状态、帧数、完成分段数、当前文件名及空闲堆 |
| `list` | 每个已完成录像一行 `FILE 文件名 字节数`，以 `END` 结束 |
| `get rec_000001.avi` | `DATA 字节数\n`，随后是指定长度的原始文件字节和 `\nEND\n` |

关闭录像时仍可读取卡中已有的完整录像。大文件传输中断后，重新打开 CDC 串口并重新发起命令。

## 许可证

本项目代码采用 Apache License 2.0，与 ESP-IDF 一致。Wireless-Tag 名称与标志归相应权利人所有，第三方组件沿用各自的许可证。[许可证全文](LICENSE)

显示界面的中文字体和相机字形取自 Noto Sans SC 和思源黑体，均以 SIL Open Font License 1.1 授权，固件只内置界面用到的字形。[字体许可证](components/factory_p4/assets/camera/LICENSE-font.txt)

仓库内的板级驱动、媒体处理接口、JPEG 编码和 AVI 封装源自 Wireless-Tag 的 Geekheart BSP，按三个工厂工程的需要收录。原始版权声明随源码保留。[上游许可证](components/wt_bsp/LICENSE) · [来源版本](https://github.com/geekheart/WT_BSP/tree/d034e64b41d7958cf2d333e9bed1fb06a11fe43a)
