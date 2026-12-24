# Foundation 渲染管线与研究机会

基于 `dev` 的 `3bd0c111`，2026-12-20。下文区分源码已有行为、Rooms 实测和待验证假设。相关工作是定向检索，不能据此宣称首创。

**最值得先做的实验是让可重光照探针在太阳移动时保持准确。** Foundation 已经能把同一批路径用于多种光照，也知道哪些表面会用到哪些探针。当前采样优化主要针对离散光照下的亮度，而用户会连续拖动太阳。Rooms 数据显示，这两种目标会选出不同的方法。

| 优先级 | 研究问题 | 最便宜的判定方法 |
|---|---|---|
| 1 | 五组太阳响应能否同时还原亮度和随角度的变化？ | 回放已有 FAPV，比较线性、三次和受约束的重建，再决定是否改烘焙器 |
| 2 | 缓存训练和探针采样，下一毫秒该花在哪里？ | 拆开两类随机种子，测共享误差对接收面的实际贡献 |
| 3 | 薄墙、梁柱交界处，增加探针和改善可见性哪个更有效？ | 固定存储与纹理读取预算，分开比较错误遮挡和光照误差 |
| 4 | 连续 LOD 和透射材质各自在哪些像素破坏历史复用？ | 分别做几何一致性和玻璃运动测试，先测错配分布 |

## 一帧怎么走

图中箭头表示数据依赖。烘焙按需运行，虚线表示发布后跨帧使用的数据。一个视口选择一条主路径，多个视口可以共享已提交的场景。

```mermaid
flowchart TD
    Assets["资源导入 · Meshlet DAG · LOD0 · 材质"] --> Scene["GPUScene · 场景表和纹理池"]
    Anim["动画与脚本 · 本帧姿态"] --> Scene
    Scene --> Prepare["共用准备图 · 几何历史 · 上传 · 可选 BLAS / TLAS 更新"]
    Scene --> Bake["按需烘焙 · 漫反射探针 / 反射探针 / Lightmap"]
    Bake -.-> GI["预计算数据 · 天空和太阳变化时解析 PRT"]
    Prepare --> R["Raster · 可见性与 G-buffer"]
    R --> Lighting["直接光 · 烘焙光照或环境 · 可选 SSR / SSGI"]
    GI -.-> Lighting
    Prepare --> P["Progressive PT · 多次散射 · 累积"]
    Prepare --> T["Realtime PT · 可选 SHaRC / RELAX"]
    Lighting --> Out["RendererOutputs · 漫反射 / 镜面 / 深度 / 实例 ID"]
    P --> Out
    T --> Out
    Out --> Post["视口后处理 · 显示变换"]
    Post --> Present["Editor 合成与 Present"]
```

### 图和资源归谁管

- [Editor/Main.cpp](../../Editor/Main.cpp) 的 `ConfigureViews` 建共用的准备图，`Frame` 在姿态变化或需要收尾更新历史时提交它。[Editor/View.cpp](../../Editor/View.cpp) 给每个视口建图，标记加速结构已准备，并按 `Pipeline` 分支。独立示例可以把准备工作放进自己的图。
- [GPUScene](GPUScene/SceneTables.cpp) 管实例、前一姿态、材质、光源和探针等场景表。[Renderer.cpp](Renderer.cpp) 导入句柄，动态几何先保存历史再覆盖。TLAS 服务于场景求交，Light BVH 服务于光源选择，两者分别更新。纹理通过 bindless 池访问。
- [RenderCore/Renderer.cpp](../RenderCore/Renderer.cpp) 的 `EndSetup` 裁剪并排序 pass、编译同步、分析生命周期、准备资源和管线状态。之后可以多帧执行同一张图。[TransientMemory.cpp](../RenderCore/TransientMemory.cpp) 处理临时内存复用。源码里注册 pass 的顺序不能直接当 GPU 时间线。

### 三条主路径

