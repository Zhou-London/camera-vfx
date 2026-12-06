# CameraVFX 设计概要

实测数字见 [RESULTS.md](RESULTS.md)。

## 1. 管线

```
UVC 采集卡 ─USB─> Media Foundation SourceReader（异步、低延迟、只取原生无压缩格式）
                    │ 采集回调：memcpy 进 D3D11 动态纹理（唯一一次 CPU→GPU 拷贝），同时检测重复帧
                    ▼
        ┌──────────────── 渲染线程 ────────────────┐
        │ 颜色转换（像素着色器）→ RGBA，源分辨率     │
        │ Pacer：显示时刻 → (帧 nA, 帧 nB, t)        │
        │ Maxine VideoFrameGeneration（显式 t）      │  CUDA
        │ Maxine TrueHDR（默认在源分辨率，10-bit）   │  CUDA
        │ Maxine VideoSuperRes（1080p → 4K）         │  CUDA
        │ Blit：等比缩放、SDR↔PQ、时间码条           │
        │ Present：flip-discard，最大帧延迟 1，      │
        │          VRR 下 tearing + 按排程时刻提交    │
        └───────────────────────────────────────────┘
```

* D3D 与 CUDA 只在两处交接：每个内容帧进入时一次（源分辨率），每个输出帧出来时一次。三个特效在同一条 CUDA 流上串行，中间不回 D3D。
* 线程：
  * MF 回调：上传、重复帧检测、时间码解码。
  * 渲染线程（MMCSS "Games"）：节奏、推理、合成、呈现，处理按键和设置。
  * vblank 线程：阻塞在 `WaitForVBlank` 上，给固定刷新模式提供显示时钟。
  * 音频线程（MMCSS "Pro Audio"）：WASAPI 采集和播放。
  * 表盘线程和日志写线程，均为低优先级；渲染线程只向它们的无锁队列写入，从不等待。
* 切换模型档位或采集格式时，加载在工作线程上进行；渲染线程继续取采集帧喂给源时钟，并画暂停画面。

### 模块划分

```
src/core/   采集核心链路：采集 → 节奏 → 呈现，外加声音（cameravfx_core；util 单独成库 cameravfx_util）
            pipeline/pipeline.h     Pipeline：Step() 一次走完 等待 → 取帧 → 节奏 → [FrameStage] → Blit → Present
            pipeline/frame_stage.h  FrameStage：节奏与 Blit 之间唯一的处理插槽
src/vfx/    VFX 功能：Maxine 补帧 / 超分 / TrueHDR（cameravfx_vfx），VfxStage 实现 FrameStage
src/model/  数据模型（cameravfx_model，只有头文件）：状态、设置项与设置命令、逐帧延迟样本，以及渲染线程和界面线程之间的 Telemetry 通道
src/ui/     TUI：终端表盘（cameravfx_ui），只认 model；面板按版面组合（latency / status）
src/gui/    画面上的控件（cameravfx_gui）：工具条、截图选区菜单、Claude 回答面板（Markdown）、手柄输入，产出叠加层图像
src/agent/  Claude Code 子进程（cameravfx_agent）：stream-json 收发、预设 Prompt、消息模板
src/ocr/    截图 → Markdown（cameravfx_ocr）：OXR 服务的 HTTP 客户端（单张与批量），保存 .md，探测服务是否在线
src/app/    组装：选项、设置菜单、状态与报告（cameravfx_app），把以上各模块接起来
```

依赖只有一个方向：`util ← core ← vfx`，`util ← model ← ui`，`util ← gui`，`util ← agent`，`util ← ocr`，`app` 在最上面。

