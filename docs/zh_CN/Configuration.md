# 连接和配置

[帮助首页](HelpMain.md) · [故障排查与反馈](Issues.md) · [连接安全与隐私](Security.md)

## 先连接两台电脑

1. 在接有键鼠的电脑上选择**主控**。展开“连接配置”，点击“配置服务器”。
2. 按照真实摆放位置添加副机。电脑名称应与副机窗口显示的名称一致。副机放在左侧，就把它放到主控图标左边。
3. 在另一台电脑上选择**副机**，填写主控的局域网地址。两端使用同一个端口，默认为 TCP 24800。
4. 保持 TLS 加密开启。先启动主控，再启动副机。核对双方证书指纹一致后再信任对方。
5. 主控显示“设备连接（1）”后，把指针移过相邻的屏幕边缘，再移回来。若只能单向切换，请检查两边的连接方向。

### 网线直连和传输速度

两台电脑可继续通过 Wi-Fi 上网，同时用网线互连。在以太网接口上选择一个与现有网络不同的网段。例如，主控设为 `192.168.50.1`，副机设为 `192.168.50.2`，子网掩码都用 `255.255.255.0`。直连网卡的默认网关留空。副机连接地址填 `192.168.50.1`。

若传输速度只有 **1 MB/s**，先在两台 Windows 电脑的 PowerShell 中查看网卡状态和协商速率。

```
Get-NetAdapter | Select-Object Name, Status, LinkSpeed
```

查看实际使用的以太网接口。`10 Mbps` 表示每秒 10 兆比特，除以 8 后理论上限是 **1.25 MB/s**，约 **1.19 MiB/s**。扣除协议开销，约 1 MB/s 符合这条链路的能力。若两端都支持千兆，先重新插好网线，换一根已知正常的网线或更换端口，并确认两端都使用自动协商。重新查看速率，再用同一个大文件测速。

### 共享剪贴板和文件

1. 在主控的“配置服务器 → 高级”中勾选“启用剪贴板共享”。旁边的“限制为”控制文字、截图等普通剪贴板数据的上限，默认 64 MiB，界面标为 MB。截图展开后可能比 PNG 文件大。
2. 要传文件，在两端打开“设置 → 文件传输”，勾选“启用文件复制（Windows ↔ Windows）”。保留 TLS 加密，保存设置后重新连接。
3. 在一端的资源管理器中选择文件或文件夹，按 **Ctrl+C**。接收端显示绿勾后，在目标文件夹按 **Ctrl+V**。反向操作相同。文件互传支持一台主控连接一台副机。
4. 截图或网页图片可以直接粘贴到画图或聊天窗口。要保存为文件，请在接收端右键单击托盘图标，选择“将剪贴板图片保存为 PNG…”。

### 管理接收缓存

打开“设置 → 文件传输 → 管理文件缓存…”，选择有足够空间的本地专用目录。留空时使用 `%LOCALAPPDATA%\Deskflow\file-transfer`。修改路径不会迁移旧文件。不要选择磁盘根目录、网络路径、符号链接或目录联接。

默认缓存容量为 20 GiB。程序按带有效标记的接收批次统计用量，未清理的批次残留文件也会占用配额。接收前还会检查磁盘实际可用空间。文件在接收端就绪后，请及时粘贴到要长期保存的位置。

在**设置 → 文件传输 → 自动清理缓存**中选择清理频率。每台电脑分别设置，清理时跳过受保护的批次，包括正在接收和当前剪贴板引用的批次。已粘贴到缓存以外的文件不受影响。

| 选项 | 配置值 | 保留范围 |
|---|---|---|
| 每天（默认） | `daily` | 最近 1 天 |
| 每周 | `weekly` | 最近 7 天 |
| 每月 | `monthly` | 最近 1 个月 |
| 关闭 | `off` | 保留缓存，按需手动清理 |

首次启用文件复制、更换缓存目录或修改清理周期时，先等满一个周期再清理。应用运行期间会定期检查，错过的清理会在下次启动后补做。缓存正忙时稍后重试。关闭文件复制后暂停自动清理。

需要手动清理时，先确认所有粘贴操作已完成，其他应用不再使用相关文件，再到“管理文件缓存…”中清理。没有有效标记的旧缓存和其他目录会保留。

### 开机自启和登录前控制