| 路径 | 主要工作 | 跨帧状态和近似 |
|---|---|---|
| [Raster](Rasterizer.cpp) | 实例与 Meshlet 剔除、G-buffer、光照、可选雾和 TAA | 遮挡 Hi-Z、可选降噪历史、TAA 历史。烘焙场和屏幕空间命中负责不同部分的间接光 |
| [Progressive PT](ProgressivePathtracer.cpp) | [单内核积分](Shaders/EPathTracingProgressive.slang)，显式采光、MIS、多次散射、俄罗斯轮盘赌。支持毛发、次表面、物理镜头和体积事件 | 按样本数渐进累积漫反射与镜面。适合检查最终光照，比较烘焙误差前需对齐材质、路径范围和反弹数 |
| [Realtime PT](RealtimePathtracer.cpp) | 可选 SHaRC 低分辨率更新、解析，再追踪并查询缓存。可选 [RELAX](PathtracerDenoiser.cpp) 降噪、材质重调制，之后可合成雾 | 世界空间辐射缓存和图像空间历史分开。启用降噪时默认半高棋盘格光照，主可见性与拾取仍用渲染分辨率 |

**Rasterizer 的三角形 G-buffer 需要 Mesh Shader。** 静态网格使用 DAG Meshlet。动态网格按连续的 96 个索引划分为最多 32 个三角形的隐式 Meshlet，直接读取当前顶点和索引流。动态几何没有可靠的变形包围盒，因此只在第一阶段提交一次，跳过静态 LOD、视锥与遮挡测试。两类网格共用 [EMSBasic](Shaders/EMSBasic.slang) 和间接绘制列表。曲线和前向透明仍走各自的顶点着色器。

**光栅路径有两套 Hi-Z。** [导入器](../../Asset/Importer/Mesh.cpp) 构建并量化几何。[ECSCullMeshlets](Shaders/ECSCullMeshlets.slang) 按投影误差选择层级。开启遮挡剔除时，上一帧深度帮助筛出第一批可见几何，早期深度金字塔用于第二轮复测。[最终深度金字塔](../RenderUtils/Shaders/CSHiZ.slang) 保留最远深度，供本帧体积雾和下一帧几何剔除使用。它按原始像素归约，用填充对齐到二次幂。[线性深度金字塔](Shaders/ECSScreenHiZ.slang) 则保留最近深度，供 GTAO 和屏幕空间追踪使用。

**Froxel 雾场按视口分配。** [深度剔除](Shaders/ECSFroxelDepth.slang) 为每列计算可见切片数，覆盖线性或三次重建需要的邻域。Realtime PT 和未开启几何遮挡剔除的 Raster 直接归约主表面深度。开启时域重投影后，Raster 和 Realtime PT 的环境光模式共用散射场作为历史，连同积分场需要三份 RGBA16F 体纹理。APV 只提供入射光。Realtime PT 的 gather 模式分开保存直接光与间接光历史，需要六份。关闭时域重投影后均只需两份全尺寸体纹理。

**光栅路径的 RT 开关含义不同。** [RT 直接光](Shaders/ECSRasterDirect.slang) 使用场景求交，可均匀抽取局部光源，也可按 Light BVH 抽样。[SSR 与 SSGI](Shaders/ECSRasterScreenTrace.slang) 在屏幕深度上求交，即使开关名带 RT，也不依赖 TLAS。[基础光照](Shaders/ECSLighting.slang) 先算局部环境，[Resolve](Shaders/ECSRasterScreenResolve.slang) 按命中置信度混合，[Compose](Shaders/ECSRasterScreenCompose.slang) 扣掉已被替换的环境份额。漏掉这一步会重复计光。可选 RELAX 在合成前处理光照信号。

**Low 默认使用全分辨率的太阳硬阴影。** 也可单独选择 Raster lighting → Shadow preset → Sun Only (first directional)。只对场景顺序中的第一盏可见方向光追踪阴影；如果没有方向光，或该灯关闭了 Cast shadows，就不追踪阴影。其他灯按中心采样，保留对表面和雾的照明。此视口跳过 Light BVH 的 refit 和选灯，也不生成 NEE-AT 反馈。切回 All lights 会恢复原有的局部光采样设置。

**直接光选灯可以分两步调试。** Spatial proposal 默认 Light BVH，Temporal proposal 默认 [NEE-AT](Shaders/NEE-AT.slang)。将 Temporal proposal 切换到 Uniform 可单独使用空间分布。启用 NEE-AT 时，每个 8×8 区域按 4×2 分层，[跨帧保存](NEE-AT.hpp) 8 组光源 ID 和可见贡献权重。用上一帧的相机矩阵重投影，合并同一光源的权重并归一化。历史有效且有效记录数达到阈值时，按 History share 混合空间分布与历史分布。估计贡献和 PT 命中时的 MIS 都用混合后的选灯概率。当前帧重新采样光源表面并检查遮挡。

