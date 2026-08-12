# 商用级 Gaussian / 3D Tiles Godot 插件完整实施方案

- 日期：2026-07-19
- 状态：复审修订版；架构有条件通过（Architecture approved with blocking revisions）
- 目标仓库：`godot-gaussian-splatting`
- 参考实现目录：工作区同级 `gaussian-reference/`
- 当前阶段：OpenSpec change 集合已按依赖拆分创建；只允许先实施 lazy-load、GPU safety 和阻断性 spike，阻断门槛通过前不得冻结跨模块 ABI 或开始完整多瓦片实现
- 前置材料：
  - [当前加载问题核查](../reviews/2026-07-19-gaussian-loading-analysis.md)
  - [开源方案与 digitalearth-dev 调研](../research/2026-07-19-open-source-gaussian-loading-survey.md)
  - [本实施方案复审记录](../reviews/2026-07-19-commercial-gaussian-plan-review.md)

## 1. 执行结论

目标仍然是建设一个不依赖 Godot 二开引擎、可作为普通 Godot 4 插件交付的商用空间流式运行时。以下方向通过复审：

1. 保留当前 `gdgs` 中已验证的 Gaussian 数学、RenderingDevice/Compositor、编辑器节点和单文件能力，按组件渐进迁移，不先做整套 C++ 重写。
2. 有条件采用锁定版本的 Cesium Native，负责 3D Tiles 选择、SSE、视锥、refinement、请求调度和地理空间数据模型；是否成为正式依赖须通过内容桥、线程、包体和目标平台门槛。
3. 参考 `digitalearth-dev` 的“Cesium 选瓦片 + Gaussian 内容准备 + 按瓦片释放 GPU 资源”行为，但独立重实现，不复制其源码、私有扩展或固定超大 GPU 工作区。
4. 参考 `3D-Tiles-For-Godot` 的 GDExtension、Cesium/Godot 生命周期和普通 mesh 集成，但不把参考项目现状等同于商用品完成度。
5. 长期采用锁定快照的 `KHR_gaussian_splatting` Release Candidate 与相应 SPZ 扩展档案；在规范正式稳定前不得笼统宣称支持“所有标准 KHR/SPZ”。
6. 为现有 `gauss-test/ldg_plys/tileSet.json` 建立明确的 Legacy LDG 兼容层。该文件不是可直接交给标准 Cesium 路径的合规 3D Tiles 清单。
7. 所有 Gaussian 加载默认按需。项目扫描、打开编辑器、选中资源、进入场景或改变可见性都不得隐式深度解码；编辑器预览必须由用户显式触发。
8. 源码采用一个共享 Core 和两个功能模块；产品交付为三个互斥 Edition，而不是让两个带 Core 的插件在用户项目中叠加安装。

复审后的总判断不是“推翻原方案”，而是把它从方向性架构草案改为带停止条件的实施路线。当前必须先解决以下阻断项：

| ID | 阻断项 | 不解决的后果 | 解除条件 |
| --- | --- | --- | --- |
| B0 | 现有 lazy-load OpenSpec 与旧计划的 API、策略、缓存和数据布局冲突 | 第一项 change 实施即出现两套公开契约 | 以现有 spec 为阶段一权威，统一 `request_load()`、仅显式请求、最后 lease 释放和 240B 过渡布局 |
| B1 | LDG 清单方言、ENU 中心和 `refine: NONE` 未规范化 | Cesium 可能选到 tile，但模型地理位置或 refinement 错误 | Legacy normalizer 在 strict/compat 两种模式下通过样例、坐标和树语义测试 |
| B2 | Cesium Native 的 tile content 只能进入 `CesiumGltf::Model`，不能直接返回 `GaussianBatch` | 旧 `ContentRouter -> GaussianBatch` 设计无法接入上游生命周期 | 完成 upstream-only 内容桥 spike，或形成维护 Cesium fork 的正式成本决策 |
| B3 | 当前屏幕 tile 排序缓冲无可靠容量保护，16-bit bin key 不能覆盖 8K | 极端 splat 可能写越界，多瓦片后风险放大 | 完成容量 admission/overflow、key-width、Vulkan validation 和极端 covariance 测试 |
| B4 | GPU 上传完成、`REPLACE` render-ready、in-flight page 回收尚无闭环 | 父 tile 过早撤下造成空洞，或 page 复用导致 GPU use-after-free | render-thread readiness bridge、真实 GPU completion fence/已验证等价保证和 transition reserve 原型通过 |
| B5 | v1 内容协议、Godot ABI、ARM64、供应链和测试资产未冻结 | “可商用”无法被测试或重复构建 | 对应 decision gates 全部签署并进入机器可读矩阵 |

### 1.1 插件拆分与发行模型

源码边界保持：

```text
spatial_streaming_core
├── gaussian_feature
└── mesh_3d_tiles_feature
```

- 开发形态：单仓多模块，统一版本、CI、依赖锁和测试资产。
- 逻辑能力：Gaussian 与普通 mesh 3D Tiles 分别拥有 decoder、renderer、编辑器入口和能力声明。
- 共享能力：Cesium Native、任务池、网络、本地资源访问、地理参考、credits、telemetry 和预算协调只存在一套。
- 产品形态：
  - Gaussian Edition = Core + Gaussian。
  - 3D Tiles Edition = Core + Mesh 3D Tiles。
  - Complete Edition = Core + Gaussian + Mesh 3D Tiles。
- 三个 Edition 在 v1 中互斥安装；Complete 替代单功能包，不能靠同时安装 Gaussian Edition 与 3D Tiles Edition 组合出来。
- 每个 Edition 只有一个顶层 addon、一个 `plugin.cfg`、一个 `.gdextension`、一个原生入口和一份 Core/Cesium。
- “两个插件”描述的是源码和产品能力边界，不代表两个带 Core 的二进制可以在同一 Godot 项目中任意叠加。
- 若未来确实需要分别安装后动态组合，应作为 v2 单独设计共享 Core 动态库和稳定 C ABI。

## 2. 参考项目的职责边界

| 项目 | 可采用的价值 | 明确不直接采用 |
| --- | --- | --- |
| `digitalearth-dev` | 验证 Cesium 选瓦片、PLY Gaussian 内容准备、按 tile GPU 生命周期以及 Gaussian/mesh 同入口可行 | 引擎 fork、无权利链源码、非标准 `"ply"` glTF 标记、固定约 1.3 GiB 工作区、激进缓存默认值 |
| `cesium-native` | 3D Tiles selection、SSE、refinement、异步、地理坐标、glTF/KHR Gaussian 数据模型 | 不把它当渲染器；不修改其闭合 content variant，除非 upstream-only spike 明确失败并获批维护 fork |
| `3D-Tiles-For-Godot` | Godot 4 GDExtension 构建、Cesium 生命周期、地理参考和 mesh 资源准备 | 不照搬 SSL/缓存缺口，不假定其已经支持 Gaussian 或全部 3D Tiles 内容 |
| `cesium-unreal` | Cesium 生命周期、资源释放、credits、官方 Gaussian 接入参考 | Unreal 专用对象模型和渲染实现 |
| `spz` | 格式、编解码和互操作测试参考 | 不再独立链接第二套与 Cesium 传递依赖不同版本的 SPZ |
| `splat-transform` | 无压缩 KHR GLB 基准、SOG/LOD、离线校验 | Node 工具不嵌入运行时 |
| `3DGS-PLY-3DTiles-Converter` | 切瓦片、LOD 算法和实验 fixture | 当前输出不能未经 schema 与互操作验证直接作为生产标准工具 |
| `supersplat-viewer` | 渐进加载、预算、事件和诊断体验 | 不直接移植 WebGL/WebGPU 实现 |

