# PeripheralBattery

Windows 任务栏托盘小工具：汇总显示外设的剩余电量，**不需要安装 G HUB / ATK / GameSir Nexus / Steam 等官方软件在后台常驻**。

支持的设备（同一时间可以有很多台）：

- 罗技 HID++ 无线设备（一个接收器最多 6 台，鼠标 / 键盘 / 小键盘都行）；
- ATK / VGN 键盘（2.4G 接收器或有线）；
- GameSir 手柄（GameSir Connect 家族的厂商 HID 通道，或 GameSir Nexus / Xbox 协议的 Windows.Gaming.Input 电量报告）；
- Steam Controller（2025 款有线 / 接收器，2015 款接收器）；
- 其它 Xbox 协议手柄（Windows.Gaming.Input 精确百分比；读不到时用 XInput 四档兜底，标注为估算）。

**托盘图标只画电量最低的 3 台设备**（外环 / 最上行 = 最低），更多设备全部列在右键菜单里；悬停提示同样显示最低的 3 台并注明还有几台。

![托盘菜单](docs/menu.png)

两种图标样式（上：同心圆环；下：胶囊条）

![图标样式](docs/styles.png)

## 下载

到 [Releases](https://github.com/xiali8726/PeripheralBattery/releases) 下载 `PeripheralBattery.exe`（单文件，免安装运行库），或按下方[构建](#构建)自行编译。

## 实测结果

| 设备 | 接收器 | 协议 | 实测读数 |
| --- | --- | --- | --- |
| 罗技 G304 X LIGHTSPEED | `046D:C0A7` | HID++ 2.0，Feature `0x1004` Unified Battery | 60% |
| ATK V75X | `320F:5088`（2.4G） | 厂商 HID 报告 `reportId=4`，命令 `00 00 1A 06` | 76% |
| GameSir G7 Pro（`3537:1004`，原生 XGIP） | 2.4G / 有线 | `Windows.Gaming.Input` 的 BatteryReport | **40%，实测通过**（Windows 每 10% 一档，见下） |
| GameSir `3537:100A`（Xbox 360 兼容模式） | 有线 / 2.4G | `Windows.Gaming.Input` 的 BatteryReport | 只有 `1000/1000` 占位，显示“电量未知” |
| GameSir G7 Pro 8K / Cyclone 2 等 | `3537:10C5` / `10C6` 等 | 厂商集合 `FFF0:0040`，`0F 0B` → 状态帧 `0x12` | 协议来自 GameSir Connect，尚未在本机实测 |
| Steam Controller（2025） | `28DE:1302` / `1304` / `1305` | SDL Triton 协议，被动监听 `0x43` | 接收器上已抓到 `0x43` 电池帧（74%），有线身份尚未实测 |
| Steam Controller（2015） | `28DE:1102` / `1142` | 被动监听 64 字节 `01 00 04` 电池帧 | 协议来自 Linux `hid-steam`，尚未在本机实测 |

> 有线模式 `320F:5055` 也已纳入；2.4G 接收器读到时不会再重复显示有线条目。
> 本轮新增的两类手柄协议是按公开实现移植的，**没有对应硬件可验证**；如果你的型号读不到，请用 `--dump` 和 `--devices` 输出反馈。

## 功能

- **单个托盘图标汇总任意数量的设备**，支持两种样式（菜单「图标样式」切换，选择会持久化）：
  - **同心圆环**（默认）：外环 = 电量最低的设备，往内依次是第二、第三低；绿色 ≥50%、黄色 20–49%、红色 <20%、充电中蓝色、离线灰色。
  - **胶囊条**：无边框、无底色的圆头实心条，长度即电量；最上面一行是电量最低的设备，最多三行。
  - 超过 3 台时，图标只保留最低的 3 台，其余在菜单里。
- **悬停提示**：显示电量最低的 3 台，例如 `G304 X LIGHTSPEED 60%  |  ATK V75X 76%`；还有更多设备时补一句「另 N 台」。
- **左键 / 右键菜单**：全部设备明细（同样按电量从低到高排序，超过 3 台时有「共 N 台」标题）、立即刷新、图标样式（同心圆环 / 胶囊条）、开机自启开关、退出。
- **自动刷新**：默认每 60 秒轮询一次；USB 拔插或设备变化时 800ms 防抖后立即刷新。
- **休眠保留**：设备休眠时保留上一次**校验通过**的读数并标注“（休眠，上次读数）”，连续 15 轮（约 15 分钟）读不到才回落为“离线”。
- **单实例**：重复启动会直接退出，不会出现两个图标。
- **零配置文件**：所有设置（开机自启、图标样式）存 `HKCU\Software\PeripheralBattery`，不落配置文件。

## 设备覆盖说明

### 罗技（HID++ 2.0）

自动扫描每个接收器的 1–6 号设备槽，一个接收器上的鼠标、键盘、小键盘可以同时显示。每台设备独立校验：唤醒瞬间的大幅跳变要下一轮复现才采信。

### ATK / VGN

`ReadAtk()` 里的型号表固定了当前支持的两个 PID；同族新型号加一行 `{PID, 显示名}` 即可。

### GameSir（Nexus / Connect 家族）

在 `3537` 的厂商集合 `FFF0:0040` 上发一条只读的「读取当前配置档」请求（output report `0x0F`，命令 `0x0B`），手柄回 input report `0x12`：第 35 字节充电状态（1=充电），第 36 字节电量百分比。全零状态帧会被跳过（充电座身份会先回一帧全零）。

- 同型号的「有线」和「接收器」是两个 PID，但显示名相同，会合并成一条；
- 手柄处于 Xbox 360 兼容模式（`3537:100A`）时，厂商集合对 `0F 0B` 完全不回帧（整帧 / 两字节 / `HidD_SetOutputReport` 三种写法都实测过，见 `--gamesir-raw`），且 Windows 只给 `1000/1000` 占位，此时显示「电量未知」；
- 手柄处于原生 XGIP 身份（`3537:1004`）时，系统里**没有任何 3537 的 HID 集合**（设备挂在 `XboxComposite` 类下），厂商通道无从打开，只能拿 `Windows.Gaming.Input` 的电池报告：满容量固定报 `1000`，剩余容量按 **10% 一档** 给（`400` = 40% 档）。所以它和 GameSir Nexus 的读数天然会有最多一档（约 9 个百分点）的差，例如 Nexus 显示 49% 时这里显示 40%。这种读数会标注 **≈** 与「粗略估算」，不会当成精确值；
- 手柄在 `100A` / `1004` 之间来回切换时，两条同名记录会按「厂商 + 显示名」合并成一条（优先保留读到电量、且不是粗估的那条），id 只按厂商编号，切模式不会多出一条；
- 手柄不在当前配置文件上时也能读，请求是只读的。

### Steam Controller

- **2025 款**：有线 `28DE:1302` 只认 `FF00:0001` 集合；接收器 `1304/1305` 按接口 2–5 分槽。全程**只读**，不向手柄写任何东西（SDL 会写 lizard mode 等设置，本工具不写）。监听 input report `0x43`：充电状态在第 1 字节（1 放电、2 充电、4 充满），电量在第 2 字节。`0x79/0x46` 表示连接 / 断开，`0x42/0x45/0x47` 用来确认槽位上有手柄。`0x43` 大约 2.5 秒一帧，所以每次最多听 3 秒。
- **2015 款**：监听 64 字节报文 `01 00 <类型>`，类型 `0x04` 的电池帧在第 14 字节带电量；充电状态这一帧不带，所以不显示充电。
- 蓝牙 `1303` 以及其它 Valve 产品不在支持范围内。

### Xbox 协议手柄（Windows.Gaming.Input / XInput）

Xbox 协议手柄优先读 Windows.Gaming.Input 的电池报告（见下节）；WGI 拿不到报告时才用 `xinput1_4.dll` / `xinput1_3.dll` 的 `XInputGetBatteryInformation` 兜底。它只有空 / 低 / 中 / 满四档，换算成 5% / 20% / 55% / 100%，在菜单和提示里标注 **≈** 与「粗略估算」。有线（`BatteryType=1`）不读——有线手柄本来就没有可信电量。WGI 报告满容量恰好为 `1000`（Windows 的占位满容量，即读数只有 10% 粒度）时同样标注为估算。

## 资源占用

- 单个 exe，约 **400 KB**（静态链接，无运行库依赖）。
- 工作集约 **8–12 MB**，私有内存约 **2 MB**；空闲 CPU 接近 0。
- 只有一个后台轮询线程；HID 句柄仅在每次读取时打开、读完立即关闭。

## 安装

### 方式一：脚本安装（推荐）

```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

脚本会：

1. 结束正在运行的旧实例；
2. 复制到 `%LOCALAPPDATA%\PeripheralBattery\PeripheralBattery.exe`；
3. 启动程序。

> **务必安装到普通目录**（如 `%LOCALAPPDATA%`）。放在被标记为 Low 完整性级别的目录（某些沙箱/工作区）时，进程会继承 Low 令牌，会同时坏两件事：
>
> 1. Windows 的 UIPI 拒绝托盘注册，表现为“进程在跑但看不到图标”；
> 2. WinRT 的 `RoGetActivationFactory` 被 UIPI 拦住，`Windows.Gaming.Input` 读不到 Xbox 协议手柄，表现为“手柄电量未知”。
>
> 注意 Low 标签**无法就地去除**（`icacls /setintegritylevel` 会报 Access denied，因为父目录的继承规则锁住了），但**复制到普通目录后不会跟着走**。所以 `build.ps1` 在检测到工作区带 Low 标签时会打印提示，`install.ps1` 会检查安装后的标签并在必要时提升到 Medium。直接双击 `dist\` 里的 exe 是错误用法。

### 方式二：手动

把 `dist\PeripheralBattery.exe` 复制到任意常规目录后双击运行。

首次启动会写入：

```
HKCU\Software\Microsoft\Windows\CurrentVersion\Run
    值名 PeripheralBattery = "<安装路径>\PeripheralBattery.exe"
```

可在菜单里取消勾选“开机自启”，会同时删除该启动项。

### 图标在“隐藏的图标”里？

Windows 会把新托盘图标放进溢出区（任务栏的 `^`）。把它从溢出面板拖到任务栏上即可常驻；这是系统对托盘图标可见性的管理，程序本身无法强制。

## 使用

- **悬停图标**：查看电量最低的 3 台设备；有更多设备时会注明「另 N 台」。
- **左键/右键图标**：打开菜单。
  - 灰色明细是全部设备（名称 + 百分比 / 离线 / 充电中），按电量从低到高排列；超过 3 台时最上面一行是「共 N 台」；
  - **立即刷新**：立刻重新读取一次；
  - **图标样式**：同心圆环 / 胶囊条；
  - **开机自启**：勾选状态即当前设置；
  - **退出**：移除图标并结束进程。
- **双击图标**：立即刷新。

## 免驱原理

### 罗技 G304 X（HID++ 2.0）

接收器通过 HID++ 暴露两个 vendor collection：

- 7 字节短报文接口：写请求（`0x10` 报告）；
- 20 字节长报文接口：读响应。

程序先查询 Feature `0x1004`（Unified Battery）的 `GetStatus`，直接得到百分比与充电状态；不支持时依次回退：

- `0x1000` Battery Status（百分比 + 充电状态）；
- `0x1001` Battery Voltage（毫伏，按单节锂电池曲线估算百分比）。

任意罗技 HID++ 接收器（不限于 `C0A7`）只要提供这些 Feature 都会被自动发现，因此换同系鼠标通常无需改代码。

### ATK V75X（厂商 HID 报告）

在 `usagePage=0xFF1C, usage=0x0092` 的 64 字节报告接口上发送：

```
reportId = 0x04
payload  = 00 00 1A 06 00 ...
```

响应：

```
[0]=0x04, [2]=0x1A, [7]=电量%, [8]=充电标志
```

只做只读查询，不写入设备配置。

### GameSir（Nexus / Connect 家族）

手柄在 `3537` 的厂商集合 `FFF0:0040` 上平时是静默的。程序发送一条只读的「读取当前配置档」请求：

```
output report 0x0F，载荷 0x0B（其余补 0）
```

手柄随即回一帧 input report `0x12`：

```
[0]=0x12, [35]=充电状态（1=充电）, [36]=电量%
```

- 全零状态帧会被跳过（充电座身份会先回一帧全零）；
- 有线 / 接收器两个 PID 只要型号名相同就合并为一条；
- 只发这一条请求，不改任何配置。

### Steam Controller

**2025 款**：`28DE:1302`（有线，只认 `FF00:0001` 集合）或接收器 `28DE:1304` / `1305`（接口 2–5，每个接口一个手柄槽）。全程被动监听，不写入：

```
0x43  电池：第 1 字节充电状态（1 放电 / 2 充电 / 4 充满），第 2 字节电量
0x79 / 0x46  连接状态：第 1 字节 1=断开、2=已连接
0x42 / 0x45 / 0x47  手柄状态帧：确认槽位上有手柄
```

`0x43` 大约 2.5 秒一帧，所以每次监听 3 秒；最近没动静的槽位只快速探一下，整轮最多 7 秒。

**2015 款**：接收器 `28DE:1142` / 有线 `28DE:1102`，被动监听 64 字节报文 `01 00 <类型>`；类型 `0x04` 为电池帧，第 14 字节是电量。该帧不带充电状态，因此不显示充电。

蓝牙 `28DE:1303` 和其它 Valve 产品不支持。

### Windows.Gaming.Input（GameSir Nexus 系列 / Xbox 协议手柄）

不少 Xbox 授权手柄（GameSir Nexus 系列等）没有可用的厂商 HID 电量通道，电量由 Windows 的 Xbox 协议栈给出。程序枚举 `Windows.Gaming.Input.RawGameController`：

- 通过 `IGameControllerBatteryInfo::TryGetBatteryReport()` 取剩余 / 满电容量算百分比，充电状态取 `BatteryStatus`；
- 名字优先用 `IRawGameController2::DisplayName`；Windows 只报通用名（`支持 Windows 的 XBOX 360 手柄`）时换成品牌名；
- **`1000/1000` 的容量值一律当作占位值**：它既可能是 `3537:1098` 那种假满值（实测真实 69%），也可能是真满电，无法区分，因此这台设备会显示为「电量未知」而不是一个可能错的 100%。设备本身仍会出现在菜单和图标里（灰色空心环）。
- WinRT 的手柄列表是**异步填充**的：首次调用时常常是空的，而且那个空容器会一直是空的，必须重新 `get_RawGameControllers()` 才能拿到填充后的新容器。`WgiReadBatteriesWait()` 每 200ms 重取一次；没有 Xbox 类设备在场时只等 200ms，避免白等。

这部分用 C 写在 `src/wgi.c`：MinGW 的 WinRT ABI 头在 C++ 模式下有 `IReference<boolean>` / `IReference<BYTE>` 重复定义问题，只能单独按 C 编译。`WgiReadBatteries()` 通过 `combase.dll` 动态加载 WinRT 入口，不新增链接依赖。

### Xbox 协议手柄（XInput 兜底）

如果某台手柄既没有厂商通道、Windows.Gaming.Input 也拿不到电池报告，才退回 XInput：动态加载 `xinput1_4.dll`（回退 `xinput1_3.dll`）的 `XInputGetBatteryInformation`：

```
BatteryType = 2（碱性）/ 3（NiMH）才有档位；1（有线）不读
BatteryLevel = 0/1/2/3 → 5% / 20% / 55% / 100%
```

只有四档，因此这些读数在菜单和提示里会标注 **≈** 和「粗略估算」。只要 WGI 读到了任意一台手柄，就不再跑 XInput，避免同一台手柄显示两遍。

## 扩展更多外设

### 同协议新型号

- **罗技**：无需改代码，自动扫描所有 `VID_046D` 且提供 HID++ 电池 Feature 的接收器。
- **ATK / VGN 同族**：在 `src/providers.cpp` 的 `ReadAtk()` 里给 `targets` 增加 `{PID, 显示名}` 即可。

### 全新协议

1. 在 `src/providers.cpp` 写一个 `ReadXxx(std::vector<DeviceReading>& out)`，用 `EnumerateHidInterfaces()` 找到接口、`OpenHidInterface()` 打开、`HidWrite`/`HidRead` 收发；
2. 往 `out` 里填 `DeviceReading{ id, name, percent, charging, online }`；
3. 在 `ReadAllDevices()` 里调用它。

UI 不需要改：`ReadAllDevices()` 返回多少台，图标就从中取电量最低的 3 台，菜单列出全部；tooltip 同样取最低 3 台。

## 构建

需要 MinGW-w64 g++ 与 gcc（本机为 WinLibs GCC 16.2，两者同一套）：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

产物：`build\PeripheralBattery.exe`，并复制一份到 `dist\PeripheralBattery.exe`。

手动编译命令（WinRT 部分必须用 gcc 按 C 编译）：

```powershell
gcc -std=c11 -O2 -DUNICODE -D_UNICODE -c src\wgi.c -o build\wgi.o

g++ -std=c++17 -O2 -s -municode -mwindows -DUNICODE -D_UNICODE `
    -o build\PeripheralBattery.exe `
    src\hid.cpp src\providers.cpp src\service.cpp src\icon.cpp src\main.cpp build\wgi.o `
    -lsetupapi -lhid -lcomctl32 -lgdi32 -luser32 -lshell32 -ladvapi32 `
    -static -static-libgcc -static-libstdc++
```

## 诊断

```powershell
# 当前读数（不创建窗口）
.\PeripheralBattery.exe --probe

# 逐设备打印 id（logi: / atk: / gamesir: / steam: / xinput:）、电量与在线状态
.\PeripheralBattery.exe --devices

# 列出所有 HID 接口及其 usage page / 报告长度（含 WGI 手柄的满容量与 XInput 原始档位）
.\PeripheralBattery.exe --dump

# 在 GameSir 的 fff0:0040 集合上试三种请求写法，打印原始响应帧
.\PeripheralBattery.exe --gamesir-raw

# 导出 64x64 图标效果（BMP）
.\PeripheralBattery.exe --preview icon.bmp

# 命令行查看菜单项文本
.\PeripheralBattery.exe --menu-dump
```

## 已知限制

- 需要 2.4G 接收器插在电脑上；设备深度休眠时读不到，会显示上次读数并标注“休眠”。
- 罗技老型号若只有 `0x1001` 电压，百分比是按曲线估算，不是设备精确上报。
- **GameSir**：带 `FFF0:0040` 厂商状态通道的型号（G7 Pro 8K、Cyclone 2 等）走厂商协议；Xbox 360 兼容模式（如 `3537:100A`）下厂商通道不回帧，退回 `Windows.Gaming.Input`；原生 XGIP 身份（`3537:1004`）下系统没有该厂商集合，只能拿 Windows 每 10% 一档的读数（标注为估算，与 GameSir Nexus 最多差一档）；两者都拿不到可信电量时显示「电量未知」，不会编造 100%。
- **Steam Controller**：只支持 2025 款（有线 / 接收器）和 2015 款接收器；蓝牙模式不支持。2015 款没有充电状态。
- XInput 只有四档，且个别第三方接收器可能一直返回「满」这种占位值；显示为 `≈` 时请当作粗略参考。
- 原生 XGIP 身份下的 Xbox 协议手柄（如 `3537:1004`）Windows 只给 10% 粒度，和厂商软件读数最多差一档，无法做到逐个百分点一致。
- 罗技多设备是按接收器槽位发现的：每轮（60 秒）都会扫一遍空槽位，设备醒来或新配对后最多约一分钟出现；USB 拔插会立即触发刷新。
- tooltip 受 Windows 127 字符限制，设备名很长时可能被截断。
- 诊断命令（`--probe` / `--devices` / `--dump` / `--menu-dump`）会临时挂到父进程控制台；从没有控制台的宿主（如某些编辑器任务）运行时请把输出重定向到文件。
- 仅支持 Windows 10/11 x64。
- 不支持蓝牙 LE 设备的通用电量读取（Steam Controller 的蓝牙模式除外）。

## 目录

```
PeripheralBattery/
├─ src/
│  ├─ main.cpp        # 窗口、托盘、菜单、自启、命令行诊断
│  ├─ providers.cpp   # 罗技 HID++ / ATK / GameSir / Steam / XInput 协议
│  ├─ wgi.c           # Windows.Gaming.Input 电量报告（WinRT，按 C 编译）
│  ├─ hid.cpp         # HID 枚举与 overlapped 读写
│  ├─ service.cpp     # 单后台轮询线程
│  └─ icon.cpp        # 同心圆环 / 胶囊条 两种托盘图标绘制
├─ docs/menu.png
├─ build.ps1
├─ install.ps1
├─ LICENSE
├─ CONTRIBUTING.md
└─ README.md
```

## 许可证

[MIT](LICENSE) © 2026 xiali8726





