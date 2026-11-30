# 草地光栅性能实验

Windows 原生 D3D11 / Shader Model 5，独立 CMake 工程，依赖 Windows SDK。直接运行 `build/Release/grass_bench.exe`，同目录的 `grass.hlsl` 会在启动时编译。

![草地与六棵阔叶树的默认视角](preview-trees.jpg)

默认场景有六棵静态阔叶树。树干、枝条、树叶、草簇和草地贴图均由本工程程序化生成。用 **F** 切换带树和纯草地场景，或在启动时加 `--grass-only` 复现原有 CSV 的场景。

树在草地之前写入同一套深度缓冲和 G-buffer，因此树会遮挡后方的草。草地的 GPU 时间戳从树绘制结束后开始，表中的耗时包含遮挡造成的草地工作量变化。每份新 CSV 的 `scene` 列记录场景。带树的 RTX 3070 默认相机 1440p 结果见 [trees-1440p.csv](trees-1440p.csv)，下文标注为历史基线的 CSV 使用纯草地场景。

在 Windows 上安装 Visual Studio 2022 的“使用 C++ 的桌面开发”工作负载和 CMake，从本目录构建并启动。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
.\build\Release\grass_bench.exe
```

## 实测结论

- **长距离草地**：RTX 3070、1440p、200 米时，交叉草片关闭 Prepass 的草地端到端 P50 为 1.36 ms，开启为 2.32 ms。相同镜头下，实心草 + Albedo 关闭 Prepass 为 5.55 ms。小场地的 1440p 对照中，交叉草片和裁边网格则同为 0.260 ms。[距离对照](#最远-200-米的草) · [分辨率对照](#720p-与-1440p-对照)
- **逐叶裁边**：200 米时，裁边让 PS 调用从 4,428 万降至 1,503 万，同时将输入三角形和 VS 调用增至 6 倍。保留矩形外轮廓的细分对照也显著变慢。[逐 draw 分析、截图和抓帧下载](docs/grass-profile/README.md)
- **组内排序**：200 米打乱输入时，交叉草片关闭 Prepass，64 实例组内排序使剔除阶段从 0.135 增至 0.215 ms，端到端从 1.23 增至 1.31 ms。按 Z 行存储时，两条路径都约 1.36 ms。[正序](distance-200-1440p.csv) · [打乱输入](distance-200-shuffled-1440p.csv)

## 操作

| 按键 | 行为 |
|---|---|
| 1–4 | 切换下表中的草地表示 |
| P | 切换深度预通道 |
| T | 在方案 1、2 开启预通道后，切换双遍裁剪与仅预通道裁剪 |
| C | 切换原始纹理与 BC 压缩纹理 |
| M | 切换 Mask 的固定 LOD 0 与保覆盖率 mip |
| O | 反转实例提交顺序，相机与草簇位置固定 |
| V | 在简单光照、Albedo、编码法线、线性深度之间轮换 |
| WASD / 方向键 | 水平移动 / 旋转视角 |
| R | 回到基准相机 |
| B | 在当前镜头锁定相机并测完当前实验的所有配置，默认写入 grass-results.csv |
| Esc | 退出 |

## 场景与比较条件

草地约 46 × 36 m，每平方米约 9.8 个草簇。16,128 个实例共用固定种子，位置、旋转、缩放和色差在各方案中一致。每簇 18 片叶子，最高约 45 cm。所有几何均使用双面实例化绘制。每个 pass 一次 indexed instanced draw，整片草地统一提交。实例按世界 Z 行顺序存储，默认相机大致从近到远绘制。转身复测会同时改变可见范围和相对绘制顺序。场景使用固定几何细节，未接入风、阴影、距离 LOD 或分块剔除。

| 方案 | 每簇三角形 | 几何与材质 |
|---|---:|---|
| 1 | 6 | 三张交叉的草簇卡片；独立的 R8 Mask 和 RGBA8 Albedo |
| 2 | 36 | 每片叶子一张紧贴弯曲轮廓的倾斜四边形；沿用方案 1 的 Mask 和 Albedo |
| 3 | 90 | 按同一轮廓生成实心叶片，使用相同 UV 和 Albedo |
| 4 | 90 | 复用方案 3 的顶点和索引，按世界 XZ 采样 128² biome 色图，再按叶高调整亮度 |

一个实例共用一套位置、朝向和缩放。交叉草片方案用三张卡，每张卡画六个叶片轮廓。下图仅提交一个实例，左图接近平视，右图从斜上方看同一簇。

![单个草簇的两个视角](docs/grass-profile/one-grass-tuft.png)

下面依次是生成器输出的 Mask、Albedo、两者合成的预览，以及实心草方案使用的 biome 色图。原始 Mask 在 mip 0 的白色纹素占 22.9%。

![草地贴图与裁剪效果](docs/grass-profile/grass-materials.png)

512² Mask 和 Albedo 从实心叶片的分段线性轮廓生成。Mask 阈值为 0.5，可选择固定 LOD 0 或按导数选级的三线性采样。保覆盖率 mip 对每一级盒式平均后的 Mask 调整比例，使超过阈值的纹素比例尽可能接近原图。小 mip 的量化、压缩和屏幕过滤仍会改变最终覆盖。Albedo 与 biome 使用三线性 mip 过滤。方案 3 和 4 每片元均取一次颜色纹理，区别在纹理尺寸、坐标和颜色运算。

## 渲染与计时

默认 1280 × 720，启动参数 `--1440p` 将交换链、G-buffer、深度和视口切到 2560 × 1440。两档均为单采样。G-buffer 为 RGBA8 的线性 Albedo + 粗糙度、RGB10A2 的编码世界法线 + 金属度，以及可采样 D32 深度。天空和地面在随后的全屏显示 pass 中绘制。关闭预通道时 G-buffer 使用 LESS 并写深度；开启时先写深度，再以 EQUAL 生成 G-buffer 并关闭深度写入。Masked 方案在预通道开启时可选双遍 Alpha Test，或只在预通道做 Alpha Test。后一种在 G-buffer 遍复用无 Mask 的 Albedo shader，只用 EQUAL 判断可见性。实心模型的深度 pass 只绑定 VS。

CSV 使用 D3D11 GPU timestamp，跳过 disjoint 样本。每组分三轮，每轮打乱 32 组的顺序，每个组合先预热 8 帧、再采 16 帧。报告 prepass / G-buffer 的 P50 和二者逐帧合计的 P50、P95。草地总耗时从首个草地 draw 前到末个草地 draw 后，包含两遍之间的状态切换。清屏、全屏光照、Present 与 CPU 时间均在区间外。窗口标题每半秒更新一次 FPS，按主循环实际完成的帧数除以经过的时间计算。旁边的 `grass … ms` 是最近最多 60 个有效样本的草地总耗时中位数。

## 扩展对照

每种 Masked 几何各有 12 组，即 3 种裁剪位置 × 2 种纹理格式 × 2 种 Mask LOD。每种实心几何各有 4 组，即预通道开关 × 2 种颜色纹理格式。原始格式为 R8 Mask 和 RGBA8 颜色，压缩格式为 BC4 Mask 和 BC7 颜色（含 biome）。两套资源从相同的 CPU mip 链生成并预先上传。BC7 编码使用 mode 6。[微软格式参考](https://learn.microsoft.com/en-us/windows/win32/direct3d11/bc7-format-mode-reference)

CSV 的 alpha_test_pass 列用 base、both、pre_only、none 标记裁剪位置。instance_order 记录提交顺序。默认镜头下 forward 大致由近到远，reverse 使用完全相反的实例序列。在任一顺序下均可单独比较其他变量。

## 复现

在本目录运行：

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
.\build\Release\grass_bench.exe --verify --benchmark --csv my-run.csv
.\build\Release\grass_bench.exe --verify --benchmark --reverse-order --csv my-reverse.csv
```