本地复审基线为：`3D-Tiles-For-Godot@2993df6e5d41`、`cesium-native@004a56acdd0b`、`cesium-unreal@f71495e9b68b`、`spz@21715c3b7a60`、`splat-transform@6f6adcbcad8f`、`supersplat-viewer@e9bdbb28f24c`、`3DGS-PLY-3DTiles-Converter@7a6fb5cea3fe`。`digitalearth-dev` 当前副本没有 Git 元数据，根目录也未确认项目级许可证，只能作为不可复制的行为参考。

所有参考仓库继续保留在工作区同级 `gaussian-reference/`，不进入产品仓库、构建图或发布包。

## 3. 产品范围与 conformance profile

### 3.1 商用 v1 必须包含

- 编辑器和运行时默认不主动深度加载 Gaussian 文件。
- 单文件节点提供显式请求、进度、逻辑取消、卸载、稳定错误和共享结果。
- 本地 LDG 方言清单经兼容层规范化后，按相机只加载被选中的 PLY tile。
- Cesium Native 是 tile selection/refinement 的唯一权威；功能层只报告内容是否 render-ready，不再实现第二套 refinement 状态机。
- 普通 mesh 与 Gaussian tile 共享同一个 spatial process service、地理参考和 tileset 入口。
- 同一 view 内，standalone Gaussian 与所有 tileset Gaussian page 进入统一的屏幕 tile/depth overlap 流。
- CPU、GPU、上传、请求和并发有硬预算；超限发生在 admission 之前并返回可诊断状态。
- Windows x64、Linux x64 进入 v1；指定麒麟/统信 ARM64 只有通过前置 Vulkan 能力门槛后才成为强制发布平台。
- 提供可诊断日志、credits、错误码、基准、迁移、SBOM、签名/校验和与可重复构建。

### 3.2 v1 格式与功能矩阵

`Required` 表示商业 v1 必须通过产品测试；`Optional` 表示构建开关或合同项；`Rejected` 表示识别后明确报错；`Deferred` 表示不在 v1 承诺范围。

| 能力/格式 | v1 状态 | 精确边界 |
| --- | --- | --- |
| GraphDECO PLY | Required | `binary_little_endian`；按 header 映射属性；SH degree 0-3，完整低阶链有效，部分系数/非法字段报错 |
| 当前 chunk/packed compressed PLY（含 `.compressed.ply`） | Required | 保持 v3.1 的 chunk + packed position/rotation/scale/color 档案，并补 SH/导出/PCK 回归 |
| ASCII PLY、big-endian PLY、list property | Rejected | v1 做结构化拒绝测试，不把 parser 测试写成支持承诺 |
| 现有 32-byte `.splat` | Required | 保持 v3.1 已有格式契约并补回归 fixture |
| 现有 SOG | Required | 仅当前 reader 已支持的 SOG v2 ZIP 档案 |
| Streamed/目录式 SOG | Deferred | 另建 change，不与普通 SOG 混称 |
| 直接 `.spz` v1-v4 | Deferred | 版本分开列档；是否加入 v1 由 DG-6 决定 |
| KHR Gaussian GLB | Required（锁定档） | 锁定准确 spec commit、Cesium commit、属性和 3σ/cameraDistance 语义 |
| GLB 内嵌 SPZ 扩展 | Required（锁定档） | 锁定 draft/RC commit 和 SPZ payload 版本，不承诺未来草案自动兼容 |
| Legacy LDG `tileSet.json` + PLY | Required | 仅通过 `LegacyLdgTilesetNormalizer` 兼容，不污染标准 parser |
| 3D Tiles 显式树、`REPLACE`/`ADD`、external tileset | Required | 锁定 3D Tiles 版本；`REPLACE` 由 Cesium selected replacement set 驱动 |
| GLB、B3DM mesh tile | Required | “Cesium 能解析”与“Godot 能渲染”分别验收 |
| multiple contents、mixed primitives in one GLB | Deferred | Complete v1 支持不同 tile 间混合；单 GLB 内部分成功不允许静默发生 |
| implicit tiling、I3DM、PNTS、CMPT、metadata | Deferred | Native 支持不等于产品支持 |
| Draco/meshopt、KTX2/Basis、raster overlay | Deferred/Optional | 逐项建立 decoder、渲染和许可验收 |
| Cesium ion | Optional | 单独 source/token/credits/服务条款 change；本地和自建 HTTP 不依赖 ion |
| 持久化磁盘 cache | Deferred | v1 可先做有界内存/临时缓存；若纳入必须单独 threat model/change |
| HTTP retry | Required | 支持重试和校验；不把它表述为 range resume |
| HTTP range resume | Deferred | 只有服务端、accessor 和缓存协议共同支持时再加入 |
| standalone Gaussian collision bake | Required | 保留显式 editor bake；不得因碰撞导致所有 stream tile 常驻 |
| streamed Gaussian collision | Deferred | 单独预算和生命周期设计 |
| 单主 viewport | Required | 多 view 架构必须正确；正式支持数量和工作区上限由 DG-5B 冻结 |
| XR、Compatibility/OpenGL、macOS | Deferred | 提供明确能力错误，不静默失败 |

运行时自动切割超大 PLY、训练/编辑 Gaussian、复制 Godot 引擎 fork，以及同时支持所有实验格式均不属于 v1。

## 4. 目标架构

```text
每进程 SpatialProcessServices
├── task processor / network / PCK-aware local accessor
├── raw blob cache / credential partitions / credits
├── Cesium converter registry / telemetry
└── edition capability registry

每 World3D + RenderingDevice：SpatialWorldRuntime
├── BudgetCoordinator / render upload queue
├── GaussianDeviceArena + GaussianWorldRegistry
└── 每 Viewport/Camera：SpatialViewContext / GaussianViewScheduler

每 SpatialTileset3D：SpatialTilesetInstance
├── Cesium Tileset（selection/refinement 的唯一权威）
├── LegacyLdgTilesetNormalizer（仅兼容方言）
├── CesiumTileContentBridge
└── CompositePrepareRendererResources
    ├── Mesh payload factory
    └── Gaussian payload factory
```

### 4.1 所有权层级

- `SpatialProcessServices`：进程级任务池、网络、PCK 本地访问、raw cache、adapter/converter registry、credits 和全局诊断。
- `SpatialWorldRuntime`：每个 `World3D + RenderingDevice` 一份预算、上传队列和 Gaussian world renderer。
- `SpatialTilesetInstance`：每个 tileset 节点一份 Cesium `Tileset`、options、view group 和 refinement 状态；不同实例不共享 selection state。
- `SpatialViewContext`：每个 viewport/camera 一份相机输入、selected set、overlap stream 和排序工作区。
- `GaussianDeviceArena`：每 RenderingDevice 的 immutable resident pages。
- `GaussianWorldRegistry`：汇集同一 World3D 中 standalone 与 tileset Gaussian 实例。
- `GaussianViewScheduler`：同一 view 内统一选择、排序和提交；不同 view 共享 resident attribute pages，不共享可见集和工作区。

