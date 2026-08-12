# 开源 Gaussian Splat 加载方案调研

日期：2026-07-19
范围：加载生命周期、渐进加载、LOD/分块、压缩格式、Godot 集成成本和许可证
结论状态：已完成三轮官方文档、开源仓库与本地实现核查，已补充 digitalearth-dev 统一加载实现

## 1. 结论

当前不建议把 `gdgs` 直接替换成某个现成项目。在本次检查到的成熟实现中，没有一个是可直接接入 Godot `RenderingDevice`、场景树、Compositor 和碰撞工具链的原生 Godot 插件。成熟项目主要位于 PlayCanvas/Three.js、Unity 和 Cesium/3D Tiles 生态，直接替换意味着嵌入 Web 运行时或重写引擎集成层。

建议采用“保留 Godot 渲染集成，引入成熟调度层，替换资产生命周期和数据管线”的分层路线：

1. 先完成 `lazy-load-gaussian-assets`：停止项目扫描时的深度导入，建立显式异步加载、取消、共享缓存和卸载。
2. 以 PlayCanvas 的 `splat-transform + SuperSplat Viewer` 为离线格式、分块和 splat budget 参考。
3. 以本地 `digitalearth-dev` 为“同一 TileSet 运行时加载倾斜模型与 PLY Gaussian tile”的直接迁移蓝本，但在项目授权未确认前只参考架构与行为。
4. 以 `3D-Tiles-For-Godot + Cesium Native` 为更接近当前上游的 TileSet、SSE/LOD、请求、缓存和取消调度基础；它们不能直接替代 Gaussian 渲染器。
5. 在调度层与现有 `gdgs` `RenderingDevice` 渲染器之间实现 Gaussian 内容适配器，短期读取当前 PLY tile，长期支持 SOG、SPZ 和标准 `KHR_gaussian_splatting` glTF payload。
6. 对 `gauss-test/ldg_plys/tileSet.json` 另建 change；把它视为调度清单，不是一次性全量加载入口。

当前没有一个仓库能够直接作为“各方面完善、可商用、装入 Godot 即可用”的完整 Gaussian 插件。可商用目标应通过 Apache-2.0/MIT 组件的分层组合实现，并由本项目补齐 Godot 渲染适配、平台验证、资源预算、错误恢复、测试和发布工程。

## 2. 候选项目对比

