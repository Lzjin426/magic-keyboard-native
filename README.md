# 妙控键盘助手

![妙控键盘助手的设置界面](docs/screenshot.png)

截图展示开发验证版；当前未检测到受支持的妙控键盘，驱动仍待签名与实机验证。

## 当前交付状态

这是 0.1.0 开发验证版。包含可运行的 C++／Win32 设置程序、KMDF 驱动源码、已编译的未签名驱动包和按键转换测试。

**完整替代仍待驱动签名与实机验证。当前 EXE 可以检测设备、编辑设置和导出诊断。按键适配需要已签名的 MknFilter 驱动安装并绑定到键盘。**

首个目标是本机的 2024 款妙控键盘，蓝牙 VID `004C`、PID `0320`。USB 检测和 INF 声明包含 `05AC:0320`、`05AC:0321` 的 `MI_01` 接口。USB 路径仍待实机确认。

## 打开程序

从 [GitHub 开发版发布页](https://github.com/Lzjin426/magic-keyboard-native/releases/tag/v0.1.0-dev) 下载 Windows x64 压缩包并解压。

双击同目录的 `MagicKeyboardNative.exe`。设置窗口使用 Windows 原生控件，任务栏通知区域显示蓝色的 `fn` 图标。

- “应用设置”保存当前配置。
- “重新检测”刷新设备接口和驱动状态。
- “导出诊断”保存设备路径、驱动和接口访问结果。
- “隐藏”和窗口关闭按钮将程序收起到通知区域。
- 右键 `fn` 图标，选择“退出”结束程序。
- “登录 Windows 时启动”默认关闭，勾选并应用后写入当前用户的启动项。

配置保存在 `%LOCALAPPDATA%\MagicKeyboardNative\settings.bin`。配置写入使用临时文件和原子替换。文件格式和内容通过校验后才会载入。

## 已实现的代码路径

以下按键功能已经完成源码和转换逻辑测试，端到端生效仍依赖驱动签名、安装和实机测试。

| 功能 | 行为 |
| --- | --- |
| 功能键模式 | 图标优先或 F1–F12 优先，Fn 临时反转 |
| Fn + Esc | 切换优先模式，并保存到配置 |
| 修饰键映射 | Fn、Caps、左右 Control／Command／Option／Shift |
| Fn + 退格 | Delete |
| Fn + 回车 | Insert |
| Fn + 左／右 | Home／End |
| Fn + 上／下 | Page Up／Page Down |
| F1／F2 图标功能 | 调整支持 DDC/CI 的外接显示器，以及通过 WMI 暴露亮度接口的内屏 |
| F3–F6 图标功能 | 任务视图、搜索、语音输入、通知中心 |
| F7–F12 图标功能 | 上一曲、播放暂停、下一曲、静音、音量减、音量加 |
| 锁定键 | 锁定 Windows、Delete 或停用 |
| 轻按 Fn | 可选打开 Windows 表情面板 |
| 音量／亮度长按 | 按住 400 ms 后，每 120 ms 重复 |

修饰键和 Fn 导航映射在驱动中完成。后台通过异步 IOCTL 接收功能动作，调用 Windows API。普通按键的内容保持在键盘输入栈中。驱动仅保存当前按下状态和功能动作队列。

当前设置界面提供修饰键映射。普通字母键的可视化任意映射编辑器仍待实现。

## 架构与资源占用

程序采用 C++17、Win32 对话框和系统托盘。运行时使用 Windows 系统库，并静态链接 MSVC 运行库。应用通过设备通知检测连接变化，通过 overlapped I/O 等待驱动事件。重复定时器仅在音量键或亮度键按住时启动。

本机对隐藏托盘程序采样 55.8 秒，工作集约 16.63 MiB，私有内存约 5.98 MiB，累计 CPU 时间增量为 0 秒。该采样在适配驱动未加载、键盘未连接时完成。完整输入负载下的资源占用仍需测量。EXE 为 310,784 字节，驱动 SYS 为 16,896 字节。

驱动采用 KMDF 1.15，继续使用 Windows 自带的 USB、蓝牙、HID 和键盘类驱动。过滤器仅绑定 INF 中声明的键盘接口。按键按下时确定映射，并保持到抬起，处理按住按键期间修改配置的情况。关闭应用后，驱动会停用适配。

媒体和系统快捷键使用 `SendInput`。Windows 的完整性级别限制可能影响向管理员窗口发送快捷键。亮度结果取决于显示器、DDC/CI 设置和显示驱动。

## 验证结果与待完成项

已在当前 Windows 11 x64 环境执行以下验证。

- 应用和驱动通过 MSVC `/W4 /WX` 编译。
- 按键转换测试通过，包含模式切换、Fn 导航、修饰键映射、按住时修改配置、逻辑 Fn 轻点判断和 20,000 组随机输入快照。
- 驱动 INF 通过 `InfVerif /w` 检查。
- `Inf2Cat` 生成目录文件，检查结果为零错误、零警告。
- 已从原生界面修改 Command 映射和功能键模式，并读取保存文件验证结果。
- 已执行独立源码检查，并修复模式恢复、配置换代和控制设备生命周期中的问题。

仍需完成以下工作。

- 微软驱动签名，以及目标机安装、回滚和 Driver Verifier／HLK 验证。
- 实机确认蓝牙及 USB 的报告格式、Fn 位、锁定键位和报告顺序。
- 验证蓝牙断线重连、USB 热插拔、睡眠唤醒及持续输入。
- 实现并验证电量、充电状态读取。
- 补齐普通按键映射编辑器和截图中的桌面切换动画选项。

当前 F6 绑定 Windows 通知中心。桌面动画选项和原软件的全部行为尚未复现。

## 驱动包

`driver\unsigned` 中包含 `MknFilter.sys`、INF 和 CAT。CAT 已生成，签名状态为 `NotSigned`。正常 Windows 11 上部署内核驱动，需要完成适用的微软签名流程。

驱动正式部署应在签名及实机验证后进行。目标机需要先完成现有过滤驱动到 MknFilter 的切换，再确认设备绑定和输入状态。这个开发包目前只提供构建产物。

## 重新构建

应用需要 Visual Studio 2022 Build Tools 的 C++ x64 工具链，以及 Windows SDK。

```powershell
.\build.ps1 -Test
```

驱动额外需要 WDK。当前构建使用微软 NuGet 包 `Microsoft.Windows.WDK.x64` 的 `10.0.26100.1` 版本，包含 `10.0.26100.0` 头文件和库。解压后，把含 `Include`、`Lib` 和 `bin` 的 `c` 目录传入。

```powershell
.\build.ps1 -WdkRoot "C:\path\to\WDK\c" -Test
```

输出的 EXE 位于项目根目录，驱动包位于 `driver\unsigned`。构建脚本输出的签名检查只确认打包条件，CAT 的实际签名状态还需要单独核验。

## 命令行

```powershell
# 在通知区域启动
.\MagicKeyboardNative.exe --tray

# 使用指定配置，适合隔离验证
.\MagicKeyboardNative.exe --config "C:\path\settings.bin"

# 导出设备诊断后退出
.\MagicKeyboardNative.exe --diagnose "C:\path\diagnostics.txt"

# 结束当前会话中的本程序
.\MagicKeyboardNative.exe --quit
```

## 技术依据

Windows HID 及驱动结构依据微软文档。报告布局的初始假设参考公开开源项目，仍需用目标键盘验证。实现代码保存在本项目的 `src` 目录。

- [Windows HID 键盘驱动结构](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/keyboard-and-mouse-hid-client-drivers)
- [微软 WDK NuGet 安装说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/install-the-wdk-using-nuget)
- [微软驱动签名说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings)
- [SendInput 的权限和按键状态约束](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput)
- [Linux Apple 设备 ID 定义](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-ids.h)
- [WinAppleKey 项目](https://github.com/samartzidis/WinAppleKey)
- [Apple Peripherals for Windows 项目](https://github.com/sheehanmunim/apple-peripherals-for-windows)
- [MagicFn 项目](https://github.com/Aezakme/MagicFn)