* core 不认识 NVIDIA SDK 和 FTXUI，include 路径里只有 `src/core`。不给 FrameStage 时就是纯采集 → 显示：`tests/pipeline_demo.cpp` 只链接 core。
* Pipeline 向外通知走 `PipelineListener`（暂停 / 恢复、加载画面的每一帧、每个上屏帧、倍数被 GPU 压低、被 DWM 合成），状态通过只读访问器取。它不产生界面文字。
* VfxStage 管模型加载与档位、补帧 / 超分开关、输出尺寸。换档由 app 发起，用 Pipeline 的暂停原语（`BeginPause` / `WhileLoading` / `EndPause`）盖住加载过程。
* ui 只依赖 model：Dashboard 读 `AppStatus` / `SettingItem` / `FrameSample`，写按键和 `SettingCmd`。`tests/tui_demo.cpp` 只链接 ui。表盘是底层工具，只用键盘。
* 表盘的面板（标题栏、延迟、GPU 构成、历史、设置 / 状态、日志、设置弹窗）按版面取用：`latency` 是测量仪表；`status` 只有状态、设置和日志，不需要逐帧样本，此时 app 不往 Telemetry 里推 `FrameSample`。`CAMERAVFX_TUI=OFF` 时 ui 模块和 FTXUI 都不参与构建，model 仍在，状态照常发布，按键脚本照常可用。
* gui 和 agent 也只依赖 util，互相不认识，也不认识 Pipeline。core 为它们各留了一个通用出口：窗口的鼠标 / 按键事件，和一张按脏矩形更新、在 Blit 里合成的叠加层纹理（外加一个选区高亮矩形）；截图走 `Freeze` / `SaveFrozen`。
* app 是唯一同时认识所有模块的地方：把 `Options` 拆成 `PipelineOptions` 和 `VfxOptions`，填 `AppStatus`，生成并执行设置菜单，把窗口输入转给 gui、把截图交给 agent、把回答送回 gui。

### 画面上的控件与截图

* 默认场景是电视：控件尺寸按 1080p 高度为基准整体缩放，所有功能都有可点的按钮，指针（鼠标、触屏合成的鼠标消息）和手柄是主要输入，键盘只是快捷键。手柄走 XInput，在自己的线程上读，方向键 / 左摇杆在可操作项之间按方向移动焦点，A 触发，B 返回；截图时两根摇杆移动和缩放选区。指针和手柄走同一个"触发某一项"的入口。
* 整个控件层可以隐藏：隐藏后只在有输入时显示一个恢复按钮，面板状态和已有回答保留。截图和开面板的快捷键会先恢复显示。
* 控件在自己的线程上用 Direct2D 软件渲染到一张与窗口等大的预乘 BGRA 位图，只把变化的矩形交出来；渲染线程每帧最多做一次 `UpdateSubresource`，然后在 Blit 着色器里和画面混合（HDR 输出时在线性光下混合）。拖动选区时的变暗和边框由着色器按一个矩形参数画，不需要上传。
* 回答按 Markdown 的常用子集解析成块（标题、段落、列表项、引用、代码块、分隔线、表格行）和行内样式区间，每块一个 DirectWrite 文本布局，纵向排开后按滚动位置裁剪绘制；内容或宽度不变时布局复用。
* 截图时画面冻结在最新的源内容帧上（VFX 之前、源分辨率、SDR），所以存下来的就是选区里的原始采集内容，不含控件。采集、节奏和声音在冻结期间照常运行。面板里的预设按钮不进入选区：冻结、取全画面、解冻在同一帧内完成。
* 选区从窗口坐标换算到图像坐标，裁剪后在后台线程回读并写成 PNG：`screenshots\<年-月-日>\<时分秒-毫秒>.png`。
* 编译期开关：`CAMERAVFX_OVERLAY=OFF` 时 gui 模块不参与构建，core 里的叠加层纹理、选区高亮、鼠标事件队列、`Freeze` / `SaveFrozen` 和着色器里的混合分支都不编译；`CAMERAVFX_AGENT=OFF` 只去掉 agent 模块和 app 里对应的接线；`CAMERAVFX_VFX=OFF` 时 vfx 模块只剩档位名称表，`VfxStage` 换成一个什么都不做的替身，Pipeline 不带处理插槽运行。预设 `game`（无叠加层）和 `office`（无 VFX）就是这三个开关的两种组合。`CAMERAVFX_OCR` 默认关，只有 `office` 打开：关着时 ocr 模块不参与构建。

### Claude Code 子进程