在 PT 的 Sampling 或光栅的 Raster lighting 中可以调节以下参数。光栅仅在启用 RT 阴影和局部光源采样时使用 NEE-AT。同一视口的三条渲染路径共用这些数值，光栅与 PT 分别保存是否开启引导。

| 控件 | 默认值 | 含义 |
|---|---|---|
| History share | 50% | 从历史分布抽样的概率。范围 0% 到 95%，为新光源保留空间采样机会 |
| Min valid samples | 2 | 每个 tile 至少需要多少条正贡献记录。范围 1 到 8，数量不足时只用空间分布 |
| Weight exponent | 0.5 | 对每条正贡献亮度取幂后再合并同一光源。0 按出现次数，1 按亮度，最高 2。降低指数可减弱单个极亮样本的影响 |
| Temporal tile jitter | 开 | 用 R2 序列每帧平移 8×8 网格，历史缓冲头部保存生成时的整数偏移 |
| Neighbor top-up | 开 | 每个 tile 在中心附近 32×32 范围额外随机读取 64 个像素，越界跳过 |
| Independent NEE RNG | 关 | 用独立的 PCG 序列选灯和采样发光面。PT 仍消耗原有的四个随机维度，保持后续采样维度不变 |
| Per-pixel feedback | 开 | 关闭时每个 4×2 分层轮换一个写入者。开启后收集所有着色像素，渐进 PT 同帧的多个样本通过加权蓄水池合成一条记录 |
| NEE candidates | 1 | 主表面从同一混合分布生成 1 到 8 个候选，按估算的入射贡献做加权蓄水池采样（WRS），只对选中的候选测试可见性 |

启用 NEE-AT 会使用每像素 8 字节的临时缓冲（光栅使用阴影采样分辨率）。[归约 pass](Shaders/ECSNEEAT.slang) 将每个分层及其邻域补样压缩为一个光源 ID 和总权重。Min valid samples 统计归约后非空的槽位数，重复 ID 也计数。邻域补样不检查几何边界，可能引入无关的光源。WRS 将选中的贡献乘以总权重除以候选数和选中权重的乘积，PT 命中时的 MIS 仍使用最初的混合概率。关掉四个开关并将候选数设为 1 可对照固定网格，边缘保留有效像素。

**调试视图显示最近一次追踪写出的反馈。** 这些记录供下一帧重投影使用。NEE-AT coverage 用蓝到黄表示 1 到 8 条有效记录，红色表示有贡献但未达到阈值。NEE-AT dominant light 用颜色区分合计权重最大的光源 ID。NEE-AT concentration 用蓝到黄表示该光源占历史分布的比例从 0 到 100%。后两种视图中，低于阈值的区域显示黑色。没有反馈的 tile 在三种视图中均为黑色。切换这三种视图可保留渐进 PT 的样本和暂停状态。

光栅只引导 RT 直接光的随机局部光源，方向光和 Tiled reference 保持原行为。两种 PT 只引导首个表面的常规 NEE，渐进 PT 每帧用第一个样本写历史。重投影未补偿物体运动，也未做深度拒绝。遮挡改变时，失效的引导可能增加方差。可运行 ExampleRenderer_Probes --test 查看双灯遮挡场景的原始漫反射均值和逐像素时间方差。

**合流点是 [RendererOutputs](Renderer.hpp)。** 颜色分量、深度和 ID 供各路径共用，运动矢量、响应掩码及调试输出按需产生。[视口后处理](PostprocessStack.cpp) 按注入点执行，依次可做测光、运动模糊、景深、FSR 重建、Bloom 准备和最终显示变换。Editor 在启用 FSR 时跳过原生 TAA，渐进 PT 用镜头采样处理景深。

### 烘焙数据怎样回到光栅路径

