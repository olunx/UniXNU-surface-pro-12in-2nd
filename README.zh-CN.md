# 在 Surface Pro 12 寸（二代）上运行 macOS

[English](README.md) | **简体中文**

把 macOS 27.3（`26C5035r`）移植到 **Microsoft Surface Pro 12 寸二代**（型号 2150，5G 商用版，Snapdragon X2 Plus `X2P-42-100`，代号 Kalambo）的实验项目，基于 [UniXNU](https://github.com/UniXNU/UniXNU)。系统直接跑在这台机器上：原厂 Surface UEFI 从外置 USB 硬盘启动 UniXNU 引导程序，再由它启动苹果开源的 XNU 内核。不是虚拟机，也不是远程桌面。

**当前进度（2026-12-24）。** 约 55 秒进入 macOS 桌面，显卡加速、清晰且可选大小的显示、亮度调节、键盘盖、触控板、触摸屏、电量显示、5G 上网、睡眠和蓝牙（鼠标，睡眠唤醒后仍可用）可用。Safari 经 5G 可以打开网页。声音和录音可用，还有杂音。Wi‑Fi 能连上，但还不能上网。**现在不能日常使用，也不是安装器。**

| | |
| --- | --- |
| 最近一次上机验证的构建 | `3773fda`（`dev` 和 `main` 分支） |
| 最新代码 | `dev` 分支；比上面那个构建多出来的内容，下表用 🧪 标出 |
| 验证过的机器 | 一台：机主自己的 2150，16 GB / 512 GB，固件 10.5150.155 |
| 内置硬盘 | 不使用、不写入，Windows 保持原样 |

下面每一条状态都来自机主在这一台机器上的实际启动。每条结论的记录在 [porting.toml](porting.toml)。

## 目录

- [驱动适配状态](#驱动适配状态)：[第一层 基本走通](#第一层基本走通)、[第二层 性能优化](#第二层性能优化)
- [硬件](#硬件)
- [启动过程](#启动过程)
- [构建和运行](#构建和运行)
- [启动菜单](#启动菜单)
- [已知问题](#已知问题)
- [接下来做什么](#接下来做什么)
- [仓库结构](#仓库结构)
- [仓库里没有什么](#仓库里没有什么)
- [对苹果自带程序和服务的改动](#对苹果自带程序和服务的改动)
- [风险](#风险)
- [致谢与许可](#致谢与许可)

## 驱动适配状态

| 标记 | 含义 |
| :-: | --- |
| ✅ | 可用，已在机器上看到 |
| 🟡 | 部分可用 |
| 🧪 | 已写好并通过模拟测试，还没上机 |
| ❌ | 还不能用 |
| ⬜ | 还没开始 |
| ⏸ | 试过，暂时放下 |

### 第一层：基本走通

硬件在 macOS 下能不能完成它最基本的功能。

| 子系统 | 硬件 | 状态 | 机器上看到的结果 |
| --- | --- | :-: | --- |
| 引导链 | 原厂 Surface UEFI，关闭 Secure Boot | ✅ | UniXNU 菜单、DarwinBoot、XNU。固件在 EL2 交接，内核运行在 EL1 |
| 处理器 | 6 个 Oryon 核心 | ✅ | 六核全部运行。中断控制器（GICv3/v4）和定时器正常 |
| 内存 | 16 GB LPDDR5X | ✅ | macOS 使用 16 GiB 里的 14 GiB（构建 `967be92` 起为默认；菜单最后一条退路用 6 GiB） |
| 屏幕 | 12 寸 2196×1464 | ✅ | 通过固件的帧缓冲出图；可在系统设置里选其他分辨率 |
| 清晰显示 | 每英寸 220 点 | ✅ | macOS 按每点两个像素、按一块比实际更大的屏幕渲染，再由拷贝把每一帧缩到 2196×1464。默认“看起来像 1464×976”，也就是 Windows 给这块屏推荐的 150%：清晰，拖动窗口不卡（构建 `988b144`）。系统运行时可以换大小，在菜单栏小工具或系统设置里：Windows 的 200%、175%、150%，以及 1280×853。比开机那档更大的尺寸（125%）会缺一部分画面，所以只作为一个启动项提供 |
| 亮度 | 背光接在电源芯片的 PWM 输出上 | ✅ | 控制中心的滑块和键盘盖的亮度键可用，已在主启动项里（构建 `988b144`）。换显示大小时亮度保持不变（构建 `e08db67`） |
| 显卡 | Adreno X2-45 | ✅ | 桌面有 Metal 加速；显卡卡死后 3 秒内自动重启。应用列表里的图标正常显示（构建 `91cc3ac`） |
| 系统盘 | 外置 USB 硬盘（三星 T7） | ✅ | 系统和数据卷都在盘上，设置和文件重启后还在。只有 USB 2 速度 |
| 内置硬盘 | 512 GB UFS | 🟡 | 只读测试在日常启动项里再次通过（构建 `3773fda`：识别 511 GB，读到四个分区，约 1.77 GB/s，没有发出任何写命令）。不用作系统盘 |
| USB | USB-C 接口 | 🟡 | USB 2：硬盘、鼠标、扩展坞可用。USB 3：系统盘在启动用的那个口上跑 10 Gb/s，沿用固件的设置（构建 `9e014ea`）；本移植自己做的高速通道初始化也能连上（`surface-usb3=1`）。此前所有试验用的都是一根只有 USB 2 的线。USB 3 设备热插拔、睡眠之后的高速通道还没试。不带系统盘的那个口可以插 U 盘：能识别、读写、推出（USB 2 速度，构建 `e08db67`） |
| 键盘盖 | Surface 键盘（经 SAM） | ✅ | 打字、启动菜单按键 |
| 触控板 | 键盘盖触控板 | ✅ | 移动、轻点、重按、按住拖动、两指滚动；系统设置里出现“触控板”页 |
| 触摸屏 | I2C-HID | 🟡 | 单指，当指针用。多点触控见第二层 |
| 电池 | 经 SAM | ✅ | 菜单栏显示电量和充电状态 |
| 关机、重启 | | ✅ | 从苹果菜单操作 |
| 睡眠 | | 🟡 | 苹果菜单、电源键、合盖都能睡眠，连着 Wi‑Fi 时也行；按任意键、碰触控板、电源键、开盖、点屏幕都能唤醒，桌面立刻可用，系统盘接在 USB 3 上也一样。宣布睡眠的那一刻屏幕就全黑；显示器单独睡眠（`pmset displaysleepnow`）时键盘灯一起灭，碰触控板两者都回来（构建 `35cfc12`）。黑屏之后真正睡着还要 10 到 45 秒：日志显示在等蓝牙服务和电源服务 |
| 时钟 | 开机用固件时钟，睡眠期间靠处理器的计数器 | ✅ | 开机后时间正确；时区手动选一次。每次唤醒都会把睡掉的时间补上（构建 `93c9457`：睡 78 秒，醒来后时钟比内核运行时间多走了 78.9 秒） |
| 登录 | | ✅ | 用构建时生成的账户自动登录 |
| 5G | Snapdragon X65，PCIe（MHI、MBIM） | ✅ | 注册、拨号，macOS 把它当网卡使用。只有选了 5G 启动项才打开；漫游时不连接，除非机主自己打开 |
| 5G 菜单栏小工具 | `package/cell-menu` | ✅ | 显示状态、信号和流量；移动数据和漫游两个开关，不用密码，设置记在用户自己的偏好设置里；“运营商”，搜索周围的运营商并手动选择一个（或改回自动选择），下次开机仍然保持（构建 `b17f284`）。在“显示大小”里换大小之后，会把 macOS 现在按多大在画告诉显示驱动 🧪 |
| 菜单栏状态工具（ErhaiStatus） | fork `olunx/ErhaiStatus` 的 `surface` 分支 | 🧪 | 已写好，只做过主机上的检查（`dev` 分支）：菜单栏显示 CPU、内存、网络和电源，5G 菜单的功能并入其中（移动数据、漫游、流量、运营商选择、重启到 Windows、把日志拷到 D500、显示大小）。原来的 5G 小工具改为不带菜单、只在后台工作。fork 编译不过时，构建保留原来的 5G 小工具；`SURFACE_MENU=old` 可以直接指定用原来的。运营商的名字和制式（4G、5G）显示在面板里圆形按钮上方的标题栏；不显示电源卡片；菜单栏不显示网速 |
| Wi‑Fi | FastConnect 7800 | 🟡 | 能列出网络，能连上手机热点（WPA2）并打开网页（构建 `91cc3ac`：43 秒内发出 13790 帧数据，抽查的前 1273 帧全部被确认）。macOS 给每个网络用一个私有地址，无线电用自己的地址；现在连接期间接口使用无线电的地址。需要网页认证的开放网络能连上，系统的认证助手会弹出，认证后能上网（构建 `dca4b49`）；万一助手没出来，菜单栏小工具会用浏览器打开登录页。手机热点在菜单栏列表里有、在系统设置列表里没有，原因还不清楚 |
| 蓝牙 | FastConnect 7800 | 🟡 | 能搜到设备，蓝牙鼠标能连上、能用，睡眠唤醒两次之后仍然可用（构建 `adfba6d`，日常启动项加蓝牙）。用的是在机主的 Mac 上为这颗芯片生成的蓝牙服务。自构建 `21f11f4` 起并入所有启动项；`surface-bt=0 surface-sbin=0` 是不带蓝牙的退路。键盘、音频、传文件还没试过 |
| 声音 | 音频处理器、扬声器功放 | ✅ | 14 GB 内存下从构建 `9acee5b` 起正常（上机播放长视频有声音）；从构建 `dba8f56` 到那之前，日常启动项里没有声音，被一条保护拦住，现在保护改成了精确判断。两颗功放放音干净，音量和静音可用，第一个声音前的杂音已经消失：功放先以低增益接通，再逐级加大（构建 `e08db67`）。最大音量限制在满幅的五分之一；这个上限和测试音可以在系统运行时设置（`sysctl kern.surface_sound_max`、`kern.surface_tone`）；`sudo sysctl kern.surface_sound_check=1` 会让麦克风一步一步听通路的启动 |
| 麦克风 | 音频模块上的两颗数字麦克风 | ✅ | 只在有程序录音时打开，在带声音的启动项里。`sysctl kern.surface_mic`（0 不用，1 有人录音时，2 有声音播放时就开）、`sudo sysctl kern.surface_mic_gain=<0..40>`（增益 dB，默认 24）。录音可用（构建 `bd6694d`），但有底噪。上机对比过五种引脚和时钟设置（构建 `e08db67`，`sudo sysctl kern.surface_sound_check=2`），底噪都一样，几乎全在 3 kHz 以上，是麦克风自身的。现在按频率去除，已没有杂音，人声正常（构建 `91cc3ac`）；`sudo sysctl kern.surface_mic_quiet=0` 关闭 |
| Safari | | ✅ | 经 5G 可以打开网页（构建 `21f11f4`）。此前每个网页进程都死在 WebKit 的第一步：它要一整块 128 GiB 的地址空间，而本移植里每个进程一共只有 512 GiB，其中 384 GiB 被留给苹果自家显卡驱动（“GPU carveout”），本移植并不使用。现在不再预留这一块（`surface-carveout=1` 可恢复） |

### 第二层：性能优化

第一层已经走通的部分，在速度、发热、续航和细节上做得怎么样。

| 项目 | 状态 | 现状 |
| --- | :-: | --- |
| 显卡从开机就启动 | ✅ | 约 55 秒进桌面（原来约 86 秒），不再弹“WindowServer 意外退出”。已是默认 |
| 显卡频率 | 🟡 | 按负载在 410–760 MHz 之间变化，测试启动项里验证过（第 11 次启动）；从最新代码起是默认 🧪。915 MHz 没试过 |
| 显卡卡死恢复 | ✅ | 3 秒内重启显卡，桌面保留 |
| 多窗口时整屏闪烁 | ✅ | 已消除 |
| 清晰尺寸的开销 | 🟡 | 每一帧都由处理器缩小（2560×1706 在构建机上约 16 毫秒一帧），这些帧不走显卡的直通路径 |
| 菜单栏高度 | 🧪 | 已按这块屏幕调整，还没有反馈 |
| 处理器频率 | 🟡 | 核心运行在固件留下的 3.9 GHz。“频率跟随负载”暂时搁置：Linux 在参考板上放调速控制器共享内存的地址，本机上的内容每次开机都不一样，不是消息通道；信箱的接收区全是 0；读它的发送区会让机器重启（构建 `7e8f5b8`、`acb139a`）。不按猜测写任何东西。待查：本机固件把通道放在哪里（Windows 的电源驱动用的就是这样一个通道） |
| 处理器空闲 | ✅ | 空闲核心进固件的保持状态（包括第一个核心），Wi‑Fi 线程多休息：构建 `abe7fc0` 的观察和构建 `9acee5b` 的一段使用（含看视频和两次短睡眠）都上机跑过，没有被拒绝，没有故障；此后在日常启动项里默认启用（`surface-idle=0`、`surface-rest=0` 可关）。屏幕亮着空闲时电池少耗约 1 W（读数少）。带着它们长时间睡眠还没试。让核心断电还没试 |
| 显卡使用芯片的系统缓存 | 🧪 | 固件没有给显卡的两份缓存设置份额，也没有启用（已在机器上读出）。已写好、只做过主机上的检查（开关 `gc`，在待测的那一项里）：按 Linux 的参数表给两份缓存设置份额并启用，每个值写完都读回核对后才启用，再把缓存编号告诉显卡的总线接口；任何一步不符合预期就停下，显卡照原样运行 |
| 摄像头做成 macOS 可用的相机 | 🧪 | 已写好，只做过主机上的检查（`dev` 分支）：原始画面转彩色、内核出帧、照 OPPO Pad Mini 项目做法的 macOS 相机扩展。只有选了相机那个启动项才启用；还没在 Mac 上编译过，也没上过机 |
| 原生 Metal（不经过 Vulkan 转译） | ⬜ | 框架的 NativeMetal 只支持 Adreno 740 和 750，见[接下来做什么](#接下来做什么) |
| 6 GiB 以上内存 | ✅ | 16 GiB 里约 14 GiB 可用，构建 `dba8f56` 起是默认：内核启动时按实际剩余的地址空间分配。两次进桌面，休眠唤醒正常，没有内存被压缩（6 GiB 时休眠前后大部分内存被压缩，唤醒后头几秒会卡）。菜单第 4 项是回到 6 GiB 的退路。在 `dev` 上，还没进 `main` |
| 系统盘速度 | ✅ | 用带高速线芯的线时走 USB 3，10 Gb/s（构建 `9e014ea`）：普通启动沿用固件的设置，直接在高速端口上找到系统盘。用只有 USB 2 的线时约 18 MB/s，开机很慢；这个构建之前的试验用的都是这样一根线。把系统搬到内置硬盘的计划不变 |
| macOS 装进内置硬盘，和 Windows 并存 | 🧪 | `dev` 分支，已写好并上锁：安装程序从 USB 盘拷贝正在运行的系统（系统、日志和固件、正在使用的数据、引导分区），内核能从内置硬盘启动（`surface-inner=1`），引导程序能把自己排到固件启动顺序里 Windows 的前面，也能撤回。在模型上跑通，引导部分在两块硬盘的模拟器里跑通；没构建、没上机。每个构建里都有一道编译开关（`SURFACE_INNER_WRITES`，固定为 0）挡住所有写入，等机主放行。`sudo sysctl kern.surface_inner=2` 只做计划、只读。更新：用试好的版本从 USB 系统盘启动，执行 `sudo sysctl kern.surface_inner=4`；数据和日志保留，写进去的每一段都读回核对，中途断掉也不会启动成新旧混合的系统，再执行一次就能补完。日志：插上 USB 系统盘，在菜单栏工具里点“把日志拷到 D500”（或 `sysctl kern.surface_logs_copy=1`），再到 Mac 上照常 `--dump-log` |
| 打开 Secure Boot 启动（去掉红锁） | 🧪 | 已写好，默认不启用（`SURFACE_SECUREBOOT=1`）：先由微软签名的 shim 启动，再启动带机主自己签名的引导程序和 DarwinBoot.efi。在强制 Secure Boot 的模拟器里跑通；还没上机，上机时要在机器上手动登记一次密钥 |
| 重启到 Windows | ✅ | `sysctl kern.surface_windows=1` 后重启：下一次启动进了 Windows，再下一次回到本移植的启动菜单（构建 `3773fda`，从 USB 盘启动）。Secure Boot 关着时 Windows 每次都要 BitLocker 恢复密钥；把 Secure Boot 重新打开（见“红锁”）之后才不用 |
| 5G 后台流量 | ✅ | 网卡标记为按流量计费，系统后台流量降到原来的一小部分 |
| 触摸屏多点触控 | ✅ | 最多 8 指，作为内置触摸屏交给 macOS：Safari 里两指滚动和缩放、三指切换桌面都正常（构建 `cad920f`；`kern.surface_touch_fingers=0` 回到单指针）。在 `dev` 上，还没进 `main` |
| 睡眠功耗 | 🟡 | 合盖、用电池、从 USB 盘启动，量了三次：14 分钟 4.6 W，26 分钟 4.1 W（构建 `c0c3b2d`），35 分钟 4.0 W（构建 `0404359`）；睡前空闲时是 7.6 W。也就是睡一小时掉约一成电：处理器核心关了，其余几乎都没断电。已写好一份记录（开关 `nap`，在待测的那一项里，只读）：睡眠前后各记一次每个核心的休息情况、系统盘的 USB 链路状态和温度。本移植自己选择保持通电的部分是已知的：USB 控制器和上面的系统盘、内存、显卡、处于休息状态的两个无线模块；要真正降下来得让芯片进入自己的深度睡眠，这要等系统装进内置硬盘之后 |
| 定位 | ✅ | 苹果地图能定位到本机位置（构建 `9acee5b`，上机）。原先缺的是：每次 Wi‑Fi 扫描后要通知系统“保存的网络列表已更新”，这是 OPPO Pad Mini 项目找到的。此后默认启用；`surface-loc=0` 可以关掉 |
| 苹果账号 | 🧪 | 待测的那一项给 macOS 本机自己的序列号、主板号和网卡标识（在机主电脑上一次性随机生成，见“对苹果自带程序和服务的改动”第 12 行）。上机（构建 `9acee5b`）：启动正常，序列号能看到，登录提示“验证失败，未知原因”。此后在这一项里账号相关的服务也不再被告知这是虚拟机，还没上机。Apple Music 不在此列 |
| AirDrop | 🧪 | 已写好、只做过主机上的检查：上游参考包里的 AirDrop 接口（`awdl0`，UniXNU-sheng 的 `WifiAwdl.cpp`，原样使用）编进内核，在 Wi‑Fi 起来之后启动；带 `awdl=1`（待测的那一项）时点对点服务 `wifip2pd` 正常运行、不再用替身，并且不向共享相关的服务报告虚拟机。还没在机器上跑过；AirDrop 占用信道时还不会通知蓝牙让路 |
| 外接显示器 | 🧪 | USB-C DisplayPort，四步写了前两步：读 USB‑C 口的插拔报告；插上显示器后读它的能力和身份。还没有画面。构建 `967be92`：不再重启（最初是读了一个时钟被固件关着的控制器），和负责报告端口状态的控制处理器之间的通道已经连上。读显示器这一步要等有外接显示器才能测 |
| 摄像头 | 🟡 | 两颗彩色感光元件都能把真实画面送进内存（构建 `7e8f5b8`）：前 OV02C10 1928x1092 每秒 30 帧，后 OV13B10 2104x1560 每秒 60 帧，链路没有错误。指示灯是引脚 113，机主已亲眼看到；同一个引脚也给感光部分供电，所以灯不亮就没有画面（引脚拉低时前摄像头出的是全黑画面）。目前只能手动：`sudo sysctl kern.surface_camera=3`（前）、`=4`（后）、`=5`（只点灯），各约 5 秒，画面不保存。还没写：把原始画面处理成彩色，以及给 macOS 用的相机。红外摄像头不做 |
| 程序兼容性 | 🟡 | 照 OPPO Pad Mini 移植做的两处内核修复（调入系统共享库时被信号打断；系统报告的处理器频率），加上框架自带的 `pipe2` 和本地网络规则。构建 `cad920f` 里运行正常；各自解决的问题还没有逐个验证。同一个构建起，`usermanagerd` 不再每次启动都因断言退出（设备树声明数据会保留） |
| 视频硬件解码 | ⬜ | 现在由处理器解码。OPPO Pad Mini 移植在相近的视频单元上已经做通 |
| 屏幕键盘、自动旋转、自动亮度 | ⬜ | 不接键盘盖时用。OPPO Pad Mini 移植三样都有 |

## 硬件

| 部件 | Surface Pro 12 寸二代（2150） |
| --- | --- |
| 芯片 | Snapdragon X2 Plus `X2P-42-100`（Kalambo）：Glymur 平台，只启用 CPU 簇 1，6 个 Oryon 核心 |
| 内存 | 16 GiB LPDDR5X |
| 存储 | 512 GB UFS |
| 显卡 | Adreno X2-45 |
| Wi‑Fi / 蓝牙 | FastConnect 7800，PCI `17cb:1107` |
| 基带 | Snapdragon X65，PCIe，PCI `17cb:0308` |
| 屏幕 | 12 寸 2196×1464，经原厂 UEFI GOP |
| 键盘、触控板、电池 | Surface Aggregator Module（SAM） |
| 固件 | 原厂 Surface UEFI 10.5150.155（2026-11-05） |

数值来自机主这台机器的 ACPI 表和 Windows 下的硬件清单，与主线 Linux 的 `glymur.dtsi`、`kalambo.dtsi` 一致。本项目开始时，没有查到其他 X2 系列机器的移植。

## 启动过程

```
Surface UEFI（关闭 Secure Boot） →  UniXNU.efi（菜单） →  DarwinBoot.efi  →  XNU 内核  →  macOS 27.3
```

所有东西都在一块外置 USB 硬盘上，由 `tools/make-surface-usb-disk.py` 划分：

| 分区 | 内容 |
| --- | --- |
| 1 | EFI 系统分区：引导程序、内核、启动菜单 |
| 2 | macOS 系统镜像，按扇区号读取 |
| 3、4 | 启动日志（最近 64 次）和无线固件 |
| 5 | macOS 数据卷 |

更新引导和内核（`--update-loader`）不动第 2 到第 5 分区，已装的系统、保存的数据和日志都保留。

## 构建和运行

需要一台装了 Xcode 的 Mac、一块会被清空的外置 USB 硬盘，以及已关闭 Secure Boot、并保存好 BitLocker 恢复密钥的 Surface。仓库不提供任何预编译产物：构建时从你 Mac 上的苹果官方恢复镜像里取 macOS 系统镜像。

```sh
mkdir -p ~/surface-macos-build && cd ~/surface-macos-build
git clone https://github.com/olunx/UniXNU-surface-pro-12in-2nd
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --check           # 只检查缺什么，不改任何东西
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --install-tools   # 安装 Homebrew 包和 Rust 工具链
UniXNU-surface-pro-12in-2nd/tools/build-local.sh                   # 构建
```

构建结束时会打印 `device repository : <提交号>`，以及把结果写入硬盘的命令。

```sh
# 第一次：硬盘会被清空。--list 可以列出外置硬盘。
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
    --ipsw UniversalMac_27.3_26C5035r_Restore.ipsw --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip --disk diskN

# 以后每次构建完：只换引导和内核，数据和日志保留。
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
    --update-loader --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip

# 把盘上所有启动的日志导出成一个 zip。
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py --dump-log surface-logs.zip
```

`--new-data` 会重置数据卷，里面保存的东西全部丢失。更新时不要加。

不需要设备就能跑的检查：

```sh
python3 tests/boot-args.py
python3 tests/kernel-patches.py <UniXNU 目录> <XNU 目录>
python3 <UniXNU 目录>/scripts/porting-record.py check --device .
```

## 启动菜单

按数字键直接启动对应的项；不按键启动第一项。

| 按键 | 启动项 |
| :-: | --- |
| 不按 | 测试中，全部放在这一次开机里：AirDrop；macOS 的摄像头（QuickTime Player、Photo Booth）；5G 连接显示为 5G 而不是 LTE；本机自己的序列号（用于登录苹果账号）；显卡使用芯片的系统缓存；睡眠前后的运行记录。其余和日常那一项相同（**会用 SIM 卡的流量**） |
| 2 | 日常，也是退路：所有在机器上跑通过的功能，含睡眠、亮度、清晰的显示大小、5G、Wi‑Fi、蓝牙和声音（**会用 SIM 卡的流量**） |
| 3 | 测试中（只在 `native-metal` 分支）：原生 Metal，用为 X2‑45 构建的 NativeMetal 代替 Turnip，其余同日常那一项 |
| 4 | Windows，仅这一次 |

2026-12-27 起，不按键启动的是待测的那一项，按 2 是日常（机主定的：一次开机测完所有待测项；启动失败就按 2 退回）。大概率会让启动出问题的改动才单独占一项。

菜单里只留在用的几项。其余开关都还在代码里，不用重新构建就能试：`make-surface-usb-disk.py --update-loader --args "surface-gpu-opp=3"` 会给每个启动项加上参数；可用的开关列在 [boot-menu.toml](boot-menu.toml) 开头。每个驱动都有自己的开关，写成 `surface-<名字>=N` 或列表 `surface-on=wifi:4,bt:2`。

## 已知问题

- 机身发热、耗电快：处理器核心不降频、不休眠。
- 屏幕顶边偶尔有一条花纹。
- 5G：macOS 会在后台下载。不用时关掉移动数据，或者关机。

## 接下来做什么

第一层的基础功能在 `main` 上都能用。那里还剩一处：系统设置里没有“个人热点”一栏（菜单栏里有，能正常连接）。

2026-12-26 已完成：框架从本项目原先用的分叉版本换到现在的 UniXNU 框架 `UniXNU/UniXNU` `4a9aab7`。已在实机运行（编译号 `646ece9`），各项功能和以前一样，现已合并进 `main`。除显示驱动暂时留在旧版本外，各组件都跟框架固定的版本走。接下来的顺序（机主 2026-12-26 定）：先把 `dev` 上的优化项逐项上机，然后做登录 Apple 账户，全部测好之后才把系统写入内置硬盘（双系统，见下），再把显示驱动跟到新版本。那次启动里休眠唤醒后头几秒的卡顿，原因是只用 6 GiB 时内存被大量压缩；用 14 GiB（`dev` 上从 `dba8f56` 起是默认）后没有内存被压缩。

再往后是第二层：把 macOS 装进内置硬盘、和 Windows 并存（Windows 留作应急；机主明确同意之前不写内置硬盘）、处理器空闲省电和睡眠耗电、多点触控、更多内存、外接显示器、摄像头。其中几项已经写在 `dev` 分支上，还没有上机。这些项原先写在单独的 `optim` 分支上，2026-12-26 并入 `dev`；每一项上机通过后再进 `main`。

框架新的原生 Metal 路线已在 2026-12-25 读过源码，这次不采用。`NativeMetal` `7b8620c` 只认 Adreno 740 和 750：生成显卡指令的部分（约 2.8 万行）按 A7xx 的寄存器布局写死，没有 A8xx 的代码。本机的 X2-45 属于 A8xx 第二代，所以继续用 metal2vulkan + Turnip；框架把这条路线标为弃用但仍保留，它对 A8xx 的支持来自 Mesa 主线。已有一个带 Adreno 830 指令生成的分叉（[mccding/Snapdragon8Elite-Hackintosh](https://github.com/mccding/Snapdragon8Elite-Hackintosh)），针对的是 A8xx 第一代、另一套内核驱动和较旧的 NativeMetal。本机的内核驱动正是 NativeMetal 对接的那一个，缺的只是 A8xx 的指令生成：算第二层里的大项；上游有了 A8xx 支持之后，就只剩补这款显卡的参数。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `board.toml`、`boot-menu.toml` | 机型信息、默认启动参数、启动菜单 |
| `dts/`、`configs/` | 设备树和构建配置 |
| `package/yoga-usb/` | 驱动：`Surface*.cpp` 和 `surface_*.c` 是本机的；`Yoga*` 文件来自 X1E 基线 |
| `package/snap-i2c/`、`snap-touchpad/`、`wcn/`、`qbt/`、`yoga-cdc/` | 触摸屏、触控板、无线固件加载、蓝牙传输、USB 控制台 |
| `package/cell-menu/` | 5G 菜单栏小工具（Swift） |
| `patches/` | 对 XNU、ArmCpu、显卡驱动和 Mesa 的修改 |
| `tools/` | 构建、制盘、日志工具 |
| `tests/` | 驱动的模拟测试，以及对启动参数和补丁的检查 |
| `porting.toml` | 每一轮修改、每一次启动的记录 |
| `AGENTS.md` | 本仓库的工作约定 |

## 仓库里没有什么

- 没有 macOS 镜像、苹果的二进制文件或预编译内核。构建时读取你自己 Mac 上的苹果恢复镜像。
- 没有厂商固件。Wi‑Fi 和蓝牙固件在构建时从 linux-firmware 下载，按 SHA-256 核对。音频固件只存在于每台机器自己的 Windows 驱动包里，从你自己导出的驱动中读取。
- 没有密钥、设备标识和原始日志。
- 没有修改过的苹果程序。构建时会在你自己的 Mac 上、用你自己的系统镜像生成一个：蓝牙服务程序的副本，由 UniXNU 的 QcaBluetooth 组件改掉其中识别芯片的部分（`tools/build-bluetooth-service.py`）。“不改动苹果程序”是本仓库的规则，这是机主决定的唯一例外；它只在要求它的启动项里生效。

构建出来的包里有你建的账户，还有不能转发的固件，只能自己留着。

## 对苹果自带程序和服务的改动

这里记下每一处，方便以后有了不动苹果程序的办法时逐项去掉。真正改过内容的苹果程序只有第 1 项；其余是不让某个服务运行、用自己的程序顶替它的工作，或者写了系统的设置和数据文件。

| # | 对象 | 做了什么 | 原因 | 怎么退回，什么时候可以去掉 |
| :-: | --- | --- | --- | --- |
| 1 | `bluetoothd`、`BlueTool` | **唯一改过内容的苹果程序。** 系统 `bluetoothd` 的一份副本，改了其中识别蓝牙芯片的部分，加一个自己的库 `QcaBTType0.dylib`；`BlueTool` 换成自己写的。内核把这几份文件盖在 `/usr/sbin`、`/usr/lib` 上，系统卷里的原文件没有动（`tools/build-bluetooth-service.py`，`patches/xnu/surface-addon-sbin-switch.patch`） | 系统的蓝牙服务把非苹果芯片都当成 Broadcom，从不打开本机的芯片 | 启动参数加 `surface-sbin=0` 就用回原版（蓝牙不可用）。等驱动能让原版 `bluetoothd` 认出本机芯片，或上游有不改程序的办法 |
| 2 | `mobileactivationd`、`cryptexd`、`wifip2pd` | 程序没改。内核不让它们启动（待测的那一项带 AirDrop 的 `awdl=1`，这时 `wifip2pd` 本身会运行），由替身 `unixnu-absentd` 占住它们的服务名，对请求立即回绝（上游框架的做法；`tools/build-absent-service.py` 把替身放进包里） | 前两个需要 Secure Enclave 身份和 cryptex 卷，本机没有；`wifip2pd` 起不来时，`airportd` 会一直等它，Wi‑Fi 就不工作 | 跟随上游框架。这台机器没有 Secure Enclave，前两个预计长期如此 |
| 3 | `locationd`（定位服务） | 程序没改。日志任务发现它开机后 30 秒内反复自己退出（4 次以上）时，本次开机把它停用，下次开机再试（`tools/build-wifi-log.py`） | 它反复退出时，Wi‑Fi 设置页和开关会一直等它 | `sudo launchctl enable system/com.apple.locationd`。定位做好后删掉这一段 |
| 4 | 系统日志设置 | 给 `com.apple.iconservices`、`com.apple.renderbox` 两个子系统打开“记录私有数据”（`/Library/Preferences/Logging/Subsystems` 下两个文件） | 查应用图标不显示的问题 | 删掉这两个文件。图标问题查完后去掉 |
| 5 | Spotlight、Apps、Siri AI 进程 | 程序没改。图标检查做完后把这三个进程结束一次，系统会自动重新启动它们 | 同上 | 和第 4 项一起去掉 |
| 6 | Wi‑Fi 密码握手 | 程序没改。握手由包里自带的 `wpa_supplicant` 2.12 完成（自己的启动任务），没有用系统自己的。系统的 Wi‑Fi 菜单照常扫描和加入网络，密码由内核转交给它 | Wi‑Fi 驱动移植自 Linux，握手照上游项目的做法交给 `wpa_supplicant` | 要去掉得让系统自己的握手流程接管，暂无计划 |
| 7 | 摄像头扩展 | 程序没改。自己写的相机扩展，临时签名里带苹果私有的权限项，由启动任务注册，没有走系统扩展的安装流程（`tools/build-camera.py`） | 没有苹果开发者签名 | 只在按键 3 启用；构建时 `SURFACE_CAMERA=0` 可以不带 |
| 8 | 声音设备 | 程序没改。在 `/Library/Audio/Plug-Ins/HAL` 放了音频插件 `ShengAudio.driver`，这是系统留给第三方的位置 | 系统靠插件才列出声音设备 | 不打包即可 |
| 9 | 显示大小 | 程序没改。在 `/Library/Displays` 下放了本机屏幕的覆盖文件，是系统留给第三方的位置 | 增加清晰的显示大小 | 删掉文件 |
| 10 | 账户和设置助理 | 程序没改。预先做好的数据卷：一个本地管理员账户，自动登录，跳过设置助理（`tools/add-macos-account.py`） | 开机直接到桌面 | 删掉 `private/account-data.dbr` 后重新构建 |
| 11 | 内核和启动安全 | 内核用苹果公开的 XNU 源码加补丁自己构建（本仓库 28 个补丁，上游框架 72 个）；系统卷没有苹果的封印清单，改由机主签名的策略逐块校验；包里的程序靠机主自己的信任缓存运行；没有 Secure Enclave，系统认证走苹果自带的软件路径（`acm_fastsim`） | 在非苹果硬件上启动的前提 | 属于框架本身，跟随上游 |
| 12 | 告诉 macOS 的本机标识 | 程序没改。这台机器在 macOS 里没有序列号、主板号和网卡标识。`tools/make-identity.py` 在机主的电脑上一次性生成三个随机、格式合规的值（私有文件，不进仓库和日志；不属于任何真实设备，也没有在任何地方登记）；带开关 `id` 时（只有待测的那一项）内核把它们放到系统读取的位置：序列号、主板号，以及带 MLB 和 ROM 的 NVRAM 镜像（`patches/xnu/surface-own-identity.patch`）。硬件 UUID 不变。上机（构建 `9acee5b`）启动正常、序列号能看到；登录失败，此后在这一项里账号、FairPlay、推送和消息几个服务也不再被告知这是虚拟机（上游框架的 `vmm-hide` 名单，由本仓库的补丁填上） | 登录苹果账号（机主要求，用不重要的账号测试） | 不带这个开关；删掉 `private/identity.env` 则启动包里完全没有这些值 |

除蓝牙外，不反汇编、不修改任何苹果程序（见 [AGENTS.md](AGENTS.md)）。以后每加一处对苹果程序或服务的改动，都在这张表里加一行。

## 风险

- 这是针对一台机器的研究性移植，可能卡死、重启、发烫，也可能丢失数据卷里的数据。
- 不要在其他型号上运行。这里的寄存器地址和供电设置只属于这块主板。
- 关闭 Secure Boot 后，Windows 会要求输入 BitLocker 恢复密钥。先把密钥保存好。
- 目前没有任何代码写入内置硬盘。计划中的安装是把 macOS 放在内置硬盘上机主腾出的空间里，和 Windows 并存，要等机主明确同意；相关代码在 `dev` 分支上，写入开关是关着的。
- 5G 上网按你的套餐计费，漫游更贵。
- 改动启动方式之前，先向微软确认保修。
- 苹果的软件许可只允许在 Apple 品牌的硬件上安装 macOS。请自行确认适用于你的条款；这不是法律意见。

## 致谢与许可

- [UniXNU](https://github.com/UniXNU/UniXNU)：引导程序、引导链和本移植所依赖的框架。
- [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x)：本仓库从它的 `2ad5ffd` 派生。X1E 基线（引导链、补丁、驱动源码、CI）是该项目的成果；沿用下来的文件保留 `yoga` 前缀。
- UniXNU-sheng（小米平板 6S Pro 的移植）：Wi‑Fi、蓝牙、睡眠的参考。
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)（一加平板 2 Pro 的移植）：有一处内核改动来自它（macOS 27 的 libdispatch 对工作队列的一种新探测方式，内核不认识它时 `locationd` 会反复崩溃；框架自带同样的改动 `kqueue-wl-discover-only.patch` 之前，本仓库一直以补丁形式带着它）；它对 macOS 27.3 的 Wi‑Fi 服务需要驱动做什么的记录，是这部分的参考。`patches/xnu/surface-compressor-fit.patch`（8 GiB 以上内存的地址空间划分，`dev` 分支）的方法和头文件也来自它，APSL-2.0。
- [GuangYiDing/OPPO-Pad-Mini-macOS-Release](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release)（原在 nansi00 名下）和它的 [UniXNU](https://github.com/GuangYiDing/UniXNU)：USB 主机模式、外接显示器和摄像头的对照参考；`dev` 分支有两处内核修复照它们做（补丁里写明出处；另有两处在框架带来同样改动之前也是照它们做的）。
- 主线 Linux（`glymur.dtsi`、`kalambo.dtsi`，Surface Aggregator、Adreno、MHI、ath12k 驱动）和 Omarchy 为这台机器写的设备树：硬件描述的来源。
- Mesa（Turnip）：显卡的用户态驱动。
- [Snapintosh](https://github.com/Snapintosh)：X2 显卡部分的对照参考。

各文件带有自己的许可声明，继承来的软件包保留各自的 `LICENSE` 文件。只在 Linux 驱动里才有的寄存器参数（显卡、USB 3 PHY、扬声器功放、DisplayPort、摄像头）由 `tools/gen-surface-*.py` 从那些文件生成；生成的头文件和直接依据它写的代码（`package/yoga-usb/Surface*Tables.h`、`surface_wsa884x.*`、`surface_camera.*`、`SurfaceCamera.cpp`）沿用来源的许可 GPL-2.0-only。本项目是独立项目，与 Apple、Microsoft、Qualcomm 没有任何关联。所有内容按现状提供，不作任何保证。