- 登录后自动运行程序，在“设置 → 窗口”勾选“开机自启（登录后启动）”。退出前确保连接已启动。若启用了启动时隐藏，请从系统托盘打开窗口。
- 需要控制副机登录界面、管理员窗口或 UAC 提示时，先保存连接配置，再在副机打开“设置 → 高级 → Windows 完整控制”，点击“启用 / 更新组件”并确认管理员提示。
- 更新程序或更改连接、证书、缓存设置后，已启用完整控制的电脑也需要更新组件。登录前可使用键鼠。复制文件需要登录用户桌面，并等待文件代理就绪。

## 查找界面配置文件

一般只需在界面中修改设置。手工修改前，请退出程序并备份 `Deskflow.conf`。启动日志中的 `initial settings file` 会显示实际读取的文件。首次使用时，程序通常会在用户目录创建配置。其他配置文件的位置以所选设置目录为基础。

### Windows

按以下顺序查找。

1. `<安装目录>/settings/Deskflow.conf`
2. `%USERPROFILE%\AppData\Roaming\Deskflow\Deskflow.conf`
3. `C:\ProgramData\Deskflow\Deskflow.conf`

安装目录有配置文件时，程序使用便携模式，设置保存在该目录下。便携模式下常规服务模式不可用。Windows 完整控制组件单独管理。旧版资料中提到的注册表项 `HKCU\Software\Deskflow\Deskflow` 不属于当前版本的配置文件查找路径。

### Linux

若已指定 `XDG_CONFIG_HOME`，优先使用该目录。其余位置依次为用户级和系统级目录。

1. `$XDG_CONFIG_HOME/Deskflow/Deskflow.conf`
2. `~/.config/Deskflow/Deskflow.conf`
3. `/etc/Deskflow/Deskflow.conf`

### macOS

设置了 `XDG_CONFIG_HOME` 时先使用该路径下的 `Deskflow/Deskflow.conf`。否则依次查找以下文件。

1. `~/Library/Deskflow/Deskflow.conf`
2. `/Library/Deskflow/Deskflow.conf`

## 界面设置键名

配置文件使用 INI 格式。每节以方括号标出，后面每行一项设置。使用默认值的项可能不会写入。下文的“开关”可填 `true` 或 `false`。例如，配置键 `core/fileTransferCacheCleanup` 在文件中写成以下形式。

```ini
[core]
fileTransferCacheCleanup=daily
```

### 副机 [client]

| 键名 | 取值和用途 |
|---|---|
| `dynamicConnectionInterval` | 开关。按失败次数调整重连间隔，默认关闭。 |
| `languageSync` | 开关。同步主控键盘语言，默认开启。 |
| `remoteHost` | 主控 IP 或主机名。多个候选地址用英文逗号分隔。 |
| `yScrollScale` | 垂直滚动倍率，0.1 到 10.0，默认 1.0。 |
| `xScrollScale` | 水平滚动倍率，0.1 到 10.0，默认 1.0。 |
| `invertYScroll` | 开关。反转垂直滚动方向，默认关闭。 |
| `invertXScroll` | 开关。反转水平滚动方向，默认关闭。 |

### 核心 [core]

| 键名 | 取值和用途 |
|---|---|
| `coreMode` | `0` 未选择角色，`1` 副机，`2` 主控。 |
| `display` | X11 显示编号，默认自动检测。 |
| `interface` | 主控监听的本地 IP。留空时使用可用接口。 |
| `lastVersion` | 上次运行的版本号，格式为 `M.m.p.t`。 |
| `port` | TCP 端口，默认 `24800`。 |
| `preventSleep` | 开关。运行时防止睡眠，默认关闭。 |
| `processMode` | `0` 服务模式，`1` 桌面模式。可用模式取决于平台和安装方式。 |
| `computerName` | 电脑名称，通常使用主机名，需与屏幕布局一致。 |
| `useHooks` | 开关。Windows 使用输入钩子，默认开启。 |
| `language` | 界面语言代码，例如 `zh_CN` 或 `en`。 |
| `fileTransferEnabled` | 开关。启用 Windows 文件互传。 |
| `fileTransferCachePath` | 本地接收缓存目录的绝对路径。 |
| `fileTransferCacheLimitGiB` | 缓存容量上限，1 到 1024 GiB，默认 20。 |
| `fileTransferCacheCleanup` | `daily`、`weekly`、`monthly` 或 `off`，默认 `daily`。 |
| `enableEnterCommand` | 开关。进入本机屏幕时执行命令，默认关闭。 |
| `enterCommand` | 进入屏幕时执行的命令。 |
| `enableExitCommand` | 开关。离开本机屏幕时执行命令，默认关闭。 |
| `exitCommand` | 离开屏幕时执行的命令。 |