| 数据 | 生成和消费 | 容易误判的边界 |
|---|---|---|
| [APV 漫反射探针](Rasterizer/ProbeBake.cpp) | 分类和重定位、可选细分及可见性测试、可选漫反射表面缓存训练、最终采样。PRT 可保留固定光、天空可见性、四列反弹天空和五列太阳响应。[CPU 解析](GPUScene/Probes.cpp) 后上传 RGB L2 球谐场 | 太阳弧只近似反弹光，实时直射仍用实际方向。已解析的光照场可跨视口复用 |
| [静态 Lightmap](Rasterizer/LightmapBake.cpp) | 按覆盖的 texel 采样，存 RGB L1 球谐和参考法线响应。[G-buffer](Shaders/EPSGBuffer.slang) 读取烘焙值 | 可选仅间接或完整静态漫反射。Editor 的 Lightmap 分支移除 APV 绑定，光栅器关闭 SSGI |
| [局部反射探针](Shaders/ReflectionProbe.h) | 盒投影修正视差，基础着色用 GGX 预滤波立方图，随机反射回退用清晰层 | 可用 APV 与捕获参考的亮度比缩放反射。原图中的光斑位置和颜色仍来自捕获时刻 |

[IBakeSurfaceCache.h](Shaders/IBakeSurfaceCache.h) 让探针和 Lightmap 共用漫反射追踪逻辑。两者分别训练自己的缓存。首个表面保留直接采光，缓存复用后续漫反射。这个烘焙缓存与实时 PT 的 SHaRC 生命周期和目标都不同。

## 方向一　连续换光时的接收面误差

### 现有实现留下了什么问题

[ECSProbeTrace](Shaders/ECSProbeTrace.slang) 的常规 PRT 路径抽取一个太阳位置，将该项乘五，缓存命中还可以返回五列间接贡献。[Relit](Shaders/IProbeGuide.h) 估计两种天空梯度和太阳采样点下的响应能量。[Receiver](Shaders/IProbeReceivers.h) 再用每个有效探针的 64 条独立几何射线估计附近表面会用到哪些方向。两者都只改变首段方向分布。

运行时 [Resolve](GPUScene/Probes.cpp) 在相邻两列间线性插值。即使每列都算得很准，窗沿或隔墙让反弹光突然出现时，两个端点也可能无法描述区间内部。提高单点采样数对此帮助有限。

### Rooms 实测

Windows Release，AMD Radeon RX 9070 XT，场景见 [Rooms.cpp](../../Examples/Renderer/Probes/Rooms.cpp)。固定 16 × 7 × 10 布局，1,108 个有效探针，4 次反弹。`--visibility-only` 保留分类和重定位，在这个示例里关闭细分及八分区遮挡。这样可以单独看角度重建。参考值来自同一布局的固定光照烘焙，每角度 32,768 路径，关闭缓存，均匀选灯，取种子 81 和 82 的均值。

**先隔离角度误差。** 在 −60° 到 60° 每 30° 取一列。用高采样端点预测四个区间中点，直接与中点重烘焙结果比较。全场误差为 **0.012922**，两组独立种子所得残差的半差 RMS 为 **0.000401**。后者估计平均残差的随机波动，不包含共同偏差。方向性误差值得单独处理。

**再用引擎真实生成的五列 PRT 数据回放。** 固定每个有效探针 2,048 条缓存训练路径、4,096 条最终采样路径，保持默认 Light BVH。测试角为 −52.5° 到 52.5°，步长 15°，共八个，均未参与选点或拟合。下表是种子 3、7、11 各项指标的中位数，越小越好。三次方案只改 CPU 离线回放的插值权重，采用中心差分切线和单边端点切线的三次 Hermite 插值。

| 采样与重建 | 全场 SH | 地面 | 地面 Δ | 球面 | 球面 Δ | 球面 P95 | 球面最大值 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Uniform 线性 | 0.016892 | 0.012358 | 0.004221 | 0.011761 | 0.009318 | 0.022985 | 0.047854 |
| Relit 线性 | 0.014737 | 0.008525 | 0.004217 | 0.010887 | 0.009367 | 0.021137 | 0.047419 |
| Receiver 线性，当前默认 | 0.015123 | 0.006935 | 0.004217 | 0.010850 | 0.009420 | 0.020729 | 0.048065 |
| Receiver 三次 | 0.014840 | 0.006755 | 0.003846 | 0.009696 | 0.009297 | 0.019300 | 0.051434 |

