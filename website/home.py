#!/usr/bin/env python3
"""TurboDL homepage: high-craft engineering & JVM SDK landing page."""

from __future__ import annotations

from sitekit import esc, icon, md_inline, section, table


def _facts():
    import content

    return content


def _value(name: str, fallback: str) -> str:
    fact = _facts().TURBO_CONFIG.get(name, {})
    return str(fact.get("default", fallback))


def _code_lines(lines_html: list[str]) -> str:
    rows = []
    for idx, line in enumerate(lines_html, 1):
        rows.append(f'<span class="cl"><i class="ln" aria-hidden="true">{idx}</i><span class="lc">{line}</span></span>')
    return "".join(rows)


def _hero_ide(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    ver = esc(F.LATEST_VERSION)
    cli = esc(F.CLI_ASSET)

    kotlin_html = _code_lines([
        '<span class="tok-cm">// build.gradle.kts</span>',
        f'<span class="tok-fn">implementation</span>(<span class="tok-str">"dev.turbodl:turbodl-core:{ver}"</span>)',
        "",
        '<span class="tok-kw">val</span> client = <span class="tok-ty">TurboClient</span>(<span class="tok-ty">TurboConfig</span>(',
        '    maxConnectionsPerTask = <span class="tok-num">16</span>,',
        '    adaptiveConcurrency = <span class="tok-kw">true</span>',
        "))",
        '<span class="tok-kw">val</span> id = client.<span class="tok-fn">submit</span>(<span class="tok-ty">DownloadRequest</span>(url, <span class="tok-ty">File</span>(<span class="tok-str">"out.bin"</span>)))',
        '<span class="tok-kw">val</span> result = client.<span class="tok-fn">await</span>(id)',
    ])
    kotlin_raw = (
        f'// build.gradle.kts\n'
        f'implementation("dev.turbodl:turbodl-core:{F.LATEST_VERSION}")\n\n'
        'val client = TurboClient(TurboConfig(\n'
        '    maxConnectionsPerTask = 16,\n'
        '    adaptiveConcurrency = true\n'
        '))\n'
        'val id = client.submit(DownloadRequest(url, File("out.bin")))\n'
        'val result = client.await(id)'
    )

    cli_html = _code_lines([
        '<span class="tok-cm"># JVM multi-connection CLI</span>',
        f'<span class="tok-fn">java</span> <span class="tok-flag">-jar</span> {cli} <span class="tok-str">&lt;url&gt;</span> <span class="tok-flag">-o</span> out.bin <span class="tok-flag">-c</span> <span class="tok-num">16</span>',
        "",
        '<span class="tok-cm"># Scriptable NDJSON event stream + known size</span>',
        f'<span class="tok-fn">java</span> <span class="tok-flag">-jar</span> {cli} <span class="tok-str">&lt;url&gt;</span> <span class="tok-flag">--known-size</span> <span class="tok-num">32241380</span> <span class="tok-flag">--json</span>',
        "",
        '<span class="tok-cm"># Optional Zig native fast path (zero JVM startup)</span>',
        '<span class="tok-fn">turbodl</span> <span class="tok-kw">native</span> <span class="tok-str">&lt;url&gt;</span> <span class="tok-flag">-o</span> out.bin',
    ])
    cli_raw = (
        f'java -jar {F.CLI_ASSET} <url> -o out.bin -c 16\n'
        f'java -jar {F.CLI_ASSET} <url> --known-size 32241380 --json\n'
        'turbodl native <url> -o out.bin'
    )

    ndjson_html = _code_lines([
        '{<span class="tok-key">"type"</span>:<span class="tok-str">"start"</span>,<span class="tok-key">"output"</span>:<span class="tok-str">"out.bin"</span>}',
        '{<span class="tok-key">"type"</span>:<span class="tok-str">"timing"</span>,<span class="tok-key">"stage"</span>:<span class="tok-str">"metadata"</span>,<span class="tok-key">"probe_ms"</span>:<span class="tok-num">96</span>}',
        '{<span class="tok-key">"type"</span>:<span class="tok-str">"progress"</span>,<span class="tok-key">"percent"</span>:<span class="tok-num">28</span>,<span class="tok-key">"connections"</span>:<span class="tok-num">16</span>,<span class="tok-key">"eta_ms"</span>:<span class="tok-num">4000</span>}',
        '{<span class="tok-key">"type"</span>:<span class="tok-str">"completed"</span>,<span class="tok-key">"bytes"</span>:<span class="tok-num">167772160</span>,<span class="tok-key">"sha256"</span>:<span class="tok-str">"0f3a..."</span>}',
        '{<span class="tok-key">"type"</span>:<span class="tok-str">"summary"</span>,<span class="tok-key">"total"</span>:<span class="tok-num">1</span>,<span class="tok-key">"failed"</span>:<span class="tok-num">0</span>}',
    ])
    ndjson_raw = (
        '{"type":"start","output":"out.bin"}\n'
        '{"type":"timing","stage":"metadata","probe_ms":96}\n'
        '{"type":"progress","percent":28,"connections":16,"eta_ms":4000}\n'
        '{"type":"completed","bytes":167772160,"sha256":"0f3a..."}\n'
        '{"type":"summary","total":1,"failed":0}'
    )

    tabs = [
        ("kotlin", "Download.kt", kotlin_html, kotlin_raw, "Kotlin / JVM 17+ · Zero plugin deps" if en else "Kotlin / JVM 17+ · 核心零插件依赖"),
        ("cli", "CLI / Native", cli_html, cli_raw, "Executable JAR + optional Zig data plane" if en else "可执行 JAR + 可选 Zig 原生数据面"),
        ("ndjson", "events.ndjson", ndjson_html, ndjson_raw, "Structured stdout stream for hosts & CI" if en else "面向宿主与脚本的结构化 NDJSON 流"),
    ]
    btns = []
    panels = []
    for idx, (tid, label, html_body, raw_text, foot) in enumerate(tabs):
        active = idx == 0
        btns.append(
            f'<button type="button" role="tab" id="ide-tab-{tid}" aria-controls="ide-panel-{tid}" '
            f'aria-selected="{"true" if active else "false"}" data-code-tab="{tid}">{esc(label)}</button>'
        )
        hidden = "" if active else " hidden"
        panels.append(
            f'<div class="ide-panel" role="tabpanel" id="ide-panel-{tid}" aria-labelledby="ide-tab-{tid}" '
            f'data-code-panel="{tid}" data-code-block{hidden}>'
            f'<div class="ide-scroll"><pre class="ide-pre"><code data-raw="{esc(raw_text)}">{html_body}</code></pre></div>'
            '<div class="ide-foot">'
            f'<span class="mono">{esc(foot)}</span>'
            '<button class="code-copy" type="button" data-copy-code aria-label="Copy code">'
            f'{icon("copy")}<span class="copy-label">{"Copy" if en else "复制"}</span></button>'
            "</div></div>"
        )
    return (
        '<div class="ide-window" data-code-tabs>'
        '<div class="ide-chrome">'
        '<div class="ide-dots" aria-hidden="true"><i></i><i></i><i></i></div>'
        '<div class="ide-tabs" role="tablist" aria-label="Code examples">'
        + "".join(btns)
        + "</div></div>"
        + "".join(panels)
        + "</div>"
    )


def _hero(lang: str, href) -> str:
    en = lang == "en"
    F = _facts()
    headline = (
        '<span class="accent-text">High-performance</span><br>JVM download engine'
        if en
        else '面向 JVM 的<br><span class="accent-text">高性能</span>多线程下载引擎'
    )
    lead = (
        "Pure Kotlin/JVM segmented HTTP Range transfers with positional direct writes, ETA-driven tail assist, "
        "resumable sidecars, and SHA-256 verification. Zero UI lock-in, zero required plugin dependencies."
        if en
        else "纯 Kotlin/JVM 构建的 HTTP Range 并发下载引擎。支持偏移定位直写（零合并等待）、ETA 收尾托管、断点续传与 SHA-256 校验，不绑死界面，核心零插件依赖。"
    )
    pill_text = (
        f'{F.LATEST["tag"]} · Kotlin/JVM 17+ · Optional Zig native fast path'
        if en
        else f'{F.LATEST["tag"]} · Kotlin/JVM 17+ · 支持可选 Zig 原生快路径'
    )
    coord = f'implementation("dev.turbodl:turbodl-core:{F.LATEST_VERSION}")'
    return f"""<section class="home-hero">
  <div class="hero-grid">
    <div class="hero-copy">
      <a class="release-pill" href="{href("changelog")}">
        <span class="pill-dot" aria-hidden="true"></span>
        <span>{esc(pill_text)}</span>
      </a>
      <h1 class="display">{headline}</h1>
      <p class="hero-lead">{esc(lead)}</p>
      <div class="hero-actions">
        <a class="btn btn-primary" href="{href("download")}">{icon("download")}<span>{"Download " + F.LATEST["tag"] if en else "下载 " + F.LATEST["tag"]}</span></a>
        <a class="btn" href="{href("docs")}">{icon("book")}<span>{"Engineering manual" if en else "阅读工程手册"}</span></a>
      </div>
      <div class="hero-coord">
        <code id="hero-coordinate">{esc(coord)}</code>
        <button class="coord-copy" type="button" data-copy="#hero-coordinate" aria-label="Copy dependency">{icon("copy")}<span>{"Copy" if en else "复制"}</span></button>
      </div>
    </div>
    {_hero_ide(lang)}
  </div>
</section>"""


def _metrics_strip(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    items = [
        ("57×", "Positional write speedup" if en else "定位直写提速", "11 ms vs. 627 ms (16 MB / 512 temp files)" if en else "16 MB 实测 11 ms 对比 512 分片合并 627 ms"),
        ("0 ms", "Post-download merge" if en else "落盘合并耗时", "Writes directly at file offsets; no 99% stall" if en else "直接按偏移写入目标文件，消除 99% 卡顿"),
        ("2.44×", "Zig native fast path" if en else "Zig 原生数据面", "p50 throughput on 32 MiB A/B benchmark" if en else "32 MiB A/B 实测相对 JVM 路径 p50 提速"),
        (str(F.TEST_COUNT), "Automated tests" if en else "自动化测试用例", "Core + CLI regression suite passing (JVM 17+)" if en else "核心与 CLI 回归测试全绿守护（JVM 17+）"),
    ]
    cards = "".join(
        '<div class="metric-cell">'
        f'<strong class="metric-val mono">{esc(val)}</strong>'
        f'<span class="metric-label">{esc(label)}</span>'
        f'<span class="metric-note">{esc(note)}</span>'
        "</div>"
        for val, label, note in items
    )
    return f'<section class="metrics-band" aria-label="{"Measured engineering facts" if en else "仓库实测工程指标"}"><div class="metrics-grid">{cards}</div></section>'


def _pipeline(lang: str) -> str:
    en = lang == "en"
    probe_ms = _value("probeTimeoutMs", "6_000").replace("_", ",")
    stages = [
        ("01", "Request" if en else "提交请求", "DownloadRequest", "Host submits URL, output path, optional mirrors and expectedSha256." if en else "宿主提交链接、输出路径、可选镜像与预期 SHA-256。"),
        ("02", "Probe" if en else "元信息探测", f"{probe_ms} ms", "Establishes content length, Range support and validators; falls back safely." if en else "单次 Range 探测确认大小与校验器，不支持自动回退单流。"),
        ("03", "Partition" if en else "动态分片", f'{_value("segmentsPerConnection", "4")}x / lane', "Creates work-stealing blocks capped by blockSize to bound fan-out." if en else "按每连接四块切分并受 blockSize 约束，留出工作窃取余量。"),
        ("04", "Concurrency" if en else "受控并发", f'{_value("maxConnectionsPerTask", "16")} lanes', "Workers write positionally at exact offsets; ETA tail-assist eliminates slow tails." if en else "协程按精确偏移直写磁盘，ETA 收尾托管消除单线程长尾。"),
        ("05", "Verify" if en else "终态校验", "Byte-exact" if en else "字节一致", "Verifies byte range bounds, merged length and optional streaming SHA-256." if en else "核对返回字节区间、文件总长与可选流式 SHA-256 摘要。"),
    ]
    arrow_svg = (
        '<svg class="pipe-arrow" viewBox="0 0 20 20" width="16" height="16" fill="none" '
        'stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">'
        '<path d="M4 10h12m-4-4 4 4-4 4"/></svg>'
    )
    items = []
    for idx, (num, name, val, desc) in enumerate(stages):
        arrow = arrow_svg if idx < len(stages) - 1 else ""
        items.append(
            '<li class="pipe-node">'
            '<div class="pipe-card">'
            f'<div class="pipe-top"><span class="pipe-num mono">{num}</span><span class="pipe-param mono">{esc(val)}</span></div>'
            f"<h3>{esc(name)}</h3>"
            f"<p>{esc(desc)}</p>"
            "</div>"
            f"{arrow}</li>"
        )
    return section(
        "Transfer pipeline" if en else "五阶段下载执行管道",
        '<p class="section-lead">'
        + (
            "Every transfer moves through five observable stages. Parameter defaults below come directly from TurboConfig.kt."
            if en
            else "每个下载任务都沿五个清晰可观测的阶段推进，参数默认值直接来自源码 TurboConfig.kt。"
        )
        + "</p>"
        + f'<ol class="pipe-flow">{"".join(items)}</ol>',
    )


def _bento_highlights(lang: str) -> str:
    en = lang == "en"
    return section(
        "Engineered for correctness at high concurrency" if en else "面向高并发与字节级正确性的底层设计",
        '<p class="section-lead">'
        + (
            "Built from scratch in Kotlin/JVM with audited recovery, bounded budgets, and zero silent file corruption."
            if en
            else "从零编写的独立内核，围绕偏移直写、故障归因、多源容错与全局资源预算打磨。"
        )
        + "</p>"
        + '<div class="bento-grid">'
        '<article class="bento-card bento-wide">'
        "<div>"
        f'<h3>{"No merge phase: positional direct I/O" if en else "零合并等待：按偏移定位直写"}</h3>'
        "<p>"
        + (
            "Segments write directly into the target file at their exact byte offsets using direct ByteBuffers on desktop JVM. "
            "No temp-file fan-out and no stuck-at-99% concatenation."
            if en
            else "各并发分片通过直接字节缓冲区按精确偏移写入目标文件，不产生数百个临时小文件，也彻底告别下载到 99% 卡住合并的顽疾。"
        )
        + "</p></div>"
        '<div class="bench-box" aria-hidden="true">'
        '<div class="bench-row">'
        f'<div class="bench-head"><span>{"512 temp files + concat (16 MB)" if en else "512 临时分片合并（16 MB）"}</span><strong class="mono">627 ms</strong></div>'
        '<div class="bench-track"><i class="is-slow" style="width:100%"></i></div>'
        "</div>"
        '<div class="bench-row">'
        f'<div class="bench-head"><span>{"TurboDL positional write" if en else "TurboDL 定位直写"}</span><strong class="mono is-fast">11 ms · 57×</strong></div>'
        '<div class="bench-track"><i class="is-fast" style="width:4%"></i></div>'
        "</div></div>"
        "</article>"
        '<article class="bento-card bento-side">'
        f'<h3>{"ETA endgame & host-controlled concurrency" if en else "ETA 长尾接管与宿主控并发"}</h3>'
        "<p>"
        + (
            "Tail assist tracks each active lane's EWMA throughput and steals remaining bytes from the slowest estimated finish time, "
            "while DOWNWARD/UPWARD policies react to real 429/503 backpressure instead of routine jitter."
            if en
            else "收尾阶段按各连接 EWMA 速率预测剩余耗时，精准接管最慢分片尾部；自适应并发仅对真实 429/503 背压和无效连接收敛。"
        )
        + "</p>"
        "</article>"
        '<article class="bento-card">'
        f'<h3>{"Multi-source mirrors & failover" if en else "多源镜像优选与容错"}</h3>'
        "<p>"
        + (
            "Pass alternate URLs via DownloadRequest.mirrors. The engine samples sources, routes segments to faster mirrors, and rejects mismatched lengths."
            if en
            else "通过 DownloadRequest.mirrors 传入备用镜像，引擎自动测速优选、故障切换，并拦截大小不一致的异常源站。"
        )
        + "</p></article>"
        '<article class="bento-card">'
        f'<h3>{"Resumable sidecars & SHA-256" if en else "可靠断点续传与 SHA-256"}</h3>'
        "<p>"
        + (
            "Sidecars flush durably with file identity checks. Supply expectedSha256 to stream-verify completed output before marking success."
            if en
            else "进度文件带文件身份校验与备份机制；传入 expectedSha256 可在完结前流式核验完整性，杜绝脏数据复用。"
        )
        + "</p></article>"
        '<article class="bento-card">'
        f'<h3>{"Optional Zig native fast path" if en else "可选 Zig 原生极速路径"}</h3>'
        "<p>"
        + (
            "Run turbodl native <url> for instant zero-JVM startup HTTP Range downloads while keeping the full Kotlin/JVM SDK & plugin runtime intact."
            if en
            else "支持 turbodl native <url> 零 JVM 启动直连下载，同时完整保留 Kotlin/JVM SDK 与插件生态能力。"
        )
        + "</p></article>"
        "</div>",
    )


def _operating_defaults(lang: str) -> str:
    en = lang == "en"
    rows = [
        ['<span class="mono">maxConnectionsPerTask</span>', '<span class="data-value">16</span>', "1..256", "Default concurrent connections per task." if en else "单任务默认并发连接数。"],
        ['<span class="mono">maxConcurrentTasks</span>', '<span class="data-value">3</span>', "1..64", "Bounded active task queue." if en else "并发活跃任务上限。"],
        ['<span class="mono">segmentsPerConnection</span>', '<span class="data-value">4</span>', "1..64", "Work-stealing reserve per lane." if en else "每条连接的工作窃取分片余量。"],
        ['<span class="mono">blockSize</span>', '<span class="data-value">16 MiB</span>', "Upper bound" if en else "单块上限", "Limits HTTP request fan-out on large files." if en else "限制大文件请求扇出数量。"],
        ['<span class="mono">tailAssistMinBytes</span>', '<span class="data-value">8 KiB</span>', "Tail threshold" if en else "收尾阈值", "Minimum remaining span eligible for tail assist." if en else "低于该大小不再拆分尾部。"],
        ['<span class="mono">maxRetries</span>', '<span class="data-value">5</span>', "0..50", "Per-segment retry budget." if en else "单个分片的最大重试次数。"],
        ['<span class="mono">probeTimeoutMs</span>', '<span class="data-value">6,000 ms</span>', "Min 1,000" if en else "最小 1,000", "Bounded metadata probe timeout." if en else "有界元信息探测超时。"],
        ['<span class="mono">stallTimeoutMs</span>', '<span class="data-value">45,000 ms</span>', "0 = off" if en else "0 = 关闭", "Detects stalled sockets without tripping on jitter." if en else "检测半死连接，不误判普通网络抖动。"],
    ]
    return section(
        "Operating defaults" if en else "默认运行参数",
        '<p class="section-lead">'
        + (
            "Public defaults defined in <span class=\"mono\">TurboConfig.kt</span>, overridable per client instance."
            if en
            else "<span class=\"mono\">TurboConfig.kt</span> 中的公开默认值，支持按客户端实例覆盖。"
        )
        + "</p>"
        + table(
            ["Config field" if en else "配置字段", "Default" if en else "默认值", "Range" if en else "范围", "Effect" if en else "作用"],
            rows,
            compact=True,
            label="TurboConfig defaults" if en else "TurboConfig 默认参数",
        ),
    )


def _controls(lang: str) -> str:
    en = lang == "en"
    controls = [
        ("dynamicSegmentation", True, "Dynamic segmentation" if en else "动态分片", "Works with tailAssist to allow trailing-segment takeover." if en else "与 tailAssist 配合开启长尾分片接管。"),
        ("tailAssist", True, "Tail assist" if en else "收尾托管", "Idle workers assist slow in-flight ranges after the queue empties." if en else "队列空后，空闲连接协助慢速在飞分片收尾。"),
        ("adaptiveConcurrency", True, "Adaptive concurrency" if en else "自适应并发", "Scales concurrency down on server backpressure only." if en else "仅在服务端背压或限流时向下收敛并发。"),
        ("slowStart", True, "Slow start" if en else "慢启动", "Ramps connections smoothly instead of opening all sockets at once." if en else "平滑拉升连接数，避免瞬间打满连接。"),
        ("warmUpConnections", True, "Connection warm-up" if en else "连接预热", "Bounded optional warm-up that never blocks transfers." if en else "有超时上限的可选预热机制。"),
        ("skipProbeWhenSizeKnown", True, "Skip known-size probe" if en else "已知大小跳过探测", "Skips extra metadata request when host already supplies length." if en else "宿主已提供文件大小时跳过探测请求。"),
    ]
    rows = []
    for field, on, label, copy in controls:
        checked = "true" if on else "false"
        rows.append(
            f"""<div class="control-row">
  <div class="control-name">
    <strong>{esc(label)}</strong>
    <span class="mono small muted">{field}</span>
  </div>
  <p>{esc(copy)}</p>
  <button class="switch" type="button" role="switch" aria-checked="{checked}"
    data-on-label="{"On" if en else "开启"}"
    data-off-label="{"Off" if en else "关闭"}">
    <span class="switch-track" aria-hidden="true"><i></i></span>
    <span class="switch-label">{"On" if en else "开启"}</span>
  </button>
</div>"""
        )
    return section(
        "Runtime switches" if en else "运行时开关",
        '<p class="section-lead">'
        + (
            "Active boolean controls in TurboConfig.kt. Toggles below illustrate state only."
            if en
            else "当前生效的布尔控制项（点击仅作状态演示）。"
        )
        + "</p>"
        + '<div class="control-ledger">'
        + "".join(rows)
        + "</div>",
    )


def _modules(lang: str) -> str:
    en = lang == "en"
    rows = [
        ['<span class="mono">turbodl-core</span>', '<span class="scope-pill is-req">' + ("Required" if en else "必需") + "</span>", "HTTP Range engine, resume, retry, bounded queue, DNS and proxy." if en else "HTTP Range 分片引擎、续传、重试、队列与 DNS/代理。"],
        ['<span class="mono">turbo-plugin-runtime</span>', '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>", "Plugin lifecycle, disposal, services, event bus, extension points." if en else "插件生命周期、清理、服务注册、事件总线与扩展点。"],
        ['<span class="mono">turbo-plugin-bootstrap</span>', '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>", "One-call assembly for plugin runtime and default HTTP backend." if en else "一行代码装配基础插件运行时与 HTTP 后端。"],
        ['<span class="mono">turbo-plugin-hls</span>', '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>", "HLS VOD playlists, concurrent segments, AES-128 decryption." if en else "HLS 点播清单解析、分片并发与 AES-128 解密。"],
        ['<span class="mono">turbo-plugin-js</span>', '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>", "QuickJS loader for sandboxed JavaScript plugins." if en else "基于 QuickJS 的 JavaScript 插件加载器。"],
        ['<span class="mono">turbo-plugin-parser</span>', '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>", "Share-link parser for Weibo, Xiaohongshu, and Pixiv." if en else "微博、小红书与 Pixiv 分享链接解析器。"],
        ['<span class="mono">turbodl-cli</span>', '<span class="scope-pill">' + ("Standalone" if en else "独立工具") + "</span>", "Executable JAR over the SDK with batch mode and NDJSON output." if en else "独立命令行 JAR，支持批量任务与 NDJSON 输出。"],
    ]
    return section(
        "Modular repository architecture" if en else "七个独立构件，单向清晰依赖",
        '<p class="section-lead">'
        + (
            "Core works alone with zero plugin dependency. Optional modules add protocol and host support without reversing dependencies."
            if en
            else "核心模块独立可用、零插件依赖，其余模块按需单向依赖核心。"
        )
        + "</p>"
        + table(
            ["Artifact" if en else "模块", "Scope" if en else "定位", "Responsibility" if en else "职责"],
            rows,
            compact=True,
            label="Repository artifacts" if en else "仓库模块列表",
        ),
    )


def _refusals(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    rows = []
    for plugin in F.OFFICIAL_PLUGINS:
        refused = " · ".join(esc(reason) for reason in plugin["refuses"][lang])
        rows.append(
            [
                f'<strong>{esc(plugin["name"])}</strong><br><span class="mono small muted">{esc(plugin["id"])}</span>',
                f'<span class="small">{refused}</span>',
                md_inline(plugin["refuses_note"][lang]),
            ]
        )
    return section(
        "Fail-closed plugin boundaries" if en else "失败即拒绝的安全边界",
        '<p class="section-lead">'
        + (
            "Unsupported inputs are rejected explicitly before a corrupt output file can be written."
            if en
            else "官方插件在执行前明确拒绝不支持的流类型，避免悄悄写出损坏文件。"
        )
        + "</p>"
        + table(
            ["Plugin" if en else "插件", "Refused" if en else "明确拒绝", "Rationale" if en else "原因"],
            rows,
            label="Plugin boundaries" if en else "插件安全边界",
        ),
    )


def _faq(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    qa = [
        ("Does TurboDL require Android?", "No. The core is pure Kotlin/JVM (JVM 17+) and runs on desktop, server, CLI, or Android.", "必须运行在 Android 上吗？", "不需要。核心为纯 Kotlin/JVM（JVM 17+），可用于桌面端、服务端、命令行或 Android。"),
        ("Is the plugin framework required?", 'No. <span class="mono">turbodl-core</span> has zero plugin dependencies.', "必须引入插件框架吗？", '不需要。<span class="mono">turbodl-core</span> 零插件框架依赖。'),
        ("Are coordinates on Maven Central?", f'Not yet. Use the offline Maven repository bundle attached to <a href="{F.LATEST["url"]}" rel="noopener">{F.LATEST["tag"]}</a>.', "上架 Maven Central 了吗？", f'尚未上架，目前使用 <a href="{F.LATEST["url"]}" rel="noopener">{F.LATEST["tag"]}</a> 附带的离线 Maven 仓库包。'),
        ("What if a server ignores Range headers?", "Returned bytes are verified against requested offsets and fall back cleanly instead of corrupting files.", "服务端忽略 Range 会怎样？", "返回字节会与请求偏移逐项核对，不支持时安全回退单流，不会写坏文件。"),
        ("Does it support HLS?", "VOD HLS is supported by the official HLS plugin; live streams, DRM, fMP4, and discontinuities are refused.", "支持 HLS 下载吗？", "点播 HLS 由官方 HLS 插件提供；直播流、DRM、fMP4 与不连续序列会被拒绝。"),
    ]
    items = []
    for index, (q_en, a_en, q_zh, a_zh) in enumerate(qa):
        opened = " open" if index == 0 else ""
        items.append(
            f'<details class="faq-item"{opened}><summary>'
            f'<span>{esc(q_en if en else q_zh)}</span>{icon("chevron")}'
            f'</summary><div class="answer"><p>{a_en if en else a_zh}</p></div></details>'
        )
    return section("FAQ" if en else "常见问题", '<div class="faq">' + "".join(items) + "</div>")


def _closing(lang: str, href) -> str:
    en = lang == "en"
    F = _facts()
    coordinate = f'implementation("dev.turbodl:turbodl-core:{F.LATEST_VERSION}")'
    return (
        '<section class="closing-cta"><div class="closing-card">'
        '<div class="closing-copy">'
        f'<h2>{"Start integrating TurboDL " + F.LATEST["tag"] if en else "开始集成 TurboDL " + F.LATEST["tag"]}</h2>'
        '<p>'
        + (
            "Grab the offline Maven repository bundle or standalone CLI JAR, verified by 356 automated tests."
            if en
            else "获取离线 Maven 仓库包或独立命令行 JAR，附带完整文档与 356 个自动化测试保障。"
        )
        + "</p>"
        '<div class="coordinate-row"><code id="core-coordinate">'
        + esc(coordinate)
        + '</code><button class="copy-button" type="button" data-copy="#core-coordinate" aria-label="Copy dependency">'
        + icon("copy")
        + f'<span>{"Copy" if en else "复制"}</span></button></div>'
        "</div>"
        '<div class="closing-actions">'
        f'<a class="btn btn-primary" href="{href("download")}">{icon("download")}<span>{"Download artifacts" if en else "下载构件"}</span></a>'
        f'<a class="btn" href="{href("plugins")}">{icon("plug")}<span>{"Plugins" if en else "插件手册"}</span></a>'
        "</div></div></section>"
    )


def page(lang: str, href) -> str:
    return "".join(
        [
            _hero(lang, href),
            _metrics_strip(lang),
            _pipeline(lang),
            _bento_highlights(lang),
            _operating_defaults(lang),
            _controls(lang),
            _modules(lang),
            _refusals(lang),
            _faq(lang),
            _closing(lang, href),
        ]
    )
