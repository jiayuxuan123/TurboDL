# TurboDL

> High-performance multi-threaded download engine SDK & shared C++20 native core (`turbodl_engine.dll` / Linux `libturbodl_engine.so` / Android 4-ABI `libturbodl_engine.so`), paired with a pure Kotlin/JVM core (zero Android or plugin dependencies) and cross-compiled native CLI launchers.

[![License](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

**Latest release, binaries & changelog:** [GitHub Releases](https://github.com/jiayuxuan123/TurboDL/releases) · **Website:** [turbodl.yunl.us.ci](https://turbodl.yunl.us.ci/)

**Languages:** English · [简体中文](docs/i18n/README_zh-CN.md) · [繁體中文](docs/i18n/README_zh-TW.md) · [日本語](docs/i18n/README_ja.md) · [한국어](docs/i18n/README_ko.md) · [Deutsch](docs/i18n/README_de.md)

**Engineering docs:** [Performance ledger](PERF.md) · [Industrial roadmap](engineering/industrial/ROADMAP.md) · [Risk register](engineering/industrial/RISK_REGISTER.md) · [Plugin guide](docs/plugins/README.md) · [Contributing](CONTRIBUTING.md)

TurboDL is a download core written from scratch. It **only draws on the architectural and algorithmic ideas** of mature download managers (aria2, IDM/XDM, axel, Persepolis, Motrix, ab-download-manager) **without copying any of their source code**, and is released under the permissive **MIT License (with supplemental terms)**, free to use in open-source or commercial projects.

---

## Architecture & Core Capabilities

- **TurboCore v2 native C++20 data plane**: shared across Windows x64, Linux x64, and Android (`arm64-v8a`, `armeabi-v7a`, `x86_64`, `x86`) with zero-allocation async write queues, slab buffer recycling, and tiered connection memory budgets — keeping high-concurrency resident memory compact (~12 MiB class) instead of scaling linearly with connection count.
- **Positional direct writes (no merge phase)**: HTTP Range segments write directly at their final file offsets, eliminating temporary part concatenation and "stuck at 99%" stalls.
- **Zero-barrier `.tdj` resume journal & integrity verification**: continuous offset checkpointing survives pause, process kill, and restarts with minimal re-transfer. Validates `ETag` / `Last-Modified` / `Content-Range`, supports `expectedSha256` final verification, and performs targeted block-level repair when a trusted digest is available.
- **Host-controlled adaptive concurrency & backpressure**: configured connection counts act as a ceiling. Slow start and throughput-based adaptation are decoupled; HTTP `429`/`503` backpressure always takes priority, and ETA-based tail assist prevents slow connections from dragging out completion.
- **Multi-protocol native coverage**: HTTP/1.1, HTTP/2, HTTP/3 (QUIC), FTP/SFTP, HLS/DASH (including AES-128 & byte-range), BitTorrent/magnet, Metalink, and in-place repair (`tdl-vnext repair`).
- **Pure Kotlin/JVM SDK + lazy JVM fallback**: `turbodl-core` runs standalone with zero Android or plugin dependencies; when the native C++20 engine is used via `turbodl-native`, the legacy JVM OkHttp pool stays uninitialized to save host memory.
- **Multi-source mirrors & per-task policy**: `DownloadRequest.mirrors` routes segments across verified mirrors with size/header isolation; `TaskTransferPolicy` snapshots per-task segment size, block size, slow start, adaptive mode, and backpressure group without mutating global `TurboConfig`.

## Release Artifacts

Check [GitHub Releases](https://github.com/jiayuxuan123/TurboDL/releases) for the latest `<version>` and SHA-256 checksums:

- **Native polyglot archive** (`TurboDL-v<version>-polyglot-local.zip`): Windows x64 (`turbodl_engine.dll`, `tdl-vnext.exe`, `turbodl.exe`), Linux x64 (`libturbodl_engine.so`, `tdl-vnext`), Android 4-ABI (`libturbodl_engine.so`), C ABI header (`engine.h`), and JVM JNI bindings.
- **Linux packages**: `TurboDL-v<version>-linux-x64.tar.gz` and `TurboDL-v<version>-linux-x64.deb`.
- **Offline Maven bundle** (`TurboDL-v<version>-mavenLocal.zip`) and individual module JAR/POM/module artifacts for `turbodl-core`, `turbo-plugin-*`, and `turbodl-cli-all.jar`.

## Key Configuration (`TurboConfig` & `TaskTransferPolicy`)

| Capability | Config field |
|---|---|
| Global speed limit | `globalSpeedLimitBytesPerSec` (token bucket, `0` = unlimited) |
| Per-task connection ceiling | `maxConnectionsPerTask` (native HTTP up to 512; JVM core 1..256) |
| Concurrent tasks | `maxConcurrentTasks` (1..64) |
| Global connection budget | `maxTotalConnections` (`0` = unlimited) |
| Final SHA-256 check | `DownloadRequest.expectedSha256` (optional 64-hex digest) |
| Retries & dynamic tail assist | `maxRetries`, `dynamicSegmentation`, `tailAssist` |
| Adaptive concurrency & slow start | `adaptiveConcurrencyMode`, `slowStart`, `slowStartInitial` |
| Proxy & DNS | `proxy = Direct / System / Manual / Pac`, `dns = System / StaticHosts / DoH` |
| Mirror sources | `DownloadRequest.mirrors` (speed-weighted routing + failover) |
| Resume policy | `UnverifiableResumePolicy.FAIL` (opt-in strict resume verification) |

## Quick Start (Kotlin / JVM / Android)

Check out the desired release tag (or extract `TurboDL-v<version>-mavenLocal.zip` into `~/.m2/repository`) and publish locally with JDK 17+:

```sh
./gradlew :turbodl-core:publishToMavenLocal
```

Add `mavenLocal()` and `mavenCentral()` to your host repositories, then declare the dependency using the release `<version>` you installed:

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

scope.launch {
    client.events.collect { event ->
        when (event) {
            is TurboEvent.Progress -> println("${event.progress.percent}%  ${event.progress.speedBytesPerSec} B/s")
            is TurboEvent.Completed -> println("done: ${event.file}")
            is TurboEvent.Failed -> println("failed: ${event.reason}")
            else -> {}
        }
    }
}

val result = client.await(id) // Result<File>
client.shutdown()
```

For per-task overrides (segment size, block size, adaptive mode, per-host cap, backpressure group), build an immutable `TaskTransferPolicy` and call `client.submitWithPolicy(request, policy)`.

## Command Line

### Native CLI (`tdl-vnext` / `turbodl`)

```bash
tdl-vnext --version
tdl-vnext <url> -o out.bin -c 16
tdl-vnext repair <url> -o out.bin --sha256 <64-hex>
```

### Standalone JVM CLI (`turbodl-cli`)

```bash
./gradlew :turbodl-cli:fatJar
java -jar turbodl-cli/build/libs/turbodl-cli-all.jar <url> -o out.bin -c 64
java -jar turbodl-cli/build/libs/turbodl-cli-all.jar <url> --json
java -jar turbodl-cli/build/libs/turbodl-cli-all.jar --batch tasks.txt -c 64 --jobs 4
```

- Exit codes: `0` success, `1` download failed, `2` usage error.
- `--json` emits machine-readable NDJSON events (`start`/`progress`/`completed`/`failed`) for scripts and agents.
- An npm wrapper (`@turbodl/cli`, source in [`npm/cli`](npm/cli)) is also available for `npx @turbodl/cli <url> --json` (requires Java 17+).

## Build & Test

```bash
./gradlew test        # compile + run all JVM module unit/integration tests
```

## Modules

- `turbodl-core`: standalone pure Kotlin/JVM download engine SDK (no plugin-framework dependency).
- `turbodl-native`: JVM/Android JNI bridge for the shared C++20 native engine (`turbodl_engine`).
- `native/engine` + `native/launcher`: shared C++20 TurboCore v2 native engine (Windows x64, Linux x64, Android 4-ABI) and cross-compiled native launchers.
- `turbodl-cli`: standalone command-line tool (`fatJar`) with batch mode and NDJSON event output.
- `turbo-plugin-runtime`: **optional** plugin runtime kernel (lifecycle, disposer, event bus, service registry, extension points, version handshake, diagnostics).
- `turbo-plugin-bootstrap`: **optional** one-click wiring for base plugins.
- `turbo-plugin-hls`: **optional** JVM HLS VOD protocol adapter plugin (AES-128, byte-range; explicit failure on live/DRM).
- `turbo-plugin-js`: **optional** QuickJS-backed JavaScript plugin loader (one isolated runtime/context per script, sandboxed capabilities). See [`turbo-plugin-js/README.md`](turbo-plugin-js/README.md).
- `turbo-plugin-parser`: **optional** link-parser plugin (Weibo, Xiaohongshu, Pixiv; holds no credentials).
- `demo`: runnable Kotlin integration examples (`./gradlew :demo:run --args="all"`).

## Plugin Framework (Optional)

TurboDL works standalone as `turbodl-core` and optionally as a plugin host (`runtime → core`, never the reverse), guarded by a versioned public API (`ApiVersion` `1.0.0`) load-time handshake.

Plugin documentation:
- [Plugin authoring guide](docs/plugins/README.md)
- [Development Convention](docs/plugins/CONVENTION.md)
- [Plugin Market](docs/plugins/MARKET.md)
- [Manifest schema](docs/plugins/turbodl-plugin.schema.json)

## Design Notes & Acknowledgements

TurboDL's design draws on the ideas of mature open-source downloaders (ideas only, **no source copied**):
[aria2](https://github.com/aria2/aria2), [Xtreme Download Manager](https://github.com/subhra74/xdm), [axel](https://github.com/axel-download-accelerator/axel), [Persepolis](https://github.com/persepolisdm/persepolis), [Motrix](https://github.com/agalwood/Motrix), [ab-download-manager](https://github.com/amir1376/ab-download-manager).

AI collaboration acknowledgements: maintained in collaboration with **DeepSeek**, **ChatGPT**, and **Gemini**.

## License

[MIT License](LICENSE), with supplemental terms covering:
1. **Plugin ecosystem** — clarifying that plugins are independent works, may be licensed freely, and are not considered derivative works merely by interacting through public APIs / extension points.
2. **AI tooling & contribution policy (Clause 5)** — welcoming human contributions and approved collaboration tools (DeepSeek, ChatGPT, Gemini) while explicitly declining participation, code generation, review, refactoring, or contributions from Anthropic Claude, Claude Code, or Claude-based agents. This governs official repository contribution admission only and does **not** restrict downstream users under the MIT License.

See [LICENSE](LICENSE), [docs/legal/TERMS.md](docs/legal/TERMS.md), [CONTRIBUTING.md](CONTRIBUTING.md), and [CLAUDE.md](CLAUDE.md) for details.