不得照搬参考项目“每个 tileset 创建一套 task processor/cache/credit system”的做法。

### 4.2 Godot 对外 API

命名需在 API change 中最终冻结；为避免全局 ClassDB 名称冲突，倾向使用带产品前缀的 `GDSpatialTileset3D`，而不是过于通用的 `SpatialTileset3D`。

单文件 Gaussian 第一阶段以现有 `lazy-load-gaussian-assets` spec 为权威：

- 第一阶段不公开 `load_policy` enum/property，只支持调用 `request_load()` 的显式请求；scene entry、ready、visibility 和资源选中不得调用加载。
- 方法：`request_load()`、`cancel_load()`、`unload()`。
- 状态：`UNLOADED / QUEUED / LOADING / LOADED / FAILED`。
- 信号：`load_state_changed`、`load_progress`、`load_completed`、`load_failed`、`unloaded`。
- `FAILED` 后再次调用 `request_load()` 即重试，不额外冻结 `retry_failed()`。
- 当前 change 的最后 lease 释放即丢弃缓存；可配置 LRU 若需要，必须由后续 change 用 `MODIFIED Requirements` 引入。

持续流式 tileset 不能照搬“总进度到 100%”的单文件语义：

- 状态：`UNLOADED -> LOADING_ROOT -> STREAMING -> STOPPING / FAILED`。
- `request_load()` 只承诺根 metadata 加载完成，不承诺整个无限流式场景 ready。
- 提供 `pause_streaming()`、`resume_streaming()`、`unload()`。
- 信号区分 `root_ready`、`first_content_ready`、`view_quiescent`、`streaming_stats_changed` 和失败事件。
- `cancel` 首先保证逻辑取消、generation 失效和禁止陈旧提交；底层传输中止只有 accessor 明确支持时才是 best effort。

Core 还需提供 `SpatialGeoreference3D`、`georeference_path`、显式 camera/view 注册、editor camera provider、origin-rebase 事件和 anchor API；不得隐含依赖默认 viewport camera 或父节点关系。

### 4.3 Cesium 内容桥

当前 Cesium Native 的 `TileLoadResult::TileContentKind` 是闭合 variant，converter 只能产出 `CesiumGltf::Model`。因此正式 upstream-only 路径是：

1. `CesiumTileContentBridge` 按 MIME、magic 和扩展名识别内容。
2. PLY converter 注册 `ply\n`、`ply\r` 和扩展名 fallback，避免 CRLF header 被漏识别。
3. converter 构造只存在于内存中的、符合已锁定 KHR Gaussian 档案的 `CesiumGltf::Model`；不得使用 `digitalearth-dev` 的虚假 `"ply"` required extension。
4. 数据尽量 move 到 model buffer；`GaussianAttributeView` 从 accessor 建立不可变视图。是否达到零拷贝必须用 spike 计数证明，不预先承诺。
5. 每个 tileset 只设置一个 `CompositePrepareRendererResources`，按 primitive/extension 分派给 Mesh 或 Gaussian payload factory。
6. `prepareInLoadThread` 产出的 bundle 记录 adapter owner；主线程准备、render-thread 上传和 `free` 必须回到同一 owner。
7. required primitive 没有 adapter 时整 tile 失败并保留可用父 tile；不得把 unsupported tile 标成 ready 后静默丢内容。
8. spike 必须证明 Cesium 在 render-thread upload completion 前确实保持 tile 非 renderable。若上游 API 无法表达该状态，应先设计可验证的 wrapper/延迟提交；仍不可行才进入窄 fork 决策。

Complete v1 必须支持一个 tileset 中不同 tile 的 mesh/Gaussian 混合。一个 GLB 内混合 primitive 或 multiple contents 的原子失败/部分成功策略暂不进入 v1。

如果该路径不能满足性能或生命周期要求，备选方案不是直接复制二开引擎，而是提交最小复现、需要扩展的 `TileContentKind`/loader API、维护成本和 upstream 可能性，经 DG-10 批准后才维护窄 Cesium fork。

### 4.4 缓存与预算所有权

Cesium Native 是 tile selection、refinement 和 tile CPU 生命周期的唯一权威，Core 不维护第二套 decoded tile LRU。缓存分层为：

| 层 | Key | 所有权 |
| --- | --- | --- |
| 请求/raw blob | canonical URI + credential/cache partition + Accept/encoding + ETag/content identity | `SpatialProcessServices` |
| decoded CPU | content identity + decoder/version/options | 可共享 immutable payload；受 Cesium tile 生命周期约束 |
| GPU resident | decoded identity + RenderingDevice + layout/shader version | `GaussianDeviceArena` / mesh resource owner |
| per-view workspace | View + resolution + key layout + frame generation | `SpatialViewContext` |

per-tile transform、instance data 和每 view sort workspace 不得误判为可共享资源。认证 token、tenant、`Vary` 和重定向后的 origin 必须进入缓存隔离策略。

`BudgetCoordinator` 将全局预算分配给 Cesium `maximumCachedBytes`、并发、各功能 GPU residency 和上传队列；它不能绕过 Cesium 私自淘汰 still-required tile。GPU admission 在上传前完成，根 tile 都无法容纳时返回 `BUDGET_EXCEEDED`。

在后续 Core 引入 retained raw/decoded cache 前，单文件路径仍遵守现有 lazy spec 的“最后 lease 释放即丢弃”。若希望单文件与 tileset 共用有界 LRU，`add-spatial-streaming-core` 必须显式提交相应 `MODIFIED Requirements` 和迁移测试，不能用内部实现悄悄改变生命周期。

### 4.5 线程、取消和销毁

- worker 线程只执行网络/文件 I/O、校验和 CPU decode，并只产出 immutable payload。
- main thread 只创建/修改 Godot Object、Node、Resource 和场景树状态。
- render thread 独占 RenderingDevice/RID 创建、更新、提交和销毁，并消费带字节上限的 upload queue。
- unload/cancel 只撤销 owner 和 generation；worker 不能直接释放 RID。
- HTTP 取消分成逻辑取消、decoder cooperative cancellation 和 transport abort 三层，日志必须说明实际达到哪一层。
- GDExtension 初始化顺序为 Core types -> process services -> feature converters/adapters -> editor；销毁严格反向。
- 退出时先停止新请求，再逻辑取消并等待 worker，随后排空 main/render queue、退休 GPU page，最后销毁 Cesium/runtime。
- v1 原生扩展默认不可热重载；若要支持，必须证明进程级 converter 函数指针和 singleton 均可安全注销。
- 官方 Godot 兼容版把“停用功能”和“卸载原生二进制”分开：停用只在 owner 排空后停止新 admission，GDExtension、ClassDB 类型和 converter registry 保持进程常驻；安装、更新、删除或回滚原生文件前必须先停止 Godot。
- 插件自身不得调用 `GDExtensionManager.unload_extension()`；官方 Godot 没有扩展 unload veto hook，项目脚本直接调用该 manager API 属于明确不支持的宿主破坏操作，不能把 `reloadable=false` 描述成可拦截它。

