# CameraVFX

采集卡实时画面 → NVIDIA Maxine VFX 补帧 + 超分 + TrueHDR → 低延迟上屏，同时播放 HDMI 里的声音。整条视频管线在 GPU 上跑，每一段延迟都有测量。

```
UVC 采集卡 → Media Foundation（原生无压缩格式）→ D3D11 纹理（同时检测重复帧）→ RGB
          → 出帧节奏（按显示时刻算插帧位置 t，伺服延迟，适应内容帧率）
          → Maxine VideoFrameGeneration → TrueHDR → VideoSuperRes（1080p → 4K）
          → flip-model 交换链（VRR 下按排程提交）
采集卡 HDMI 音频 → WASAPI（漂移伺服，自动音画同步）→ 默认输出设备
```

* 设计：[docs/DESIGN.md](docs/DESIGN.md)
* 实测数据：[docs/RESULTS.md](docs/RESULTS.md)

## 实测摘要

RTX 5090 + UGREEN 25173 + AW2725QF（4K，VRR），1080p60 输入，单位 ms：

| 配置 | GPU 推理 p50 / p99 | 最新源帧到达 → 翻页 p50 / p99 |
|---|---|---|
| 直通基线（VRR，立即呈现） | — | 0.25 / 0.33 |
| 补帧 low，VRR 60 → 120 fps | 0.66 / 1.14 | 12.3 / 13.9 |
| **补帧 low + TrueHDR + 超分 → 4K120 HDR** | **2.15 / 2.55** | **12.8 / 13.8** |
| 30 帧内容补到 60 fps（合成源），VRR | 约 2.2 | 21.1 / 23.7 |
| PS5 30 帧游戏，补帧 high + 超分 hb-ultra → 60 fps | 约 9.4 | 28.2 / 29.1 |

* 采集卡交付本身（USB 传输）约 9.8 ms，不在上表内。
* 2× 补帧必须等下一张内容帧：60 帧内容多 8.3 ms，30 帧内容多 16.7 ms；其余是推理和 1 ms 余量。

## 需要

* Windows 10 / 11 x64
* NVIDIA RTX 显卡和较新的驱动
* UVC 采集卡（提供 YUY2 / NV12 / P010 / RGB 原生格式）；支持 VRR 的显示器效果最好
* 构建：Visual Studio 2022（"使用 C++ 的桌面开发"，含 Windows SDK）和 CMake ≥ 3.26。不需要 CUDA Toolkit

## 快速开始

```powershell
powershell -ExecutionPolicy Bypass -File tools\get-vfx-runtime.ps1
cmake --preset default
cmake --build --preset release
ctest --preset release
build\Release\CameraVFX.exe
```