- **指标定义**　全场 SH 是对有效探针、RGB 和均匀法线求 RMS，由正交基系数误差平方和除以 4π 得到均方误差。地面取 3,168 个采样点，排除隔墙占地。球体取七个位置，每处 512 个方向。CPU 复现单层法线偏移、有效角点归一化、三线性插值、L2 求值和非负截断，统计线性辐照度除以 π 的 RGB RMSE。P95 和最大值先对各点跨角度及通道求 RMSE，再对点取分位数或最大值。
- **Δ 的含义**　固定同一接收点，算相邻测试角的光照差，再和参考的光照差比较。这项测试没有模拟物体运动、帧间抖动或降噪。球体位置用于检验未参与烘焙的接收面。
- **校验与限制**　线性回放与引擎 `--freeze` 在 7.5°、Receiver 种子 3 上的全场差为 3.45 × 10⁻⁷。参考与被测共用空间布局，故看不出布局自身的漏光。没有计入 GPU 图集量化、曝光、材质反照率或最终显示。三个种子和单场景只支持筛选假设。

**这组结果会改变选题。** Relit 线性在全场 SH 上优于 Receiver 线性，但地面排序反过来。Receiver 从线性换成三次，球面平均误差下降约 10.6%，最大值却上升约 7.0%。这说明用全场平均误差选方案可能损失实际表面质量。也不能仅凭平均值把三次插值设为默认。

### 反例　给每个探针自由选角度

另做一组固定光照场的离线实验。用每 15° 一组的九个训练角，固定两端，在七个内部角中选三个，有 35 种组合。每个探针先用独立的 1,024 路径预采样选组合，再用最小二乘拟合五组 SH。测试仍用上面八个留出角。

高采样训练场下，全场误差从等距五点线性的 0.010676，降至固定节点拟合的 0.008687、逐探针选点拟合的 0.008169。但这些拟合读了更多数据。把训练预算限制为每个有效探针 **46,080 条路径** 后，结果如下。

| 固定光照烘焙方案 | 路径分配 | 全场 SH | 地面 | 球面 | 球面 Δ |
|---|---|---:|---:|---:|---:|
| 五点线性 | 5 × 9,216 | 0.014794 | 0.009350 | 0.011151 | 0.009341 |
| 五点三次 | 5 × 9,216 | 0.014511 | 0.008888 | 0.009982 | 0.009170 |
| 九点拟合等距五点 | 9 × 5,120 | 0.015971 | 0.012217 | 0.010181 | 0.008930 |
| 九点拟合局部五点 | 9 × (1,024 + 4,096) | 0.016953 | 0.013783 | 0.010226 | 0.007454 |
| 九点线性，额外存储对照 | 9 × 5,120 | 0.015497 | 0.012201 | 0.009135 | 0.006632 |

逐探针选点改善球面 Δ，但地面误差明显上升。这里按角度独立调用固定光照烘焙器，同一轮角度使用相同种子，连固定光源也一起重估。路径数相同，耗时、射线数和存储开销不同。局部五点还需要选点索引。此表用于检验表示与采样的取舍，不能直接与上一表比较速度或归因于 PRT 采样器。

### 更有研究价值的下一步

