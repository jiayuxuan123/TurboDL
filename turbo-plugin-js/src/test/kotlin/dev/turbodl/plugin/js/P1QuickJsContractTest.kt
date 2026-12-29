package dev.turbodl.plugin.js

import dev.turbodl.core.TurboConfig
import dev.turbodl.plugin.runtime.PluginHost
import dev.turbodl.plugin.runtime.PluginSource
import dev.turbodl.plugin.runtime.ext.ExtensionPoints
import java.io.File
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class P1QuickJsContractTest {

    private class MemorySecrets : JsSecretStore {
        private val map = LinkedHashMap<String, MutableMap<String, String>>()
        override fun get(scope: JsSecretScope, key: String): String? = map[scope.ownerId()]?.get(key)
        override fun put(scope: JsSecretScope, key: String, value: String) {
            map.getOrPut(scope.ownerId()) { LinkedHashMap() }[key] = value
        }
        override fun remove(scope: JsSecretScope, key: String): Boolean = map[scope.ownerId()]?.remove(key) != null
        override fun keys(scope: JsSecretScope): List<String> = map[scope.ownerId()]?.keys?.sorted().orEmpty()
        override fun purgeOwner(scope: JsSecretScope) { map.remove(scope.ownerId()) }
        override fun isAvailable(): Boolean = true
    }

    private fun pluginsDir(): File? {
        val candidates = listOf(
            File("../YunGet-Plugins/plugins"),
            File("../../YunGet-Plugins/plugins"),
            File("C:/Users/38476/Desktop/yunluo/YunGet-Plugins/plugins"),
        )
        return candidates.firstOrNull { it.isDirectory }
    }

    private fun newHost(): PluginHost {
        val allGrants = setOf(
            JsCapability.HTTP, JsCapability.CRYPTO, JsCapability.LOG, JsCapability.TIME,
            JsCapability.STORAGE, JsCapability.ACCOUNT,
            JsCapability.STRATEGY, JsCapability.UI, JsCapability.WEBVIEW,
        )
        val h = PluginHost(logger = { _, _ -> })
        h.install(JsPluginLoaderPlugin(TurboConfig(), JsPluginConfig(permissions = allGrants, secretStore = MemorySecrets())))
        return h
    }

    @Test
    fun `all 22 provider plugins load cleanly on QuickJS ABI v2`() {
        JsEngineProbe.requireEngine()
        val dir = pluginsDir() ?: return
        val providerDirs = dir.listFiles { f -> f.isDirectory && f.name.startsWith("provider.") }
            ?.sortedBy { it.name }.orEmpty()
        assertEquals(22, providerDirs.size, "expected 22 provider.* plugins")

        val h = newHost()
        try {
            for (pd in providerDirs) {
                val js = File(pd, "${pd.name}.js")
                assertTrue(js.isFile, "missing ${js.path}")
                val code = js.readText(Charsets.UTF_8)
                h.loadSource(PluginSource(kind = "js", uri = "inline:$code", attributes = mapOf("pluginId" to pd.name)))
            }
            val adapters = h.extensions.all(ExtensionPoints.PROVIDER_ADAPTER)
            assertEquals(22, adapters.size, "expected 22 registered ProviderAdapter instances on QuickJS")

            val quark = adapters.first { it.descriptor.id == "quark" }
            val lanzou = adapters.first { it.descriptor.id == "lanzou" }
            assertTrue("refresh_link" in quark.descriptor.capabilities, "quark must declare refresh_link")
            assertTrue("refresh_link" in lanzou.descriptor.capabilities, "lanzou must declare refresh_link")

            // Fixture contract checks without outbound network: missing context & anti-echo
            val qErr = assertFailsWith<Exception> {
                quark.invokeOperation("onRefreshDownloadLink", mapOf("url" to "https://dl-pc-zb.drive.quark.cn/stale"))
            }
            assertTrue(qErr.message.orEmpty().contains("MISSING_REFRESH_CONTEXT"), "quark error was: ${qErr.message}")

            val lErr = assertFailsWith<Exception> {
                lanzou.invokeOperation("onRefreshDownloadLink", mapOf("url" to "https://developer-oss.lanrar.com/file/stale.apk"))
            }
            assertTrue(lErr.message.orEmpty().contains("MISSING_REFRESH_CONTEXT"), "lanzou error was: ${lErr.message}")

            // Legacy plugin without onRefreshDownloadLink surfaces unsupported error cleanly
            h.loadSource(
                PluginSource(
                    kind = "js",
                    uri = "inline:" + """
                        plugin.defineMeta({ id: 'provider.legacy-fixture', name: 'LegacyFixture', version: '1.0.0' });
                        plugin.registerCloudProvider({
                            id: 'legacy-fixture',
                            name: 'LegacyFixture',
                            getDownloadLink: function(args) { return { url: 'https://cdn.example.com/legacy-new.bin', size: 128 }; }
                        });
                    """.trimIndent(),
                    attributes = mapOf("pluginId" to "provider.legacy-fixture"),
                ),
            )
            val legacy = h.extensions.all(ExtensionPoints.PROVIDER_ADAPTER).first { it.descriptor.id == "legacy-fixture" }
            val unsupportedErr = assertFailsWith<JsAbi.AbiException> {
                legacy.invokeOperation("onRefreshDownloadLink", mapOf("url" to "https://cdn.example.com/old.bin"))
            }
            assertEquals(JsAbi.Code.UNSUPPORTED, unsupportedErr.code)
            val reconstructed = legacy.invokeOperation("getDownloadLink", mapOf("fileId" to "f1", "shareId" to "s1"))
            assertNotNull(reconstructed)
            assertEquals("https://cdn.example.com/legacy-new.bin", reconstructed["url"])
        } finally {
            h.shutdown()
        }
    }
}