* `get-vfx-runtime.ps1` 从 NVIDIA 官方 pip 源下载 `nvidia-vfx` wheel（约 500 MB，校验 SHA256），把 VFX 1.3 运行时解到 `third_party\nvvfx_runtime\`。该目录不入库。
* 构建时运行时被复制到 exe 旁的 `nvvfx_runtime\`（只在运行时变化时复制）。运行时放在别处时用 `cmake --preset default -DCAMERAVFX_VFX_RUNTIME_DIR=<目录>`。
* 程序先找环境变量 `CAMERAVFX_VFX_RUNTIME` 指向的目录，再找 exe 旁的 `nvvfx_runtime\`。

### 两个裁剪版本

上面的 `default` 预设带全部功能。另有两个预设，各自编译到自己的目录，互不影响：

| 预设 | 用途 | 有 | 没有 | 输出 |
|---|---|---|---|---|
| `game` | 打游戏 | 补帧 / 超分 / HDR、终端表盘（延迟版面） | 画面控件、截图、Claude | `build-game\Release\CameraVFX.exe` |
| `office` | 办公 | 画面控件（可拖动/缩放/调透明度）、截图、OCR、Claude / Antigravity、终端表盘（状态版面） | 补帧 / 超分 / HDR（不需要 NVIDIA 运行时） | `build-office\Release\CameraVFX.exe` |

```powershell
cmake --preset game
cmake --build --preset game
cmake --preset office
cmake --build --preset office
```

对应五个 CMake 开关，可以自行组合：`CAMERAVFX_VFX`、`CAMERAVFX_TUI`（关掉后只有纯文本日志）、`CAMERAVFX_OVERLAY`、`CAMERAVFX_AGENT`（依赖 `CAMERAVFX_OVERLAY`）、`CAMERAVFX_OCR`（依赖 `CAMERAVFX_AGENT`，默认关，只有 `office` 预设打开）。没有 VFX 的版本仍然认识 `fg`、`sr`、`hdr` 这些选项，只是启动时提示一句并忽略；没有 OCR 的版本同样认识 `ocr` 系列选项并忽略。所以各个版本可以共用同一份 ini。

## 安装 / 换机器

```powershell
cmake --install build --config Release --prefix dist\CameraVFX
```

得到一个自包含的文件夹：

```
CameraVFX.exe       静态链接 MSVC 运行库，不需要 VC++ 运行库安装包
CameraVFX.ini
prompts\            预设 Prompt，一个文件一个
nvvfx_runtime\      VFX 运行时和它的许可证（licenses\）
```

把整个文件夹复制到另一台机器即可运行，目标机只需要 NVIDIA 驱动。重新安装会用仓库里的 `CameraVFX.ini` 覆盖目标文件夹里的同名文件。

## 配置

程序读取 exe 旁的 `CameraVFX.ini`（或 `--config 文件`），每行 `键 = 值`，`[分组]` 只用于归类。命令行 `--键 值` 优先于文件；开关写 `--fg` / `--no-fg`；`--no-config` 忽略文件。

| 键 | 取值（默认） | 说明 |
|---|---|---|
| `device` | 名字片段或序号（第一个设备） | 采集设备，见 `--list` |
| `capture` | `WxH@HZ`（`1920x1080@60`） | 采集模式：画面尺寸和信号频率 |
| `format` | `yuy2` `nv12` `p010` `rgb24` `rgb32`（`yuy2`） | 采集格式 |
| `fg` | 开关（关） | Maxine 补帧 |
| `fg-quality` | `low` `medium` `high`（`low`） | 1080p 下约 1.1 / 2.5 / 6.9 ms |
| `fg-multiplier` | `1..4`（`2`） | VRR 下低于门槛的内容 × 倍数 |
| `fg-threshold` | 帧率（`60`） | 内容帧率达到它就原样显示；`0` = 总是补帧 |
| `fg-cut-detect` | 开关（关） | 让补帧自己检测切镜头，切点处重复真实帧；大幅运动时也会误判，误判处退回内容帧率（看起来像掉帧） |
| `content-rates` | `auto` 或列表（`auto`） | 信号里可能的内容帧率，PS5 在 60 Hz 下用 `60,30` |
| `sr` | 开关（关） | Maxine 超分 |
| `sr-quality` | `low`…`ultra`、`hb-low`…`hb-ultra`、`streaming-medium`、`streaming-ultra` 等（`streaming-medium`） | 超分档位；干净信号用 `hb-*` |
| `hdr` | 开关（关） | TrueHDR，需要 Windows 打开"使用 HDR" |
| `out` | `auto` 或 `WxH`（`auto` = 显示器尺寸） | 处理输出尺寸 |
| `audio` | 开关（开） | 播放采集卡的 HDMI 声音 |
| `audio-in` / `audio-out` | 名字片段（采集卡自己的音频 / 系统默认输出） | 音频设备 |
| `audio-volume` | `0..200`（`100`） | 音量 |
| `mode` | `auto` `vrr` `fixed` `passthrough`（`auto`） | 出帧方式；`auto` 探测显示器是否 VRR |
| `gpu` | `auto`、名字片段或序号（`auto`） | 用哪块显卡渲染和跑补帧 / 超分 / HDR，见 `--list`；`auto` 取性能最高的那块。显示器可以接在另一块显卡上 |
| `monitor` | 序号（`0`） | 输出到哪个显示器，见 `--list`：先排所选显卡自己接的显示器，再排其他显卡接的 |
| `agent-backend` | `antigravity` `claude`（`antigravity`） | 当前 AI 后端（也接受 `agy`），在 `CameraVFX.ini` 或命令行中配置 |
| `agent-command` | 命令行（`claude -p …`，见"截图与 AI"） | 启动 Claude Code 子进程的命令 |
| `agy-command` | 命令行（`agy --input-format stream-json …`） | 启动 Antigravity（`agy`）子进程的命令 |
| `overlay-opacity` | `0.2..1.0`（`0.88`） | 叠加层回答面板的初始透明度 |
| `overlay-font-scale` | `0.7..1.8`（`1.0`） | 叠加层回答面板的初始字号缩放 |
| `ui` | `auto` `tui` `plain`（`auto`） | 终端表盘或纯文本日志；不是交互式控制台（输出被重定向）时 `tui` 也用纯文本 |
| `log` | `auto` `off` 或文件路径（`auto`） | 日志文件；`auto` 每次运行写到 exe 旁边的 `logs\CameraVFX-日期-时间.log`，只保留最新 30 个 |
| `report` | 秒数（`2`） | 状态行间隔：纯文本模式打印到控制台，表盘模式只写进日志文件；`0` = 只在退出时 |

仓库里的 `CameraVFX.ini` 打开了补帧 high ×2（门槛 60，内容帧率 60,30）和超分 hb-ultra，出帧方式 vrr。

* `--print-config`：打印最终生效的全部设置，格式可直接写进 ini。
* `--help`：全部选项、取值范围和默认值；设置弹窗里也有的选项会注明。
* `--list`：采集设备、原生格式、音频设备、显卡和显示器（各自的序号，以及每个显示器接在哪块显卡上）。

### 多块显卡

显示器不必接在渲染用的显卡上。例如主显示器接核显、另有一块 RTX 独显：`gpu = auto` 选中独显来渲染和跑 VFX，画面照样输出到核显接的显示器，不用改任何设置。

* 这时每一帧要由 Windows 从一块显卡交给另一块，启动时日志里有一条警告写明两块显卡的名字。想要最低延迟，把显示器接到渲染用的那块显卡上。
* 补帧 / 超分 / HDR 只能在 NVIDIA RTX 显卡上跑。`gpu` 选了别的显卡又开着它们时，启动会报错并说明原因；`office` 版没有 VFX，可以用 `gpu` 选任意一块。
* `gpu` 写的名字或序号对不上任何显卡时启动报错，不会悄悄换一块。

## 按键与设置弹窗

**s** 打开设置弹窗，**m** 静音，**esc** 或 Ctrl+C 退出。视频窗口里 esc 和 m 同样有效。视频窗口里的画面控件（截图、Claude 面板）见下一节。

弹窗在终端表盘里：j/k 移动，h/l 改值，空格开关，回车执行，s 或 esc 关闭。终端表盘只用键盘操作。

表盘有两种版面，`dashboard = latency|status|auto` 选择：

* `latency`：延迟大数字和构成、GPU 预算、历史曲线，加上设置和日志。带 VFX 的版本默认用它。
* `status`：只有接了什么、开了什么（采集、输出、音频、截图数量、Claude 状态、OCR 服务状态）、设置和日志，不显示延迟。没有 VFX 的版本默认用它。

| 组 | 项 |
|---|---|
| 采集 | 格式（旁边写出实测交付时间，其他格式按每像素字节数估算）、分辨率、矩阵、范围 |
| 补帧 | 开启、档位；VRR 下还有倍数、门槛（旁边写出实际输出帧率和受限原因） |
| 超分 | 开启、档位 |
| 声音 | 静音、音量 |
| 其他 | 时间码、打印统计、重置统计、保存为默认（写回正在用的 ini） |

切换格式、分辨率或模型档位时先暂停：画面停在变暗的最后一帧上显示加载进度，加载完再继续。`ui = plain` 时没有弹窗，可用 `--key-script 10:fg-quality=medium,30:esc` 按时间改设置。

## 截图与 AI（Claude / Antigravity）

画面上的控件优先支持纯鼠标操作（也兼容触屏和手柄），不需要键盘。画面上常驻一个可拖动的悬浮小圆点（静置自动淡化，有暂存截图时显示张数）：点击一次在旁侧展开快捷控件（截图 / Agent / 新对话 / 清空暂存），再点一次收起；收起控件栏不会关闭已经打开的 Agent 对话窗口。`--no-gui` 关掉全部画面控件。

| 操作 | 鼠标 / 触屏 | 手柄（XInput） | 键盘（可选） |
|---|---|---|---|
| 展开 / 收起快捷控件 | 点击悬浮小圆点（拖动可移动位置，靠右自动向左展开） | Y | h |
| 打开 / 关闭 Agent 窗口 | 点控件栏「Agent」，或点窗口右上角 ✕ 手动关闭 | Menu 键，B 关闭 | Tab |
| 移动 / 缩放叠加层窗口 | 拖动标题栏移动；拖动四边、四角或右下角手柄缩放；点 ↺ 恢复默认位置 | | |
| 调整叠加层透明度 | 拖动或点击标题栏透明度滑块，或在滑块上滚动滚轮（20%–100%） | | |
| 调整对话窗口字号 | 点标题栏 `A−` / `A+`，或在字号按钮上滚动滚轮（70%–180%） | | |
| 折叠 / 展开底部选项 | 点对话窗口底部的 `▾` / `▴` 按钮 | 方向键选中，A | |
| 用预设提问（全画面） | 点面板底部的预设按钮 | 方向键选中，A | |
| 截图选区 | 点「截图」，拖出区域，或点「全画面」 | X，左摇杆移动选区、右摇杆改大小，A 确认 | c，Enter 取全画面 |
| 选区后的菜单 | 点「仅保存」、某个预设、「暂存」或「取消」 | 方向键选中，A | 0 仅保存，1–9 预设，a 暂存 |
| 清空暂存的截图 | 点控件栏「清空 N 张」 | 方向键选中，A | |
| 翻看回答 | 在面板里上下拖动，或滚轮 | 右摇杆 | |
| 取消 / 返回 | 点「取消」，或右键 | B | Esc |

* **悬浮小圆点**：收起时只占画面一角的小圆点，5 秒无操作自动淡化不遮视线；拖动小圆点可放到任意位置，点一次展开控件、再点一次隐藏控件。隐藏控件不会影响已打开的 Agent 窗口，窗口需手动点右上角 ✕ 关闭。
* **预设 Prompt**：exe 旁的 `prompts\` 文件夹（`prompts` 可以指定别的文件夹），里面每个 `.md` 或 `.txt` 文件就是一个按钮，最多 9 个，改完重启生效。
  * 文件名是按钮上的名称，开头的数字只决定顺序、不显示：`1 讲解画面.md` 的按钮是"讲解画面"。
  * 文件内容整个就是这个预设的 Prompt，没有任何语法。
  * 文件夹里没有预设文件时，没有内置的 Prompt，Claude 相关的按钮不出现。
  * 文件名以 `_` 开头的不加载，可以用来临时停用一个预设。
* **消息模板**：程序发给 Claude 的每一个字都来自 `prompts\` 里的文件，代码里没有写死的话，改完重启生效，不用重新编译。Claude 不会直接收到截图内容，而是被告知去读哪些文件；"告知"用的那段话就是消息模板。
  * `_消息模板-图片.md`：不做 OCR 时使用，交给 Claude 的是截图文件（`.png`）。
  * `_消息模板-文本.md`：`office` 版做 OCR 时使用，交给 Claude 的是识别结果文件（`.md`）。
  * 模板里 `{prompt}` 换成所选预设的内容，`{files}` 换成要读的文件，每行一个完整路径，按截图顺序。预设文件里也可以写 `{files}`，例如把模板改成只有一行 `{prompt}`，在每个预设里自己写"读取 {files}，然后…"。
  * 模板文件不存在或是空的时，无法提问，面板里会写明缺的是模板。
  * Claude 要自己读文件，所以用 `--tools` 限制工具时要留着 `Read`。
  * 面板底部的按钮一点就截取当前全画面并提问；先选区再点菜单里的预设，则只问那一块。
* **几屏内容一起问**：一屏放不下的内容，选区后点"暂存，继续截"，画面恢复后去翻页，再截下一张；截到最后一张时点预设，暂存的几张连同这一张按截图顺序一起提问。
  * 工具条上的"清空 N 张"显示已暂存的张数，点它放弃暂存（文件还在）；"新对话"也会清空。最多暂存 9 张。
  * 有暂存时，面板底部的预设按钮不再截全画面，而是直接用暂存的几张提问。* **回答**：显示在右侧面板里，按 Markdown 排版（标题、粗体 / 斜体、行内代码、代码块、列表、引用、分隔线、链接文字；表格按行显示，不对齐列）。
* **保存位置**：exe 旁的 `screenshots\年-月-日\时分秒-毫秒.png`，`screenshot-dir` 可以改。存的是 VFX 之前的源画面，不含画面上的控件。
* **AI 后端（Claude Code / Antigravity）**：支持使用本机装好并登录的 [Claude Code](https://code.claude.com/docs/en/setup)（`claude`）或 Antigravity CLI（`agy`），在 `CameraVFX.ini` 中通过 `agent-backend` 选择。第一次提问时启动对应子进程；同一会话里连续提问会带着上下文，"新对话"重新开始。`--no-agent` 只保留截图。
* **等待时的状态行**：回答还没出来时，标题下面有一行状态，写着当前正在做什么、已经等了几秒（思考时还会显示估计的思考 token 数）；Antigravity 的回答支持流式实时输出。这一行原地改写，每秒最多一次，不会往面板里堆内容。
* **命令行配置**：`agent-backend` 在配置文件或命令行中指定后端（`claude` 或 `antigravity`）；Claude Code 命令由 `agent-command` 决定，默认 `claude -p --input-format stream-json --output-format stream-json --verbose --permission-mode auto`；Antigravity 命令由 `agy-command` 决定，默认 `agy --input-format stream-json --output-format stream-json --dangerously-skip-permissions`，两者都在截图目录里运行。想换模型可在命令末尾加 `--model <模型名>`；程序路径里有空格时只给路径加双引号。

注意两点：auto 权限模式下 Claude Code 可以自行使用工具（执行命令、读写文件、联网），而发给它的截图内容来自屏幕，画面里的文字有可能被它当成指令；每次提问按你 Claude Code 的默认模型计费，面板里每条回答下面写着耗时和费用。

### OCR（office 版）

`office` 版里 Claude 不看截图：截图先交给本机的 OXR 文档解析服务识别成 Markdown 并存成文件，Claude 被告知去读这些 `.md` 文件（用的是 `_消息模板-文本.md`）。OXR 的客户端代码在 `src/ocr/` 里，和程序一起编译。

* **识别什么**：文字、表格（Markdown 表格）和数学公式（LaTeX，`$...$` / `$$...$$`）。图片和图表不识别，也不会描述。
* **保存**：识别结果存在截图旁边，同名的 `.md`，例如 `175426-170.png` 对应 `175426-170.md`，每张截图一个。只有提问时才识别，"仅保存"和还在暂存的截图不识别。
* **几张一起**：一次提问带几张截图时，它们同时发给服务，模型把它们合成一批来算，所以三张用的时间和一张差不多，而不是三倍。
* **识别不出来时**：截图里没有文字，或者服务连不上，这一次提问直接失败，面板里写明原因，不会改成让它读图片。几张里只有个别读不出来时跳过那几张并提示一次，其余照常提问。
* **服务**：由 `tools/deploy_oxr_wsl.sh` 部署在 WSL2 的 Docker 里（`wsl -d Ubuntu-24.04 -- bash -l /mnt/c/.../tools/deploy_oxr_wsl.sh`）（需要 NVIDIA 显卡，权重约 3.2 GB，占 8–10 GB 显存），默认地址 `http://127.0.0.1:8000/v1`。重启电脑或 WSL 后可用以下脚本一键拉起 / 停止（模型加载约 1–2 分钟）：
  * 双击 `tools\start-office.cmd`：后台拉起 OXR 并立即启动 Office 版 `CameraVFX.exe`（加载完成后画面自动提示“OCR 服务已连上”）。
  * 双击 `tools\start-oxr.cmd` / `tools\stop-oxr.cmd`：单独拉起 OXR（等待至就绪）或停止容器释放显存。
  * 命令行：`powershell -ExecutionPolicy Bypass -File tools\oxr.ps1 [start|stop|restart|status|logs] [-NoWait]`。
  * 程序每 10 秒探测一次，状态显示在表盘的"OCR"一行；连不上和重新连上时画面上各提示一次。