[AC IV 的光照分享](https://bartwronski.com/wp-content/uploads/2014/03/ac4_gdc_notes.pdf#page=9) 已对关键时刻的太阳反弹光插值，[Clustered PCA for PRT](https://www.microsoft.com/en-us/research/publication/clustered-principal-components-precomputed-radiance-transfer/) 已研究局部传输压缩，[Temporal Gradient-Domain Path Tracing](https://dspace.mit.edu/entities/publication/f83b1184-17e9-49dc-ab3a-a012f466e4ad) 已利用时间差分。单做插值、压缩或相关采样的贡献有限。

建议把问题收窄到 **同样五列、相同烘焙时间下，怎样联合采样与重建，才能降低真实接收面的换光误差，同时保护最差区域**。

1. **先做强基线。** 保留原始五列，比较线性、三次、限斜率三次。按接收面统计过冲，检查最差点是否集中在开口、明暗交界和低能量区。对带符号 SH 逐系数限幅并不能保证所有法线方向都无过冲。
2. **再改变采样。** 在 [TraceDiffusePath](Shaders/IBakeSurfaceCache.h) 的一部分路径上，共用散射顶点并对相邻太阳方向各投一条阴影射线，直接估计差分。另保留绝对响应样本，防止差分累积漂移。分别核算直接采样项和缓存已经提供的多列项，按各自选取概率校正。先关闭缓存验证，再打开缓存测实际收益。
3. **按接收面验收。** 用独立预采样估计各区域亮度、角度差分及其不确定性，决定哪里值得多投一条射线。用未见太阳角、不同天空、Lightwell 窗洞和移动球体做留出测试。比较相同毫秒下的 RMSE、Δ、P95、最大值和 CPU 重光照时间。若只在训练角或全场均值上赢，保留简单方案。

## 方向二　把共享缓存的误差算到最终表面

[ProbeBake.cpp](Rasterizer/ProbeBake.cpp) 的 `MapProbes` 已在同一探针内合并重复的缓存命中，`MeasureProbes` 估计常数项误差。多个探针同时要求细化同一缓存单元时，取最大请求。最终采样也有独立的停止条件。[仓库已有计划 E](Rasterizer/PATH_GUIDED_BAKE_PLAN.md#e-joint-allocation-of-training-and-gathering) 提出了联合预算。最值得先验证的是跨探针相关性究竟有多大。

设接收点 r 使用探针 p 的权重为 w，探针 p 对缓存单元 c 的响应为 h。先考虑一个线性标量通道，缓存单元之间独立。来自 c 的误差会沿多条路径回到同一接收点，其方差贡献为

```text
Var[r ← c] = (Σp w[r,p] h[p,c])² Var[c]
```

两枚权重各为 0.5 的探针若完全依赖同一份误差，插值后仍保留全部方差。按独立误差计算只会得到一半。实际 SH 有符号，还可能发生抵消。不能把这个标量例子当成真实场景的收益预测。

- **第一步**　拆分训练和最终采样的随机种子。固定缓存重复采样，再独立重训多份缓存，每份都重复采样。按表面与光照状态分解组内、组间方差，另用无缓存参考测偏差。若空间偏差主导，优先调整缓存分辨率或拒绝复用。
- **第二步**　让两种预算竞争。分别估计多训练一个缓存块或多采一个探针块能消掉多少接收面误差，除以实测增量时间。对照当前逐探针相对标准误差、忽略相关性的分配、考虑相关性的分配。比较等时误差曲线、P95 和预采样开销。
- **已有边界**　[生产级 Lightmap 引导](https://arisilvennoinen.github.io/Publications/ray_guiding_For_production_lightmap_baking_author_version.pdf)、[ADGI](https://arxiv.org/abs/2301.05125) 和 [Spatial MIS](https://pubmed.ncbi.nlm.nih.gov/41774582/) 分别涉及路径引导、空间方向预算和探针间命中复用。这里要证明的增量是预测共享训练误差能改善多光照下的最终表面。[已有 B4 和 D 实验](Rasterizer/PATH_GUIDED_BAKE_PLAN.md) 也提醒，换天空权重、用同一批样本估方差再加权都可能误导判断。

## 方向三　固定读取预算下减少 APV 漏光

[最新的细分逻辑](Rasterizer/ProbeBake.cpp) 已对梁墙交界、天空开口和发光面附近的接收面打分。[ProbeLighting.h](Shaders/ProbeLighting.h) 会修正位于表面背后的采样位置、混合八分区遮挡、尝试从邻居恢复共享面，再对每层每个 SH 平面发起一到四次三线性采样。[掩码分解已有先例](https://link.springer.com/article/10.1007/s00371-022-02576-1)，Foundation 的 [ProbePartition](GPUScene/Probes.cpp) 还会测试一个分组能否对单元内八个掩码的任意混合保持可分离性。

**可验证的增量**是让细分器在烘焙时同时权衡漏光、暗斑和查询成本。对同一笔预算，比较加密邻域、改善可见性编码、维持粗网格三种选择。第一版只离线给候选单元打分，观察收益排序能否预测留出视角的结果。

用薄墙、门缝、梁墙交界、粗细网格接缝四类样例。分别记录错误放行与错误遮挡、表面亮度 P95、沿墙移动时的跳变、字节数、每像素实际采样组数和 GPU 时间。用固定静态几何、相同探针位置的射线结果标注可见性。现有 `--exact` 从名义探针位置测试实时 TLAS，重定位或移动物体会混入其他误差，不能直接用作烘焙真值。

## 方向四　实时历史复用的两个独立问题

| 切入点 | 源码证据与近邻工作 | 判定实验 |
|---|---|---|
| 连续 LOD 与跨路径几何一致性 | [Raster](Shaders/ECSCullMeshlets.slang) 动态选组，[静态网格](GPUScene/Geometry.cpp) 给 [BLAS](GPUScene/AccelerationStructures.cpp) 提供 LOD0 索引。内置 [TAA](Shaders/ECSTAA.slang) 同像素读历史并做邻域限制，[几何运动矢量](GeometryMotion.cpp) 另供降噪和后处理使用。[Nanite](https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf#page=67) 和 [TAA 综述](https://www.leiy.cc/publications/TAA/TemporalAA.pdf) 可作背景 | 固定相机轨迹，关闭抖动测光栅与主射线的深度和法线差，再开抖动测时域误差。控制三角形预算，对照全细节、原有阈值、常规运动重投影，再测投影误差界能否预测何时要拒绝历史或局部细化 |
| RTPT 玻璃的反射与透射 | [EPathTracingRealtime](Shaders/EPathTracingRealtime.slang) 把二者混入一个镜面输出，运动跟随玻璃表面。[PSR 与棋盘格分路](https://developer.nvidia.com/blog/rendering-perfect-reflections-and-refractions-in-path-traced-games) 和 [可靠运动矢量](https://zheng95z.github.io/publications/trmv21) 有直接先例 | 分别移动玻璃、背景、相机。以当前合并历史和完整双历史为对照，只在两路重投影明显分歧时分配第二份历史，比较相同显存下的拖影衰减帧数、透射边缘误差和 GPU 时间 |

这两项目前只有源码证据。先定位错配与误差是否相关，再投入重建算法。若目标是快速改善引擎体验，原生 TAA 补运动重投影、反射探针补动态颜色响应也有价值，但单独实现这些功能的研究贡献较弱。

## 复现与核对

从仓库根目录运行，使用已配置的 Release 构建、支持 Vulkan 内联射线查询的设备以及安装 NumPy 的 Python。新烘焙时选一个尚未创建的输出目录。移除 `--budget-test` 可只跑主实验。分析使用 FAPV，预览 PNG 只用于触发无窗口渲染。

```powershell
cmake --build cmake-build-release --target ExampleRenderer_Probes ExampleRenderer_Volume
python Scripts/ProbeSunSweep.py build/sun-sweep --bake cmake-build-release/bin/ExampleRenderer_Probes.exe --budget-test
python Scripts/ProbeSunSweep.py build/sun-sweep --budget-test
```

[复现脚本](../../Scripts/ProbeSunSweep.py) 专用于当前 Rooms 的 FAPV v10 布局。主实验写出 44 份场数据，加上预算对照合计 122 份。日志可按 `ord=` 找到排序后的 pass。下面三次额外运行只核对执行路径，不参与误差统计。

```powershell
$bin = Resolve-Path cmake-build-release/bin
$out = Resolve-Path build/sun-sweep
& "$bin/ExampleRenderer_Probes.exe" --load="$out/receiver_3.fapv" --sun=7.5 --receiver=0 --width=640 --rt --gtao --taa --frames=3 --capture="$out/raster.png"
& "$bin/ExampleRenderer_Probes.exe" --reference --samples=8 --sun=7.5 --receiver=0 --width=640 --capture="$out/pt.png"
& "$bin/ExampleRenderer_Volume.exe" --mode=realtime --samples=4 --capture="$out/rtpt.png"
```

本机三份日志分别包含 24、8、17 个执行 pass。光栅示例的共享 pass 名为 `SSR and SSGI Hi-Z trace`，但 [Rooms 预览设置](../../Examples/Renderer/Probes/Preview.cpp) 只开启 SSR，间接漫反射来自探针。渐进 PT 走 `Trace Compute`。实时 PT 依次出现 SHaRC 更新、解析、查询，运动矢量、光照采样准备、RELAX、材质重调制和体积雾合成。不同硬件、构建选项或视口配置会改变这些列表。