### 4.6 Legacy LDG 清单规范化

样例 `gauss-test/ldg_plys/tileSet.json` 的已确认事实：

- 顶层只有 `root`，缺少标准顶层 `asset` 和 `geometricError`。
- root 含私有 `enuCenterForWGS84`、`enuCenterForGCJ02` 和 `bounds`。
- root `content.uri` 为空，`refine` 为非标准 `NONE`；后代 39 个节点为 `REPLACE` 并引用 39 个 PLY。
- 全部 transform 是单位矩阵；标准 Cesium 不会自动把私有 ENU 中心变成地理 transform。
- 样例 WGS84 中心是 `[116.18418608646236, 40.232498008481, 0]`，GCJ02 中心是 `[116.19035331311177, 40.2337976447043, 0]`。

`LegacyLdgTilesetNormalizer` 必须：

1. 在 strict mode 中以稳定错误拒绝该方言；在 compatibility mode 中显式识别它。
2. 校验节点数、深度、URI、bounds、geometricError、矩阵和数值范围。
3. 删除空 root content；把 `NONE` 按记录在案的兼容规则规范化，不能让未知值静默继承。
4. 默认选择 WGS84 ENU 中心并构造 ENU -> ECEF/local-origin transform；GCJ02 只能由显式批准、版本化且有许可记录的 provider 转为 WGS84，缺少 provider 时稳定拒绝，禁止把 GCJ02 数值直接当 WGS84。
5. 输出内存中的标准化树和 provenance，不回写用户原文件。
6. 用已知 camera path、ECEF/经纬度落点和 `digitalearth-dev` 可见行为作对照，但不复制其实现。
7. 只规范化树与坐标；PLY request/decode/CPU 生命周期必须继续由 Cesium content request + `IPrepareRendererResources` owner/ticket 驱动，不得另建第二套 I/O、decoded cache、selection lease 或取消状态机。

规范化与地理定位 spike 必须先于“Cesium 成功选择第一个 PLY”验收。

## 5. 数据与渲染设计

### 5.1 版本化数据合同

逻辑接口采用 `GaussianAttributeView`，至少包含 position、scale/rotation 或 covariance、opacity、DC、可选 SH、bounds、count、source metadata、坐标系和 layout version。

物理布局分阶段：

- V1 Legacy：当前 lazy-load change 保留 canonical `point_data_byte`，60 float / 240 B per splat；移除永久 float 副本。这是兼容现有 shader 的过渡 backend，不是新 Core 的永久公共 ABI。
- V2 Paged：核心属性、DC 和高阶 SH 可分离，支持 page table/indirection、对齐和压缩；准确字段与格式只有在 GPU layout spike 后冻结。
- adapter 只能依赖逻辑 view 和 versioned descriptor，不能在跨模块 API 中硬编码 240B。
- 从 V1 到 V2 的迁移必须有 golden、内存峰值和 shader 一致性测试，避免 loader 与 renderer 同时二次重构。

PLY parser v1 只接受已声明支持的 binary little-endian profile；ASCII、big-endian、list property、截断、乘法溢出、NaN/Inf 和缺失必需属性必须稳定拒绝。不得把“有 parser 测试”误写成“支持所有 PLY”。

Cesium 默认 SPZ 展开可能产生 model buffer 和 Gaussian payload 的临时峰值。DG-6 必须在以下方案中冻结一个：

- 接受 Cesium 展开并量化 copy/peak；或
- 禁用上游自动展开，由 Gaussian adapter 对 bufferView 做唯一一次解码。

不得双重解码，也不得链接两套不同 SPZ。

### 5.2 GPU 安全前置修复

当前实现按 `point_count * 10` 分配 overlap key/value，但 projection shader 会按实际覆盖的所有 screen tile 写入且没有有效容量 clamp；当前 key 还把 screen-bin ID 压为 16 bit。多瓦片前必须完成：

1. count + prefix-sum，或有证明的 admission/capacity 算法。
2. 显式 overflow flag、dropped pair 计数和稳定降级；禁止静默越界。
3. 能覆盖 8K/超宽屏的 key layout，或明确拒绝超过可表示范围的 viewport。
4. 超大投影半径、极端 covariance、近裁面、8K、多 viewport 和 Vulkan validation 测试。
5. 预算指标从 visible splat 数升级为 emitted `(screen-bin, splat)` pair 数、pixel coverage、sort bytes 和各 GPU 阶段时间。

该项是独立 P0 change，不能等到完整 multi-tile renderer 才处理。

### 5.3 GPU residency 与生命周期

- 每 tile/batch 使用独立 resident attribute page；增删一个 tile 不得重建所有 resident 数据。
- upload queue、staging suballocation 和每帧 upload bytes 有硬上限。
- page 释放采用真实 GPU completion fence，或经过 Vulkan validation/压力测试证明等价的完成保证；单纯按 frame epoch 计数不够。GPU 完成读取前不得复用 offset。
- `REPLACE` 期间父 tile 和 selected replacement set 可能共存，预算必须包含可配置 transition reserve，而不只是“预算 + 一个 staging page”。
- tile 只有在 render thread 上传完成并把 generation 回报给 Cesium adapter 后才是 render-ready；否则父 tile 继续保留。
- device loss：平台支持重建时恢复；不支持时稳定报错、清理并允许用户重新加载，不无条件承诺透明恢复。

当前 GPU state 按 render target resolution 持有 splat 属性，最多还可能形成多份属性。必须先验证 resident pages 能否移到 device/world 层并被多 view 共享；未验证前不得把“多相机共享属性”写成既成事实。

### 5.4 统一排序与 refinement

现有 gdgs 已按 screen tile 和 depth 生成 overlap entries，不是简单的“每 splat 一个全局 depth key”。新实现应在同一 view 中：

1. 汇集所有 standalone 和 tileset resident page 的 active references。
2. 生成统一的 `(screen-bin, ordered-depth, page/index)` overlap stream。
3. 在 bin 内排序并统一合成。
4. 用 emitted pair 数和显存 admission 控制预算。

`REPLACE` 显示集合完全采用 Cesium 当前 selected replacement set 与 readiness；不要自行等待“所有静态子节点”。v1 默认 `forbidHoles=true`，上传完成后在帧边界原子切换父/替换集。父子同时全 opacity 淡入淡出会增亮，除非另有 opacity 归一化/抖动设计，否则 v1 不做交叉淡化。

KHR 画质一致性测试必须覆盖 3σ 边界、`cameraDistance` 排序语义、节点旋转后的 SH 方向、颜色空间和 opacity/scale 域，不能直接沿用当前 2.5σ/view-depth proxy 后宣称兼容。

### 5.5 现有 gdgs 迁移边界

