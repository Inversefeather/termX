# TermX — 六协议运维终端

一个使用 **C++17 / Win32 / libssh2** 从零实现的终端客户端，目标是覆盖 Xshell 的常用运维能力，并加入一些 Xshell 没有的增强功能。

## 支持的协议

| 协议 | 后端实现 | 关键能力 |
| --- | --- | --- |
| SSH | libssh2 | 密码 / 私钥 / 键盘交互认证、PTY、窗口尺寸同步、keepalive、登录后执行命令 |
| Telnet | Winsock | IAC 协商（WILL/WONT/DO/DONT）、NAWS、TTYPE、子选项过滤 |
| TCP | Winsock | 裸双向字节流，可选超时控制 |
| Shell | ConPTY / 匿名管道 | 本地 cmd / PowerShell，真实伪终端优先，自动回退 |
| Serial | Win32 串口 API | COM 口枚举、波特率/数据位/停止位/校验/流控 |
| Tmux | SSH 或本地 Shell 通道 | 自动 attach / new-session，控制模式可选 |

## 已实现的 Xshell 常用能力

- 多标签会话、会话管理器（新建 / 编辑 / 删除 / 导入 / 导出）
- 协议专属连接参数界面，凭据使用 Windows DPAPI 加密保存
- VT100/ANSI 终端：256 色 / 真彩色、光标控制、备用屏幕、回滚缓冲
- 鼠标选择、复制粘贴、全选、终端内容查找
- 字体与三套主题（深色 / 浅色 / Solarized）、全屏
- 会话日志、登录后自动执行命令与宏
- 串口参数可视化配置：枚举 COM 口、一键刷新（支持后插入的 USB 串口）、波特率/数据位/停止位/校验/流控

## 增强功能

- **广播输入**：一次按键发送到所有已连接标签，批量运维
- **命令面板**（Ctrl+Shift+P）：快捷命令、会话快速连接、主题切换
- **终端内查找**（Ctrl+Shift+F）：在当前屏幕内搜索并高亮
- **会话导入导出**：JSON 格式，便于版本管理与团队共享
- **多协议统一后端接口**：便于扩展新协议

## 构建

环境：Windows + MSYS2 UCRT64（g++ 16 / CMake），依赖 `libssh2`、`jsoncpp`、`OpenSSL`。

```bat
cd /d D:\projects\TermX
build.bat
```

产物：`bin\TermX.exe` 以及 `bin\test_terminal.exe`、`bin\test_config.exe`、`bin\test_protocols.exe`。构建脚本会自动把 `libssh2-1.dll`、`libcrypto-3-x64.dll`、`libssl-3-x64.dll`、`libjsoncpp-26.dll` 复制到 `bin`，双击 `run.bat` 即可启动。

## 自测

```bat
bin\test_terminal.exe
bin\test_config.exe
bin\test_protocols.exe
```

覆盖终端转义序列、DPAPI 凭据与配置往返、TCP/Telnet 回环端到端、Shell 命令执行、串口枚举等。

## 常用快捷键

| 快捷键 | 功能 |
| --- | --- |
| Ctrl+T | 新建会话 |
| Ctrl+W | 关闭当前标签 |
| Ctrl+Shift+S | 会话管理器 |
| Ctrl+Shift+P | 命令面板 |
| Ctrl+Shift+F | 查找 |
| Ctrl+Shift+C / V | 复制 / 粘贴 |
| Ctrl+Shift+A | 全选 |
| Ctrl+Shift+B | 广播输入开关 |
| Ctrl+Shift+L | 会话日志开关 |
| F11 | 全屏 |

## 目录结构

```
src/core/       终端内核、协议接口、配置、加密、日志、编码转换
src/protocols/  六种协议后端
src/ui/         主窗口、菜单、对话框、主题
tests/          自测程序
bin/            构建产物
```

## 已知限制

- SSH 主机密钥校验采用首次连接即信任的简化策略，生产环境建议增加 known_hosts 校验。
- SFTP / 端口转发 / ZModem 等扩展协议暂未在本版本中提供。
- Tmux 后端依赖远端或本地已安装 tmux；控制模式只是把 tmux -CC 字节流透传给终端。
- ConPTY 在部分环境（受限桌面/某些 MSYS2 宿主）会让子进程以 `0xC0000142` 退出；程序会检测首屏输出并在失败时自动回退到进程管道模式。本地 cmd 输出 GBK 时可在会话配置中把 `encoding` 设为 `gbk`。