`--verify` 回读四种方案的深度与两张 G-buffer，检查默认镜头覆盖率、开关预通道的可见性，以及两个实心模型的深度一致性。同深度片元在 LESS 和 EQUAL 下的覆盖顺序会不同，因此颜色和法线检查按像素总数设置容差，720p 各允许 100 个、1440p 各允许 400 个差异像素，深度与覆盖要求完全一致。仅预通道裁剪还会与双遍裁剪直接比较，强制要求深度和覆盖一致，并单独打印两张材质缓冲的差异像素数。同一深度值并不能唯一标识片元。压缩检查比较覆盖与已覆盖像素的 RGB 平均绝对误差。单独使用 `--preview` 会导出默认视图到工作目录的 grass-preview.ppm。`--warp` 显式使用软件光栅器，适合功能检查。

随附的 [default-hardware.csv](default-hardware.csv) 保留最初八组基线。本轮 RTX 3070 固定镜头测得的 64 组结果见[正序 CSV](expanded-hardware.csv) 和[反序 CSV](expanded-reverse.csv)，每组 48 个有效样本。[preview.jpg](preview.jpg) 为同一镜头的实际渲染截图。

## 720p 与 1440p 对照

固定镜头、16,128 簇和相同的实例顺序，在 RTX 3070 上用同一 Release 程序串行测了两个分辨率。每个分辨率各有 32 种配置 × 2 种提交顺序，每组 48 个有效 GPU 样本。[完整 128 行 CSV](resolution-comparison.csv)