* 命令行由 `agent-command` 给出，默认 `claude -p --input-format stream-json --output-format stream-json --verbose --permission-mode auto`，工作目录是截图根目录。第一次发送预设时才启动，之后一直复用同一会话，直到"新对话"或退出；放进 Job 对象，随本程序一起结束。
* 写入 stdin 的每一行是一条用户消息：`{"type":"user","message":{"role":"user","content":[文本块]},"parent_tool_use_id":null}`，只有一个文本块。截图的内容不进消息，图片不内嵌，识别出的文字也不粘贴：消息告诉 Claude 去读哪些文件，它用自己的 Read 工具去读（工作目录就是截图根目录）。
* 代码里没有任何发给 Claude 的话。消息的每一个字都来自 `prompts\`：预设文件，加上包着预设的消息模板（`_消息模板-图片.md` 交给它截图文件，`_消息模板-文本.md` 交给它识别结果文件）。模板里的 `{prompt}` 换成预设，`{files}` 换成文件的完整路径（每行一个，按截图顺序）；先填预设再填文件，所以预设里也能用 `{files}`。这些文件启动时读入，改完重启生效，不用重新编译。
* 没有内置的退路：没有预设文件就没有可问的按钮，没有模板文件则提问直接失败并说明缺的是模板。仓库里模板的默认措辞只有"先读取下面的文件 / 图片，再按后面的要求回答"，不说内容从哪来，也不提几张之间有没有重叠，这些由用户自己决定写不写。
* 构建时 `prompts\` 里的文件逐个拷到 exe 旁边，已有同名文件的不覆盖：那一份是用户自己改的。
* stdout 每行一个 JSON：`system/init`（会话与模型）、`assistant`（`text` 块进面板，`tool_use` / `thinking` 只更新状态行）、`result`（一轮结束，带耗时与费用；`subtype` 不是 `success` 时显示错误）。上一轮的 `result` 到达后才发下一条。
* 思考的内容 Claude Code 不给（`thinking` 块的文字是空的，而且整块要等想完才到），但思考期间它会陆续写出 `system/thinking_tokens`，带着估计的思考 token 数。会话把每一行的增量（`estimated_tokens_delta`）作为 `Thinking` 事件交出去；app 累加后和提问以来的秒数一起写进状态行：`思考中… · 12 s · 约 273 tokens`。`thinking` 块到达说明想完了（`Thought` 事件），状态行改成"思考完毕，输出中…"：接下来的回答或工具调用是整块到的，生成期间没有别的消息。实测这个块有时在想完的那一刻就到（离回答还有几秒），有时和回答同时到；后一种情况下最后一次估计之后的几秒里状态行仍是"思考中…"，只有秒数在走。状态行只在 Claude 换了一件事做、或者秒数变了的时候改写，所以每秒最多重排一次面板，其余的行类型一律忽略。

### 暂存截图：几屏内容一起提问

* 一屏放不下的内容要截几次，中间还得去翻页，而截图期间画面是冻结的。所以不是在一次冻结里连选几块，而是每张各自"冻结、选区、解冻"：选区菜单里的"暂存，继续截"只把这一张留下，画面随即恢复；截到最后一张时选预设，暂存的几张连同这一张按截图顺序一起提问。
* 有暂存时，面板里的预设按钮不再截取全画面，而是直接拿暂存的几张提问；工具条多出"清空 N 张"。gui 只发动作（`Capture` 带 `kHold`、`QuickAsk`、`ClearHeld`）并显示 app 告诉它的张数（`SetHeld`），暂存列表本身在 app 里。最多暂存 9 张；"新对话"清空暂存。
* 截图在后台线程上写盘，完成的先后不保证。app 把每个动作按发生顺序排进 `shotSteps_`（一张截图、"用暂存的提问"、"清空暂存"），只有排在前面的都完成了才执行下一个，所以暂存的顺序和提问取走哪几张不受写盘快慢影响。
* agent 的一次请求带一组截图：不带 OCR 时交给 Claude 的就是这组截图文件；带 OCR 时整组先交给 `prepare`，换成对应的 `.md` 文件。

### OCR：让 Claude 读文字而不是看图

* 只在 `office` 版里。模型（OXR-1.0）不在本进程里：它跑在 WSL2 的 Docker 容器中（`tools/deploy_oxr_wsl.sh` 部署），对外是一个 HTTP 接口。它的 C++ 客户端原先是独立的库 camss-ocr，现在是 ocr 模块的一部分，和项目一起编译：`ocr.h` / `client.cpp` / `response_parser.cpp`（命名空间 `camss::ocr`，自带的 `third_party/httplib` 和 `third_party/nlohmann` 只对这个模块可见）。`ocr_service` 在它上面包一层：整理 Markdown、存文件、探测服务。
* 批量：服务的接口一次请求只收一个文件，模型自己会把同时到达的请求合成一批来算。所以 `Client::recognize_files` 的"批量"是同时发出最多 N 个请求（每个请求一个线程，各用各的连接），结果按输入顺序返回，一张失败不影响其余。实测（RTX 5090，1080p 整屏文字）3 张逐张约 7.1 秒、一起约 3.0 秒；6 张是 14.1 秒对 3.6 秒。`OcrService::ReadAll` 一批最多同时 9 个，和暂存上限一致。
* agent 不认识 ocr。`AgentOptions::prepare` 是一个"一组截图 → 一组要读的文件"的回调，由 app 接到 `OcrService::ReadAll` 上，返回每张截图的 `.md` 路径。给了这个回调，会话线程在发出请求之前先调用它，消息里列出的就是这些 `.md`；没给就列截图本身。用哪个消息模板由 app 按有没有 OCR 来选。
* 几张截图之间重叠的行不处理：OXR 自己不做跨页合并（多页 PDF 也只是逐页拼接），程序不合并也不标注，Claude 读到的是各自独立的几个文件。
* 识别在会话的工作线程上阻塞进行，渲染线程不受影响。事件多了三种：`Reading`（面板显示"识别文字…"或"识别 N 张截图里的文字…"）、`Skipped`（某一张没读出来，画面上提示一次）和 `Asked`（请求已写给 Claude，"等待 Claude…"）。一组里读不出来的那几张被跳过，不进文件列表；全都读不出来（没有文字、服务连不上、超时、`.md` 存不下来）时这一轮以 `Failed` 结束，不退回让它读图片；Claude 进程照常保留。"新对话"或退出发生在识别途中时，结果被丢弃。
* OXR 会把页面里的图片裁出来，并在 Markdown 里留一行 `![](outputs/...)`，这个链接在本机不存在。`WithoutPictures` 去掉这种整行只有图片链接的行（围栏代码块里的不动），合并多余空行；去掉之后是空的就算"没有文字"。表格要求服务直接输出 Markdown 而不是 HTML。
* 结果写在截图旁边、同名 `.md`，每张截图一个。Claude 读的就是这个文件，所以写不下来等于这张没读出来。
* 服务状态：一个探测线程每 10 秒 GET 一次解析接口（任何 HTTP 应答都算在线，不触发推理），识别进行中不探测，因为那时一次真实请求的结果更可信。状态进 `AppStatus::ocr`，变化时画面上提示一次。
* 退出时要等探测和进行中的识别返回：探测最多 2 秒（连接超时），识别最多 `ocr-timeout` 秒，客户端的请求不能中途取消。
## 2. 出帧节奏

### 2.1 两个时钟

| 时钟 | 观测 | 模型 |
|---|---|---|
| 源（采集卡） | 帧 n 上传完成、GPU 可用的 QPC 时刻 | `S(n) = a + n·P` |
| 显示 | vblank 时刻 | `V(m) = b + m·T` |

两者都是滑动窗口（源 240 帧，显示 600 次 vblank）上的最小二乘直线，剔除残差超过约 4 倍中位残差的点后再拟合一次。这样去掉 USB 和驱动的抖动，同时跟踪 ppm 级漂移。帧序号由 MF 采样时间按实测周期算出，丢帧在序号上留下空洞，不会拉歪时间轴。

### 2.2 显示时刻 → (i, t)

每个输出帧有一个显示时刻 V：固定刷新下是预测的 vblank，VRR 下是自己排定的提交时刻。

```
x = S⁻¹(V − D)        i = ⌊x⌋,  t = x − i
```

* 插值对是 x 两侧相邻的两张**内容帧** (nA, nB)，t 按它们的实际间隔归一化。重复帧只喂时钟，不进插值对。
* t ≤ ε 显示 nA，t ≥ 1 − ε 显示 nB（`snap`，默认 0.06），省掉一次推理。
* x 只增不减，内容时间不会倒退。
* 两个时钟的漂移只表现为 t 的相位缓慢滑动，不需要丢帧或重复帧。

### 2.3 延迟 D 的伺服

每个输出帧测一次 slack = 渲染开始时刻 − 所需最新帧的就绪时刻。控制器让 2 s 窗口内的最小 slack 停在余量 `margin`（1 ms）附近。一条比例规律，两个方向各有时间常数和速度上限（e = min_slack − margin）：

```
e < 0（slack 不够）：dD/dt = −e / 0.03 s，最多 8 ms/s
e > 0（有多余）：    dD/dt = −e / 0.5 s，e ≤ 4 ms 时最多 2 ms/s，e > 4 ms 时最多 8 ms/s
```

* 增大立即执行，0.25 ms 的欠缺就用满 8 ms/s，slack 缓慢被侵蚀（相位漂移、到达延迟爬升）时不会先迟到。
* 减小要求窗口已满 3/4、最近 5 s 没有迟到；固定刷新下还要先用新的 D 把整个窗口重新评估一遍，确认 slack 仍不小于余量。平时的多余（迟到罚的余量、抖动尖峰离开窗口）不超过 4 ms，按 ≤ 2 ms/s 还回，即 ≤ 0.2% 的播放速度变化；只有确认过的大段多余（开机、切换之后）才用 8 ms/s（≤ 0.8%）。
* 固定刷新且 Pc > 1 时，评估窗口用 D − margin（稀疏相位上时钟拟合噪声的保护）；Pc = 1 不加，延迟不变。
* VRR 下 V 随 D 平移，slack 与 D 一比一变化，窗口里存的是"超出 D 的部分"。固定刷新下 V 由 vblank 决定，slack 随 D 分段变化，所以按候选 D 重新评估。
* 迟到（所需帧在渲染开始时还没到）：D 立即加上欠缺量（最多半个内容周期）和余量，每个所需帧只罚一次，然后 5 s 内不减小。
* 源停顿或画面静止（下一张内容帧过了预期还没来）不算迟到：保持最后一张内容帧，不动 D。
* 切换采集模式后重新配置时，若信号频率不变，已识别的 Pc 保留，检测器也从它开始，不会先按 Pc = 1 播一秒再跳。
* 模式、内容周期 Pc、倍数 k 或补帧开关改变时，D 直接平移两个稳态值之差，不靠伺服慢慢追：

```
稳态额外延迟 = (k − 1)/k · Pc·P   VRR
             = Pc·P               固定刷新（相位任意）
             = 0                  不补帧