### Windows 后台服务 [daemon]

| 键名 | 取值和用途 |
|---|---|
| `configFile` | 服务使用的配置文件路径。旧版的 `command` 用于指定程序文件名。 |
| `elevate` | 开关。提升服务启动程序的权限，便携模式下默认关闭。 |
| `logFile` | 后台服务日志路径。 |
| `logLevel` | 后台服务日志级别。 |

### 窗口和托盘 [gui]

| 键名 | 取值和用途 |
|---|---|
| `autoHide` | 开关。启动时隐藏窗口，默认关闭。 |
| `enableUpdateCheck` | 开关。启动时检查更新。 |
| `closeReminder` | 开关。关闭窗口时提示后台运行，默认开启。 |
| `closeToTray` | 开关。关闭窗口后保留托盘图标，默认开启。 |
| `logExpanded` | 开关。展开主窗口中的日志。 |
| `symbolicTrayIcon` | 开关。使用单色托盘图标，默认开启。 |
| `shownFirstConnectedMessage` | 开关。记录是否已显示首次连接提示。 |
| `shownServerFirstStartMessage` | 开关。记录是否已显示主控首次启动提示。 |
| `showVersionInTitle` | 开关。在标题栏显示版本号，默认关闭。旧资料中误写为 `shownVerionInTitle`。 |
| `startCoreWithGui` | 开关。界面启动时一同启动核心，退出时记录运行状态。 |
| `fullControlEnabled` | 开关。记录完整控制组件状态。启用或停用请使用界面。 |
| `updateCheckUrl` | 检查版本号的地址。默认读取项目的 `deploy/windows/latest-version.txt`。 |

旧版的 `showGenericClientFailureDialog` 控制连接失败提示，当前版本不再使用这个键。

### 日志 [log]

| 键名 | 取值和用途 |
|---|---|
| `file` | 保存日志的文件路径。 |
| `level` | 日志级别。日常使用建议选“信息”。 |
| `toFile` | 开关。将日志写入 `file` 指定的文件。 |
| `guiDebug` | 开关。显示界面内部调试消息。 |

### 安全 [security]

| 键名 | 取值和用途 |
|---|---|
| `checkPeerFingerprints` | 开关。确认并保存对端证书指纹，默认开启。 |
| `certificate` | 本机 TLS 证书文件路径。 |
| `keySize` | 密钥长度，`2048` 或 `4096`，默认 `2048`。 |
| `tlsEnabled` | 开关。使用 TLS 加密，默认开启。文件互传需要两端启用。 |

### 主控 [server]

| 键名 | 取值和用途 |
|---|---|
| `clipboardSize` | 普通剪贴板上限，单位 MiB，默认 64。填写正整数。 |
| `defaultLockToComputerState` | 开关。切换后将光标锁定在目标电脑，默认关闭。 |
| `disableLockToComputer` | 开关。禁用光标锁定，默认关闭。 |
| `enableClipboard` | 开关。共享剪贴板，默认开启。关闭后不传输剪贴板内容，`clipboardSize` 也不再生效。 |
| `enableHeartbeat` | 开关。使用指定的心跳间隔，默认关闭。常规连接有内置保活机制。 |
| `enableSwitchDelay` | 开关。在边缘停留后切换，默认关闭。 |
| `enableSwitchDoubleTap` | 开关。快速触碰边缘两次后切换，默认关闭。 |
| `externalConfig` | 开关。使用外部屏幕布局文件。 |
| `externalConfigFile` | 外部配置文件路径。使用内置布局时，界面从 `[internalConfig]` 生成主控配置。 |
| `gridHeight` | 布局网格行数，默认 3。 |
| `gridWidth` | 布局网格列数，默认 5。 |
| `heartbeat` | 心跳间隔，单位毫秒，默认 5000。连续多个间隔未收到响应时会断开连接。 |
| `protocol` | 握手协议，`barrier` 或 `synergy`，默认 `barrier`。 |
| `relativeMouseMoves` | 开关。锁定光标后在副机使用相对鼠标移动，默认关闭。部分游戏需要此选项。 |
| `switchDelay` | 在屏幕边缘停留的毫秒数，默认 250。 |
| `switchDoubleTap` | 指针离开后再次触碰同一边缘的最大间隔，默认 250 毫秒。 |
| `win32KeepForeground` | 开关。切入副机时保持 Windows 当前窗口在前台，默认开启。 |