下表采用 BC 压缩、关闭预通道，Masked 几何使用保覆盖率 mip。单位为草地 GPU 总耗时 P50（ms）。

| 几何与着色 | 720p 正序 | 1440p 正序 | 1440p 反序 |
|---|---:|---:|---:|
| 交叉草卡 | 0.101 | 0.260 | 0.321 |
| 紧边叶片网格 | 0.209 | 0.260 | 0.327 |
| 实心叶片 + Albedo | 0.227 | 0.289 | 0.345 |
| 实心叶片 + biome | 0.228 | 0.288 | 0.347 |

像素数增加 4 倍时，交叉草卡耗时增加到 2.57 倍，紧边网格增加到 1.25 倍。1440p 下两种几何的正序耗时相同。交叉草卡在 1440p 正序、关闭预通道、固定 LOD 0 时，从原始纹理换到 BC 使耗时从 0.507 降至 0.331 ms；采用保覆盖率 mip 后对应值为 0.262 和 0.260 ms。BC 草卡开启预通道、仅在深度遍裁剪时约 0.352 ms，双遍裁剪约 0.353 ms。以上为当前几何、镜头和草地 pass 的实测，不含后续光照。

复测 1440p：

```powershell
.\build\Release\grass_bench.exe --1440p --verify --benchmark --csv my-1440p.csv
.\build\Release\grass_bench.exe --1440p --verify --benchmark --reverse-order --csv my-1440p-reverse.csv
```

## GPU 实例剔除与组内排序

双击 [instance-sort-1440p.cmd](instance-sort-1440p.cmd) 或用 `--instance-sort` 进入本实验。G 在三条路径间切换，O 轮换原始 Z 行、反序和固定种子打乱的实例布局。每种布局使用相同的世界空间 transform 和 bounds 集合。B 锁定相机与输入布局，随机交错测试四种草、预通道开关和三条路径。每轮预热 8 帧、采 16 帧，共 9 轮。实验默认 BC 压缩，Masked 草使用保覆盖率 mip，开启预通道时仅在预通道裁剪。

| 路径 | GPU 操作 |
|---|---|
| direct | VS 直接按区间读取 StructuredBuffer 中的实例数据，绘制区间内所有实例 |
| cull | 每个 64 线程组读取一段连续 ID，根据世界空间包围球做六面视锥剔除。每个非空组用一次全局原子操作预留输出区间，按 lane 顺序写入可见 ID |
| cull_sort64 | 同样的剔除与分配，使用 groupshared bitonic sort 按包围球中心的视深度递增写入，同深度按 ID 排序。组与组之间的顺序取决于原子预留顺序 |

剔除路径用 GPU 生成的实例数执行 DrawIndexedInstancedIndirect。Prepass 和 G-buffer 共用同一帧的可见 ID，不重复 dispatch。此实验测视锥剔除，草丛之间的遮挡交给绘制时的深度测试。VS 从同一个记录里读取变换和材质参数。每个视锥测试使用记录中的世界空间包围球。

