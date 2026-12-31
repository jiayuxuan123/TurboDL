"""Plugin source manifests as distinct from release artifact version."""
import json
from sitekit import esc,md_inline,code_block,icon
from download_portal import size,digest
def T(lang,en,zh):return en if lang=='en' else zh
def manifest(p,F):
    m=json.loads((F.ROOT/p['artifact']/'turbodl-plugin.json').read_text(encoding='utf-8'))
    if m['id']!=p['id']:raise ValueError('official module identity changed')
    return m
def fmt(x):return ', '.join(map(str,x)) if isinstance(x,list) and x else '—' if not x else str(x)
def links(p,l,h,F,detail=False):
    t=lambda a,b:T(l,a,b)
    name=p['artifact']+'-'+F.LATEST_VERSION+'.jar'
    a=next((a for a in F.LATEST['assets'] if a['name']==name),None)
    source=f'<a href="{esc(p["manifest"])}">{t("Source manifest","源码清单")}</a><a href="{esc(p["source"])}">{t("Module source","模块源码")}</a>'
    if detail and a:
        source+=f'<a class="btn btn-primary" href="{esc(F.release_download_url(a["url"]))}">{icon("download")} JAR · {esc(F.LATEST["tag"])} · {size(a["size"])}</a><a href="{esc(a["url"])}">GitHub</a>'
        if digest(a):source+=f'<details class="pp-sha"><summary>SHA-256 · {esc(name)}</summary><code>{digest(a)}</code></details>'
    elif detail:source+=f'<p>{t("No matching current-release JAR attached.","当前版本没有对应 JAR 附件。")}</p>'
    if not detail:source=f'<a class="pp-inspect btn" href="{h(p["key"])}">{t("Inspect module","查看模块")}</a>'+source
    return '<div class="pp-links">'+source+'</div>'
def safety(l,F):
    t=lambda a,b:T(l,a,b);base=F.BLOB
    facts=[('Manifest',t('Category, capability and protocol declarations are discovery/diagnostic metadata; not permission grants or routing.','分类、能力和协议是发现与诊断元数据，不授予权限，也不自动路由。'),base+'/docs/plugins/turbodl-plugin.schema.json',t('Schema source','Schema 源文件')),('QuickJS',t('Host calls are capability-gated. Default grants: HTTP, crypto, log, time. Storage, account, secrets and file operations are not granted by default; per-hop SSRF checks apply. These controls are not a security certification.','脚本调用经过宿主能力门禁。默认允许 HTTP、crypto、log、time；存储、账号、密钥、文件等默认不授予，HTTP 受逐跳 SSRF 检查约束。这不是安全认证。'),base+'/turbo-plugin-js/src/main/kotlin/dev/turbodl/plugin/js/JsPluginConfig.kt',t('Grant policy source','权限策略源码')),('Native L2',t('The host supplies the native loader. Code runs with host-process privileges; crashes are not isolated. Install, update, removal and enable/disable require restart.','宿主提供原生加载器，插件与宿主进程同权限，崩溃未隔离；安装、更新、卸载、启停须重启。'),base+'/turbo-plugin-runtime/src/main/kotlin/dev/turbodl/plugin/native/NativePluginLoaderProvider.kt',t('Loader contract','加载器契约')),('MIT',t('Read the project and each independent plugin license. A release SHA-256 identifies attachment bytes, not authorship, signatures or runtime safety.','请核对项目与每个独立插件许可。发布 SHA-256 对应附件字节，不证明作者身份、数字签名或运行安全。'),base+'/LICENSE','LICENSE')]
    return '<section id="trust" class="section pp-boundary"><h2>'+t('Know the trust boundary','先理解信任边界')+'</h2>'+''.join(f'<div class="pp-boundary-row"><h3>{esc(name)}</h3><div><p>{esc(desc)}</p><a href="{esc(url)}">{esc(label)}</a></div></div>' for name,desc,url,label in facts)+'</section>'