| 项目 | 许可证 | 已核实能力 | 对当前插件的价值 | 建议 |
|---|---|---|---|---|
| [PlayCanvas SuperSplat Viewer](https://github.com/playcanvas/supersplat-viewer) + [splat-transform](https://github.com/playcanvas/splat-transform) | MIT | Viewer 支持 PLY、SOG、`lod-meta.json`，有 splat budget；默认可流式 LOD，`fullload` 才会在首帧前加载全部。转换器可读写多种格式并生成分块的 Streamed SOG | 数据格式、离线工具、LOD chunk、预算调度和加载策略最完整；当前碰撞模块也已借鉴其思路 | **首选架构基线**；移植设计与算法，不直接嵌入 JS 引擎 |
| [PlayCanvas Engine](https://github.com/playcanvas/engine) | MIT | 第一等 Gaussian Splat 支持，WebGL/WebGPU，异步资源流系统 | 研究加载器/渲染资源边界、多场景共享和 GPU 生命周期 | 作为源码参考，不替换 Godot 主引擎 |
| [Spark](https://github.com/sparkjsdev/spark) | MIT | 活跃的 Three.js + Rust/WASM 渲染器；支持 PLY、Compressed PLY、SPZ、SPLAT、KSPLAT、SOG，多 splat 对象和低功耗设备 | 格式兼容、WASM/Rust 解码和多对象排序值得参考 | 第二参考；README 未给出与 Streamed SOG 同等明确的分块 LOD 契约 |
| [GaussianSplats3D](https://github.com/mkkellogg/GaussianSplats3D) | MIT | `progressiveLoad`、进度 UI、PLY/SPLAT/KSPLAT、多场景、worker/WASM 排序 | 与本次显式进度和渐进发布需求很接近，代码较容易阅读 | 仅作加载 API 参考；仓库已明确不再活跃开发，并推荐 Spark |
| [Niantic SPZ](https://github.com/nianticlabs/spz) | MIT | 官方 C++ 编解码库和 Python/WASM 工具；仓库称通常比 PLY 小约 10 倍且视觉差异很小 | 适合未来 GDExtension 编解码、减少磁盘/传输体积 | 值得做独立格式 change；SPZ 本身不解决 TileSet LOD 调度 |
| [3DGS-PLY-3DTiles-Converter](https://github.com/WilliamLiu-1997/3DGS-PLY-3DTiles-Converter) | Apache-2.0 | 将 GraphDECO/KHR PLY 切分成带 LOD 的 3D Tiles，并实验性输出 SPZ GLB | 与项目现有层次数据最接近，可参考切片、LOD 和 fixture 生成 | 当前输出与 KHR/SPZ 草案版本存在需验证的差异；不能未经 schema 和互操作测试作为生产标准工具 |
| 本地 `digitalearth-dev` | **项目级授权未确认** | Godot 衍生 i3D 引擎的 C++ 插件；定制 Cesium Native，使 TileSet 可直接把 PLY 内容交给 Gaussian GPU 渲染器；同一 `I3DTileset` 也用于倾斜摄影/glTF | 与当前 PLY `tileSet.json` 和目标引擎最接近，已经实现短期路线所需的 PLY content adapter、Cesium LOD 和按 tile GPU 资源释放 | **统一加载实现首选迁移蓝本**；不能因内含 Apache-2.0 的 Cesium Native 就推定整个项目可商用复制 |
| [3D Tiles for Godot](https://github.com/Battle-Road-Labs/3D-Tiles-For-Godot) | Apache-2.0 | Godot 4 C++ GDExtension/引擎模块，基于 Cesium Native 提供 3D Tiles 流式加载、编辑器/运行时接入、URL/可选 Cesium ion 数据源及碰撞支持 | 最接近现有 Godot 项目的成熟 TileSet 接入层，可重点复用或移植调度、异步、缓存和引擎绑定方式 | **TileSet 集成首选参考**；公开说明未确认 Gaussian/KHR 扩展渲染，不能当作现成 Gauss 插件 |
| [Cesium Native](https://github.com/CesiumGS/cesium-native) | Apache-2.0 | C++ 3D Tiles streaming 库，负责 tile selection、LOD、视锥裁剪、缓存、异步请求、HTTP 和 glTF 解析；当前源码还包含 `KHR_gaussian_splatting` 与 SPZ 解码数据模型 | 可承担完整插件最难重复造轮子的 TileSet 运行时基础设施和标准 Gaussian payload 解码 | **调度内核候选**；它不是渲染器，且 1.0 前 API 变化及目标平台构建需要隔离和验证 |
| [CesiumJS](https://github.com/CesiumGS/cesium) / [Cesium for Unreal](https://github.com/CesiumGS/cesium-unreal) | Apache-2.0 | Cesium 官方已有 3D Gaussian Splat 3D Tiles 与层次 LOD 支持 | 可作为标准扩展、tile payload 生命周期、LOD 过渡和引擎渲染集成的权威实现参考 | 只参考或移植明确可分离的 Apache-2.0 实现，不把 Web/Unreal 运行时嵌入 Godot |
| [UnityGaussianSplatting](https://github.com/aras-p/UnityGaussianSplatting) | MIT | PLY/SPZ 导入、压缩资产、成熟的 GPU 布局/排序与性能数据 | 可参考压缩布局、平台约束和显存估算 | 不作为加载基线；作者已说明不计划重大开发，且是 Unity 专用 |

## 3. PlayCanvas 与 Cesium 的职责划分

`splat-transform` 已把源格式、编辑格式和运行时交付格式分开。其官方仓库明确支持读取 PLY、Compressed PLY、SOG、Streamed SOG、SPZ、SPLAT、KSPLAT、LCC/LCC2，并能输出 `lod-meta.json` 多 LOD bundle。默认 LOD chunk 目标约为 512K Gaussians、空间范围约 16 米，这提供了可直接做实验的离线切分基线。

SuperSplat Viewer 的 `content` 可直接指向 `lod-meta.json`，有全局 splat budget；只有显式指定 `fullload` 才要求首帧前读完全部流式 LOD。这与我们的目标一致：加载入口管理整个数据集，但任何时刻只保留当前需要的 chunk。

需要移植的是以下边界，而不是 PlayCanvas 的 TypeScript/WebGPU 实现本身：

- source/manifest 与 decoded resource 分离；
- chunk 独立加载、取消和卸载；
- 全局 splat/显存预算；
- 相机驱动的优先队列；
- parent/child `REPLACE` 切换的无缝提交；
- 后台解码与主线程 GPU 发布分离；
- LRU/引用计数和失败重试。

PlayCanvas 路线主要解决“Gaussian 数据怎样压缩、分块、预算和渐进交付”；Cesium 路线主要解决“空间树怎样选择、请求、缓存、取消和按 SSE/LOD 切换”。两者不是二选一。

对完整 Godot 插件，更合理的组合为：

```text
3D-Tiles-For-Godot / Cesium Native
    └─ TileSet、SSE/LOD、视锥、请求、缓存、取消
        └─ Gaussian content adapter
            ├─ 当前兼容：PLY tile
            ├─ 离线流式：SOG / Streamed SOG
            └─ 标准交付：glTF + KHR Gaussian + SPZ
                └─ 现有 gdgs RenderingDevice renderer
```

这一架构保留现有 Godot 节点、Compositor、碰撞及渲染代码，同时把 TileSet 基础设施建立在成熟 C++ 生态上。是否直接依赖 Cesium Native，仍需通过一个独立的技术验证 change 决定；若二进制体积、平台移植或 API 稳定性不满足要求，则只移植其调度模型并保持自研轻量实现。

## 4. CesiumLab 与 Cesium 官方能力不是一回事

### 4.1 CesiumLab

[CesiumLab 官方页面](https://cesiumlab.com/)和[产品介绍](https://m.cesiumlab.com/cesiumlab.html)显示，它是国内第三方 GIS 数据处理、切片、发布和预览平台，公开能力重点包括地形、影像、普通点云、OSGB 倾斜摄影模型，以及 FBX/OBJ/BIM/SHP 等数据向 3D Tiles 的处理。

本轮未在其公开产品说明中确认 Gaussian Splat/3DGS 加载能力。因此不能因为名称包含 Cesium，就把 CesiumLab 当作成熟 Gaussian 加载器。用户记忆中的“加载模型”更可能是：

- 倾斜摄影模型：摄影测量生成的带纹理三角网格，常见源格式为 OSGB，交付格式可为 3D Tiles；
- 普通点云：以位置、颜色等离散点属性为主；
- Gaussian Splat：还包含协方差/尺度旋转、不透明度及球谐颜色等渲染属性。

这三类数据的外观可能接近，但数据结构和渲染管线不同。CesiumLab 可作为可选的 GIS/3D Tiles 离线工具或服务进行单独采购评估，不应成为插件运行时的强依赖。

### 4.2 Cesium 官方 3D Gaussian Splat 路线

截至 2026-07-19，[Cesium 官方 3D Gaussian Splats LOD 说明](https://cesium.com/blog/2026/04/27/3d-gaussian-splats-lod/)已确认 CesiumJS、Cesium for Unreal 和 Cesium ion 支持带层次 LOD 的 3D Gaussian Splats。其交付方式使用 3D Tiles 作为空间索引，并以 glTF Gaussian 扩展和 SPZ 压缩承载内容。

这里的“官方路线”不等于 Khronos 扩展已经永久稳定。[Khronos glTF 扩展注册表](https://github.com/KhronosGroup/glTF/blob/main/extensions/README.md)仍将 `KHR_gaussian_splatting` 列为 Release Candidate，`KHR_gaussian_splatting_compression_spz_2` 仍处于[开放 PR #2531](https://github.com/KhronosGroup/glTF/pull/2531)。商业兼容声明必须按具体 draft/commit 和 payload version 写成“支持某一锁定档案”，并通过 schema 与至少两个独立 runtime 互操作验证；不能笼统承诺所有未来 KHR/SPZ 版本。

这条路线对本项目的价值是标准化和互操作，而不是要求使用 Cesium ion。Cesium ion 属于可选商业云服务；一个可商用的 Godot 插件应能从本地目录、自建 HTTP 服务或用户自己的对象存储加载 tileset，不把云账户作为运行前提。

需要特别说明：当前 `gauss-test/ldg_plys/tileSet.json` 的 content URI 直接指向 `.ply`。它是 3D Tiles 风格或定制的层次清单，但不是 Cesium 当前标准 Gaussian payload。官方 Cesium Native 不会因此自动获得 PLY Gaussian 渲染；短期必须实现自定义 PLY tile content adapter，长期再转换为标准的 SPZ/glTF Gaussian tiles。`digitalearth-dev` 已经证明短期适配路线可行，但采用的是定制实现。

## 5. `digitalearth-dev` 统一加载实现核查

### 5.1 已确认的加载链路

该目录是一个 Godot 衍生 i3D 引擎的 C++17 插件，缓存生成于 2026-07-19。它把倾斜摄影和 Gaussian 放在同一个 `I3DTileset` 组件中：倾斜摄影 demo 设置 `IsGaussian=false`，Gaussian demo 设置 `IsGaussian=true` 并让用户选择一个 TileSet JSON。

Gaussian TileSet 的关键链路为：

```text
Cesium Native updateView / SSE / culling / cache
    → 只请求被选中的 content URI
    → 定制 registerMagic("ply\n", IplyToGltfConverter::convert)
    → 动态 PlyParserPlugin 解析 PLY body
    → 构造带非标准 required extension "ply" 的 CesiumGltf::Model
    → loadModelAnyThreadPart 生成每 tile Gaussian record
    → CreateOnGameThread 创建 GaussianRasterizer 和 GPU buffer
    → Tile 离开缓存时 IPrepareRendererResources::free 释放组件/GPU 资源
```

这与当前需求高度一致：加载 TileSet 只建立调度器，不会立即把全部 PLY 解码进 GPU；相机每帧驱动 `updateView`，由 Cesium Native 决定加载、显示、隐藏和释放哪些 tile。它还保留 `maximumCachedBytes`、`maximumSimultaneousTileLoads`、祖先/兄弟预加载、`forbidHoles` 和 descendant limit 等成熟策略。

### 5.2 与标准 Cesium Native 的区别

`digitalearth-dev` 内置的是经过修改的 Cesium Native：新增 `IplyToGltfConverter`、`PlyParserPluginManager` 和 `ply\n` magic 注册，并把属性名暂存在 `model.extensionsUsed`、顶点数暂存在 `model.scene`，再用一个非标准的 required extension `"ply"` 标记 Gaussian 内容。这不是 `KHR_gaussian_splatting`。

单独下载的当前官方 Cesium Native（本地 commit `004a56acdd0b`）已经包含：

- `KHR_gaussian_splatting` 数据模型与 reader/writer；
- `KHR_gaussian_splatting_compression_spz_2`；
- SPZ 解码及把压缩数据展开为标准 Gaussian attributes 的测试。

因此正确的组合不是把 digitalearth 的旧版 Cesium Native 整体搬入，而是：把它的 PLY tile adapter 和 Godot/i3D 资源生命周期设计移植到当前 Cesium Native；标准 SPZ/glTF 则直接对接当前上游的数据模型。

### 5.3 性能价值与需要修正的问题

值得复用的部分：

- Tile 级按需加载，而不是启动时全量加载；
- load thread 和 main/render thread 两阶段资源准备；
- 每 tile 独立 Gaussian GPU buffer，tile 淘汰时释放；
- Cesium SSE/LOD、视锥裁剪、缓存、并发队列和 `REPLACE` 生命周期；
- Gaussian 与普通 glTF/倾斜摄影共用 TileSet 入口。

不能原样照搬的部分：

- PLY 转换链存在多阶段内存复制：下载 buffer → parser `vertexData` → Cesium model buffer → Packed 数组 → 16-float records → GPU；
- 默认 parser 虽然记录属性类型，但下游把整个 body 直接视为 `float32`，对混合类型、ASCII、大小端和异常属性布局的兼容性不足；
- TileSet Gaussian record 只有 16 floats/splat，保留 position/covariance/opacity/DC color，没有完整 45 个 SH 系数；独立 PLY loader 的 60-float 管线与 TileSet 管线并不统一；
- `RenderingContext_Gaussian` 按硬编码 `GS_FLOAT_COUNT=400000000` 建立全局工作区。根据源码常量静态估算，culled/sort/histogram 固定共享 buffer 约 **1.307 GiB**，尚未计入每 tile 约 64 bytes/splat、渲染纹理和其他资源；
- `MaximumCachedBytes` 默认 4 GiB、`MaximumSimultaneousTileLoads` 默认 100，且 setter 最低限制为 12，属于偏激进配置，不适合作为通用商业插件默认值；
- `IsGaussian` 在 C++ 字段中默认 `true`，源码注释也承认非 Gaussian 时不应初始化相关对象；需要改成内容能力检测或显式模式；
- 当前目录不是 Git 工作树，根目录没有项目级 LICENSE/NOTICE。内置 Cesium Native 的 Apache-2.0 只覆盖上游部分，不能证明其新增插件、解析器和引擎集成代码允许复制商用。

“运行效率还可以”与静态检查并不矛盾：它通过 TileSet 只激活可见 tile，所以避免了 39 个 PLY 同时驻留；但固定大工作区和激进缓存默认值意味着它更像针对高配设备调优的工程版本。我们应保留其 tile-level streaming 优点，同时改成按预算增长/复用的 GPU workspace、较保守默认值和可观测的 CPU/GPU 内存上限。

### 5.4 对当前方案的优先级调整

后续 TileSet change 应按以下顺序取材：

1. `digitalearth-dev`：验证当前 PLY `tileSet.json` 的 content adapter、tile GPU 生命周期和同入口切换；
2. 当前官方 Cesium Native：采用当前 3D Tiles selection 和锁定快照的 KHR Gaussian/SPZ 数据模型；
3. `3D-Tiles-For-Godot`：采用更干净的 Godot 4 GDExtension、构建和平台接入方式；
4. 当前 `gdgs`：保留现有 RenderingDevice/Compositor/碰撞集成并重构 renderer 输入接口。

## 6. 对 `tileSet.json` 的直接启示

现有 `gauss-test/ldg_plys/tileSet.json` 具有 3D Tiles 风格的 `boundingVolume`、节点 `geometricError` 和树结构，但它是 Legacy LDG 方言：缺少顶层 `asset/geometricError`，root 使用非标准 `refine: "NONE"` 和空 content URI，并通过私有 `enuCenterForWGS84/GCJ02` 表示 ENU 地理中心；后代 39 个节点才使用 `REPLACE` 并指向原始 PLY。它不能未经规范化就当作标准 3D Tiles 输入。

正确的运行时含义应是：

- 首先只解析 JSON 元数据，经 `LegacyLdgTilesetNormalizer` 删除空 root content、规范化 refinement，并生成 ENU -> ECEF/local-origin transform；
- 根据相机与 geometric error 选择少量节点；
- 通过本次 change 提供的单资产 loader 请求这些 URI；
- Cesium 当前 selected replacement set 全部达到 render-ready 后再替换父节点；
- 离开预算或视锥的节点取消/卸载；
- 不因为“加载 TileSet”而同时解码 39 个 PLY。

后续有两条实现路线：

### 路线 A：规范化现有 JSON，复用 Cesium 调度

保留原始 PLY 和当前 JSON，通过独立 normalizer 生成内存标准树，再由 Cesium 负责 SSE、selected set 和 `REPLACE`；Gaussian adapter 只负责被选中 PLY 的内容准备与 render-ready。优点是复用当前数据同时避免第二套调度器；缺点是要明确私有 ENU/`NONE` 语义，而且每个 PLY 仍较大、没有文件内部渐进能力。

### 路线 B：离线转换为 Streamed SOG 或标准 3D Tiles

使用 `splat-transform` 将大场景构建为 Streamed SOG，或用 3D Tiles 转换器输出 SPZ/GLB tiles，再在 Godot 中实现对应格式与调度。优点是磁盘、传输和 LOD 工具链更成熟；缺点是格式、坐标系和渲染输入都需要额外验证。

建议先走 A 验证调度正确性，再用同一 loader 接口试验 B。这样格式选择不会阻塞当前的主动加载问题修复。

## 7. 可直接复用与必须重写的部分

可以直接采用或在许可证要求下移植：

- MIT/Apache-2.0 项目的格式规范、调度思想和有明确来源标注的算法；
- `splat-transform` 作为外部离线 CLI，而不是复制转换代码；
- Niantic SPZ C++ 库作为未来 GDExtension 第三方依赖（需保留许可证）；
- 3D Tiles 转换器作为构建工具链中的可选步骤。
- `3D-Tiles-For-Godot` 与 Cesium Native 的 TileSet 选择、请求、缓存、取消和 Godot/C++ 绑定实现；
- `digitalearth-dev` 的 PLY content adapter 边界和按 tile Gaussian 资源生命周期（仅在项目授权确认后才能复制源码；此前只做独立重写）；

仍需 Godot 原生实现：

- `GaussianSplatNode` 状态和信号；
- `WorkerThreadPool` 任务、取消令牌和主线程发布；
- `GaussianSceneRegistry` 注册/卸载；
- `RenderingDevice` buffer 生命周期；
- Godot 导出打包；
- TileSet 与 Godot Camera/SceneTree 的集成。
- PLY/SOG/SPZ/KHR Gaussian content adapter 与当前 `RenderingDevice` 输入布局之间的转换。

## 8. 商业使用、许可证与发布边界

推荐核心候选 `3D-Tiles-For-Godot`、Cesium Native、CesiumJS/Cesium for Unreal 均为 Apache-2.0，Niantic SPZ 与 PlayCanvas 工具链为 MIT，许可证方向允许商业使用。但“许可证宽松”不等于可以无记录复制，正式集成仍必须：

- 锁定并记录具体 commit/version，不追随未经验证的上游最新版；
- 保存每个依赖的 LICENSE、NOTICE 和修改说明；
- 生成 `THIRD_PARTY_NOTICES` 与 SBOM，并在发布包中履行归属要求；
- 对直接移植的源码保留出处，对自行实现的算法记录设计来源；
- 把 Cesium ion、CesiumLab 等付费产品保持为可选数据源或工具，不写成运行时强依赖；
- 单独验证 Windows、Linux、目标麒麟系统及 ARM64 架构；公开的 `3D-Tiles-For-Godot` 支持说明不能替代麒麟 ARM64 实机验证。

Gaussian 数据集本身的许可证与 viewer 代码许可证是两件事。尤其原始 GraphDECO/INRIA 训练与研究实现不是宽松商业许可证，不应复制其受限源码进入商业插件；即使 viewer 是 MIT/Apache-2.0，也必须单独确认 PLY/SPZ 数据的生成来源、模型权利和商用授权。

以上是工程许可证筛选结论，不替代正式法律审查。

`digitalearth-dev` 是额外的授权例外：其根目录缺少项目级许可证且不是 Git 工作树。除非用户能提供该项目版权归属和复用授权，否则不得把其中新增的 Cesium Native 修改、PLY parser 或引擎集成源码直接合入商业插件。

## 9. 参考仓库的本地放置与分析优先级

参考仓库不放入当前插件仓库，建议统一放在工作区外的独立参考目录：

```text
<reference-root>/
```

后续分析应先建立本地索引，再定点读取源码。推荐顺序为：

1. `digitalearth-dev`：统一 PLY Gaussian/倾斜模型加载的直接迁移蓝本；
2. `cesium-native`：当前上游调度与 KHR Gaussian/SPZ 基础；
3. `3D-Tiles-For-Godot`：Godot 4 GDExtension 构建和绑定；
4. `splat-transform` + `supersplat-viewer`：离线格式、Streamed SOG 和预算策略；
5. `spz`：C++ 编解码；
6. `3DGS-PLY-3DTiles-Converter`：Gaussian 3D Tiles 切片与实验性构建；
7. `cesium-unreal`：官方 C++ 引擎渲染集成参考。

Spark、GaussianSplats3D 和 UnityGaussianSplatting 仍可按具体问题在线查阅，不必继续下载。所有参考目录都不提交进插件仓库。

## 10. 对当前 change 的影响

调研没有改变第一步边界，反而确认应先建立稳定的资产生命周期。`lazy-load-gaussian-assets` 将：

- 默认取消深度 `EditorImportPlugin` 注册；
- 使用 source path + 显式异步请求；
- 支持进度、错误、取消、共享和卸载；
- 只保留一份完整 GPU record；
- 让 TileSet manager 以后可以按节点复用同一套请求接口。

Streamed SOG、SPZ、3D Tiles 和 TileSet camera/LOD 调度均留给独立 change，避免一次改动同时承担加载语义、格式迁移和渲染器重构。

下一阶段建议单独建立“Cesium Native/3D Tiles 集成可行性验证”change，以 `digitalearth-dev` 的已工作行为为对照，先验证 Legacy LDG normalizer/ENU 定位，再验证 Godot 版本、GDExtension、二进制体积、麒麟 ARM64、PCK/HTTP、锁定 KHR/SPZ 档案、Cesium composite prepare 和现有渲染器的 render-ready 交接，最后决定采用上游依赖还是维护更窄的自研/扩展层。
