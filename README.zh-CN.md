# Rats Search Adv

[English](README.md) · **简体中文**

Rats Search Adv 是 **Rats Search** 的分支项目。它是一款内置种子下载客户端的 BitTorrent 搜索工具，保留了 DHT 索引、基于 Manticore 的全文检索、节点搜索，以及 Qt 桌面和无界面运行模式。

原始仓库是 [DEgITx/rats-search](https://github.com/DEgITx/rats-search)，目前上游项目位于 [librats/rats-search](https://github.com/librats/rats-search)。本分支在 [MikiyaKkt/rats-search-DEV](https://github.com/MikiyaKkt/rats-search-DEV) 维护，使用独立的[版本号](VERSION)、[更新日志](CHANGELOG.md)和[发布渠道](https://github.com/MikiyaKkt/rats-search-DEV/releases)。

## 本分支的主要改进

| 功能 | Rats Search Adv 的改动 |
| --- | --- |
| 高级检索 | 改进中文等连续文字的匹配，支持引号精确短语、空格分词和可选的错字匹配。搜索文件时，所有条件必须命中同一路径。[搜索说明](docs/MANUAL.md#searching-torrents-and-files) |
| 搜索响应 | 桌面、API 和节点检索在后台执行。桌面只接收当前请求的远程结果，并只向支持查询 ID 的节点发起请求。应用仍可应答旧版客户端发出的兼容查询。[检索计划与验证](docs/SEARCH_EXECUTION_PLAN.md) |
| 种子库 | v1.3.0 支持从 `.torrent` 文件、文件夹和磁力链接批量导入。可浏览本地种子、查看文件清单，以及单独或批量排除和恢复种子。[种子库指南](docs/MANUAL.md#importing-torrents) |
| 内容模式 | v1.3.0 默认在桌面搜索和种子库隐藏成人内容。在三秒内连续点击搜索栏左侧图标五次可显示模式选择器。[内容模式说明](docs/MANUAL.md#adult-content-modes) |
| 收藏管理 | 可多选结果并批量收藏，按文件夹管理收藏，在检索中隐藏已收藏项。支持按所选项目、当前文件夹或全部收藏导出 JSON 或 Excel，可附带文件列表和收藏时间。[收藏说明](docs/MANUAL.md#organizing-and-exporting-favorites) |
| 数据目录迁移 | 可在存储设置中立即迁移，或安排下次启动时迁移。应用暂停索引和下载，确认复制后的数据库可打开再切换，原目录保留为备份。[迁移说明](docs/MANUAL.md#moving-the-data-directory) |
| 下载控制 | 支持选择下载文件、调整队列和带宽限制、设置每周限速计划以及配置做种目标。[下载说明](docs/MANUAL.md#s3-advanced-controls) |
| 索引性能 | 可调节并发元数据请求数、待处理任务上限和数据库批次大小。[索引器说明](docs/MANUAL.md#crawler-concurrency) |

## 下载与使用

在本分支的发布页下载 [Rats Search Adv v1.3.0](https://github.com/MikiyaKkt/rats-search-DEV/releases/tag/v1.3.0-adv.1)。

| 平台 | v1.3.0 安装包 |
| --- | --- |
| Windows x64 | `*-setup.exe` 安装包或便携 `.zip`。便携包解压后运行 `RatsSearch.exe`。 |
| Linux x64 | `.AppImage` |
| macOS Apple Silicon | `.dmg` |

软件显示名称为 **Rats Search Adv**。可执行文件沿用 `RatsSearch`（Windows 为 `RatsSearch.exe`），从本分支的 v1.1.0 升级可继续使用原默认数据目录和设置。旧索引可能在首次启动时重建。[索引升级说明](docs/MANUAL.md#searching-torrents-and-files)

输入 `电影` 可查找连续中文词，`电影 1080p` 要求同时匹配两个条件，`"Ubuntu Linux"` 用于精确短语。启用「模糊查找」可补充单个字符有误的匹配项。

加上 `--console` 可在无界面模式下运行。用 `--data-dir <path> --no-remember-data-dir` 可指定独立数据目录，避免覆盖已记住的目录。[服务器配置](docs/SERVER.md) · [REST 与 WebSocket API](docs/API.md)

## 从源码构建

下面的命令需要支持 C++17 的编译器、CMake 3.16 或更新版本、含 WebSockets 和 LinguistTools 的 Qt 6，以及 Ninja。发布工作流使用 Qt 6.10.1。Windows 下可在要构建的源码目录运行 `build-windows.cmd -Release`，构建、测试并生成带版本号的便携 ZIP。[Windows 构建说明](docs/BUILD_WINDOWS.md)

以下命令检出 v1.3.0 源码和对应的子模块版本。

```bash
git clone --branch v1.3.0-adv.1 --recurse-submodules https://github.com/MikiyaKkt/rats-search-DEV.git
cd rats-search-DEV
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DRATS_SEARCH_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

可执行文件或 macOS 应用包位于 `build/bin/`。构建默认使用仓库固定的 librats 子模块。[子模块来源](.gitmodules)

## 反馈与许可证

Rats Search Adv 的问题请提交到[本分支 Issues](https://github.com/MikiyaKkt/rats-search-DEV/issues)。原版项目相关问题请查看[上游仓库](https://github.com/librats/rats-search)。

感谢 Alexey Kasyanchuk（DEgITx）和上游贡献者。本项目采用 [MIT 许可证](LICENSE)。
