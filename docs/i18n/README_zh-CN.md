# TurboDL

当前维护版本 **0.6.0**。本版将共享 C++20 原生内核升级为双通道异步 I/O 架构，内置自适应 BDP 爬坡并发与原生损坏/中断文件就地修复（`tdl-vnext repair`），并修复本地代理路由拦截问题（实测真实公网大文件提速 2.6×）。云取 2.8.8 的 Windows 和 Android 共用同一版原生核心。详见 [0.6.0 更新日志](../../engineering/maintenance/RELEASE-0.6.0.md)。

> 高性能多线程下载引擎 SDK —— 核心为纯 Kotlin/JVM（无 Android 或插件框架依赖），同时提供共享 **C++20 原生内核**（Windows x64 与 Android 四架构）以及跨平台 Zig 启动器。

[![License](https://img.shields.io/badge/license-MIT-blue.svg)](../../LICENSE)

**语言：** [English](../../README.md) · 简体中文 · [繁體中文](README_zh-TW.md) · [日本語](README_ja.md) · [한국어](README_ko.md) · [Deutsch](README_de.md)

**官网：**[turbodl.yunl.us.ci](https://turbodl.yunl.us.ci/) —— 下载、工程手册、插件开发指南、更新日志

TurboDL 是一个从零编写的多线程下载内核。它只参考了业界成熟下载器（aria2、IDM/XDM、axel、Persepolis、Motrix、ab-download-manager）的架构与算法思想，**未复制任何源码**，以宽松的 **MIT（附插件生态追加条款）** 协议发布，可自由用于开源或商业项目。

## 核心特性

- **按偏移定位直写（零合并等待）**：HTTP Range 并发分片直接按精确偏移写入目标文件，不产生数百个临时小文件，也消除下载到 99% 卡在合并的问题。
- **ETA 收尾接管与动态分片**：按各连接 EWMA 速率预测剩余时间，空闲连接接管最慢分片尾部；收尾交接边界受保护，旧写入不会覆盖新连接负责的区间。
- **单次扫描断点续传与完整性核验**：分片进度原子落盘并带文件身份检查，原生内核在一次有序扫描中完成分块校验与进度重建；传入 `expectedSha256` 可在完成前流式校验 SHA-256。
- **多源镜像优选与容错**：通过 `DownloadRequest.mirrors` 传入备用镜像，引擎自动测速路由、故障切换，并拦截大小不一致的源站；跨源重定向不泄露敏感请求头。
- **失败归因与克制自适应**：每个分片独立记录失败原因，被其他分片打断的请求不消耗自身重试预算；仅在服务端 429/503 背压或稳定吞吐窗口证明冗余时才收敛并发。
- **全局资源预算**：FIFO 原子任务槽与 `maxTotalConnections` 全局连接上限，防止多任务同时拉爆宿主与路由连接数；支持任务级不可变策略 `TaskTransferPolicy`。
- **共享 C++20 原生核心与多平台 CLI**：除纯 JVM SDK 外，提供与云取 2.8.8 共用的 C++20 原生核心（HTTP/1.1/2/3、FTP/SFTP、HLS/DASH、BT/磁力、就地续传修复）与跨平台 Zig 启动器。

## 引擎能力与主要配置

| 能力 | 配置项 |
|---|---|
| 全局速度限制 | `globalSpeedLimitBytesPerSec`（令牌桶，0 = 不限速） |
| 单任务连接上限 | `maxConnectionsPerTask`（1..256） |
| 并发任务数 | `maxConcurrentTasks`（1..64） |
| 全局连接总预算 | `maxTotalConnections`（0 = 不限） |
| 终态 SHA-256 校验 | `DownloadRequest.expectedSha256` |
| 最大重试次数 | `maxRetries`（0..50） |
| 动态分片与收尾托管 | `dynamicSegmentation` / `tailAssist` |
| 代理 | `proxy = Direct / System / Manual(HTTP,SOCKS,鉴权) / Pac(url)` |
| DNS | `dns = System / StaticHosts / DoH(url)` |
| 备用镜像源 | `DownloadRequest.mirrors` |
| 忽略 SSL（调试用） | `trustAllCerts` |

## 快速开始

从 Release 下载 `TurboDL-v0.6.0-mavenLocal.zip` 解压到 `~/.m2/repository`（或在源码根目录执行 `./gradlew :turbodl-core:publishToMavenLocal`），然后在宿主项目中引入依赖：

```kotlin
dependencies {
    implementation("dev.turbodl:turbodl-core:0.6.0")
}
```

```kotlin
import dev.turbodl.core.*
import java.io.File

val client = TurboClient(
    TurboConfig(
        maxConnectionsPerTask = 16,
        globalSpeedLimitBytesPerSec = 0,
        adaptiveConcurrency = true,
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

## 命令行（原生启动器与独立 JVM JAR）

从官网下载页获取多平台包 `TurboDL-v0.6.0-polyglot-local.zip` 或独立可执行包 `turbodl-cli-all.jar`（需要 Java 17+）：

```bash
# 多平台原生命令行
turbodl --version
turbodl <url> -o out.bin -c 16

# 独立 JVM CLI（支持已知大小跳过探测、NDJSON 事件流与批量任务）
java -jar turbodl-cli-all.jar <url> -o out.bin -c 16
java -jar turbodl-cli-all.jar <url> --known-size 32241380 -c 32 --json
java -jar turbodl-cli-all.jar --batch tasks.txt --jobs 4
```

## 模块结构

- `turbodl-core`：核心下载引擎 SDK（独立可用，零插件框架依赖）。
- `turbodl-native`：JVM / Android 对接共享 C++20 原生核心的桥接层。
- `native/engine` + `native/launcher`：共享 C++20 原生引擎核心（Windows x64 DLL 与 Android 四架构 `.so`）以及跨平台 Zig 启动器。
- `turbodl-cli`：独立命令行工具（`fatJar`），支持批量任务与 NDJSON 输出。
- `turbo-plugin-runtime`：可选插件运行时内核（生命周期、清理、事件总线、服务注册表、扩展点、版本握手与诊断）。
- `turbo-plugin-bootstrap`：可选基础装配模块。
- `turbo-plugin-hls`：可选 JVM HLS 点播协议插件（支持并发分片、AES-128 解密与字节范围，明确拒绝直播与 DRM）。
- `turbo-plugin-js`：可选 JavaScript 插件加载器（内嵌 QuickJS，每脚本独立 runtime 与 context）。
- `turbo-plugin-parser`：可选平台链接解析插件（微博、小红书、Pixiv，不持有凭证）。
- `demo`：可运行集成示例。

## 构建与测试

```bash
./gradlew test                 # 运行全部 JVM 模块测试
./gradlew :turbodl-cli:fatJar  # 构建独立命令行 JAR
```

## 插件文档与许可

- [插件接入教程](../plugins/README.md) · [开发规范](../plugins/CONVENTION.md) · [插件市场](../plugins/MARKET.md) · [JavaScript 插件](../../turbo-plugin-js/README.md)
- 开源协议：[MIT License](../../LICENSE)（附插件生态追加条款）。