延迟切换和双击边缘可以同时启用，满足其中一项即可切换。旧配置的 `clipboardSharingSize` 对应当前主控的 `clipboardSize`。

### 屏幕别名 [screen_foo]

把 `foo` 替换为屏幕名称。`aliases` 使用合法的主机名，多个别名用英文逗号分隔。例如，给 `iMac` 和 `curly` 各设置一个别名。

```ini
[screen_iMac]
aliases=John-Smiths-iMac-3.local

[screen_curly]
aliases=shemp
```

### 内置布局 [internalConfig]

界面将屏幕、修饰键、边角和热键保存为带序号的数组。建议直接在“配置服务器”中编辑。下面的原始示例包含 5 列、3 行和一组热键。`size` 表示数组长度。

```ini
[internalConfig]
hotkeys\1\actions\1\activeOnRelease=false
hotkeys\1\actions\1\hasScreens=true
hotkeys\1\actions\1\keys\1\key=83
hotkeys\1\actions\1\keys\size=1
hotkeys\1\actions\1\lockCursorToScreen=0
hotkeys\1\actions\1\restartServer=false
hotkeys\1\actions\1\switchInDirection=0
hotkeys\1\actions\1\switchScreenName=void
hotkeys\1\actions\1\type=0
hotkeys\1\actions\1\typeScreenNames\size=0
hotkeys\1\actions\size=1
hotkeys\1\keys\1\key=83
hotkeys\1\keys\size=1
hotkeys\size=1
screens\1\name=
screens\10\fixArray\1\fix=false
screens\10\fixArray\2\fix=false
screens\10\fixArray\3\fix=false
screens\10\fixArray\4\fix=false
screens\10\fixArray\size=4
screens\10\modifierArray\1\modifier=0
screens\10\modifierArray\2\modifier=1
screens\10\modifierArray\3\modifier=2
screens\10\modifierArray\4\modifier=3
screens\10\modifierArray\5\modifier=4
screens\10\modifierArray\6\modifier=5
screens\10\modifierArray\size=6
screens\10\name=null
screens\10\switchCornerArray\1\switchCorner=false
screens\10\switchCornerArray\2\switchCorner=false
screens\10\switchCornerArray\3\switchCorner=false
screens\10\switchCornerArray\4\switchCorner=false
screens\10\switchCornerArray\size=4
screens\10\switchCornerSize=0
screens\11\name=
screens\12\name=
screens\13\name=
screens\14\name=
screens\15\name=
screens\2\name=
screens\3\name=
screens\4\name=
screens\5\name=
screens\6\name=
screens\7\fixArray\1\fix=false
screens\7\fixArray\2\fix=false
screens\7\fixArray\3\fix=false
screens\7\fixArray\4\fix=false
screens\7\fixArray\size=4
screens\7\modifierArray\1\modifier=0
screens\7\modifierArray\2\modifier=1
screens\7\modifierArray\3\modifier=2
screens\7\modifierArray\4\modifier=3
screens\7\modifierArray\5\modifier=4
screens\7\modifierArray\6\modifier=5
screens\7\modifierArray\size=6
screens\7\name=void
screens\7\switchCornerArray\1\switchCorner=false
screens\7\switchCornerArray\2\switchCorner=false
screens\7\switchCornerArray\3\switchCorner=false
screens\7\switchCornerArray\4\switchCorner=false
screens\7\switchCornerArray\size=4
screens\7\switchCornerSize=0
screens\8\fixArray\1\fix=false
screens\8\fixArray\2\fix=false
screens\8\fixArray\3\fix=false
screens\8\fixArray\4\fix=false
screens\8\fixArray\size=4
screens\8\modifierArray\1\modifier=0
screens\8\modifierArray\2\modifier=1
screens\8\modifierArray\3\modifier=2
screens\8\modifierArray\4\modifier=3
screens\8\modifierArray\5\modifier=4
screens\8\modifierArray\6\modifier=5
screens\8\modifierArray\size=6
screens\8\name=chris-Precision-5570
screens\8\switchCornerArray\1\switchCorner=false
screens\8\switchCornerArray\2\switchCorner=false
screens\8\switchCornerArray\3\switchCorner=false
screens\8\switchCornerArray\4\switchCorner=false
screens\8\switchCornerArray\size=4
screens\8\switchCornerSize=0
screens\9\fixArray\1\fix=false
screens\9\fixArray\2\fix=false
screens\9\fixArray\3\fix=false
screens\9\fixArray\4\fix=false
screens\9\fixArray\size=4
screens\9\modifierArray\1\modifier=0
screens\9\modifierArray\2\modifier=1
screens\9\modifierArray\3\modifier=2
screens\9\modifierArray\4\modifier=3
screens\9\modifierArray\5\modifier=4
screens\9\modifierArray\6\modifier=5
screens\9\modifierArray\size=6
screens\9\name=abyss.lan
screens\9\switchCornerArray\1\switchCorner=false
screens\9\switchCornerArray\2\switchCorner=false
screens\9\switchCornerArray\3\switchCorner=false
screens\9\switchCornerArray\4\switchCorner=false
screens\9\switchCornerArray\size=4
screens\9\switchCornerSize=0
screens\size=15
```

