package dev.turbodl.plugin.js

import dev.turbodl.core.TurboConfig
import dev.turbodl.plugin.runtime.PluginHost
import dev.turbodl.plugin.runtime.PluginSource
import dev.turbodl.plugin.runtime.ext.ExtensionPoints
import dev.turbodl.plugin.runtime.ext.PostProcessContext
import dev.turbodl.plugin.runtime.ext.StrategyContext
import dev.turbodl.plugin.runtime.ext.StrategyPhase
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class JsAbiV2Test {

    private class InMemorySecretStore : JsSecretStore {
        private val data = LinkedHashMap<String, MutableMap<String, String>>()
        override fun get(scope: JsSecretScope, key: String): String? = data[scope.ownerId()]?.get(key)
        override fun put(scope: JsSecretScope, key: String, value: String) {
            data.getOrPut(scope.ownerId()) { LinkedHashMap() }[key] = value
        }
        override fun remove(scope: JsSecretScope, key: String): Boolean = data[scope.ownerId()]?.remove(key) != null
        override fun keys(scope: JsSecretScope): List<String> = data[scope.ownerId()]?.keys?.sorted().orEmpty()
        override fun purgeOwner(scope: JsSecretScope) { data.remove(scope.ownerId()) }
        override fun isAvailable(): Boolean = true
    }

    private fun host(): PluginHost = PluginHost(logger = { _, _ -> })

    private fun loadInline(h: PluginHost, id: String, code: String, permissions: String? = null): List<String> {
        val attrs = buildMap {
            put("pluginId", id)
            if (permissions != null) put("permissions", permissions)
        }
        return h.loadSource(PluginSource(kind = "js", uri = "inline:$code", attributes = attrs))
    }

    @Test
    fun `abi v1 script stays compatible and minimal grants block opt-in capabilities`() {
        JsEngineProbe.requireEngine()
        val h = host()
        val loader = JsPluginLoaderPlugin(TurboConfig(), JsPluginConfig())
        h.install(loader)
        val v1Script = """
            plugin.defineMeta({ id: 'legacy.v1', name: 'Legacy', version: '1.0.0' });
            plugin.requires({ abiMajor: 1, permissions: ['http', 'crypto'] });
            plugin.registerParser({
                parse: function(p) {
                    var caps = host.capabilities();
                    if (caps.abiMajor !== 2) throw new Error('expected host abiMajor=2');
                    return { url: 'https://example.com/v1.bin', fileName: 'v1.bin' };
                }
            });
        """.trimIndent()
        loadInline(h, "legacy.v1", v1Script)
        val parsers = h.extensions.all(ExtensionPoints.LINK_PARSER)
        assertEquals(1, parsers.size)
        val parsed = parsers.first().parse("demo://1")
        assertNotNull(parsed)
        assertEquals("https://example.com/v1.bin", parsed.first().url)

        // Minimal default grant MUST reject opt-in capabilities (storage/strategy/ui/webview/account)
        val blocked = """
            plugin.requires({ abiMajor: 2, permissions: ['storage'] });
        """.trimIndent()
        loadInline(h, "blocked.storage", blocked)
        assertTrue("blocked.storage" !in loader.livePluginIds())
        h.shutdown()
    }

    @Test
    fun `abi v2 negotiation crypto account isolation strategy provider webview and uiPanel work end to end`() {
        JsEngineProbe.requireEngine()
        val store = InMemorySecretStore()
        val allGrants = setOf(
            JsCapability.HTTP, JsCapability.CRYPTO, JsCapability.LOG, JsCapability.TIME,
            JsCapability.ACCOUNT, JsCapability.STRATEGY, JsCapability.WEBVIEW, JsCapability.UI,
        )
        val h = host()
        h.install(JsPluginLoaderPlugin(TurboConfig(), JsPluginConfig(permissions = allGrants, secretStore = store)))

        val scriptA = """
            plugin.defineMeta({ id: 'demo.v2.a', name: 'DemoA', version: '2.0.0' });
            var neg = plugin.negotiate({
                minApi: 2,
                maxApi: 2,
                requiredCapabilities: ['crypto', 'account', 'strategy', 'webview', 'ui'],
                optionalCapabilities: ['timer']
            });
            if (neg.abiMajor !== 2 || neg.missingOptional.indexOf('timer') < 0) {
                throw new Error('bad negotiate: ' + JSON.stringify(neg));
            }
            // Crypto v2 roundtrip: utf8 + base64DecodeText + url + AES-GCM + AES-CBC
            var b64 = host.crypto.utf8Encode('云取3.0');
            if (host.crypto.base64DecodeText(b64) !== '云取3.0') throw new Error('base64DecodeText failed');
            if (host.crypto.urlDecode(host.crypto.urlEncode('a b/云')) !== 'a b/云') throw new Error('urlCodec failed');
            var key16 = host.crypto.randomBytes(16).base64;
            var iv12 = host.crypto.randomBytes(12).base64;
            var gcmEnc = host.crypto.aesGcmEncrypt(key16, iv12, b64);
            if (host.crypto.utf8Decode(host.crypto.aesGcmDecrypt(key16, iv12, gcmEnc)) !== '云取3.0') {
                throw new Error('aesGcm failed');
            }
            var iv16 = host.crypto.randomBytes(16).base64;
            var cbcEnc = host.crypto.aesCbcEncrypt(key16, iv16, b64);
            if (host.crypto.utf8Decode(host.crypto.aesCbcDecrypt(key16, iv16, cbcEnc)) !== '云取3.0') {
                throw new Error('aesCbc failed');
            }

            // Isolated multi-account vault
            host.account.saveAccount('acc1', { nickname: '测试号' }, { cookie: 'secret_a_123' }, true);

            // Strategy layer
            plugin.registerStrategyLayer({
                matchDomains: ['cdn.example.com'],
                onHttpError: function(ctx) {
                    if (ctx.httpStatus === 429) return { maxConnections: 4, retryDelayMs: 3000, forceHttp1: true };
                    return null;
                }
            });

            // CloudProvider
            plugin.registerCloudProvider({
                id: 'demo_cloud',
                name: '示例网盘',
                matchPatterns: ['https://demo.cloud/s/*'],
                capabilities: ['browse', 'share', 'noSaveDirect'],
                resolveShare: function(args) {
                    return { title: '课程包', items: [{ id: 'f1', name: '01.mp4', size: 1024, isDir: false }] };
                }
            });

            // WebView UserScript
            plugin.registerWebViewScript({
                id: 'helper',
                matches: ['https://demo.cloud/*'],
                runAt: 'document-end',
                script: 'window.__yungetLoaded = true;',
                onBridgeMessage: function(msg) { return { received: msg.url || '' }; }
            });

            // Declarative YunUI RenderIR panel
            plugin.registerUiPanel({
                id: 'settings',
                slot: 'settings',
                title: '示例设置',
                render: function(state) {
                    return [{ key: 'h1', kind: 'heading', props: { text: '策略配置' } }];
                },
                onAction: function(ev) { return { handled: ev.actionId || '' }; }
            });
        """.trimIndent()

        val scriptB = """
            plugin.defineMeta({ id: 'demo.v2.b', name: 'DemoB', version: '2.0.0' });
            plugin.requires({ abiMajor: 2, permissions: ['account'] });
            plugin.registerCloudProvider({
                id: 'demo_cloud_b',
                name: '隔离检查',
                verifyAccount: function() {
                    return { leaked: host.account.getSecret('acc1', 'cookie') };
                }
            });
        """.trimIndent()

        loadInline(h, "demo.v2.a", scriptA)
        loadInline(h, "demo.v2.b", scriptB)

        // Verify strategy directive
        val strategy = h.extensions.all(ExtensionPoints.STRATEGY_LAYER).single()
        val dir = strategy.evaluate(
            StrategyContext(taskId = "t1", url = "https://cdn.example.com/a.bin", host = "cdn.example.com", phase = StrategyPhase.HTTP_ERROR, httpStatus = 429),
        )
        assertNotNull(dir)
        assertEquals(4, dir.maxConnections)
        assertEquals(3000, dir.retryDelayMs)
        assertEquals(true, dir.forceHttp1)

        // Verify CloudProvider + strict cross-plugin account isolation
        val providers = h.extensions.all(ExtensionPoints.PROVIDER_ADAPTER)
        val pA = providers.first { it.descriptor.id == "demo_cloud" }
        val resolved = pA.invokeOperation("resolveShare", mapOf("url" to "https://demo.cloud/s/abc"))
        assertEquals("课程包", resolved?.get("title"))

        val pB = providers.first { it.descriptor.id == "demo_cloud_b" }
        val check = pB.invokeOperation("verifyAccount", emptyMap())
        assertNull(check?.get("leaked"), "Plugin B must NEVER read Plugin A's account secrets")

        // Verify WebViewScript & YunUI RenderIR panel
        val wv = h.extensions.all(ExtensionPoints.WEBVIEW_SCRIPT).single()
        assertEquals(listOf("https://demo.cloud/*"), wv.matches)
        assertEquals("https://a.bin", wv.onBridgeMessage(mapOf("url" to "https://a.bin"))?.get("received"))

        val panel = h.extensions.all(ExtensionPoints.UI_PANEL).single()
        val irJson = panel.render(emptyMap())
        assertTrue(irJson != null && irJson.contains("\"kind\":\"heading\""))
        assertEquals("save", panel.onAction(mapOf("actionId" to "save"))?.get("handled"))

        h.shutdown()
    }

    @Test
    fun `security invariants enforce account prefix isolation secrets separation cookie crlf and layer validation`() {
        JsEngineProbe.requireEngine()
        val store = InMemorySecretStore()
        val grants = setOf(
            JsCapability.HTTP, JsCapability.CRYPTO, JsCapability.LOG, JsCapability.TIME,
            JsCapability.ACCOUNT, JsCapability.SECRETS, JsCapability.STRATEGY,
        )
        val h = host()
        val loader = JsPluginLoaderPlugin(TurboConfig(), JsPluginConfig(permissions = grants, secretStore = store))
        h.install(loader)

        // 1. Account prefix isolation ("a" vs "a_b"), crypto aliases, secrets reserved-prefix guard, cookie CRLF guard,
        //    negotiate range check, resolveBatch, NaN strategy guard, and postProcess reserved filename guard.
        val script = """
            plugin.defineMeta({ id: 'sec.audit', name: 'SecAudit', version: '2.0.0' });
            // Invalid negotiate range must throw validation error
            var badNeg = false;
            try { plugin.negotiate({ minApi: 3, maxApi: 1 }); } catch (e) { badNeg = (e.code === 'validation'); }
            if (!badNeg) throw new Error('expected validation error on minApi > maxApi');

            // Crypto convenience aliases
            if (host.crypto.md5('abc') !== '900150983cd24fb0d6963f7d28e17f72') throw new Error('md5 alias failed');
            if (host.crypto.sha256('abc').length !== 64) throw new Error('sha256 alias failed');
            if (host.crypto.hmacSha256('k', 'v').length !== 64) throw new Error('hmacSha256 alias failed');

            // Account prefix isolation: deleting 'a' MUST NOT touch 'a_b'
            host.account.saveAccount('a', { nick: 'A' }, { token: 'tokA' }, true);
            host.account.saveAccount('a_b', { nick: 'AB' }, { token: 'tokAB' }, false);
            host.account.removeAccount('a');
            if (host.account.getSecret('a_b', 'token') !== 'tokAB') {
                throw new Error('deleting account a clobbered account a_b');
            }

            // host.secrets works for regular keys but rejects reserved account prefixes
            host.secrets.set('my_key', 'my_val');
            if (host.secrets.get('my_key') !== 'my_val') throw new Error('secrets roundtrip failed');
            var reservedBlocked = false;
            try { host.secrets.set('acc:1:a:token', 'evil'); } catch (e) { reservedBlocked = true; }
            if (!reservedBlocked) throw new Error('secrets allowed reserved acc: prefix');

            // Cookie CRLF injection must be rejected
            var crlfBlocked = false;
            try { host.cookie.set('example.com', 'sid', "abc\r\nX-Injected: 1"); } catch (e) { crlfBlocked = true; }
            if (!crlfBlocked) throw new Error('cookie accepted CRLF');

            // Resolver layer batch
            plugin.registerResolverLayer({
                matchPatterns: ['demo://*'],
                resolve: function(input) { return { url: 'https://example.com/' + input, fileName: input + '.bin' }; },
                resolveBatch: function(inputs) {
                    return inputs.map(function(i) { return { url: 'https://example.com/' + i, fileName: i + '.bin' }; });
                }
            });

            // Strategy layer returning NaN / out-of-range values
            plugin.registerStrategyLayer({
                matchDomains: ['nan.example.com'],
                evaluate: function() { return { maxConnections: NaN, retryDelayMs: 1e18, chunkSizeBytes: -5 }; }
            });

            // PostProcess layer using process() alias attempting Windows reserved device filename
            plugin.registerPostProcessLayer({
                matchExtensions: ['bin'],
                process: function() { return { renameTo: 'CON.txt', moveToRelativeDir: '../escape' }; }
            });
        """.trimIndent()
        loadInline(h, "sec.audit", script)
        assertTrue("sec.audit" in loader.livePluginIds())

        val resolver = h.extensions.all(ExtensionPoints.RESOLVER_LAYER).single()
        val batchRes = resolver.resolveBatch(listOf("one", "two"))
        assertEquals(2, batchRes.size)
        assertEquals("https://example.com/two", batchRes["two"]?.single()?.url)

        val strat = h.extensions.all(ExtensionPoints.STRATEGY_LAYER).single()
        val dir = strat.evaluate(StrategyContext("t", "https://nan.example.com/a", "nan.example.com", StrategyPhase.INIT))
        assertNotNull(dir)
        assertNull(dir.maxConnections)
        assertNull(dir.retryDelayMs)
        assertNull(dir.chunkSizeBytes)

        val pp = h.extensions.all(ExtensionPoints.POST_PROCESS_LAYER).single()
        val ppRes = pp.afterDownload(PostProcessContext("t", "demo.bin", "/tmp/demo.bin", 10L, "https://example.com/demo.bin"))
        assertNotNull(ppRes)
        assertNull(ppRes.renameTo, "Windows reserved filename CON.txt must be rejected")
        assertNull(ppRes.moveToRelativeDir, "Parent directory traversal must be rejected")

        // 2. Empty permissions attribute MUST NOT escalate to config.permissions; SECRETS-only MUST NOT reach host.account
        val secretsOnlyScript = """
            plugin.defineMeta({ id: 'sec.only', name: 'SecretsOnly', version: '2.0.0' });
            host.account.list();
        """.trimIndent()
        loadInline(h, "sec.only", secretsOnlyScript, permissions = "secrets,log")
        assertFalse("sec.only" in loader.livePluginIds(), "SECRETS capability must not grant host.account")

        val emptyPermScript = """
            plugin.defineMeta({ id: 'sec.empty', name: 'EmptyPerm', version: '2.0.0' });
            host.secrets.get('my_key');
        """.trimIndent()
        loadInline(h, "sec.empty", emptyPermScript, permissions = "")
        assertFalse("sec.empty" in loader.livePluginIds(), "empty permissions attribute must not escalate to loader defaults")

        h.shutdown()
    }
}