`--range FIRST COUNT` 以当前布局中的连续 ID 为输入，支持不对齐的起点和不足一组的末尾。`--verify` 对照 CPU 视锥测试和 GPU 输出的 ID 集合，检查间接绘制参数、各组 ID 的连续性与组内顺序，并将深度、覆盖与直接绘制逐像素比较。检查还包含非零起点的 117 个实例和空区间。

```powershell
.\build\Release\grass_bench.exe --instance-sort --1440p --verify --benchmark --csv sort-forward.csv
.\build\Release\grass_bench.exe --instance-sort --1440p --shuffle --verify --benchmark --csv sort-shuffled.csv
.\build\Release\grass_bench.exe --instance-sort --range 4099 5001 --verify
```

[RTX 3070 完整结果](instance-sort-results.csv) 含 720p 与 1440p、三种输入布局、四种几何材质、Prepass 开关、三条路径。每组 144 个有效样本。cs_p50_ms 包含重置间接参数、剔除、可选的排序及切换到绘制的开销。grass_p50_ms 是草地绘制时间；end_to_end_p50_ms 与 end_to_end_p95_ms 从重置参数前计到最后一次草地 draw 后。direct 只计直接绘制。请用端到端数据判断排序收益，各分段中位数相加可能与总中位数稍有不同。
本次默认镜头从 16,128 个输入中保留 10,664 个。48 对匹配配置中，组内排序的端到端 P50 有 47 对更高、1 对相同。以 1440p、交叉草卡、关闭 Prepass、打乱输入为例，绘制 P50 从 0.3144 降到 0.3133 ms，端到端 P50 从 0.3236 增到 0.3256 ms。每组只改变自己连续输出区间内的顺序。不同组之间的遮挡和原子分配顺序仍影响结果。

## 最远 200 米的草

`--grass-distance N` 接受 1–200 的整数，自动启用 GPU 实例剔除。固定的 400.64 × 400.64 米草地含 1,567,504 簇，格距 0.32 米。距离取相机到草簇中心的水平距离，同时对包围球做视锥测试。相机远裁面为 240 米。移动到场地边缘时可以看到种植边界。

```powershell
.\build\Release\grass_bench.exe --1440p --grass-distance 200 --verify --benchmark --csv my-200m.csv
```

四种草地表示分别测试 Prepass 开关和 64 实例组内排序开关，共 16 组。每组分三轮采集，共 48 帧。距离实验统一使用 BC 压缩和完整几何密度，Masked 草使用保覆盖率 mip，开启 Prepass 时仅在深度遍裁剪。GPU 每帧扫描整个输入缓冲。树写入深度，但计时范围只包含草地剔除及绘制。各 CSV 的 `draw_instances` 为剔除后提交的草簇数。

RTX 3070，2560 × 1440，默认相机和树木，按 Z 行排列。下列时间是 GPU 端到端 P50，单位 ms，使用视锥与距离剔除，关闭组内排序。

| 表示 | 50 m，无 Prepass | 100 m，无 Prepass | 200 m，无 Prepass | 200 m，有 Prepass |
|---|---:|---:|---:|---:|
| 交叉草片 + Mask | 0.43 | 0.62 | 1.36 | 2.32 |
| 裁边网格 + Mask | 0.54 | 1.23 | 4.25 | 7.57 |
| 实心草叶 + Albedo | 0.60 | 1.44 | 5.55 | 10.80 |
| 实心草叶 + biome | 0.59 | 1.44 | 5.63 | 10.75 |

三个距离分别提交 19,780、78,320 和 311,660 簇。200 米时，每遍交叉草片提交 187 万个三角形，实心草叶提交 2,805 万个。此实验使用固定密度和几何细节，未计入草的风动、阴影及全屏延迟光照。原始数据见 [50 m](distance-50-1440p.csv)、[100 m](distance-100-1440p.csv)、[200 m](distance-200-1440p.csv) 和 [200 m 打乱输入](distance-200-shuffled-1440p.csv)。