D ≈ 稳态额外延迟 + 渲染提前量 + 就绪抖动 + 余量
```

### 2.4 出帧方式

| 模式 | 行为 |
|---|---|
| `vrr` | 输出落在步长 Pc/k 的网格上：`V = S(x) + D`，x ∈ {锚点 + j·Pc/k}，锚点是内容节奏开始的那张内容帧，所以 t 只取 0, 1/k, 2/k…。下一个格点按时间取：至少比上一帧的显示时刻晚半步。D 变大时位置先停在上一帧（画面保持），翻页间隔仍是半步到一步半，不会出现一个长间隔；赶不上就跳到下一个格点（计入 skip）。在 V − lead 开始渲染，提交 GPU 工作后睡到 V 前 0.3 ms 才调用 `Present(0, ALLOW_TEARING)`，翻页间隔因此很准。 |
| `fixed` | 每个 vblank 一帧。默认晚锁存：睡到 V − lead 才开始渲染，`Present(1)`。显示频率与内容不成整数比时各种相位都会出现，额外延迟接近一整个内容周期。 |
| `passthrough` | 不插帧，每个信号帧到达就转换并呈现；`passthrough-sync 0` 立即提交，是延迟基线。 |
| `auto` | 先以 passthrough、sync 1 探测 2.5 s。DXGI 帧统计里每次 present 刷新次数 < 1.2 判为 VRR（且支持 tearing）→ `vrr`，否则 `fixed`。 |

渲染提前量 lead：单帧开销取 CPU 提交时间与 VFX GPU 时间 + 0.3 ms 的较大者，下限是最近 300 帧开销的 p99 + 0.75 ms。VRR 下到提交时刻 GPU 还没完成就加 0.25 ms，固定刷新错过 vblank 就加 0.5 ms；3 s 没有调整就减 0.1 ms，直到下限。上限是输出周期 − 0.5 ms，和倍数的保持规则用同一个余量：倍数能保留的帧，lead 一定盖得住它的开销。

### 2.5 按内容帧率自适应

60 Hz 信号里的内容常常更慢：30 帧游戏每帧发两遍，24p 是 3:2。只按信号帧插值的话，一半插值发生在两张相同的图之间。

* **重复帧检测**（`detect-repeats`，采集线程，上传时顺带）：隔行比较当前帧与上一张内容帧，数出变化超过阈值（YUV 6 级，RGB 8 级，RGB 转换带抖动噪声）的样本。全局变化比例 ≤ 2e-5、且每个 32×16 小块变化 ≤ 16 个样本才算重复；小块判据让光标、HUD 这类小物体不会被全局比例淹没。参考是上一张内容帧，缓慢渐变会累积超过阈值。
* **内容周期 Pc**（以信号帧计，60 帧 = 1，30 帧 = 2，24p = 2.5）：40 帧窗口内相邻内容帧间隔的均值，在 10% 以内吸附到允许值（默认对应 60/48/45/40/30/24/20/15 帧；`content-rates` 可以限定）。估计值连续 30 帧停在同一个允许值上才切换，60↔30 过渡期扫过的中间值不会生效。
* **倍数 k**（只在 VRR 下）：内容帧率达到 `fg-threshold` 时 k = 1，否则 k = `fg-multiplier`；再受两个上限约束：k × 内容帧率不超过显示器刷新率；生成一帧的 GPU 开销要放得进一个输出周期（升档要求开销 + 1.5 ms、lead + 1 ms 都放得下，保持只要求较大者 + 0.5 ms，避免来回跳）。被压低时状态行、表盘和弹窗写明原因。
* 源时钟始终用每个信号帧拟合（含重复帧），内容帧率变化时不用重置。
* 长时间重复后画面再动起来，插值从 nB − Pc 开始，因为这段重复帧就是 nA 的画面。
* passthrough 和 auto 探测按信号帧呈现，保证呈现频率在 VRR 范围内，避免低帧率触发显示器倍帧（LFC）导致误判。

## 3. 延迟指标

全部是 QPC 时间。`--csv` 逐帧记录；每 `report` 秒输出状态，`warmup` 秒后统计清零一次。

| 指标 | 定义 |
|---|---|
| `cap.sample_to_arrival_ms` | 驱动打的采样时间 → 采集回调。主要是 USB 传输 |
| `cap.upload_ms` | 回调开始 → 拷进 GPU 纹理完成 |
| `cap.interval_ms` | 相邻帧到达间隔 |
| `vfx.fg / hdr / sr / out / gpu_total` | CUDA event 计时的各段 GPU 时间 |
| `gpu.*` | D3D11 timestamp query 计时的 D3D 段 |
| `lat.arrival_to_shown_ms` | 用到的最新源帧到达 → 上屏。VRR 与立即模式下上屏取翻页（present 调用）时刻，固定刷新取 `GetFrameStatistics` 按 PresentCount 匹配到的实际 vblank；状态行写作 `arrival->flip` 或 `arrival->scanout` |
| `lat.content_to_shown_ms` | 画面内容的采样时刻（生成帧按 t 在两帧采样时间间插值）→ 上屏，即运动延迟；单峰分布，表盘的大数字就是它 |
| `loop.scanout_to_arrival_ms` | HDMI 回环：时间码里的预定显示时刻 → 采集到达 |
| `pace.delay_ms` / `pace.t` | 伺服的 D 和实际使用的 t |

* VRR 下 `SyncQPCTime` 是被拉长的 vblank 的起点，不是该帧开始扫描的时刻，所以 VRR 下用翻页时刻。
* ×2 补帧时"到达 → 翻页"是双峰的（t = 0.5 与 t = 0 的帧离新帧到达的时间不同），比较不同设置用"内容 → 翻页"。
* 采集卡内部和显示器本身的延迟要靠外部回路：`--timecode` + `--decode-timecode` 的 HDMI 回环，或 `--marker` 方块加光电二极管 / 慢动作拍摄。

## 4. 声音

WASAPI 共享模式，事件驱动。采集端默认取与视频采集卡同一物理设备（`ContainerId`）的音频端点，输出为系统默认设备。两端时钟的漂移用 PI 伺服微调播放采样率（`IAudioClockAdjustment`），缓冲稳定在目标值。音频比视频早时，按视频的"内容 → 翻页" p50 渐进补延迟（≤ 4 ms/s）；本来就晚则不处理。每次欠载缓冲目标加 3 ms（上限 30 ms），30 s 无欠载还回 1 ms。