## 主控布局文件

使用内置布局时，主控会根据 `Deskflow.conf` 中的设置生成 `deskflow-server.conf`。直接编辑生成文件可能会被下次保存覆盖。需要自定义边缘范围时，可以在主控指定外部配置文件。使用 Windows 完整控制的主控请保留内置布局。

旧版独立程序 `deskflow-server` 的 `-c` 或 `--config` 用于指定布局文件。当前核心 `deskflow-core server` 的 `-s` 或 `--settings` 指定的是界面设置文件 `Deskflow.conf`。要从该文件引用外部布局，可在 `[server]` 中设置 `externalConfig=true` 和 `externalConfigFile`。

布局文件为区分大小写的纯文本。`#` 后面的内容为注释。先写 `screens` 声明电脑，再用 `links` 指定相邻关系，最后用 `options` 设置热键。每节以 `end` 结束。旧文件中的 `section: aliases` 会被跳过，别名请写入上文的屏幕设置。

### 声明电脑 screens

每台电脑单独占一行，名称后加英文冒号。主控和所有副机都要列出，名称必须唯一。通常使用电脑的主机名，macOS 主机名有时带 `.local`。专用选项写在对应名称下，每行一项。

```
section: screens
    moe:
    larry:
        halfDuplexCapsLock = true
        halfDuplexNumLock = true
    curly:
        meta = alt
end
```

这里 `larry` 的大写锁定键和数字锁定键使用半双工模式。`curly` 将主控的 Meta 键映射为 Alt 键。

#### 单台电脑的选项

| 选项 | 取值和用途 |
|---|---|
| `halfDuplexCapsLock` | 开关。适用于 Caps Lock 开启时仅报告按下、关闭时仅报告松开的键盘。 |
| `halfDuplexNumLock` | 开关。为 Num Lock 启用相同处理。 |
| `halfDuplexScrollLock` | 开关。为 Scroll Lock 启用相同处理。 |
| `xtestIsXineramaUnaware` | 开关。仅用于 X11 副机，处理旧 XTest 与 Xinerama 在多屏环境下的定位问题。 |
| `preserveFocus` | 开关。切换电脑时保留焦点。 |
| `switchCorners` | 指针在这些边角时不切换电脑。支持 `none`、`top-left`、`top-right`、`bottom-left`、`bottom-right`、`left`、`right`、`top`、`bottom` 和 `all`。 |
| `switchCornerSize` | 边角区域的大小，单位为像素。 |
| `shift`、`ctrl`、`alt`、`altgr`、`meta`、`super` | 将主控的修饰键映射到所选键。可填前列的键名，用 `none` 取消映射。 |

锁定键在所有电脑上都异常时，先检查主控。只有一台副机异常时，只调整对应副机的选项。角落列表用 `+` 增加区域、`-` 移除区域。例如 `all -left +top-left` 先选中四角，去掉左侧两角，再加回左上角，最终只有左下角允许切换。

### 指定相邻关系 links

每行链接的格式是 `方向(起点,终点) = 目标电脑(起点,终点)`。方向可用 `left`、`right`、`up` 和 `down`。左边的范围决定从哪里离开，右边的范围决定从哪里进入。

范围用 0 到 100 的百分比表示。水平边缘从左向右计算，垂直边缘从上向下计算。起点必须小于终点。同一屏幕同一方向的范围不能重叠。省略括号表示整条边。

