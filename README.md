# PeripheralBattery

Windows 任务栏托盘小工具：显示 **罗技 G304 X LIGHTSPEED** 鼠标与 **ATK V75X** 键盘的剩余电量，**不需要安装 G HUB / ATK 驱动**，也不依赖任何官方控制软件在后台运行。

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

> 有线模式 `320F:5055` 也已纳入；2.4G 接收器读到时不会再重复显示有线条目。

## 功能

- **单个托盘图标汇总**，支持两种样式（菜单「图标样式」切换，选择会持久化）：
  - **同心圆环**（默认）：外环 = 鼠标、中环 = 键盘、内环 = 第三台设备；绿色 ≥50%、黄色 20–49%、红色 <20%、充电中蓝色、离线灰色。
  - **胶囊条**：无边框、无底色的圆头实心条，长度即电量；最多三行为三台设备，1 台时自动加粗。
- **悬停提示**：显示设备名与百分比，例如 `G304 X LIGHTSPEED 60%  |  ATK V75X 76%`。
- **左键 / 右键菜单**：设备明细、立即刷新、图标样式（同心圆环 / 胶囊条）、开机自启开关、退出。
- **自动刷新**：默认每 60 秒轮询一次；USB 拔插或设备变化时 800ms 防抖后立即刷新。
- **休眠保留**：设备休眠时保留上一次**校验通过**的读数并标注“（休眠，上次读数）”，连续 15 轮（约 15 分钟）读不到才回落为“离线”。
- **单实例**：重复启动会直接退出，不会出现两个图标。
- **零配置文件**：所有设置（开机自启、图标样式）存 `HKCU\Software\PeripheralBattery`，不落配置文件。

## 资源占用

- 单个 exe，约 **327 KB**（静态链接，无运行库依赖）。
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

> **务必安装到普通目录**（如 `%LOCALAPPDATA%`）。放在被标记为 Low 完整性级别的目录（某些沙箱/工作区）时，进程会继承 Low 令牌，Windows 的 UIPI 会拒绝托盘注册，表现为“进程在跑但看不到图标”。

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

- **悬停图标**：查看两台设备的百分比。
- **左键/右键图标**：打开菜单。
  - 灰色两行是设备明细（名称 + 百分比 / 离线 / 充电中）；
  - **立即刷新**：立刻重新读取一次；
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

## 扩展更多外设

### 同协议新型号

- **罗技**：无需改代码，自动扫描所有 `VID_046D` 且提供 HID++ 电池 Feature 的接收器。
- **ATK / VGN 同族**：在 `src/providers.cpp` 的 `ReadAtk()` 里给 `targets` 增加 `{PID, 显示名}` 即可。

### 全新协议

1. 在 `src/providers.cpp` 写一个 `ReadXxx(std::vector<DeviceReading>& out)`，用 `EnumerateHidInterfaces()` 找到接口、`OpenHidInterface()` 打开、`HidWrite`/`HidRead` 收发；
2. 往 `out` 里填 `DeviceReading{ id, name, percent, charging, online }`；
3. 在 `ReadAllDevices()` 里调用它。

UI 不需要改：图标固定画前两个设备，更多设备会全部出现在菜单与 tooltip（tooltip 最多 3 个）。

## 构建

需要 MinGW-w64 g++（本机为 WinLibs GCC 16.2）：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

产物：`build\PeripheralBattery.exe`，并复制一份到 `dist\PeripheralBattery.exe`。

手动编译命令：

```powershell
g++ -std=c++17 -O2 -s -municode -mwindows -DUNICODE -D_UNICODE `
    -o build\PeripheralBattery.exe `
    src\hid.cpp src\providers.cpp src\service.cpp src\icon.cpp src\main.cpp `
    -lsetupapi -lhid -lcomctl32 -lgdi32 -luser32 -lshell32 -ladvapi32 `
    -static -static-libgcc -static-libstdc++
```

## 诊断

```powershell
# 当前读数（不创建窗口）
.\PeripheralBattery.exe --probe

# 逐设备打印 id（接收器 PID + 槽位）、电量与在线状态
.\PeripheralBattery.exe --devices

# 列出所有 HID 接口及其 usage page / 报告长度
.\PeripheralBattery.exe --dump

# 导出 64x64 图标效果（BMP）
.\PeripheralBattery.exe --preview icon.bmp

# 命令行查看菜单项文本
.\PeripheralBattery.exe --menu-dump
```

## 已知限制

- 需要 2.4G 接收器插在电脑上；设备深度休眠时读不到，会显示上次读数并标注“休眠”。
- 罗技老型号若只有 `0x1001` 电压，百分比是按曲线估算，不是设备精确上报。
- 仅支持 Windows 10/11 x64。
- 不支持蓝牙 LE 设备的通用电量读取（当前只针对上述 2.4G 设备）。

## 目录

```
PeripheralBattery/
├─ src/
│  ├─ main.cpp        # 窗口、托盘、菜单、自启、命令行诊断
│  ├─ providers.cpp   # 罗技 HID++ / ATK 协议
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





