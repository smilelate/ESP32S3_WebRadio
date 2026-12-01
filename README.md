# ESP32-S3 网络收音机

一块 2.25 英寸长条屏、一颗 ESP32-S3、一个旋转编码器，1635 个网络电台随转随听。

![platform](https://img.shields.io/badge/platform-ESP32--S3-informational)
![flash](https://img.shields.io/badge/Flash-16MB-blue)
![license](https://img.shields.io/badge/license-MIT-green)

---

## 功能特性

- **1635 个内置电台**：国内频道 935、港澳台频道 97、国际频道 603，数据直接编译进固件，无需联网加载列表
- **中文字体分流**：港澳台组自动使用繁体字库（`efontTW`），其余分组使用简体字库（`efontCN`）
- **白底黑字主页**：顶部显示开发者、当前时间、信号强度（dB），第二行显示阳历、星期、农历与当天节气；下半屏为分组入口
- **长条屏界面**：ST7789 284×76，1 fps 整屏刷新；台名过长时自动从 16px 降到 12px 并截断
- **单旋钮操作**：主页旋转选分组、短按进入、长按返回主页；播放界面旋转调音量
- **农历与节气**：内置 1900–2099 农历数据，24 节气按天文公式计算并做例外修正
- **列表加速**：1635 个台也能快速翻到底，快速旋转时步进 1 → 3 → 8 → 25 自动放大
- **网页配网**：连不上 WiFi 自动开热点 `WebRadio-XXXX`，手机打开 `192.168.4.1` 填账号密码即可，最多保存 6 组
- **网页电台管理**：连上 WiFi 后浏览器访问设备 IP，即可增删自定义电台（上限 1000 条），保存后立即生效并置顶显示
- **我的收藏**：选台列表里按备用旋钮给电台打星，主页「收藏」一键进入收藏夹；收藏按 URL 存 LittleFS，重排电台也不丢
- **掉电记忆**：音量与上次播放的电台保存在 NVS，重新上电继续播
- **断线重连**：WiFi 掉线后每 20 秒按列表重试一轮，恢复后自动续播

## 硬件清单

| 序号 | 器件 | 规格 | 数量 |
|---|---|---|---|
| 1 | 主控 | ESP32-S3 N16R8（16MB Flash + 8MB OPI PSRAM，板载 PCB 天线） | 1 |
| 2 | 显示屏 | 2.25" TFT，ST7789，76×284（旋转后 284×76） | 1 |
| 3 | 音频功放 | MAX98357A I2S 数字功放 | 1 |
| 4 | 喇叭 | 3W / 4Ω | 1 |
| 5 | 旋转编码器 | 带按键，5 针（GND / + / SW / DT / CLK） | 1 |

> 整套方案不需要面包板，也不需要 OLED。

## 接线表

### 显示屏（ST7789）

| 屏幕引脚 | 接到 | 说明 |
|---|---|---|
| VCC | **3V3** | 接 5V 会烧屏 |
| GND | GND | |
| SCL | GPIO12 | SPI 时钟 |
| SDA | GPIO11 | SPI 数据 |
| CS | GPIO10 | 片选 |
| DC | GPIO13 | 数据/命令 |
| RES | 板上 RST / EN | 代码里 `TFT_RST = -1`，不复占用 GPIO |
| BLK | GPIO15 | 背光 PWM |

### 功放（MAX98357A）

| 功放引脚 | 接到 | 说明 |
|---|---|---|
| Vin | **5V** | 接 3.3V 声音会很小 |
| GND | GND | |
| SD | 3V3 | 拉高使能 |
| GAIN | 悬空 | 悬空 = 9 dB 增益 |
| BCLK | GPIO4 | I2S 位时钟 |
| LRC | GPIO5 | I2S 左右声道时钟 |
| DIN | GPIO6 | I2S 数据 |

喇叭接功放输出端子，**不要**接屏幕或主控。

### 旋转编码器

| 编码器引脚 | 接到 | 说明 |
|---|---|---|
| + | 3V3 | 只能接 3.3V |
| GND | GND | |
| CLK | GPIO38 | 主旋钮 A 相 |
| DT | GPIO47 | 主旋钮 B 相 |
| SW | GPIO17 | 按下（不要接 GPIO48，那是板载 RGB 灯） |

转动方向相反时，把 CLK / DT 两根线对调即可。

> 代码里还保留了一个**可选备用旋钮**（`ENC1`：A=GPIO1、B=GPIO2、SW=GPIO16），短按用于暂停/继续。不接也不影响任何主功能。

### 不可用的引脚

| 引脚 | 原因 |
|---|---|
| GPIO26–37 | 被 Flash / PSRAM 占用 |
| GPIO0 / 45 / 46 | Strapping 引脚 |
| GPIO19 / 20 | USB |
| GPIO43 / 44 | UART0 |
| GPIO48 | 板载 RGB 灯 |

## 软件环境

- **Arduino IDE 2.x** + ESP32 开发板支持包（arduino-esp32 3.x）
- 依赖库（库管理器按名字搜索安装）：
  - [ESP32-audioI2S](https://github.com/schreibfaul1/ESP32-audioI2S)（4.0.1 验证可用）
  - [LovyanGFX](https://github.com/lovyan03/LovyanGFX)（自带 `efontCN` / `efontTW` 中文点阵字体）

### 开发板设置

| 选项 | 值 |
|---|---|
| Board | ESP32S3 Dev Module |
| PSRAM | **OPI PSRAM**（必须，否则缓冲不足会卡顿） |
| Flash Size | 16MB |
| Partition Scheme | **Custom**（使用仓库内 `partitions.csv`） |
| USB CDC On Boot | Enabled |

对应 FQBN：

```
esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom,CDCOnBoot=cdc
```

### 关于分区表

固件约 5 MB，默认 3 MB APP 分区装不下，必须使用仓库里的 [`partitions.csv`](partitions.csv)：

```
nvs,      data, nvs,     0x9000,  0x5000,
otadata,  data, ota,     0xe000,  0x2000,
factory,  app,  factory, 0x10000, 0xA00000,
userdata, data, spiffs,  0xA10000, 0x100000,
```

即工厂应用分区 10 MB（APP 内含简体 + 繁体两套中文字库），外加 1 MB `userdata` 分区（LittleFS，存放自定义电台，上限 1000 条）。

## 编译与烧录

### 方式一：Arduino IDE

打开 `ESP32S3_WebRadio.ino`，按上表选好开发板选项后点「上传」。

### 方式二：命令行编译

```bat
arduino-cli compile ^
  --fqbn esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=custom,CDCOnBoot=cdc ^
  --output-dir build ESP32S3_WebRadio.ino
```

### 方式三：一键烧录（推荐给使用者）

双击 [`Flash.bat`](Flash.bat)：

- 自动定位本机 `esptool.exe`
- 自动枚举串口，按序号选择
- 默认整片烧录 `build\ESP32S3_WebRadio.ino.merged.bin`（含 bootloader / 分区表 / APP）
- 加参数 `app` 则只写 `0x10000` 处的应用固件，保留 NVS 中已保存的 WiFi

```bat
Flash.bat            :: 交互式，自动探测端口
Flash.bat COM3       :: 指定端口，整片烧录
Flash.bat COM3 app   :: 只更新应用固件
```

### 方式四：手动 esptool

```bat
esptool --chip esp32s3 -p COM3 -b 921600 --after hard-reset ^
  write-flash 0x0 build\ESP32S3_WebRadio.ino.merged.bin
```

> 注意：esptool 5.x 的 `--after` 参数写 `hard-reset`（新式写法），旧写法 `hard_reset` 已废弃。
> 烧录前请关闭 Arduino IDE 的串口监视器，它会占用 COM 口。

## 使用说明

| 操作 | 效果 |
|---|---|
| 旋转旋钮（主页） | 切换分组：国际 / 国内 / 港澳台 / 收藏（有自定义台时再加一个「自定义」） |
| 短按旋钮（主页） | 进入该组，播放该组第一台；选「收藏」则打开收藏列表 |
| 旋转旋钮（播放界面） | 调节音量 0–21，底部音量条实时变化 |
| 短按旋钮（播放界面） | 进入选台列表（同时停止当前电台，选台不占网络） |
| 旋转旋钮（列表界面） | 上下选台，快速旋转自动加速 |
| 短按旋钮（列表界面） | 确认并播放 |
| 短按备用旋钮（列表界面） | 给当前高亮电台打星 / 取消收藏 |
| 短按备用旋钮（其他界面） | 暂停 / 继续 |
| 长按旋钮（播放界面 / 列表界面） | 回到主页 |
| 开机时按住旋钮不放 | 强制进入配网模式 |

## 网页配网

1. 开机后连不上任何已保存的 WiFi，屏幕提示 `SETUP: join WebRadio-XXXX`
2. 手机连接热点 `WebRadio-XXXX`（无密码）
3. 浏览器打开 `192.168.4.1`（部分手机会自动弹出配网页）
4. 选择或输入 **2.4G** WiFi 名称、填入密码，点保存
5. 设备自动重启并连接

> 只支持 2.4G，5G 热点连不上。

## 网页电台管理

设备正常连上 WiFi 后，Web 服务常驻运行：

1. 串口日志会打印 `[web] http://192.168.x.x/`，也可以在路由器后台找到设备 IP
2. 浏览器打开该地址，进入中文管理页
3. 支持三种操作：
   - **单条添加**：填台名、分组（留空归入「自定义」）、流地址
   - **删除**：表格右侧点「删除」
   - **批量导入**：每行 `台名<Tab>分组<Tab>地址`，整表覆盖
4. 保存后立即重建电台表并刷新屏幕，**无需重启**；自定义台置顶显示
5. 上限 **1000 条**，存放在 1 MB 的 `userdata` 分区（LittleFS），掉电不丢

> 配网模式（AP）下同一个 80 端口提供的是 WiFi 配网页，两者互不冲突。

## 目录结构

| 文件 | 说明 |
|---|---|
| `ESP32S3_WebRadio.ino` | 主固件（含 1635 条电台数据） |
| `partitions.csv` | 自定义分区表（10MB APP，必需） |
| `Flash.bat` | 一键烧录脚本 |
| `技术交底书.html` | 完整技术文档（硬件 / 接线 / 烧录 / 配网 / 验收 / 常见问题） |
| `接线圈.html` | 带编号的接线图 |
| `配网页面.html` | 配网页 UI 预览 |
| `验收测试.ps1` | 自动验收脚本（固件哈希 / 芯片识别 / 串口日志断言） |
| `验收报告模板.md` | 验收报告模板 |

## 注意事项

- 屏幕 VCC 只能接 **3V3**，误接 5V 会烧屏
- 功放 Vin 必须接 **5V**，否则音量明显偏小
- 喇叭接功放端子，不要接屏幕或主控
- 首次烧录失败时：按住 BOOT → 点一下 RST → 松开 BOOT，再重试
- 换数据线：部分 Type-C 线只供电不传数据

## 致谢

- [ESP32-audioI2S](https://github.com/schreibfaul1/ESP32-audioI2S) — I2S 音频解码
- [LovyanGFX](https://github.com/lovyan03/LovyanGFX) — 显示驱动与中文点阵字体

## 许可证

本项目基于 [MIT License](LICENSE) 开源。