def page(l,h,F):
    import manifest_builder
    t=lambda a,b:T(l,a,b);rows=[]
    for i,p in enumerate(F.OFFICIAL_PLUGINS,1):
        m=manifest(p,F);values=[(t('Category','分类'),m['category']),(t('Protocol labels','协议声明'),fmt(m.get('protocols',[]))),(t('Declared plugin version','清单插件版本'),m['version']),(t('Required API','所需 API'),m['turbodl']['requiredApiVersion']),(t('License declaration','许可声明'),m.get('license','—'))]
        fields=''.join(f'<div><dt>{esc(k)}</dt><dd><code>{esc(v)}</code></dd></div>' for k,v in values)
        rows.append(f'<article class="pp-module" id="official-{esc(m["id"])}"><div class="pp-module-id"><code>{esc(m["id"])}</code><h3>{esc(m["name"])}</h3><p>{md_inline(p["summary"][l])}</p></div><dl class="pp-meta">{fields}</dl>{links(p,l,h,F)}</article>')
    cats=''.join(f'<div><code>{esc(k)}</code><span>{md_inline(v[l])}</span></div>' for k,v in F.PLUGIN_CATEGORIES)
    return f'''<section class="pp-head"><p class="tdl-kicker">PLUGIN RUNTIME</p><h1>{t('Extend the engine.','扩展下载引擎。')}</h1><p class="lead">{t('Three official modules and typed extension contracts. The standalone JVM core does not depend on the plugin framework.','三个官方模块与类型化扩展契约；独立 JVM 核心不依赖插件框架。')}</p><nav class="pp-links" aria-label="{t('Plugin topics','插件主题')}"><a href="#official">{t('Official modules','官方模块')}</a><a href="#manifest-builder">{t('Build a manifest','编写清单')}</a><a href="#trust">{t('Trust boundary','信任边界')}</a><a href="{h('doc-plugins')}">{t('Authoring guide','开发指南')}</a></nav></section><section id="official" class="section"><h2>{t('Official modules','官方模块')}</h2><p>{t('Source-manifest metadata may differ from the current release artifact version.','源码清单自报插件版本与当前发布构件版本可能不同。')}</p>{''.join(rows)}</section><section class="section pp-category"><h2>{t('Publication categories','发布分类')}</h2><p>{t('Six market categories, not access controls.','六种市场分类，不是访问控制。')}</p><div class="pp-categories">{cats}</div><a href="{h('doc-market')}">{t('Publishing convention','发布规范')}</a></section>{manifest_builder.render(l,F)}{safety(l,F)}'''
def detail(p,l,h,F):
    t=lambda a,b:T(l,a,b);m=manifest(p,F);a=m.get('artifact',{})
    values=[(t('Manifest schema version','清单格式版本'),m['manifestVersion']),(t('Declared plugin version','声明的插件版本'),m['version']),(t('Category','分类'),m['category']),(t('License declaration','许可声明'),m.get('license','—')),(t('Required public API','所需公开 API'),m['turbodl']['requiredApiVersion']),(t('Current source public API','当前源码公开 API'),F.API_VERSION),(t('Entry language','入口语言'),m['entry']['language']),(t('Entry class / script','入口类或脚本'),m['entry']['pluginClass']),(t('Protocol labels','协议声明'),fmt(m.get('protocols',[]))),(t('Capability labels','能力声明'),fmt(m.get('capabilities',[]))),(t('Extension points','扩展点'),fmt(m.get('extensionPoints',[]))),(t('Source manifest coordinates','源码清单坐标'),a.get('coordinates',a.get('url','—')))]
    fields=''.join(f'<div><dt>{esc(k)}</dt><dd><code>{esc(v)}</code></dd></div>' for k,v in values)
    refuse=''.join(f'<li>{md_inline(x)}</li>' for x in p['refuses'][l])
    abi=f'<p>{t("Kotlin public API and QuickJS host ABI are distinct. v0.8.3 release notes announce QuickJS ABI v2.","Kotlin 公开 API 与 QuickJS 宿主 ABI 是不同契约。v0.8.3 发布说明宣布 QuickJS ABI v2。")}</p><a href="{esc(F.LATEST["url"])}">{t("Release notes","发布说明")}</a>' if m['id']=='loader.js' and F.LATEST.get("tag")=="v0.8.3" else ''
    return f'''<section class="pp-head"><p class="tdl-kicker">{esc(m['id'])}</p><h1>{esc(m['name'])}</h1><p class="lead">{md_inline(p['summary'][l])}</p>{links(p,l,h,F,True)}</section><section class="section pp-detail"><h2>{t('Declared contract','声明契约')}</h2><p>{t('Source metadata, not a runtime compatibility test.','以下是源码清单，不是运行兼容性测试。')}</p><dl class="pp-meta">{fields}</dl>{abi}</section><section class="section"><h2>{t('Explicit limitations','明确限制')}</h2><ul>{refuse}</ul><p>{md_inline(p['refuses_note'][l])}</p></section><section class="section"><details><summary>{t('Raw source manifest','原始源码清单')}</summary>{code_block(json.dumps(m,ensure_ascii=False,indent=2),'turbodl-plugin.json')}</details></section><p class="pp-links"><a href="{h('plugins')}#trust">{t('Trust boundary','信任边界')}</a><a href="{h('plugins')}">{t('All official plugins','全部官方插件')}</a></p>'''
