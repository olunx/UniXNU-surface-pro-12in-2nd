# 在 Surface Pro 12 寸（二代）上运行 macOS

[English](README.md) | **简体中文**

把 macOS 27.3.1 移植到 **Microsoft Surface Pro 12 寸二代**（型号 2150，5G 商用版，Snapdragon X2 Plus `X2P-42-100`）的实验项目，基于 [UniXNU](https://github.com/UniXNU/UniXNU)。系统直接跑在这台机器上：原厂 Surface UEFI 从外置 USB 硬盘启动 UniXNU 引导程序，再启动苹果开源的 XNU 内核。不是虚拟机，也不是远程桌面。

先看这三段，其余是补充说明：

1. [现在到哪一步了](#现在到哪一步了)：硬件通了哪些，优化做了哪些
2. [想参与开发](#想参与开发)
3. [想装到自己的机器上](#想装到自己的机器上)

## 现在到哪一步了

**2026-12-31：日常能用，系统在外置 USB 盘上。** 约 55 秒进桌面；显示、键盘盖、触控板、触摸屏、Wi‑Fi（含 6 GHz）、蓝牙、5G、声音、麦克风、睡眠、苹果账号、定位、AirDrop、摄像头、两个音量键、屏幕键盘、自动亮度和自动旋转都可用。通过的功能都已并进日常项（`ff69f2d` 上机正常）。下一步：把系统装进内置硬盘、和 Windows 并存，只读验证已通过，等机主放行；外接显示器前两步已通过（`fc58fa2`），第三步（点亮）链路已通到显示器（`c1fcf88`），显示器逐帧收到了带颜色的测试图（`67522b4`），`1cd2d8c` 上显示器亮了背光但没有画面（到达的内容每帧都不同，最可能是像素时钟只有以为的一半），`82584c4` 上外接显示器亮了 ✅（控制器自带的棋盘格测试图，2560×1440 和 3840×2160 都清晰完整；还不是 macOS 桌面），第四步（给 macOS 当第二块屏）还没写。拔显示器的线不再登出桌面（`166b8a6`）。开机后 Wi‑Fi 自己连上（`e594385`）。蓝牙恢复可用（`9a64e02`；`9366261` 到 `e594385` 这几版里 macOS 没有蓝牙，AirDrop 也因此不行）。之后是 USB 3、视频硬件解码和续航；90 Hz 试了六轮没成，先放下。

| | |
| --- | --- |
| 系统 | macOS 27.3.1（26C91）。装着 27.3 测试版的旧盘不能用它更新，要重新制盘 |
| 最近一次上机的构建 | `5070e15`（2027-01-01）。标 🧪 的是写好了、还没上机的 |
| 分支 | `main` 的代码是 `5070e15`，即最近一次上机的构建；`dev` 在它之后有标 🧪 的改动，还没构建 |
| 验证过的机器 | 只有一台：2150，16 GB / 512 GB，固件 10.5150.155 |
| 系统在哪 | 外置 USB 硬盘。内置硬盘不使用、不写入，Windows 保持原样 |
| 这不是什么 | 不是安装器，没有预编译的包，换一个型号不能用 |

✅ 可用　🟡 部分可用　🧪 写好了、还没上机　⬜ 没开始　❌ 不做

### 硬件

| 部件 | 状态 | 一句话 |
| --- | :-: | --- |
| 引导 | ✅ | 原厂 UEFI（关闭 Secure Boot）→ UniXNU → XNU |
| 处理器 | ✅ | 6 个核心全部运行 |
| 内存 | ✅ | 16 GB 里 14 GB 可用 |
| 屏幕 | ✅ | 2196×1464，清晰显示，可选大小，可手动竖屏；60 Hz |
| 亮度 | ✅ | 控制中心和键盘亮度键 |
| 显卡 | ✅ | 桌面有 Metal 加速（经 Vulkan 转译）；卡死后 3 秒内自动恢复 |
| 系统盘 | ✅ | 外置 USB 硬盘或 U 盘，USB 3 |
| 内置硬盘 | 🟡 | 只读可用：能读，机主为本移植建的两个分区都认到；还没有写入过，不作系统盘 |
| USB | 🟡 | USB 2 的硬盘、鼠标、扩展坞可用；运行中插入的 USB 3 设备只有 USB 2 速度。不带系统盘的那个口用命令交给 macOS 自己的 USB 驱动以后，U 盘以 USB 3（5 Gbit/s）连上并能读写（`2dcf9b2` 上机），交出去期间合盖睡眠也正常（`a042203`）；还不是默认 |
| 键盘盖、触控板 | ✅ | 打字、轻点、拖动、两指滚动 |
| 触摸屏 | ✅ | 最多 8 指，滚动、缩放、切换桌面 |
| 电池 | ✅ | 菜单栏显示电量和充电状态 |
| 关机、重启、睡眠 | ✅ | 合盖、电源键、苹果菜单都能睡，按键或开盖唤醒 |
| Wi‑Fi | 🟡 | 能连接、能上网，包括要网页认证的开放网络；网络列表正常；6 GHz 能扫到、能加入（WPA3，`2dcf9b2` 上机）；手机热点只在菜单栏的列表里出现 |
| 蓝牙 | 🟡 | 可用：`9a64e02` 上 macOS 重新有了蓝牙，AirDrop 能发现对方（`9366261` 到 `e594385` 这几版里没有）；蓝牙鼠标可用，键盘、音频、传文件没试过 |
| 5G | ✅ | 能上网，菜单栏有开关和流量显示；默认不漫游 |
| 声音、麦克风 | ✅ | 扬声器和两颗麦克风 |
| 摄像头 | ✅ | QuickTime 和 Photo Booth 的预览、录制正常，前后方向都对；用原生 Metal 的那一项里 Photo Booth 也能打开（`2dcf9b2` 上机）；它底部那条白色是 Photo Booth 自己放历史照片的一栏，不是问题 |
| 音量键 | ✅ | 音量加、音量减都可用 |
| 自动亮度、自动旋转 | ✅ | 都生效（`a042203` 上机，机主确认）：亮度跟着环境光变，机器竖起来画面跟着转、放平转回来；菜单栏工具里可以锁定旋转。`ff69f2d` 起每个启动项都带（那一版的日常项里转动和自动亮度都正常） |
| 外接显示器 | 🟡 | 四步过了前两步（`fc58fa2`、`166b8a6` 上机）：认得出显示器插上、读得到它的能力和身份（Studio Display，4 条通道，3840×2160 60 Hz）。第三步（点亮）在 `c1fcf88` 上走到了头：锁相环锁上、链路训练一次通过、显示器自己报告“收到画面”，但屏幕是黑的。`67522b4` 查明发出去的画面不是黑的（显示器自己算的校验值证明它逐帧收到了带颜色的图），`1cd2d8c` 上显示器亮了背光、没有画面：到达的内容每一帧都不一样，而且每秒只有 30 帧。对照内置屏的设置，最可能的原因是像素时钟实际只有以为的一半；**`82584c4` 上机：外接显示器亮了 ✅**，Studio Display 上显示出控制器自带的棋盘格测试图，2560×1440 和 3840×2160（60 Hz）都清晰完整。查实的两件事：这颗芯片在 5.4 Gbit/s 下 PHY 给像素时钟的输出是 675 MHz，不是 Linux 写的 1350 MHz；链路训练要给足时间。第四步（给 macOS 当第二块屏）分三段：第一段 `8f9c9e2` 上机通过 ✅，画面改由显示处理器送出（和内置屏同一条通路，用内置屏没用到的部件），纯色画面按 60 帧显示，内置屏不受影响；第二段 `47be918` 上机通过 ✅，内存里的彩条图以 3840×2160、60 帧显示出来，显示器的校验值证明每个像素都原样到达；第三段 `85d1f10` 上机通过 ✅：macOS 把 Studio Display 当成第二块屏，桌面延伸过去，3840×2160，13 分钟没有掉线、没有错误。颜色泛白已查明并改好默认值（macOS 给这块屏的是已经编码过的半浮点帧，原来多提亮了一次；机主用开关当场确认）。拔线再插回也正常（`6c6289b`）。每帧拷贝改成四个线程一起做，从 22 到 26 毫秒降到 10 到 12 毫秒（`71230b7` 上机，机主：比之前顺）。带着显示器开机也正常了（`5070e15`：开机时两个 USB 口都问一遍哪个是系统盘，多花 0.12 秒），外接屏自己亮、自己出桌面 |
| 视频硬件解码 | 🟡 | 视频单元能启动并正确解出一张内置图片；播放视频仍由处理器解码 |
| 90 Hz | 🟡 | 面板支持，但六轮、二十多种时序都没让它显示出 90 Hz 的画面；先放下，试验开关还留着 |

### 系统功能

| 功能 | 状态 | 一句话 |
| --- | :-: | --- |
| 登录、Safari、时钟 | ✅ | 自动登录；网页正常 |
| 苹果账号 | ✅ | 能登录（iCloud 等） |
| 定位 | ✅ | 苹果地图能定位 |
| AirDrop | 🟡 | 断开 Wi‑Fi 或路由器用 149 信道时，和 iPhone 双向互传成功；连着其他信道时还看不到对方 |
| 屏幕键盘 | ✅ | 用苹果自带的辅助功能键盘：桌面上由菜单栏工具开关，登录和锁屏时没有键盘才自动出现 |
| 重启到 Windows | ✅ | 启动菜单按 3，或一条命令；只生效一次 |
| Apple Music 原生播放 | ❌ | 需要伪造苹果的设备证明，本项目不做；可用浏览器打开 music.apple.com |

### 优化

| 项目 | 状态 | 一句话 |
| --- | :-: | --- |
| 开机速度 | ✅ | 约 55 秒进桌面（原来约 86 秒）；系统盘读取加快后登录窗口又早了约 5 秒 |
| 系统盘读取 | ✅ | 读到的数据放进普通内存，一条命令最多读 128 KB：系统读盘从约 35 MB/s 到 60–73 MB/s |
| 显卡变频 | 🟡 | 按负载在 410–760 MHz 之间变化 |
| 显卡使用芯片的系统缓存 | ✅ | 已启用 |
| 处理器空闲省电 | ✅ | 空闲核心进保持状态，屏幕亮着空闲时约省 1 W |
| 处理器按负载调速 | ✅ | 闲时降到最低档，忙时到固件的 3.9 GHz；流畅、不热 |
| 14 GB 内存 | ✅ | 已是默认 |
| 5G 后台流量 | ✅ | 标记为按流量计费，后台下载大幅减少 |
| 睡眠耗电 | 🟡 | 合盖约 3.4 W（原来约 4 W）：睡眠时停掉屏幕这一级是默认；再关显卡、USB、系统盘链路的第 3 级是每个启动项的默认（`ff69f2d` 起；之前只在待测的那一项）：上机睡了七次都正常醒来，连着睡的 4.3 小时量得约 2.9 W；芯片深度睡眠要等系统装进内置硬盘 |
| 原生 Metal（不经 Vulkan） | 🟡 | 不花屏，流畅程度和日常项相当或更好；两个启动项都用它画图（日常项从 `ff69f2d` 起）；`surface-metal=0` 回到 Turnip |
| 装进内置硬盘，和 Windows 并存 | 🧪 | 已写好；只读验证（分区、空间、读取、睡眠后再读）在机器上通过；写入开关锁着，等机主放行 |
| 打开 Secure Boot 启动（去掉红锁） | 🧪 | 已写好，默认不启用 |

### 已知问题

- 续航短：合盖睡眠约 3 到 4 W，芯片还不会深度睡眠。
- 5G：macOS 会在后台下载。不用时关掉移动数据，或者关机。
- Secure Boot 关着时，每次进 Windows 都要输 BitLocker 恢复密钥。
- 其余几处小毛病（Wi‑Fi 热点列表、AirDrop 的信道）见详细状态。

每一项的细节和开关在 [详细状态](docs/status.zh-CN.md)；哪个构建、哪次启动、日志里看到了什么，在 [porting.toml](porting.toml)。

## 想参与开发

**需要什么。** 一台装了 Xcode 的 Mac。没有这台 Surface 也能改代码、跑主机测试；上机验证需要同型号的机器。

**先读。** [AGENTS.md](AGENTS.md)（工作约定）和 [porting.toml](porting.toml)（每一轮修改和每一次开机的记录）。

**分支。**

| 分支 | 用途 |
| --- | --- |
| `dev` | 日常开发，每次尝试都推到这里 |
| `main` | 主线：做好的功能合并到这里。最近一次合并是 2027-01-01（`5070e15`，上过机）；还没并入日常项的功能只在不按键的那个启动项里 |

只有这两个分支。

**取代码、构建。** 仓库不带任何预编译产物，构建时从你 Mac 上的苹果恢复镜像里取系统。

```sh
mkdir -p ~/surface-macos-build && cd ~/surface-macos-build
git clone https://github.com/olunx/UniXNU-surface-pro-12in-2nd
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --check           # 只检查缺什么，不改任何东西
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --install-tools   # 安装 Homebrew 包和 Rust 工具链
UniXNU-surface-pro-12in-2nd/tools/build-local.sh                   # 构建
```

**不需要机器就能跑的检查。**

```sh
python3 tests/boot-args.py                                   # 启动参数长度和开关
sh tests/usb-hid.sh                                          # 各驱动的模拟测试都在 tests/，编译命令在文件第二行
python3 <UniXNU 目录>/scripts/porting-record.py check --device .   # 记录是否跟上了代码
```

**代码在哪。**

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

**改代码时的规矩。**

- 每个新功能一个开关，写成 `surface-on=wifi:4,bt:2` 这样的列表或 `surface-<名字>=N`；可用的开关列在 [boot-menu.toml](boot-menu.toml) 开头。
- 和硬件无关的判断放进头文件，配一个主机测试。
- 改代码的同时更新 `porting.toml` 里对应区域的记录。
- 不反汇编、不修改苹果的程序（唯一的例外见下面“对苹果自带程序和服务的改动”）；不写内置硬盘；密钥、设备标识、原始日志、厂商固件不进仓库。
- 待测的改动攒成一批，放进不按键启动的那一项，一次开机测完。

**上机和取日志。** 见下一节的第 3 到第 6 步。每次开机的日志都留在盘上（最近 64 次），`--dump-log` 一次导出。

**接下来做什么。** 装进内置硬盘（等机主放行）；外接显示器的前两步再上机；USB 口默认用 macOS 自己的驱动；外接显示器的后两步；视频硬件解码的后半部分；去掉红锁；芯片深度睡眠。顺序和每一项的现状见 [详细状态](docs/status.zh-CN.md#接下来做什么)。

## 想装到自己的机器上

**先确认三件事。**

- 只在 **2150（Surface Pro 12 寸二代，5G 版）** 这一个型号上验证过。别的型号不要试：寄存器地址和供电设置只属于这块主板。
- 这不是安装器。系统装在一块**外置 USB 硬盘**上，从它启动；内置硬盘和 Windows 不动。
- 你要自己构建：需要一台装了 Xcode 的 Mac。先读完下面的[风险](#风险)。

**步骤。**

1. **准备。** 在 Windows 里保存好 BitLocker 恢复密钥，然后在固件设置里关闭 Secure Boot。准备一块 USB 3 的外置硬盘（会被清空）。在 Mac 上下载苹果的恢复镜像 `UniversalMac_27.3.1_26C91_Restore.ipsw`。
2. **构建。** 按上一节的三条命令。`--check` 会列出还缺什么，包括要从你自己机器的 Windows 里导出的驱动（音频固件只在那里有）。构建结束时会打印 `device repository : <提交号>` 和下一步的命令。
3. **第一次制盘。** 先运行 `UniXNU-surface-pro-12in-2nd/tools/add-macos-account.py`，建一个在 Surface 上登录用的账户。 硬盘会被清空；`--list` 可以列出外置硬盘。

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
       --ipsw UniversalMac_27.3.1_26C91_Restore.ipsw --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip --disk diskN
   ```

4. **启动。** 把硬盘插到 Surface 上开机，从 USB 启动。出现菜单后按 **2**（日常项）；不按键进的是带测试项的那一项。用构建时生成的账户自动登录。
5. **以后更新。** 重新构建后只换引导和内核，数据和日志保留。不要加 `--new-data`，它会清空数据卷。

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
       --update-loader --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip
   ```

6. **出问题时。** 进不了桌面就长按电源键关机，再开机按 2。把硬盘插回 Mac 导出日志：

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py --dump-log surface-logs.zip
   ```

7. **回到 Windows。** 拔掉硬盘开机，或者在启动菜单按 3。Secure Boot 关着时 Windows 会要 BitLocker 恢复密钥。

构建出来的包里有你建的账户，还有不能转发的固件，只能自己留着，不要上传。

## 其他说明

### 启动菜单

按数字键直接启动对应的项；不按键启动第一项。

| 按键 | 启动项 |
| :-: | --- |
| 不按 | 日常项的全部，加上正在测的：外接显示器的第一步；显卡自检和原生 Metal 插件的日志查看也只在这一项里（**会用 SIM 卡的流量**）。进不了桌面就重启按 2 |
| 2 | 日常，也是退路：所有在机器上跑通过的功能（**会用 SIM 卡的流量**），`ff69f2d` 起包括原生 Metal、自动亮度和自动旋转、6 GHz、第 3 级睡眠 |
| 3 | Windows，仅这一次 |

菜单里只留在用的几项。其余开关都还在代码里，不用重新构建就能试：`make-surface-usb-disk.py --update-loader --args "surface-gpu-opp=3"` 会给每个启动项加上参数。

### 硬件规格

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

### 启动过程

```
Surface UEFI（关闭 Secure Boot） →  UniXNU.efi（菜单） →  DarwinBoot.efi  →  XNU 内核  →  macOS 27.3.1
```

所有东西都在一块外置 USB 硬盘上，由 `tools/make-surface-usb-disk.py` 划分：

| 分区 | 内容 |
| --- | --- |
| 1 | EFI 系统分区：引导程序、内核、启动菜单 |
| 2 | macOS 系统镜像，按扇区号读取 |
| 3、4 | 启动日志（最近 64 次）和无线固件 |
| 5 | macOS 数据卷 |

更新引导和内核（`--update-loader`）不动第 2 到第 5 分区，已装的系统、保存的数据和日志都保留。

### 仓库里没有什么

- 没有 macOS 镜像、苹果的二进制文件或预编译内核。构建时读取你自己 Mac 上的苹果恢复镜像。
- 没有厂商固件。Wi‑Fi 和蓝牙固件在构建时从 linux-firmware 下载，按 SHA-256 核对。音频固件只存在于每台机器自己的 Windows 驱动包里，从你自己导出的驱动中读取。
- 没有密钥、设备标识和原始日志。
- 没有修改过的苹果程序。构建时会在你自己的 Mac 上、用你自己的系统镜像生成一个：蓝牙服务程序的副本，由 UniXNU 的 QcaBluetooth 组件改掉其中识别芯片的部分（`tools/build-bluetooth-service.py`）。“不改动苹果程序”是本仓库的规则，这是机主决定的唯一例外；它只在要求它的启动项里生效。

构建出来的包里有你建的账户，还有不能转发的固件，只能自己留着。

### 对苹果自带程序和服务的改动

这里记下每一处，方便以后有了不动苹果程序的办法时逐项去掉。真正改过内容的苹果程序只有第 1 项；其余是不让某个服务运行、用自己的程序顶替它的工作，或者写了系统的设置和数据文件。

| # | 对象 | 做了什么 | 原因 | 怎么退回，什么时候可以去掉 |
| :-: | --- | --- | --- | --- |
| 1 | `bluetoothd`、`BlueTool` | **唯一改过内容的苹果程序。** 系统 `bluetoothd` 的一份副本，改了其中识别蓝牙芯片的部分，加一个自己的库 `QcaBTType0.dylib`；`BlueTool` 换成自己写的。内核把这几份文件盖在 `/usr/sbin`、`/usr/lib` 上，系统卷里的原文件没有动（`tools/build-bluetooth-service.py`，`patches/xnu/surface-addon-sbin-switch.patch`） | 系统的蓝牙服务把非苹果芯片都当成 Broadcom，从不打开本机的芯片 | 启动参数加 `surface-sbin=0` 就用回原版（蓝牙不可用）。等驱动能让原版 `bluetoothd` 认出本机芯片，或上游有不改程序的办法 |
| 2 | `mobileactivationd`、`cryptexd`、`wifip2pd` | 程序没改。内核不让它们启动（带 AirDrop 的 `awdl=1` 时，也就是不按键和日常两项，`wifip2pd` 本身会运行），由替身 `unixnu-absentd` 占住它们的服务名，对请求立即回绝（上游框架的做法；`tools/build-absent-service.py` 把替身放进包里） | 前两个需要 Secure Enclave 身份和 cryptex 卷，本机没有；`wifip2pd` 起不来时，`airportd` 会一直等它，Wi‑Fi 就不工作 | 跟随上游框架。这台机器没有 Secure Enclave，前两个预计长期如此 |
| 3 | `locationd`（定位服务） | 程序没改。日志任务发现它开机后 30 秒内反复自己退出（4 次以上）时，本次开机把它停用，下次开机再试（`tools/build-wifi-log.py`） | 它反复退出时，Wi‑Fi 设置页和开关会一直等它 | `sudo launchctl enable system/com.apple.locationd`。定位做好后删掉这一段 |
| 4 | 系统日志设置 | 给 `com.apple.iconservices`、`com.apple.renderbox` 两个子系统打开“记录私有数据”（`/Library/Preferences/Logging/Subsystems` 下两个文件） | 查应用图标不显示的问题 | 删掉这两个文件。图标问题查完后去掉 |
| 5 | Spotlight、Apps、Siri AI 进程 | 程序没改。图标检查做完后把这三个进程结束一次，系统会自动重新启动它们 | 同上 | 和第 4 项一起去掉 |
| 6 | Wi‑Fi 密码握手 | 程序没改。握手由包里自带的 `wpa_supplicant` 2.12 完成（自己的启动任务），没有用系统自己的。系统的 Wi‑Fi 菜单照常扫描和加入网络，密码由内核转交给它 | Wi‑Fi 驱动移植自 Linux，握手照上游项目的做法交给 `wpa_supplicant` | 要去掉得让系统自己的握手流程接管，暂无计划 |
| 7 | 摄像头扩展 | 程序没改。自己写的相机扩展，临时签名里带苹果私有的权限项，由启动任务注册，没有走系统扩展的安装流程（`tools/build-camera.py`） | 没有苹果开发者签名 | 每个启动项都带；启动参数 `surface-camera=0` 或构建时 `SURFACE_CAMERA=0` 可以不带 |
| 8 | 声音设备 | 程序没改。在 `/Library/Audio/Plug-Ins/HAL` 放了音频插件 `ShengAudio.driver`，这是系统留给第三方的位置 | 系统靠插件才列出声音设备 | 不打包即可 |
| 9 | 显示大小 | 程序没改。在 `/Library/Displays` 下放了本机屏幕的覆盖文件，是系统留给第三方的位置 | 增加清晰的显示大小 | 删掉文件 |
| 10 | 账户和设置助理 | 程序没改。预先做好的数据卷：一个本地管理员账户，自动登录，跳过设置助理（`tools/add-macos-account.py`） | 开机直接到桌面 | 删掉 `private/account-data.dbr` 后重新构建 |
| 11 | 内核和启动安全 | 内核用苹果公开的 XNU 源码加补丁自己构建（本仓库 28 个补丁，上游框架 72 个）；系统卷没有苹果的封印清单，改由机主签名的策略逐块校验；包里的程序靠机主自己的信任缓存运行；没有 Secure Enclave，系统认证走苹果自带的软件路径（`acm_fastsim`） | 在非苹果硬件上启动的前提 | 属于框架本身，跟随上游 |
| 12 | 告诉 macOS 的本机标识 | 程序没改。这台机器在 macOS 里没有序列号、主板号和网卡标识。`tools/make-identity.py` 在机主的电脑上一次性生成三个随机、格式合规的值（私有文件，不进仓库和日志；不属于任何真实设备，也没有在任何地方登记）；带开关 `id` 时（待测的那一项；`aa133c7` 之后的构建起日常项也带）内核把它们放到系统读取的位置：序列号、主板号，以及带 MLB 和 ROM 的 NVRAM 镜像（`patches/xnu/surface-own-identity.patch`）。硬件 UUID、Wi‑Fi 和蓝牙地址来自第四个值，芯片编号（ECID）：以前每次构建都用同一个，所以用本仓库构建的机器这几项都相同。从现在起新生成的标识文件带自己的编号，ROM 就是 Wi‑Fi 地址；已有的旧文件继续用公共编号、UUID 不变，直到机主运行 `make-identity.py --new-chip`（这一步还没上过机）。上机（构建 `9acee5b`）启动正常、序列号能看到；登录失败，此后在这一项里账号、FairPlay、推送和消息几个服务也不再被告知这是虚拟机（上游框架的 `vmm-hide` 名单，由本仓库的补丁填上） | 登录苹果账号（机主要求，用不重要的账号测试） | 不带这个开关：除芯片编号外，这些值虽在启动包里，但没有东西使用。芯片编号要退回，就把 `identity.env.before-new-chip` 放回原处。不要删除 `private/identity.env`：下次构建会生成新的，硬件 UUID 也会跟着变 |
| 13 | `wifip2pd`（点对点服务）等网卡应答；仍被拒绝时结束一次，让它重新启动 | 程序没改。带 `awdl=1` 时（不按键和日常两项），它来要 AirDrop 的接口时如果无线网卡还没应答，内核让它等到应答为止（实测 13 秒，最多 45 秒；`SurfaceWifiStack.cpp`，`surface-p2pwait=0` 不等；`e594385` 上机，Wi‑Fi 自己连上）。只有它仍被拒绝过时，日志任务才用信号结束它一次（`pkill -9`，`tools/build-wifi-log.py`），之后有程序找它时 launchd 会重新启动它。`166b8a6` 及以前是每次都结束它，时机不对时 macOS 开机后不会自己连网 | 它在无线网卡让接口能应答之前就去连，被拒绝后不再重试，AirDrop 因此发现不了对方（构建 `aa133c7` 实测） | 不带 `awdl=1` 就没有这一步。接口能在它启动前应答时去掉 |
| 14 | AirDrop 的 6 位验证码（`com.apple.Sharing` 的 `PINPairingAirDrop`）关掉 | 程序没改，只是 macOS 自己的一项设置。带 `awdl=1` 时，日志任务在没人设过的情况下写一次，并重新启动 `sharingd` | 验证码要靠在 Apple 服务器上的设备注册，这台机器注册不了；OnePlus Pad 2 Pro 移植项目查到了这一点，关掉后能双向收发 | `sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true`，再重启 |
| 15 | 开关辅助功能键盘（屏幕键盘） | 不改。`surface-osk` 打开和关上 macOS 自己的辅助功能键盘：登录窗口和锁屏上没有键盘时自动出现；桌面上只在菜单栏 app 的“屏幕键盘”打开时出现（`kern.surface_osk`）。它的签名带着做这件事的 Apple 私有权限（`tools/build-touch-keyboard.py`） | 不接键盘盖也要能打字 | 构建时加 `SURFACE_OSK=0`；马上去掉：`sudo rm /Library/LaunchAgents/org.surface.osk.plist` 后重启 |
| 16 | 平板转动时，由本项目自己的工具切换显示大小 | 程序没改；用的是系统设置里那个调用，只对这次登录有效。带传感器的启动项里（`a042203` 之后是每一项；之前只有待测的那一项），平板侧立时 `package/cell-menu/turn.swift` 选竖屏大小，转回来时恢复原来的大小 | macOS 自己不会转内置屏幕 | 菜单栏 app 里的“锁定旋转”，以后的启动也记着 |

除蓝牙外，不反汇编、不修改任何苹果程序（见 [AGENTS.md](AGENTS.md)）。以后每加一处对苹果程序或服务的改动，都在这张表里加一行。

### 风险

- 这是针对一台机器的研究性移植，可能卡死、重启、发烫，也可能丢失数据卷里的数据。
- 不要在其他型号上运行。这里的寄存器地址和供电设置只属于这块主板。
- 关闭 Secure Boot 后，Windows 会要求输入 BitLocker 恢复密钥。先把密钥保存好。
- 目前没有任何代码写入内置硬盘。计划中的安装是把 macOS 放在内置硬盘上机主腾出的空间里，和 Windows 并存，要等机主明确同意；相关代码已经在仓库里，写入开关是关着的。
- 5G 上网按你的套餐计费，漫游更贵。
- 改动启动方式之前，先向微软确认保修。
- 苹果的软件许可只允许在 Apple 品牌的硬件上安装 macOS。请自行确认适用于你的条款；这不是法律意见。

### 致谢与许可

- [UniXNU](https://github.com/UniXNU/UniXNU)：引导程序、引导链和本移植所依赖的框架。
- [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x)：本仓库从它的 `2ad5ffd` 派生。X1E 基线（引导链、补丁、驱动源码、CI）是该项目的成果；沿用下来的文件保留 `yoga` 前缀。
- UniXNU-sheng（小米平板 6S Pro 的移植）：Wi‑Fi、蓝牙、睡眠的参考。
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)（一加平板 2 Pro 的移植）：有一处内核改动来自它（macOS 27 的 libdispatch 对工作队列的一种新探测方式，内核不认识它时 `locationd` 会反复崩溃；框架自带同样的改动 `kqueue-wl-discover-only.patch` 之前，本仓库一直以补丁形式带着它）；它对 macOS 27.3 的 Wi‑Fi 服务需要驱动做什么的记录，是这部分的参考。`patches/xnu/surface-compressor-fit.patch`（8 GiB 以上内存的地址空间划分，`dev` 分支）的方法和头文件也来自它，APSL-2.0。`patches/adreno-metal/0003-core-image-kernels.patch`（程序运行时编译的 Core Image 滤镜）经由它来自 [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)，MIT。Photo Booth 黑屏的原因（`patches/adreno-metal/0004-open-usage.patch`）由它的 Metal 驱动 [yzddmr6/TurnipMetal](https://github.com/yzddmr6/TurnipMetal) 找到；连着 Wi‑Fi 时怎么向固件描述 AirDrop 的接口，照的是它的 Wi‑Fi 驱动，两者都是 BSD-2-Clause-Patent。
- [GuangYiDing/OPPO-Pad-Mini-macOS-Release](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release)（原在 nansi00 名下）和它的 [UniXNU](https://github.com/GuangYiDing/UniXNU)：USB 主机模式、外接显示器和摄像头的对照参考；`dev` 分支有两处内核修复照它们做（补丁里写明出处；另有两处在框架带来同样改动之前也是照它们做的）。
- 主线 Linux（`glymur.dtsi`、`kalambo.dtsi`，Surface Aggregator、Adreno、MHI、ath12k 驱动）和 Omarchy 为这台机器写的设备树：硬件描述的来源。
- Mesa（Turnip）：显卡的用户态驱动。
- [Snapintosh](https://github.com/Snapintosh)：X2 显卡部分的对照参考。

各文件带有自己的许可声明，继承来的软件包保留各自的 `LICENSE` 文件。只在 Linux 驱动里才有的寄存器参数（显卡、USB 3 PHY、扬声器功放、DisplayPort、摄像头、视频单元）由 `tools/gen-surface-*.py` 从那些文件生成；生成的头文件和直接依据它写的代码（`package/yoga-usb/Surface*Tables.h`、`surface_wsa884x.*`、`surface_camera.*`、`SurfaceCamera.cpp`、`SurfaceLook.cpp`）沿用来源的许可 GPL-2.0-only。本项目是独立项目，与 Apple、Microsoft、Qualcomm 没有任何关联。所有内容按现状提供，不作任何保证。