| 当前组件 | v1 处理 |
| --- | --- |
| `GaussianSplatNode` | 保留至少一个主版本作为兼容 wrapper，映射到新单文件节点 |
| `GaussianResource` / 旧 `.res` | 只读兼容；新导入不再生成巨型资源 |
| PLY/SPLAT/SOG reader | 放到显式 asset loader 后复用，并补格式档案与错误测试 |
| projection/covariance/SH shader 数学 | 优先复用；按 KHR 和容量测试修订 |
| screen-tile raster/composite | 优先复用，并扩展为 world/view 统一调度 |
| `GaussianSceneRegistry` 合并大 buffer | 替换为 page/world registry |
| `GaussianGpuStateCache` 按分辨率持有属性 | 拆为 device resident pages + per-view workspace |
| `GaussianCompositorEffect` | v1 可保留 GDScript/GLSL；是否迁 C++ 只由 profiling 决定 |
| collision | 归 Gaussian feature 的可选 editor module；streamed collision 延后 |

目录迁移必须覆盖旧脚本路径、`class_name`、场景资源、插件启用状态和 stale binary 清理，并测试 Gaussian -> Complete、Complete -> 单功能 Edition 的升级/卸载。

### 5.6 预算核算

预算至少分开统计：

- raw/decoded CPU bytes；
- resident attribute pages、page table 和 instance data；
- 每 view overlap keys/values、histogram、visible list；
- texture/material；
- staging/upload queue；
- `REPLACE` transition reserve；
- 驱动与对齐开销。

Transition 计账使用互斥分类：`steady_committed` 只包含已存在且仍有效的 resident/view 字节，`transition_delta` 只包含 incoming replacement、增量 staging/workspace、pending retirement 与增量对齐元数据；要求 `steady_committed + transition_delta <= physical_device_budget` 且 `transition_delta <= configured_transition_reserve_limit`。reserve 是 delta 的容量上限，不是再次相加的一份物理内存；每个物理字节只能属于一个分类。

基线必须报告 splat count、resident count、emitted pair count、屏幕半径分布、upload bytes/frame、CPU/GPU 各阶段 p50/p95/p99/max。只报告 FPS 或 visible splat 数不够。

## 6. 格式与离线工具路线

| 优先级 | 内容 | 运行时策略 | 工具定位 |
| --- | --- | --- | --- |
| P0 | 单体 PLY/SPLAT/SOG | 现有格式档案 + 显式异步请求 + raw export | 当前 gdgs reader；`splat-transform` 做校验 |
| P0 | Legacy LDG PLY tileset | normalizer 后交给 Cesium selection；只解码 selected tile | 兼容当前样例，不宣称标准 3D Tiles |
| P1 | GLB/B3DM mesh tiles | Cesium conversion + Godot mesh/material/texture adapter | Cesium 官方 fixture |
| P1 | KHR Gaussian RC GLB | 锁定 spec/Cesium commit，经 composite prepare 分派 | `splat-transform` 作为无压缩基准 |
| P1 | SPZ 扩展 GLB | 锁定 draft 和 payload version，单一 decoder 边界 | Cesium 自带 SPZ 依赖 |
| P2 | 直接 SPZ、Streamed SOG | 独立 adapter/change | 上游 `spz`、`splat-transform` |
| P2 | 标准化生产切片 | 离线流水线；运行时不切片 | 3DGS converter 只作算法参考/实验 fixture |

在 KHR/SPZ 尚为 RC/draft 时，生产资产必须记录 spec commit、converter commit、schema 校验结果和至少两个独立 runtime 的互操作结果。转换器当前版本不能仅凭文件扩展名通过验收。

`KHR_gaussian_splatting` / SPZ 扩展名本身没有可依赖的 in-band revision 字段，因此运行时锁定的是精确结构、属性、payload 和语义 profile，不能承诺检测结构上不可区分的“未来 revision”。若产品必须验证生产者/spec 身份，只能使用经过签名且绑定 GLB 哈希的 out-of-band profile manifest；没有该元数据时只按结构/语义 conformance 判定。

SPZ 路径必须在 Cesium 自动解码和默认值补齐之前完成 raw GLB JSON/chunk preflight，或先以 `decodeSpz=false` 解析并校验锁定压缩结构后再交给唯一 decoder。DG-6 还必须锁定 pure glTF 与 3D Tiles context 的坐标系、SPZ `CoordinateSystem`、`COLOR_0`/SH0/opacity 映射和颜色空间 oracle；decoder owner 不能只根据拷贝次数或峰值选择。

项目内资源访问必须支持 PCK-aware `res://`，不能把它简单映射成 OS 文件路径。必须测试导出 PCK 中嵌套的 tileset、PLY、GLB 和相对 URI。

## 7. OpenSpec change 依赖图

下表所列 12 个 change（1 个现有、11 个新增）已按本轮指令创建；当前均为规格与验收合同，不代表已经实施插件代码：

| 顺序 | OpenSpec change | Depends on | 主要交付与验收 |
| --- | --- | --- | --- |
| 1 | `lazy-load-gaussian-assets`（已创建） | 无；内部 task 先记录 baseline | 项目扫描不深解码；按现有 spec 提供 `request_load/cancel/unload`；V1 240B 仅保留一份；导出策略与 spec 一致 |
| 2 | `harden-gaussian-projection-capacity` | 1 的可重复基线 | 修复 overlap capacity/key-width/OOB；Vulkan validation 和 8K/极端 splat 通过 |
| 3 | `spike-cesium-godot-content-bridge` | 1 完成、2 通过、DG-0、DG-2A | 最小 GDExtension；LDG normalizer/ENU；PLY -> in-memory KHR Model；composite prepare；render-ready 回报；一个 mesh tile 对照 |
| 4 | `establish-native-build-and-edition-skeleton` | 3、DG-3、DG-4 | CMake target graph、Godot/godot-cpp ABI、单入口注册/反向销毁、三个互斥空壳 Edition；产出 DG-2B 证据，此时不宣称最终发行包 |
| 5 | `add-spatial-streaming-core` | 4、DG-2B | process/world/tileset/view 所有权、PCK/HTTP accessor、georef、credits、telemetry、预算协调、Cesium facade |
| 6a | `add-mesh-glb-b3dm-adapter` | 5；实现阶段前批准 DG-6M | 先冻结 DG-6 的 Mesh 子档，再做 Required GLB/B3DM 最小垂直实现；不包含 Gaussian renderer |
| 6b | `spike-gaussian-residency-bridge` | 5、2 | 一个真实 LDG PLY + 一个合成 page、至少两个 view：显示、独立增删、无全量重建、真实 completion 保证和 transition 预算公式；产出 DG-5A，不要求 39 tile 流式 |
| 7 | `add-budgeted-multitile-gaussian-renderer` | 6b 且 DG-5A 明确 `PASS` | 生产 page arena、统一 overlap stream、GPU completion retirement、transition reserve、多 view 边界；产出 DG-5B |
| 8 | `stream-legacy-ldg-gaussian-tileset` | 7、DG-5B | 39 tile 相机驱动选择、refinement、失败保父、预算/淘汰、地理定位和无持续空洞；不依赖 mesh feature |
| 9 | `add-locked-khr-spz-gaussian-profile` | DG-6、7 | 精确 RC/draft 档案、SH/KHR 画质、唯一 SPZ decoder、互操作 fixture |
| 10 | `migrate-editor-export-and-finalize-editions` | 1 已验收归档、6a、8、9 | v3.1 wrapper/迁移、PCK export、三个最终互斥发行包、跨重启升级/卸载、credits/诊断 UI |
| 11 | `harden-commercial-spatial-plugins` | DG-7 至 DG-9、10 | 平台、fuzz、threat model、8h soak、SBOM/NOTICE、签名、符号、文档和发布回滚 |