```
section: links
    moe:
        right        = larry
        up(50,100)   = curly(0,50)
    larry:
        left         = moe
        up(0,50)     = curly(50,100)
    curly:
        down(0,50)   = moe
        down(50,100) = larry(0,50)
end
```

从 `moe` 顶边右半段移出，会进入 `curly` 底边左半段。反向切换时，`curly` 底边左半段连接 `moe` 的整个顶边。

每个方向需要分别设置，可以使用不同范围。若只配了单向链接，请另外设置返回热键，避免指针停在没有出口的屏幕。

### 设置热键 options

使用 `条件 = 按下时的动作; 松开时的动作`。同一组动作以英文逗号分隔。两组都允许留空，只有按下动作时可省略分号。

```
section: options
    keystroke(control+super+right) = switchInDirection(right)
    keystroke(control+super+left) = switchInDirection(left)
end
```

| 条件或旧选项 | 使用说明 |
|---|---|
| `keystroke(key)` | 绑定键盘快捷键，在任一屏幕上均可生效。用 `+` 组合 `shift`、`control`、`alt`、`meta`、`super` 和普通字符或键名。组合中至少要有一个键。 |
| `mousebutton(button)` | 鼠标按键条件由可选修饰键和按钮编号组成。主键为 1，中键为 2。传统规则只处理副机上的鼠标热键。当前版本读取文本时可能忽略该条件，建议使用键盘热键。 |
| `screenSaverSync` | 自 1.14.1 起已移除。各电脑的屏幕保护程序由系统管理。 |

#### 可用动作

- `keystroke(key[,computers])` 在触发时按下、解除时松开。`keyDown(key[,computers])` 只按下，`keyUp(key[,computers])` 只松开。
- `computers` 省略时作用于当前电脑。`*` 表示所有电脑，`moe:larry` 表示两台指定电脑。所用名称必须事先声明。方括号表示可选参数，使用时请去掉方括号。
- `mousebutton(button)` 模拟一次鼠标操作。`mouseDown(button)` 和 `mouseUp(button)` 分别按下和松开鼠标按键。
- `lockCursorToScreen(mode)` 将指针锁定到当前电脑。`on` 锁定，`off` 解锁，`toggle` 切换状态，省略时使用 `toggle`。默认可用 **Scroll Lock** 切换锁定状态，除非该键已另作热键、另配了锁定动作或已禁用锁定。
- `switchToScreen(computerName)` 切到指定的电脑，可使用名称或别名。
- `switchInDirection(dir)` 按 `left`、`right`、`up` 或 `down` 指定的方向切换。
- `switchToNextScreen()` 按配置顺序切换到下一台电脑，到达最后一台后回到第一台。

#### 可用键名

键名和修饰键不区分大小写。也可用 `\uXXXX` 表示四位十六进制 Unicode 字符。实际键盘或当前键盘布局缺少的键可能无法使用。

**编辑、导航和系统键**

`BackSpace`、`Begin`、`Break`、`Cancel`、`CapsLock`、`Clear`、`Delete`、`Down`、`Eject`、`End`、`Escape`、`Execute`、`Find`、`Help`、`Home`、`Insert`、`Left`、`LeftTab`、`Linefeed`、`Menu`、`NumLock`、`PageDown`、`PageUp`、`Pause`、`Print`、`Redo`、`Return`、`Right`、`ScrollLock`、`Select`、`Sleep`、`Space`、`SysReq`、`Tab`、`Undo`、`Up`

**功能键**

`F1`、`F2`、`F3`、`F4`、`F5`、`F6`、`F7`、`F8`、`F9`、`F10`、`F11`、`F12`、`F13`、`F14`、`F15`、`F16`、`F17`、`F18`、`F19`、`F20`、`F21`、`F22`、`F23`、`F24`、`F25`、`F26`、`F27`、`F28`、`F29`、`F30`、`F31`、`F32`、`F33`、`F34`、`F35`

**数字小键盘**

`KP_0`、`KP_1`、`KP_2`、`KP_3`、`KP_4`、`KP_5`、`KP_6`、`KP_7`、`KP_8`、`KP_9`、`KP_Add`、`KP_Begin`、`KP_Decimal`、`KP_Delete`、`KP_Divide`、`KP_Down`、`KP_End`、`KP_Enter`、`KP_Equal`、`KP_F1`、`KP_F2`、`KP_F3`、`KP_F4`、`KP_Home`、`KP_Insert`、`KP_Left`、`KP_Multiply`、`KP_PageDown`、`KP_PageUp`、`KP_Right`、`KP_Separator`、`KP_Space`、`KP_Subtract`、`KP_Tab`、`KP_Up`

