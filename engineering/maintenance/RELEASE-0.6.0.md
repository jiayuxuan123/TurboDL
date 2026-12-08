# TurboDL 0.6.0

本版对共享 C++20 原生下载核心进行了底层吞吐、协议路由与完整性修复全面升级：

- **双通道异步写盘引擎（Dual-Lane Async I/O）**：将 SQLite WAL 元数据写入与并发 `pwrite64` / `OVERLAPPED WriteFile` + `xxHash64` 数据落盘彻底解耦，移除下载中途阻塞式 `fsync`，大幅降低高并发下磁盘队列延迟。
- **真实公网提速 2.6×（智能 HTTP 策略 + 缓冲区调优）**：`auto` 协议模式在多连接场景下自动优选多 socket HTTP/1.1，避免 HTTP/2 单连接队头阻塞；`CURLOPT_BUFFERSIZE` 与双缓冲块提升至 512 KiB / 1 MiB，配合 2 MiB `SO_RCVBUF`、32 MiB 自适应大分片与非抖动尾段托管。同分钟公网 A/B 实测：TUNA 155 MB 从 `2.05 MB/s` 提升至 `5.34 MB/s`（2.60×），Aliyun 单连接限速镜像达 `3.68 MB/s`（相对 curl 提升 20.4×）。
- **内置自适应 BDP 爬坡并发（`TD_TRANSFER_AUTO_CONCURRENCY`）**：根据实测吞吐与 429/503 背压自动调整实际并发度，既跑满带宽又不滥开无效连接；同时支持 `TD_TRANSFER_SKIP_FINAL_HASH`（无预期 SHA-256 时跳过终态重读整文件）以消除 99% 收尾卡顿。
- **修复本地代理路由拦截**：`socket_cb` 在严格校验目标 URL 防 SSRF 的前提下，允许连接用户显式配置的本地代理端口（如 `127.0.0.1:7897`），代理直连零额外参数即可满速跑通（GitHub 32.6 MB 实测 `2.58 MB/s`，较旧版 3.04×）。
- **原生残缺/损坏文件就地修复（`td_repair_file` / `tdl-vnext repair`）**：零 JVM 依赖原生 CLI 新增 `repair` 子命令，支持头尾指纹核验、清理尾部零洞与原位 Range 续传修复；默认交互终端进度条，非交互/脚本自动保持 JSONL 兼容。
- **全量原生回归验证**：109/109 项 C++20 原生与 JNI 测试全部通过。

本版共享 C++20 原生内核（Windows x64 + Android 四架构）与 **云取（YunGet）2.8.8** 逐字节一致。
