# AI PASSPORT 体感手柄 v1.0.0

这是独立 ESP32-C3 工程，面向 8 MiB 的 AI PASSPORT Motion 普通版 P-20。国内版为 1.0.0，国际版为 1.0.0.intl。保留原版手柄协议、永久无线安装器和硬件诊断。正常启动直接等待网页蓝牙，无需设置语言、联网、绑定账号或填写 SN / Key。名片、相册、离线小游戏和原首页均未接入。

## 操作

1. 开机后在电脑 Chrome / Edge 进入体感游戏专区。点「连接手柄」，选择与小屏同名的 Passport-XXXX。这里的四位取自本机蓝牙地址。
2. 网页订阅成功后显示「已连接网页」。上键、中键切换游戏，下键确认。游戏可以接管屏幕，显示分数、提示或横向仪表。游戏的单次占用超时为 15 秒，退回大厅不要求重连。
3. 长按下键 3 秒主动断开，暂停广播，防止网页立即重连。按上键重新广播。意外断线会重新广播。等待或暂停时，长按下键 3 秒进入无线安装器，松手可取消尚未完成的长按。也可按住上键冷启动进入安装器。退出安装器后正常回到手柄。
4. 无连接且无操作 2 分钟降亮，5 分钟熄屏并减慢广播，10 分钟深睡，按键唤醒。连接中持续运行。冷开机按住下键（OK）或通过 USB 发送 at+factory_test 可进入硬件自检。

## 构建与主机验证

在 ESP-IDF v5.5.3 已激活的终端从工程根目录执行。需要 RISC-V 工具链与组件管理器，组件版本已锁定。每个地区单独使用一个构建目录。字模和插图均已生成，详见 tools/README-ui.md。

```sh
idf.py -B build-cn -DIDF_TARGET=esp32c3 -DPASSPORT_REGION=cn build size
idf.py -B build-intl -DIDF_TARGET=esp32c3 -DPASSPORT_REGION=intl build size
sh tools/test_host.sh --sanitize --preview preview
for r in cn intl; do
  python3 -B tools/package_pad.py --build-dir "build-$r" --region "$r" --output-dir release --web-dir web
done
```

主机测试需要 Python 3.9+、C11 编译器、Node 22+。不支持 ASan/UBSan 的环境可以省略 --sanitize。打包脚本会比对四段映像、身份保护区、校验和与网页清单，不访问硬件。正式发布前另用公司标准库 audit_firmware_release.py 针对两个 ZIP 逐个执行 --partition-scheme v1 --require-no-lvgl，并完成真机验收。

## 安装边界

优先用体感游戏专区的一键安装。若用分区包，在可信的本地环境先备份设备，按 flasher_args.json 分段写入并核验。严禁整片擦除、把主程序写到 0x0，或跨越地址空洞拼成一个 BIN。分区表采用原 Motion v1.x，保留老设备的 0x356000 身份区。

| 偏移 | 文件 | 说明 |
| --- | --- | --- |
| 0x000000 | bootloader/bootloader.bin | 沿用原版启动和上键恢复逻辑 |
| 0x008000 | partition_table/partition-table.bin | ZIP 根目录另有一份相同的分区表，仅供旧工具识别 |
| 0x010000 | Motion-Controller.bin | 只放入 3 MiB 的 factory 分区 |
| 0x6C0000 | installer/Passport-Play-Installer.bin | 官方版 4.0-default.5，来自 Motion v0.9.2 |

构建器会将手柄主程序与每个 app 分区比较，提示 recovery 不够容纳主程序。这里从不把手柄写入 recovery，该分区只放置已校验的安装器，末尾的 16 KiB 也不写。官网在四段核验后另清理两个遗留启动标记扇区 0x6B8000 和 0x6BA000，避免中断安装后反复进恢复模式。ZIP 本身仅含四个烧录条目。

## 身份与兼容

手柄主程序只读原有 IMU 校准值，不写设备凭据。蓝牙名称、厂商广播和只读诊断使用芯片标识，不依赖卡片 Key。安装不会修复原本就缺失的身份。官网通过 USB 自动获得芯片编号，调用已有的 /api/devices/landing 核实普通版 P-20，只对照三个身份区的校验值。未适配的定制设备、无登记设备、P-10、容量不符或服务不可用时不开始安装。

复用了 FoloToy/ai-passport-default-firmware 的 BSP、启动钩子、手柄协议、传感器及 SDK 逻辑。安装器二进制取自官网 ai-passport-motion-cn 与 ai-passport-motion-intl 的同一 v0.9.2 发布包，清单对应提交 353ea35df446b221174d84fc8aeb3e499653bd2d，CMake 会检查其 SHA-256。该安装器独立维护。主广播保留原版 128 位游戏服务，扫描响应携带设备名和电量等厂商数据。没有名片 GATT 服务。见 LICENSE 和 NOTICES。