* **耗时**：1080p 的整屏密集文字一张 1.3–2.4 秒，文字少的画面 0.1–0.4 秒（RTX 5090），之后才开始等 Claude。整屏文字 3 张一起约 3.0 秒（逐张要 7.1 秒），6 张一起约 3.6 秒（逐张 14.1 秒）。

| 键 | 取值（默认） | 说明 |
|---|---|---|
| `ocr` | 开关（开） | 关掉后和其他版本一样，把截图本身发给 Claude |
| `ocr-url` | 地址（`http://127.0.0.1:8000/v1`） | OXR 服务地址，只支持 http，可以指向局域网里的另一台机器 |
| `ocr-timeout` | 秒数（`30`） | 一张截图最多等多久 |

画面控件和 Claude 这两部分都是编译期可选的，见"快速开始"里的两个裁剪版本。

## 测量与测试

* 坏帧检测：内容帧率稳定（如 60 Hz 信号里的 30 fps）时，每个内容帧应该原样出现两次。如果采集卡送来的原始数据里，本该重复的那一帧却有成片的行变了，节奏前后又没乱，就记一条 `capture: suspect frame` 警告，状态行计入 `suspect`，并把这对帧存成 PNG 到 `logs\suspect-frames\`（每次运行最多 8 对，文件夹只保留最新 64 张）。比对的是 CPU 收到的原始字节，在任何 GPU 处理之前，所以报出来就说明数据从采集卡过来时已经坏了；内容是 60 fps 时没有可比的重复帧，查不出来。
* `--csv 文件`：逐帧时间记录；`--report-detail`：每次状态都打印分段 p50 / p99 表。指标定义见 [DESIGN.md](docs/DESIGN.md)。
* `tools/bench.sh [秒数]`（Git Bash）：依次跑直通、补帧、全链路等配置，结果写到 `out/bench/`。exe 位置可用 `CAMERAVFX_EXE` 指定。
* HDMI 回环：`--timecode` 在画面顶部画时间码条，把显卡输出接回采集卡，加 `--decode-timecode` 即得到上屏到采集的延迟。`--marker` 画一个闪烁方块，供光电二极管或慢动作拍摄校准。
* `ctest --preset release`：`pacing_test`（出帧节奏仿真）、`startup_test`（真实开机过程回归）、`repeat_test`（重复帧检测）、`glitch_test`（坏帧检测）、`log_test`（异步日志）、`markdown_test`（Markdown 解析）、`overlay_test`（画面控件的手柄 / 指针 / 按键流程）、`agent_test`（JSON 解析、预设文件、发给 Claude 的消息、用替身进程走一遍会话）、`ocr_test`（只在带 OCR 的版本里：去掉图片占位行、服务连不上时的报错）、`ocr_client_test`（同上：OXR 客户端对一个进程内的替身服务，包括批量）。这两个都不需要服务在运行。
* `ocr_cli 图片...`（带 OCR 的版本）：不开主程序，直接把一张或几张图片交给 OXR 并打印 Markdown；几张时作为一批发出并报告总耗时，`--parallel 1` 改成逐张，`--ping` 只检查服务在不在。
* `overlay_demo 输出.png 步骤...`：不开窗口，按步骤操作画面控件（`click:600,50`、`key:c`、`pad:hide`、`held:2`、`answer:标题=Markdown`…）后把叠加层渲染成一张 PNG，用来检查界面。
* `CameraVFX.exe --selftest`：补帧画质对真值的 PSNR、超分 / TrueHDR 耗时、HDR 通道顺序、时间码编解码，不需要采集卡。
* `audio_test`：对真实音频设备测试；`tui_demo`：表盘演示。

## 已知限制

* 固定刷新且显示器频率与信号不成整数比（如 165 Hz 对 60 Hz）时，补帧要多等近一整个源周期。有 VRR 就用 VRR，`mode = auto` 会自动选。
* 24p 电影按信号时间插值，3:2 的节奏不均会减轻，但不会消失。
* Windows HDR 关着时，`--hdr` 只能看到色调映射后的 SDR 预览。
* 约 9.8 ms 的采集交付延迟几乎全是 USB 传输，换采集 API 省不掉；采 720p 再超分可少约 5 ms 交付延迟，但画质没有比较过。
* HDMI 回环测量只在软件里验证过编解码，没有接线实测。

## 许可

* `third_party/nvvfx`（VFX SDK 1.3.0 的头文件和 proxy）、`third_party/ftxui`（FTXUI 6.1.9）、`third_party/httplib`（cpp-httplib 0.69.0）和 `third_party/nlohmann`（JSON for Modern C++）都是 MIT 许可；后两个只有带 OCR 的版本用到。
* VFX 运行时 DLL 不在仓库里。它们受 NVIDIA Software License Agreement 和 AI 产品附加条款约束，PDF 随运行时放在 `nvvfx_runtime\licenses\`。再分发条款没有审查过：安装出来的文件夹可以自己换机器用，对外分发前要先确认条款。
