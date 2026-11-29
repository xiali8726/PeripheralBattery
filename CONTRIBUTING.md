# 贡献指南

感谢你有兴趣改进 PeripheralBattery！

## 提交问题

请尽量附上：

- Windows 版本（`winver`）；
- 外设型号与接收器的 `VID/PID`（设备管理器 → 属性 → 详细信息 → 硬件 ID）；
- 诊断输出：
  ```powershell
  .\PeripheralBattery.exe --dump
  .\PeripheralBattery.exe --probe
  ```
- 现象与预期，最好带托盘截图。

## 提交代码

1. Fork 本仓库并从 `main` 拉分支：`git checkout -b feat/your-feature`；
2. 保持现有结构：协议相关改动放 `src/providers.cpp`，HID 读写放 `src/hid.cpp`，UI 放 `src/main.cpp`、`src/icon.cpp`；
3. 编译通过且 `--probe` 在本机仍能读出电量：
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\build.ps1
   .\dist\PeripheralBattery.exe --probe
   ```
4. 提交信息用祈使句说明做了什么，例如 `Add provider for VXE R1 SE`；
5. 开 Pull Request，描述里写清测试过的设备型号。

## 新增外设支持

欢迎补充协议。请提供：

- 设备型号、`VID/PID`、接口 `usagePage/usage` 与报告长度（`--dump` 可见）；
- 请求帧与响应帧的字节示例；
- 若某型号走不同分支（2.4G/有线/蓝牙），请都说明。

## 代码风格

- C++17，4 空格缩进，大括号独立成行（与现有代码一致）；
- 面向用户的文案用中文，注释可中英混用；
- 不引入第三方运行库依赖，保持单文件可执行、静态链接。

## 许可证

提交的代码默认以 MIT 许可证授权。