**音量、媒体和启动器**

`AppMail`、`AppMedia`、`AppUser1`、`AppUser2`、`AudioDown`、`AudioMute`、`AudioNext`、`AudioPlay`、`AudioPrev`、`AudioStop`、`AudioUp`

**浏览器**

`WWWBack`、`WWWFavorites`、`WWWForward`、`WWWHome`、`WWWRefresh`、`WWWSearch`、`WWWStop`

**符号**

`Exclaim`、`DoubleQuote`、`Number`、`Dollar`、`Percent`、`Ampersand`、`Apostrophe`、`ParenthesisL`、`ParenthesisR`、`Asterisk`、`Plus`、`Comma`、`Minus`、`Period`、`Slash`、`Colon`、`Semicolon`、`Less`、`Equal`、`Greater`、`Question`、`At`、`BracketL`、`Backslash`、`BracketR`、`Circumflex`、`Underscore`、`Grave`、`BraceL`、`Bar`、`BraceR`、`Tilde`

### 布局示例

每段都是独立示例。使用前把示例名称换成自己的电脑名称。保留空的 `options` 段可以让主控读取通用设置。

#### 笔记本、台式机和 iMac

从左到右为 `Laptop`、`Desktop1` 和 `iMac`。如需别名，在 `Deskflow.conf` 的 `[screen_iMac]` 中写入 `aliases=John-Smiths-iMac-3.local`。

```
section: screens
    Laptop:
    Desktop1:
        shift = shift
    iMac:
end
section: links
    Desktop1:
        right(0,100) = iMac
        left = Laptop
    Laptop:
        right = Desktop1
    iMac:
        left = Desktop1
end
section: options
end
```

#### 两侧循环切换

`syn-serv` 在左，`syn-cli` 在右。指针从最左侧移出会回到最右侧，反向也可以。按 **Ctrl+Super+左方向键** 或 **Ctrl+Super+右方向键** 也能切换。

```
section: screens
    syn-serv:
    syn-cli:
end
section: links
    syn-serv:
        left = syn-cli
        right = syn-cli
    syn-cli:
        left = syn-serv
        right = syn-serv
end
section: options
    keystroke(control+super+right) = switchInDirection(right)
    keystroke(control+super+left) = switchInDirection(left)
end
```

#### AltGr 键

部分 Windows 副机输入 `@` 等字符时，可能需要把 AltGr 映射为 Alt。以下片段放入相应的屏幕配置，效果取决于键盘布局。可参考[上游问题记录 #4411](https://github.com/deskflow/deskflow/issues/4411)。

```
section: screens
    client1:
        altgr = alt
end
```

#### 上下堆叠

`moe` 在左下，`larry` 在右下，`curly` 在 `larry` 正上方。需要使用 `shemp` 这个别名时，请参照前面的屏幕别名示例。

```
section: screens
    moe:
    larry:
    curly:
end
section: links
    moe:
        right = larry
    larry:
        left = moe
        up = curly
    curly:
        down = larry
end
section: options
end
```

#### 水平排列

从左到右依次是 `moe`、`larry` 和 `curly`，相邻屏幕均可双向切换。

```
section: screens
    moe:
    larry:
    curly:
end
section: links
    moe:
        right = larry
    larry:
        left = moe
        right = curly
    curly:
        left = larry
end
section: options
end
```

#### 上方一台横跨下方两台

上方是 `curly`，下方从左到右是 `moe` 和 `larry`。指针从上方屏幕底边左半段进入 `moe`，从右半段进入 `larry`。

```
section: screens
    moe:
    larry:
    curly:
end
section: links
    moe:
        right = larry
        up = curly(0,50)
    larry:
        left = moe
        up = curly(50,100)
    curly:
        down(0,50) = moe
        down(50,100) = larry
end
section: options
end
```

更多命令行说明请查看 `deskflow-core --help`。在安装了手册页的系统上，也可以运行 `man deskflow-core`。

[帮助首页](HelpMain.md) · [故障排查与反馈](Issues.md) · [连接安全与隐私](Security.md)