依赖关系：

```text
baseline within lazy
  |-> lazy-load completion ---------\
  `-> GPU safety --------------------+-> Cesium/content bridge spike -> native skeleton -> spatial core
                                                                                              |-> mesh adapter --------\
                                                                                              `-> residency bridge --DG-5A PASS--> multi-tile renderer
                                                                                                                                               |-> full LDG stream --\
                                                                                                                                               `-> locked KHR/SPZ ----+
mesh + LDG + KHR/SPZ -> migration/editor/final editions -> commercial hardening
```

lazy 的 1.1-1.4 基线任务完成并留证后，GPU safety 可与 lazy 的其余实现并行；bridge 必须同时等待 lazy 完成和 GPU-SAFETY 通过。只有 DG-5A 明确 `PASS` 才能启动生产 multi-tile renderer，条件性或 blocking-only 结果均视为未通过。adapter ABI 只能在 bridge spike 后冻结；完整三 Edition 验收只能放在功能完成后。39 tile 流式、淘汰和无闪洞不能放在 GPU arena 之前。

每个 OpenSpec change 必须包含：`Depends on`、Non-goals、capability delta、公开 API、迁移、rollback、线程边界、预算、安全/许可、量化 acceptance 和 fixture。`openspec/config.yaml` 也应先补 Godot/C++/平台与文档规则。

## 8. Decision gates

| Gate | 必须决定/验证 | 通过证据 |
| --- | --- | --- |
| DG-0 产品与许可 | 产品许可、贡献者权利链、`digitalearth-dev` 独立重实现规则、依赖准入 | 审批记录、禁止复制清单、初版 SBOM/NOTICE |
| DG-1 lazy/API | 单文件方法、信号、仅显式请求、lease 释放、V1 数据、`.compressed.ply` 和导出过渡策略 | 计划与现有 OpenSpec 无冲突，旧场景迁移 fixture |
| DG-2A Spike build smoke | 选择一个 Windows x64 候选 Godot/godot-cpp/extension API/compiler | 最小 GDExtension 可加载并运行一个 RD/Compositor smoke；仅用于 spike，不构成产品矩阵 |
| DG-2B Production ABI | spike 后冻结 Godot minor、godot-cpp、extension API、编译器/CRT/glibc、Debug/Release/arch 矩阵 | change 4 在每个正式矩阵项完成类注册、加载和 RD/Compositor smoke |
| DG-3 LDG | 私有字段、`NONE`、空 URI、WGS84/GCJ02、ENU -> ECEF | strict/compat、坐标 golden、39 URI 和选瓦片 trace |
| DG-4 内容/线程桥 | upstream-only Model bridge、composite prepare、render-ready、free/teardown | 单 PLY + 单 GLB、取消/卸载、无父 tile 早退和悬挂函数指针 |
| DG-5A Residency prototype | V1/V2 边界、page table 可行性、真实 GPU completion/等价保证、transition 公式、双 page/双 view | change 6b validation clean；独立增删无全量重建或早复用 |
| DG-5B Production GPU | 生产 page arena、overlap capacity/key、transition reserve、正式多 view 上限 | change 7 在 8K/压力 trace 下 validation clean，预算与内存公式闭合 |
| DG-6 格式 | 精确 3D Tiles/KHR/SPZ profile、decoder 边界、collision/ion/cache 范围 | conformance 表、spec/commit lock、两个 runtime 互操作 |
| DG-7 ARM64 | 指定 CPU/GPU/OS/driver、Vulkan subgroup、sysroot/glibc、fallback/no-go | 目标机 capability probe、构建和最小 shader |
| DG-8 网络安全 | URI 信任、认证缓存隔离、redirect、递归/大小/解压限制、磁盘策略 | threat model、资源限制表、恶意 fixture |
| DG-9 质量门槛 | 测试资产权利/哈希、硬件分级、性能/画质阈值 | 机器可读 benchmark profile 和 golden baseline |
| DG-10 GDExtension 退路 | 什么证据允许增加 engine module 或 Cesium fork | 最小复现、缺失 API、维护成本和审批，不接受笼统“性能不够” |

DG-0、DG-2A 和 GPU safety 是执行内容桥 spike 的前置条件；DG-2B、DG-3、DG-4 是冻结 Core/adapter ABI 的前置条件；DG-5A 是进入完整 multi-tile renderer 的前置条件，DG-5B 是进入 39-tile 流式的前置条件；DG-6 至 DG-9 是冻结商业 v1 的前置条件。

## 9. 验收标准

### 9.1 加载与生命周期

- Godot 导入扫描不读取 PLY vertex body，也不生成数倍体积的 `.res`。
- 对新 `source_path` 节点，调用 `request_load()` 前 decoded bytes 和 GPU bytes 为 0；该断言不覆盖只读兼容的 legacy eager `GaussianResource`。
- tileset request 先完成 metadata；content 只由 Cesium selected set 触发。
- 相同 content identity 在相同 decoder contract 下请求合并；credential partition 不串用。
- logical cancel 后陈旧任务不能提交；若 transport 未中止，统计中明确显示。
- unsupported/invalid/feature-unavailable 分开报错；required adapter 缺失时 tile 不得被标记 ready。
- 100 次 request/cancel/unload 后 CPU、RID、GPU bytes 和 pending tasks 回到机器可读稳定区间。
- 8 小时固定 camera cruise 无持续内存斜率、deadlock、悬挂任务和 tile 状态卡死。

### 9.2 GPU 与画质

- projection/sort 在 Vulkan validation 下无越界、未初始化访问和 use-after-free。
- resident page、per-view workspace、staging 和 transition reserve 均有硬上限与 telemetry。
- 增删一个 tile 不重新合并/上传所有 resident splat。
- `REPLACE` 只有 selected replacement set 全部 render-ready 才在帧边界撤父；失败时保留可用祖先。
- 同一 view 内跨 standalone/tile 的边界无持续排序断层或双重高亮。
- PLY/KHR/SPZ golden 覆盖坐标轴、3σ、opacity、scale、rotation/covariance、SH 局部方向和颜色空间。
- device loss 在支持平台可重建；否则稳定失败、释放并可重新请求。

### 9.3 性能

绝对阈值必须绑定 hardware profile、Godot/driver、分辨率、asset SHA-256、camera path、warm-up、采样窗口和 percentile。baseline 完成前只使用候选工程目标，不形成销售承诺。

每次报告至少包含：

- root-ready、first-content-ready、local/HTTP 分阶段时间；
- main/render thread p50/p95/p99/max；
- projection、sort、composite GPU 时间；
- resident splat、visible splat、emitted overlap pair、pixel coverage；
- CPU/GPU/staging/transition bytes 和 upload bytes/frame；
- cache hit、queue depth、cancel latency、错误计数。

候选目标可保留“主线程调度 p95 < 2 ms”“本地 SSD first selected content < 2 s”，但必须在 DG-9 后按三档硬件转成机器可读阈值；还应给出 p99/max，不能用平均值掩盖长帧。

### 9.4 包装、迁移与运维

- Gaussian、3D Tiles、Complete 三包分别安装/启动/导出；同一项目拒绝并存两个 Edition。
- Gaussian -> Complete、Complete -> 单功能包、卸载和回滚无 stale binary、重复 class 或旧 scene 丢失。
- 旧 `GaussianSplatNode`、`GaussianResource` fixture 在兼容期内可打开并给出迁移提示。
- 导出 PCK 中 `res://` tileset、PLY、GLB 和相对依赖可读取。
- credits overlay/API、token 脱敏日志、错误分类和离线诊断包可用。
- 发布包含签名/校验和、符号、NOTICE、SBOM、支持矩阵、已知限制和回滚说明。
- 发布遵循 semantic versioning，并明确公开 API/scene schema 的兼容期、弃用至少跨一个主版本的策略，以及 Godot/OS/GPU 支持生命周期。

