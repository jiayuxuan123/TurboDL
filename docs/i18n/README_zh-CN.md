# TurboDL

> 高性能多线程下载引擎 SDK 与共享 **C++20 原生内核**（Windows x64、Linux x64 与 Android 四架构），核心 JVM 模块无 Android 或插件框架依赖，配套跨平台原生 CLI 与独立 JVM 命令行。

[![License](https://img.shields.io/badge/license-MIT-blue.svg)](../../LICENSE)

**最新版本、安装包与完整更新日志**：[GitHub Releases](https://github.com/jiayuxuan123/TurboDL/releases) · **官网**：[turbodl.yunl.us.ci](https://turbodl.yunl.us.ci/)

**语言：** [English](../../README.md) · 简体中文 · [繁體中文](README_zh-TW.md) · [日本語](README_ja.md) · [한국어](README_ko.md) · [Deutsch](README_de.md)

TurboDL 是一个从零编写的通用多线程下载引擎。它仅借鉴成熟下载器（aria2、IDM/XDM、axel、Persepolis、Motrix、ab-download-manager）的架构与算法思想，**未复制任何源码**，基于宽松的 **MIT（附插件生态与贡献准入追加条款）** 协议开源，可自由用于开源或商业项目。

## 核心架构与特性

- **TurboCore v2 共享 C++20 原生内核**：Windows x64、Linux x64 与 Android 四架构（`arm64-v8a` / `armeabi-v7a` / `x86_64` / `x86`）共用同一份原生数据平面；采用零分配异步写盘队列、Slab 缓冲复用与分层内存预算，高并发常驻内存压低至约 12 MiB 量级。
- **按偏移定位直写（零合并等待）**：HTTP Range 并发分片直接按精确偏移写入目标文件，不产生数百个临时小文件，消除下载到 99% 卡在合并的问题。
- **零屏障 `.tdj` 断点日志与完整性核验**：持续记录已落盘偏移，暂停、强杀进程或重启后快速校验恢复并大幅压低重传量；支持 `expectedSha256` 终态校验与可信摘要下的区块级精准修复（`tdl-vnext repair`）。
- **解耦式自适应并发与背压收敛**：将「慢启动」与「吞吐自适应」彻底拆离，由宿主决定并发上限策略；服务端 `429`/`503` 背压始终优先，并配合 ETA 尾段接管消除慢连接拖尾。
- **多协议原生承载**：原生支持 HTTP/1.1、HTTP/2、HTTP/3 (QUIC)、FTP/SFTP、HLS/DASH（含 AES-128 解密与字节范围）、BitTorrent/磁力与 Metalink。
- **纯 Kotlin/JVM SDK 与按需惰性化**：`turbodl-core` 可独立嵌入 JVM/Android 宿主，零插件依赖；宿主使用原生引擎路径时不会初始化冗余的旧 JVM 线程池。
- **多源镜像优选与任务级策略**：支持 `DownloadRequest.mirrors` 测速路由与跨源敏感头隔离；支持通过不可变 `TaskTransferPolicy` 为单任务独立指定分片策略、并发上限与背压分组。

## 引擎能力与主要配置

| 能力 | 配置项 |
|---|---|
| 全局速度限制 | `globalSpeedLimitBytesPerSec`（令牌桶，`0` = 不限速） |
| 单任务连接上限 | `maxConnectionsPerTask`（原生 HTTP 最高 512；JVM 核心 1..256） |
| 并发任务数 | `maxConcurrentTasks`（1..64） |
| 全局连接总预算 | `maxTotalConnections`（`0` = 不限） |
| 终态 SHA-256 校验 | `DownloadRequest.expectedSha256` |
| 最大重试与尾段托管 | `maxRetries` / `dynamicSegmentation` / `tailAssist` |
| 代理与 DNS | `proxy = Direct / System / Manual / Pac`、`dns = System / StaticHosts / DoH` |
| 备用镜像源 | `DownloadRequest.mirrors` |
| 严格断点校验策略 | `UnverifiableResumePolicy.FAIL` |

## 快速开始

从 [GitHub Releases](https://github.com/jiayuxuan123/TurboDL/releases) 下载所需版本的 `TurboDL-v<version>-mavenLocal.zip` 解压到 `~/.m2/repository`（或在源码根目录执行 `./gradlew :turbodl-core:publishToMavenLocal`），然后在宿主项目中引入对应 `<version>` 依赖：

```kotlin
dependencies {
    implementation("dev.turbodl:turbodl-core:<version>")
}
```

```kotlin
import dev.turbodl.core.*
import java.io.File

val client = TurboClient(
    TurboConfig(
        maxConnectionsPerTask = 16,
        globalSpeedLimitBytesPerSec = 0,
        dynamicSegmentation = true,
        proxy = ProxyMode.Direct,
        dns = DnsMode.System,
    )
)

val id = client.submit(
    DownloadRequest(
        url = "https://example.com/big.zip",
        destination = File("big.zip"),
    )
)

val result = client.await(id) // Result<File>
client.shutdown()
```

## 命令行（原生 CLI 与独立 JVM JAR）

从 [GitHub Releases](https://github.com/jiayuxuan123/TurboDL/releases) 获取多平台原生包 `TurboDL-v<version>-polyglot-local.zip`、Linux 包（`.tar.gz` / `.deb`）或独立 `turbodl-cli-all.jar`（需要 Java 17+）：

```bash
# 原生 C++20 命令行
tdl-vnext --version
tdl-vnext <url> -o out.bin -c 16
tdl-vnext repair <url> -o out.bin --sha256 <64位哈希>

# 独立 JVM CLI（支持 NDJSON 事件流与批量任务）
java -jar turbodl-cli-all.jar <url> -o out.bin -c 16
java -jar turbodl-cli-all.jar <url> --json
java -jar turbodl-cli-all.jar --batch tasks.txt --jobs 4
```

## 模块结构

- `turbodl-core`：核心下载引擎 SDK（独立可用，零插件框架依赖）。
- `turbodl-native`：JVM / Android 对接共享 C++20 原生核心的 JNI 桥接层。
- `native/engine` + `native/launcher`：共享 C++20 原生引擎核心（Windows x64、Linux x64、Android 四架构）与跨平台启动器。
- `turbodl-cli`：独立命令行工具（`fatJar`），支持批量任务与 NDJSON 输出。
- `turbo-plugin-runtime`：可选插件运行时内核（生命周期、清理、事件总线、服务注册表、扩展点、版本握手与诊断）。
- `turbo-plugin-bootstrap`：可选基础装配模块。
- `turbo-plugin-hls`：可选 JVM HLS 点播协议插件。
- `turbo-plugin-js`：可选 JavaScript 插件加载器（内嵌 QuickJS，每脚本独立沙箱）。
- `turbo-plugin-parser`：可选平台链接解析插件（微博、小红书、Pixiv，不持有凭证）。
- `demo`：可运行集成示例。

## 构建与测试

```bash
./gradlew test                 # 运行全部 JVM 模块测试
./gradlew :turbodl-cli:fatJar  # 构建独立命令行 JAR
```

## 插件文档、贡献准入与许可

- [插件接入教程](../plugins/README.md) · [开发规范](../plugins/CONVENTION.md) · [插件市场](../plugins/MARKET.md) · [JavaScript 插件](../../turbo-plugin-js/README.md)
- 开源协议：[MIT License](../../LICENSE)（附插件生态与第 5 条 AI 协作准入追加条款；详见 [CLAUDE.md](../../CLAUDE.md) 与 [CONTRIBUTING.md](../../CONTRIBUTING.md)）。
