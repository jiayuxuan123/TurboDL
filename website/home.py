#!/usr/bin/env python3
"""TurboDL homepage: high-craft engineering & JVM SDK landing page."""

from __future__ import annotations

from sitekit import esc, icon, md_inline, section, table
from engine_lab import scheduler_lab, engine_labs
from perf_evidence import render as performance_evidence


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

    kotlin_raw = """import dev.turbodl.core.*
import java.io.File
import kotlinx.coroutines.runBlocking

fun main() = runBlocking {
    val url = "https://example.com/file.bin" // replace
    val client = TurboClient(TurboConfig(
        maxConnectionsPerTask = 16,
        adaptiveConcurrency = true
    ))
    try {
        val id = client.submit(DownloadRequest(url, File("out.bin")))
        println(client.await(id))
    } finally {
        client.shutdown()
    }
}"""
    kotlin_html = _code_lines([esc(line) for line in kotlin_raw.splitlines()])
    cli_html = _code_lines([
        '<span class="tok-cm"># Native C++20 core via Zig launcher</span>',
        '<span class="tok-fn">turbodl</span> <span class="tok-flag">--version</span>',
        '<span class="tok-fn">turbodl</span> <span class="tok-str">&lt;url&gt;</span> <span class="tok-flag">-o</span> out.bin <span class="tok-flag">-c</span> <span class="tok-num">16</span>',
        "",
        '<span class="tok-cm"># Standalone JVM CLI + NDJSON stream &amp; batch</span>',
        f'<span class="tok-fn">java</span> <span class="tok-flag">-jar</span> {cli} <span class="tok-str">&lt;url&gt;</span> <span class="tok-flag">--known-size</span> <span class="tok-num">&lt;bytes&gt;</span> <span class="tok-flag">--json</span>',
        f'<span class="tok-fn">java</span> <span class="tok-flag">-jar</span> {cli} <span class="tok-flag">--batch</span> tasks.txt <span class="tok-flag">--jobs</span> <span class="tok-num">4</span>',
    ])
    cli_raw = (
        'turbodl --version\n'
        'turbodl <url> -o out.bin -c 16\n'
        f'java -jar {F.CLI_ASSET} <url> --known-size <bytes> --json\n'
        f'java -jar {F.CLI_ASSET} --batch tasks.txt --jobs 4'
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
        ("cli", "CLI / Native", cli_html, cli_raw, "Native launcher syntax + standalone JVM JAR (examples)" if en else "原生启动器语法 + JVM CLI JAR（示例）"),
        ("ndjson", "events.ndjson", ndjson_html, ndjson_raw, "Illustrative NDJSON · not a live download" if en else "NDJSON 示例 · 非实时下载"),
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
        '<span class="ide-index mono" aria-hidden="true">SDK / API</span>'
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
        'High-performance<br>cross-platform download engine'
        if en
        else '跨平台高性能<br>多线程下载引擎'
    )
    lead = (
        "Kotlin/JVM segmented HTTP Range SDK paired with a shared C++20 native core and Zig launchers. "
        "Positional direct writes, ETA-driven tail assist, single-pass resume verification, and SHA-256 integrity checks."
        if en
        else "Kotlin/JVM 下载引擎 SDK，搭配共享 C++20 原生内核与跨平台 Zig 启动器。支持按偏移定位直写、ETA 收尾托管、单次扫描断点校验与 SHA-256 核验，核心零插件依赖。"
    )
    pill_text = (
        f'{F.LATEST["tag"]} · JVM 17+ SDK · Shared C++20 native core'
        if en
        else f'{F.LATEST["tag"]} · JVM 17+ SDK · 共享 C++20 原生内核'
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
    {scheduler_lab(lang)}
  </div>
</section>"""


def _metrics_strip(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    items = [
        ("Range","Segmented HTTP" if en else "HTTP分段","Validated byte ranges" if en else "核对响应字节区间"),
        ("Direct I/O","Positional writes" if en else "偏移直写","No separate segment concatenation" if en else "无需单独合并分片"),
        ("C++20", "Shared native core" if en else "共享原生内核", "Windows x64 and Android native artifacts" if en else "Windows x64 与 Android 原生构件"),
        ("SHA-256","Integrity" if en else "完整性核验","Optional expected digest" if en else "支持传入预期摘要"),
    ]
    cards = "".join(
        '<div class="metric-cell">'
        f'<strong class="metric-val mono">{esc(val)}</strong>'
        f'<span class="metric-label">{esc(label)}</span>'
        f'<span class="metric-note">{esc(note)}</span>'
        "</div>"
        for val, label, note in items
    )
    return f'<section class="metrics-band" aria-label="{"Architecture facts" if en else "架构能力"}"><div class="metrics-grid">{cards}</div></section>'


def _pipeline(lang: str) -> str:
    en = lang == "en"
    probe_ms = _value("probeTimeoutMs", "6_000").replace("_", ",")
    stages = [
        ("01", "Request" if en else "提交请求", "DownloadRequest", "Host submits URL, output path, optional mirrors and expectedSha256." if en else "宿主提交链接、输出路径、可选镜像与预期 SHA-256。"),
        ("02", "Probe" if en else "元信息探测", f"{probe_ms} ms", "Establishes content length, Range support and validators; falls back safely." if en else "单次 Range 探测确认大小与校验器，不支持自动回退单流。"),
        ("03", "Partition" if en else "动态分片", f'{_value("segmentsPerConnection", "4")}x / lane', "Creates work-stealing blocks capped by blockSize to bound fan-out." if en else "按每连接四块切分并受 blockSize 约束，留出工作窃取余量。"),
        ("04", "Concurrency" if en else "受控并发", f'{_value("maxConnectionsPerTask", "16")} lanes', "Workers write positionally at exact offsets; ETA tail-assist can redistribute remaining ranges." if en else "协程按精确偏移直写磁盘，ETA 收尾托管可重新分配未完成区间。"),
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
        anchor="transfer-pipeline",
    )


def _bento_highlights(lang: str) -> str:
    en = lang == "en"
    return section(
        "Engineered for correctness at high concurrency" if en else "面向高并发与字节级正确性的底层设计",
        '<p class="section-lead">'
        + (
            "Designed around bounded resources, positional I/O and explicit recovery and integrity checks."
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
            "Avoids a separate segment-concatenation phase."
            if en
            else "各并发分片通过直接字节缓冲区按精确偏移写入目标文件，不产生数百个临时小文件，无需单独拼接分片。"
        )
        + "</p></div>"
        '<div class="bench-box" >'
        '<div class="bench-row">'
        f'<div class="bench-head"><span>{"Create 512 temp files (16 MB) · historical" if en else "创建 512 个临时文件（16 MB）· 历史微测"}</span><strong class="mono">627 ms</strong></div>'
        '<div class="bench-track"><i class="is-slow" style="width:100%"></i></div>'
        "</div>"
        '<div class="bench-row">'
        f'<div class="bench-head"><span>{"TurboDL positional write" if en else "TurboDL 定位直写"}</span><strong class="mono is-fast">11 ms</strong></div>'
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
            "Pass alternate URLs via DownloadRequest.mirrors. Alternate sources may support failover. Native parallel mirrors require an independently supplied SHA-256; matching length alone is not identity."
            if en
            else "通过 DownloadRequest.mirrors 传入备用镜像，备用来源可用于故障切换；原生并行镜像要求独立提供 SHA-256，大小相同不等于内容相同。"
        )
        + "</p></article>"
        '<article class="bento-card">'
        f'<h3>{"Resumable sidecars & SHA-256" if en else "可靠断点续传与 SHA-256"}</h3>'
        "<p>"
        + (
            "JVM resume records carry file identity; the native journal has separate recovery semantics. Supply a trusted expected SHA-256 to verify completed output."
            if en
            else "JVM 进度记录携带文件身份；原生日志有独立恢复语义。传入可信 expectedSha256，可核验完成文件。"
        )
        + "</p></article>"
        '<article class="bento-card">'
        f'<h3>{"Shared C++20 native core & Zig launcher" if en else "共享 C++20 原生内核与多平台启动器"}</h3>'
        "<p>"
        + (
            "Ships a unified C++20 core (Windows x64 DLL and 4 Android ABIs) plus cross-compiled Zig launchers, while keeping the pure Kotlin/JVM SDK and plugin runtime intact."
            if en
            else "提供 Windows x64 与 Android 四架构共用的 C++20 原生核心及多平台 Zig 启动器，同时完整保留纯 Kotlin/JVM SDK 与插件生态。"
        )
        + "</p></article>"
        "</div>",
        anchor="engine-design",
    )


def _fmt_ms(name: str, fallback: str) -> str:
    raw = _value(name, fallback).replace("_", "")
    return f"{int(raw):,} ms" if raw.isdigit() else raw


def _fmt_bytes_default(name: str, fallback: str) -> str:
    raw = _value(name, fallback).replace("_", "")
    if raw == "16L * 1024 * 1024":
        return "16 MiB"
    if raw == "8L * 1024":
        return "8 KiB"
    return raw


def _operating_defaults(lang: str) -> str:
    en = lang == "en"
    rows = [
        ['<span class="mono">maxConnectionsPerTask</span>', f'<span class="data-value">{esc(_value("maxConnectionsPerTask", "16"))}</span>', "1..256", "Default concurrent connections per task." if en else "单任务默认并发连接数。"],
        ['<span class="mono">maxConcurrentTasks</span>', f'<span class="data-value">{esc(_value("maxConcurrentTasks", "3"))}</span>', "1..64", "Bounded active task queue." if en else "并发活跃任务上限。"],
        ['<span class="mono">segmentsPerConnection</span>', f'<span class="data-value">{esc(_value("segmentsPerConnection", "4"))}</span>', "1..64", "Work-stealing reserve per lane." if en else "每条连接的工作窃取分片余量。"],
        ['<span class="mono">blockSize</span>', f'<span class="data-value">{esc(_fmt_bytes_default("blockSize", "16 MiB"))}</span>', "Upper bound" if en else "单块上限", "Limits HTTP request fan-out on large files." if en else "限制大文件请求扇出数量。"],
        ['<span class="mono">tailAssistMinBytes</span>', f'<span class="data-value">{esc(_fmt_bytes_default("tailAssistMinBytes", "8 KiB"))}</span>', "Tail threshold" if en else "收尾阈值", "Minimum remaining span eligible for tail assist." if en else "低于该大小不再拆分尾部。"],
        ['<span class="mono">maxRetries</span>', f'<span class="data-value">{esc(_value("maxRetries", "5"))}</span>', "0..50", "Per-segment retry budget." if en else "单个分片的最大重试次数。"],
        ['<span class="mono">probeTimeoutMs</span>', f'<span class="data-value">{esc(_fmt_ms("probeTimeoutMs", "6_000"))}</span>', "Min 1,000" if en else "最小 1,000", "Bounded metadata probe timeout." if en else "有界元信息探测超时。"],
        ['<span class="mono">stallTimeoutMs</span>', f'<span class="data-value">{esc(_fmt_ms("stallTimeoutMs", "30_000"))}</span>', "0 = off" if en else "0 = 关闭", "Detects stalled sockets without tripping on jitter." if en else "检测半死连接，不误判普通网络抖动。"],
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
        anchor="operating-defaults",
    )


def _controls(lang: str) -> str:
    en = lang == "en"
    controls = [
        ("dynamicSegmentation", True, "Dynamic segmentation" if en else "动态分片", "Works with tailAssist to allow trailing-segment takeover." if en else "与 tailAssist 配合开启长尾分片接管。"),
        ("tailAssist", True, "Tail assist" if en else "收尾托管", "Idle workers assist slow in-flight ranges after the queue empties." if en else "队列空后，空闲连接协助慢速在飞分片收尾。"),
        ("adaptiveConcurrency", True, "Adaptive concurrency" if en else "自适应并发", "Converges from measured throughput windows; explicit server backpressure is handled independently." if en else "按稳定吞吐窗口收敛，服务端显式背压独立优先处理。"),
        ("slowStart", True, "Slow start" if en else "慢启动", "Ramps connections smoothly instead of opening all sockets at once." if en else "平滑拉升连接数，避免瞬间打满连接。"),
        ("warmUpConnections", True, "Connection warm-up" if en else "连接预热", "Bounded optional warm-up that never blocks transfers." if en else "有超时上限的可选预热机制。"),
        ("skipProbeWhenSizeKnown", True, "Skip known-size probe" if en else "已知大小跳过探测", "Skips extra metadata request when host already supplies length." if en else "宿主已提供文件大小时跳过探测请求。"),
    ]
    rows = []
    for field, on, label, copy in controls:
        on = str(_value(field, str(on).lower())).lower() == "true"
        checked = "true" if on else "false"
        rows.append(
            f"""<div class="control-row">
  <div class="control-name">
    <strong>{esc(label)}</strong>
    <span class="mono small muted">{field}</span>
  </div>
  <p>{esc(copy)}</p>
  <button class="switch" type="button" role="switch" aria-checked="{checked}"
    aria-label="{esc(label)}" data-config-field="{field}" data-config-default="{checked}" data-on-label="{"On" if en else "开启"}"
    data-off-label="{"Off" if en else "关闭"}">
    <span class="switch-track" aria-hidden="true"><i></i></span>
    <span class="switch-label">{("On" if en else "开启") if on else ("Off" if en else "关闭")}</span>
  </button>
</div>"""
        )
    return section(
        "Runtime switches" if en else "运行时开关",
        '<p class="section-lead">'
        + (
            "Build a Kotlin TurboConfig snippet from source-defined switches. The browser never executes it."
            if en
            else "按源代码定义的开关生成 Kotlin TurboConfig 片段；网页不运行引擎。"
        )
        + "</p>"
        + '<div class="control-ledger">'
         + "".join(rows)
        + '</div><div class="td-config-export"><h3>'+("Generated Kotlin configuration" if en else "生成的 Kotlin 配置")+'</h3><pre><code id="td-config-code" data-raw="">TurboConfig()</code></pre><button type="button" class="btn" data-copy="#td-config-code">'+("Copy configuration" if en else "复制配置")+'</button><button type="button" class="btn" data-config-reset>'+("Restore defaults" if en else "恢复默认")+'</button><p role="status" data-config-status></p></div>',
        anchor="runtime-switches",
    )


def _modules(lang: str) -> str:
    en = lang == "en"
    F = _facts()
    rows = []
    for artifact, _role, desc, required in F.MODULES:
        if required:
            scope = '<span class="scope-pill is-req">' + ("Required" if en else "必需") + "</span>"
        elif artifact == "turbodl-cli":
            scope = '<span class="scope-pill">' + ("Standalone" if en else "独立工具") + "</span>"
        elif artifact.startswith("native/"):
            scope = '<span class="scope-pill">' + ("Native" if en else "原生核心") + "</span>"
        else:
            scope = '<span class="scope-pill">' + ("Optional" if en else "可选") + "</span>"
        rows.append([f'<span class="mono">{esc(artifact)}</span>', scope, md_inline(desc[lang])])
    return section(
        "Modular repository architecture" if en else "清晰分层的模块化架构",
        '<p class="section-lead">'
        + (
            "Core works alone with zero plugin dependency. Optional JVM plugins, native bridge, and the shared C++20 core compose cleanly without reversing dependencies."
            if en
            else "核心模块独立可用、零插件依赖，其余插件模块、原生桥接与共享 C++20 核心按需组合、单向依赖。"
        )
        + "</p>"
        + table(
            ["Artifact" if en else "模块", "Scope" if en else "定位", "Responsibility" if en else "职责"],
            rows,
            compact=True,
            label="Repository artifacts" if en else "仓库模块列表",
        ),
        anchor="modules",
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
        anchor="boundaries",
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
    return section("FAQ" if en else "常见问题", '<div class="faq">' + "".join(items) + "</div>", anchor="faq")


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
            "Choose the available artifacts for this exact release: native Windows/Android, offline Maven, or standalone JVM CLI. See the release manifest for other targets."
            if en
            else "按当前发行清单获取 Windows/Android 原生构件、离线 Maven 仓库包或 JVM CLI。其他平台请核对对应版本的附件。"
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
    en=lang=="en"
    jumps=[("quickstart","Quickstart","快速集成"),("transfer-pipeline","Transfer pipeline","执行管道"),("engine-labs","Engine lab","内核实验"),("engine-design","Engine design","内核设计"),("performance-ledger","Performance evidence","性能账本"),("operating-defaults","Operating defaults","运行参数"),("runtime-switches","Runtime controls","运行控制"),("modules","SDK modules","模块架构"),("boundaries","Plugin boundaries","插件边界"),("faq","FAQ","常见问题")]
    rail='<nav class="tdl-jumps" aria-label="'+("On this page" if en else "本页导览")+'">'+''.join(f'<a href="#{key}">{esc(x if en else z)}</a>' for key,x,z in jumps)+'</nav>'
    return "".join(
        [
            _hero(lang, href),
            _metrics_strip(lang),
            rail,
            '<section id="quickstart" class="section td-workbench"><div><h2>'+("From SDK to shell." if en else "从 SDK 到命令行。")+'</h2><p>'+("Real integration snippets and illustrative events. These do not execute in the browser." if en else "真实集成代码与事件示例，不在浏览器执行。")+'</p><a class="btn" href="'+href("docs")+'">'+("Read the manual" if en else "阅读工程手册")+'</a></div>'+_hero_ide(lang)+'</section>',
            _pipeline(lang),
            engine_labs(lang,href),
            _bento_highlights(lang),
            performance_evidence(lang,href),
            _operating_defaults(lang),
            _controls(lang),
            _modules(lang),
            _refusals(lang),
            _faq(lang),
            _closing(lang, href),
        ]
    )