## 10. 测试与 CI

### 10.1 测试资产

建立两级 fixture：

1. 可提交的小型合法/恶意 fixture：最小 PLY、SPLAT、SOG、KHR GLB、SPZ GLB、LDG manifest、标准 tileset、GLB/B3DM。
2. 受控大型 benchmark artifact：记录许可证、SHA-256、文件清单、点数、层级、camera path、预期 selected set、获取地址和离线镜像。

`gauss-test/ldg_plys` 可作为本地工程样例，但在形成 manifest、hash 和授权记录前不能作为唯一 CI 证据。

### 10.2 自动测试

- 单元：URI、credential partition、tileset/refinement、LDG normalize、预算、状态、错误、坐标。
- parser：支持档案 positive cases；ASCII/big-endian/list 等 rejected cases；截断、NaN/Inf、超大 count、整数溢出。
- bridge：LF/CRLF PLY magic、extension fallback、KHR accessor、mixed/unsupported primitive、adapter owner/free。
- integration：PCK、HTTP 延迟/断流/重试/redirect/ETag、逻辑取消、cache hit、external tileset 限制。
- GPU：8K/超宽、极端 covariance、capacity overflow、fence retirement、窗口重建、多 view、device loss 策略。
- 画质：固定 driver 的 golden 与容差；跨 tile/KHR/SPZ。
- 稳定：100 次生命周期、2 小时日常 soak、8 小时 release soak。
- 安全：路径穿越、跨 origin、嵌套/节点数上限、JSON 深度、纹理尺寸、压缩炸弹、授权 URL 脱敏。

### 10.3 平台与 ABI

| 平台 | v1 状态 | 说明 |
| --- | --- | --- |
| Windows 10/11 x64 + Vulkan | Required | MSVC/clang-cl、CRT、editor/template_debug/template_release |
| Linux x64 + Vulkan | Required | GCC/Clang、glibc baseline、Mesa 与至少一套专有驱动 |
| 指定麒麟/统信 ARM64 + Vulkan | Conditional Required | DG-7 通过后转 Required；否则给出 no-go 或明确降级 |
| macOS arm64 | Deferred/合同项 | 单独评估 Metal/MoltenVK、签名和分发 |
| Compatibility/OpenGL | Unsupported in v1 | 启动时稳定能力错误 |

当前 gdgs 基线要求 Godot 4.4+，因此 v1 候选最低版本先设为 4.4；DG-2B 再锁定最低/推荐/最高验证 Godot 4.x minor、godot-cpp commit、`extension_api.json`、`compatibility_minimum`、编译器和库命名矩阵。Godot 与 Cesium 升级分开进行，均有契约测试和回滚版本。

## 11. 编辑器、导出与运行时体验

Inspector/Dock 提供：

- source/tileset URI、识别的格式档案、strict/compat 状态；
- `Load`、`Cancel`、`Unload`；tileset 另有 `Pause/Resume`；
- root/first-content/view-quiescent 状态，不显示误导性的 tileset 总百分比；
- selected/requested/decoded/resident/render-ready/displayed tile 数；
- splat、overlap pair、CPU/GPU/staging/transition bytes 和分阶段耗时；
- SSE、预算、并发、失败原因、credits、bounds/LOD/cache overlay。

导出分两阶段：

- 当前 lazy-load change 为保证正确性，可按其 spec 导出所有匹配的项目内 raw Gaussian 文件。
- 后续 export graph change 才优化为“实际引用 + tileset 递归依赖”，并处理 PCK、大小写、逃逸路径和缺失依赖。

不得为了导出再次把大 PLY 转成 `.res`。`user://` 和 HTTP 不是构建时项目依赖，需在文档中分开说明。

运行时日志至少包含 `asset / tileset / network / decode / gpu / budget / georef / credit`，并记录稳定 error code、generation 和 tile/content identity；默认不得泄露 token、完整授权 URL 或用户隐私路径。

## 12. 商用许可、安全与供应链

依赖准入必须发生在引入代码之前，而不是最后 hardening 才补：

- 锁定 commit/version、archive SHA-256、工具链和构建选项。
- 正式 CI 使用内部镜像/不可变归档并验证离线构建，不依赖 mutable `main.zip` 或上游实时可用性。
- Cesium Native 当前已传递引入 SPZ；项目只保留唯一版本和 NOTICE 来源。
- 为每个 Edition 独立生成 SBOM、NOTICE、许可证全文和传递依赖清单。
- 记录测试模型、转换后数据、字体/纹理和示例资产的权利。
- 定义 CVE 扫描、漏洞响应 SLA、安全更新渠道、发布签名和撤回流程。

`digitalearth-dev` 的正确表述是“已阅读后的独立重实现，禁止复制并保留 provenance/design audit”。这不构成严格法律意义上的 clean-room；若未来要求真正 clean-room，必须另设规格团队与隔离实现团队。

网络/accessor 开发前必须完成 threat model，至少覆盖：

- token/header 生命周期、tenant/cache partition、日志脱敏；
- TLS、redirect 后重新校验 host、origin allowlist；
- external tileset 递归深度/总数、JSON 深度/节点数；
- 响应大小、纹理尺寸、解压总预算和压缩比；
- 相对 URI 规范化、本地根目录、PCK 和路径穿越；
- ETag/Vary/authorization 下的缓存一致性和过期清理。

## 13. 构建、注册与仓库布局

v1 采用混合实现：C++ GDExtension 承担 Core/Cesium/adapter bridge；现有 GDScript/GLSL renderer 先保留在 Gaussian feature 后，通过窄 bridge 接入。只有 profiling 证明瓶颈在脚本边界时才迁移渲染控制代码。

建议源码布局：

```text
addons/
  gdgs/                         # v3.1 兼容 wrapper 与现有脚本/shader
native/
  src/
    spatial_core/
    gaussian_feature/
    mesh_3d_tiles_feature/
    extension_bootstrap/
  cmake/
packaging/
  gaussian/
  3d_tiles/
  complete/
tests/
  core/
  gaussian/
  mesh_3d_tiles/
  integration/
tools/
```

