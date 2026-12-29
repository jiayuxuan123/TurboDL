package dev.turbodl.plugin.runtime.ext

import dev.turbodl.core.DownloadRequest

/**
 * ABI v2 generic extension contracts for pluggable engine control layers, remote storage providers,
 * controlled WebView user scripts, and declarative UI panels (YunUI RenderIR JSON).
 *
 * All contracts stay generic and carry zero host-app or cloud-vendor hardcoding.
 */

data class ResolverRefreshContext(
    val url: String,
    val stableKey: String = "",
    val representationId: String = "",
    val headers: Map<String, String> = emptyMap(),
    val tags: Map<String, String> = emptyMap(),
    val httpStatus: Int = 0,
    val accountId: String = "",
)

interface ResolverLayer {
    val matchPatterns: List<String> get() = emptyList()
    fun resolve(rawInput: String): List<DownloadRequest>?
    fun resolveBatch(rawInputs: List<String>): Map<String, List<DownloadRequest>> {
        val out = LinkedHashMap<String, List<DownloadRequest>>()
        for (input in rawInputs) {
            val res = resolve(input)
            if (!res.isNullOrEmpty()) out[input] = res
        }
        return out
    }
    fun refreshUrl(ctx: ResolverRefreshContext): DownloadRequest? = null
}

data class RequestLayerContext(
    val url: String,
    val method: String = "GET",
    val headers: Map<String, String> = emptyMap(),
    val tags: Map<String, String> = emptyMap(),
    val attempt: Int = 0,
)

data class RequestLayerResult(
    val url: String? = null,
    val headers: Map<String, String>? = null,
    val forceHttp1: Boolean? = null,
    val proxyTag: String? = null,
)

interface RequestLayer {
    val matchDomains: List<String> get() = emptyList()
    fun beforeRequest(ctx: RequestLayerContext): RequestLayerResult?
}

enum class StrategyPhase(val wireName: String) {
    INIT("init"),
    HTTP_ERROR("http_error"),
    SLOW_TAIL("slow_tail"),
}

data class StrategyContext(
    val taskId: String,
    val url: String,
    val host: String,
    val phase: StrategyPhase,
    val totalBytes: Long = -1L,
    val downloadedBytes: Long = 0L,
    val speedBytesPerSec: Long = 0L,
    val activeConnections: Int = 0,
    val configuredConnections: Int = 0,
    val httpStatus: Int = 0,
    val errorCode: String = "",
    val tags: Map<String, String> = emptyMap(),
)

/**
 * Low-frequency engine control directive returned by a [StrategyLayer] plugin.
 * Maps directly onto TurboDL's C ABI `td_task_apply_policy` without ever pulling bytes into JS.
 */
data class StrategyDirective(
    val maxConnections: Int? = null,
    val chunkSizeBytes: Long? = null,
    val forceHttp1: Boolean? = null,
    val tailReclaimMs: Int? = null,
    val retryDelayMs: Int? = null,
    val speedLimitBytesPerSec: Long? = null,
    val switchMirrorIndex: Int? = null,
    val downgradeSingleConn: Boolean? = null,
)

interface StrategyLayer {
    val matchDomains: List<String> get() = emptyList()
    fun evaluate(ctx: StrategyContext): StrategyDirective?
}

data class PostProcessContext(
    val taskId: String,
    val filePath: String,
    val fileName: String,
    val totalBytes: Long,
    val url: String,
    val sha256: String? = null,
    val tags: Map<String, String> = emptyMap(),
)

data class PostProcessDirective(
    val renameTo: String? = null,
    val moveToRelativeDir: String? = null,
    val expectedSha256: String? = null,
    val notifyTitle: String? = null,
    val notifyMessage: String? = null,
    val metadata: Map<String, String> = emptyMap(),
)

interface PostProcessLayer {
    val matchExtensions: List<String> get() = emptyList()
    fun afterDownload(ctx: PostProcessContext): PostProcessDirective?
}

/**
 * Generic remote storage / share provider contract (`plugin.registerCloudProvider`).
 * Allows an external JS plugin to replace a built-in drive provider 1:1 while keeping credentials
 * strictly isolated inside the host's per-plugin encrypted account vault.
 */
data class ProviderDescriptor(
    val id: String,
    val name: String,
    val icon: String = "",
    val matchPatterns: List<String> = emptyList(),
    val capabilities: Set<String> = emptySet(),
    val loginSpec: Map<String, Any?> = emptyMap(),
)

interface ProviderAdapter {
    val descriptor: ProviderDescriptor
    fun invokeOperation(operation: String, payload: Map<String, Any?>): Map<String, Any?>?
}

/**
 * Controlled WebView UserScript declaration (`plugin.registerWebViewScript`).
 * Requires explicit `webview` capability grant and respects the host browser's top kill switch.
 */
interface WebViewScriptContribution {
    val pluginId: String
    val id: String
    val matches: List<String>
    val runAt: String
    val script: String
    fun onBridgeMessage(payload: Map<String, Any?>): Map<String, Any?>? = null
}

/**
 * Declarative UI panel rendered natively via YunUI 0.7.0 RenderIR JSON (`plugin.registerUiPanel`).
 */
interface UiPanelContribution {
    val pluginId: String
    val id: String
    val slot: String
    val title: String
    fun render(state: Map<String, Any?>): String?
    fun onAction(event: Map<String, Any?>): Map<String, Any?>? = null
}