发布时每个 Edition 生成独立顶层 addon 目录，包含其唯一 `plugin.cfg`、`.gdextension`、二进制、脚本、shader 和 manifest。源码内部模块编译为静态 target，最终只组合成一个 GDExtension，避免跨 DLL C++ ABI。

`GDSPATIAL_EDITION=gaussian|3d_tiles|complete` 是发布构建唯一输入；内部 feature flags 由它派生。开发构建可以直接操作 flags，但 CI 必须拒绝冲突组合。

bootstrap 明确注册/销毁顺序并保证 converter registration 幂等。Complete 可以在运行时停用功能行为，但不能热卸载静态 feature；官方 Godot 发行版的原生安装、更新、删除和回滚均采用“先退出编辑器/进程，再替换整个 Edition”的流程。

## 14. 人力与里程碑

旧版 29-46 人周没有充分计入 QA、法务/供应链、ARM64、测试资产、ABI、发布签名和三个 Edition 的迁移矩阵，不能作为交付承诺。复审后的方向性区间：

| 阶段 | 估算 |
| --- | ---: |
| baseline、lazy-load、兼容导出 | 4-7 人周 |
| GPU 安全、Native/LDG/content bridge gates | 6-10 人周 |
| native skeleton、Core、PCK/HTTP、georef/credits | 7-11 人周 |
| GLB/B3DM mesh adapter | 4-7 人周 |
| PLY 单 tile、multi-tile residency/sort/refinement | 10-16 人周 |
| 锁定 KHR/SPZ 档案与互操作 | 4-7 人周 |
| v3.1 迁移、编辑器、export、三个最终 Edition | 5-8 人周 |
| 平台、安全、长稳、QA、发布工程 | 8-12 人周 |
| 合计 | 48-78 人周 |

建议至少两名熟悉 C++/Godot 的开发者，其中一名具备 GPU compute/rendering 经验，并持续配置 QA/构建支持。若 gate 通过且并行顺利，商业 v1 日历周期预估为 6-10 个月；DG-4、DG-5B、DG-7 后必须重估。

里程碑：

1. M1 技术修复：编辑器不全量导入，单文件显式加载可用，projection/sort 安全。
2. M2 技术预览：LDG 规范化、一个 PLY tile 与一个 GLB tile 通过 upstream-only bridge。
3. M3 Alpha：Core 所有权、PCK/HTTP、一个 tile 安全上传/卸载和互斥 Edition 空壳。
4. M4 Beta：39 tile 按需流式、预算、统一排序、refinement、地理定位稳定。
5. M5 Release Candidate：锁定 KHR/SPZ、mesh Required profile、迁移和三个最终包。
6. M6 Commercial v1：平台、长稳、安全、SBOM、文档、签名和回滚完成。

## 15. 主要风险与控制

| 风险 | 控制 |
| --- | --- |
| Cesium content variant 无自定义 payload | 先完成 in-memory KHR Model + composite prepare spike；失败才评估窄 fork |
| LDG 私有清单定位错误 | 独立 normalizer、strict/compat、WGS84 ENU golden；不让私有字段进入标准 parser |
| GPU overlap OOB / 8K key 溢出 | P0 容量与 key change、validation、overflow telemetry |
| GPU 上传未完成便撤父 | readiness bridge、selected replacement set、帧边界原子切换 |
| page 过早复用 | render-thread owner、真实 GPU completion fence/已验证等价保证、transition reserve |
| SPZ/KHR 草案变化或工具输出不一致 | 精确 spec/profile 锁、schema、双 runtime 互操作、单一 decoder |
| Cesium cache 与 Core cache 双重淘汰 | Cesium 作为 tile 权威，Core 只做分层共享和预算反馈 |
| 当前 GDScript renderer 被一次性重写 | 按组件迁移，以 profile 证据决定 C++ 化 |
| 两个 Edition 同装导致重复 Core | 互斥 manifest、安装前冲突检测、升级/卸载 fixture |
| ARM64 subgroup/driver 不可用 | DG-7 前置 capability probe 与 no-go/fallback |
| 网络缓存跨租户或资源炸弹 | accessor 前 threat model、partition key、递归/解压硬上限 |
| `digitalearth-dev` 权利链不明 | 只做独立重实现和 provenance 审计，不复制/链接/发布 |

## 16. 建议立即执行的顺序

1. 以已修订的 `lazy-load-gaussian-assets` 作为阶段一权威合同；不扩入 Cesium、tileset、LRU 或 V2 layout。
2. 在该 change 内先记录可重复 baseline，再实施“不自动深度导入 + `request_load/cancel/unload` + 单 canonical V1 payload”。
3. 单独实施并完成 projection/sort capacity P0 change。
4. 在 GPU safety 通过后，完成 DG-0 与 DG-2A 单平台 build smoke，并实施 Cesium/Godot/content bridge spike；其中第一步是 LDG normalizer 和 ENU 定位，不是直接加载 39 个 PLY。
5. spike 通过后由 native skeleton 产出 DG-2B 正式矩阵，再冻结模块 ABI、类名和 Edition manifest。
6. Core 完成后并行做一个 GLB/B3DM mesh adapter，以及“一个真实 PLY + 一个合成 page + 双 view”的 Gaussian residency bridge。
7. residency bridge 产出 DG-5A 后，才实现生产 multi-tile arena 和统一 overlap stream；该实现产出 DG-5B 后再进入完整 LDG 流式。
8. 最后锁定 KHR/SPZ 档案，完成 v3.1 迁移、编辑器/export、三个最终 Edition 和商用 hardening。

本轮只创建或更新文档与 OpenSpec changes。收到明确代码实施指令前，不修改插件源码，也不把后续 change 的能力提前混入前置 change。

## 17. 商用 v1 完成定义

只有同时满足以下条件，才能称为“完整可商用插件”：

- 默认不自动加载；单文件和 tileset 的公开生命周期分别稳定且有迁移策略。
- Legacy LDG、锁定 KHR/SPZ、Required mesh 3D Tiles profile 均通过格式、坐标和互操作验收。
- 当前 39-tile 项目按需流式，CPU/GPU/请求/上传预算有效，无全量常驻退化。
- 同一 view 的统一 overlap 排序、REPLACE readiness、fence retirement 与 SH/KHR 画质通过测试。
- Windows x64、Linux x64 和通过 DG-7 的目标 ARM64 构建、性能和长稳测试通过。
- 错误、逻辑取消、断网、损坏资产、场景销毁、扩展退出和 device 生命周期不会崩溃、泄漏或提交陈旧结果。
- v3.1 场景可迁移；三个 Edition 可安装、升级、卸载、导出和回滚，且任一项目只存在一份 Core/Cesium。
- 编辑器、credits、诊断、API、格式档案、迁移指南、离线转换和运维文档完整。
- 每个发行包可从同一 commit 和不可变依赖归档重复构建，含签名/校验和、符号、SBOM、NOTICE、许可证和安全响应信息。
- semantic versioning、公开 API/场景兼容期、弃用政策、支持平台生命周期和漏洞响应 SLA 已发布。
- 发布包不依赖 `gaussian-reference/`、`digitalearth-dev` 或任何未授权本地源码。

在所有条件完成前，产品状态只能标记为 Technical Preview、Alpha、Beta 或 Release Candidate，不能提前标记为 Commercial v1。
