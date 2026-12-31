"""Release-exact bilingual download desk and history. No guessed assets."""
import re
from cli_builder import render as cli_builder
from sitekit import esc,icon,code_block

def size(n):
    n=int(n)
    return f'{n/1048576:.1f} MiB' if n>=1048576 else f'{n/1024:.1f} KiB' if n>=1024 else f'{n} B'

def digest(a):
    v=a.get('sha256') or ''
    return v.lower() if re.fullmatch(r'[a-fA-F0-9]{64}',v) else ''

def kind(a):
    n=a['name']
    if re.fullmatch(r'turbodl-cli(?:-[\w.]+)*\.jar',n): return 'jvm'
    if re.fullmatch(r'TurboDL-.+-windows-x64(?:-portable)?\.zip',n): return 'win'
    if re.fullmatch(r'TurboDL-.+-linux-x64\.(?:deb|tar\.gz)',n): return 'linux'
    if re.fullmatch(r'TurboDL-.+-android-jniLibs\.zip',n): return 'android'
    if re.fullmatch(r'TurboDL-.+-(?:polyglot-local|native-windows-android)\.zip',n): return 'multi'
    if re.fullmatch(r'TurboDL-.+-mavenLocal\.zip',n): return 'maven'
    if re.fullmatch(r'turbodl-core-.+\.(?:jar|pom|module)',n): return 'sdk'
    if re.fullmatch(r'turbo-plugin-.+\.(?:jar|pom|module)',n): return 'plugins'
    return 'other'

def pick(r,keys):return [a for a in r.get('assets',[]) if kind(a) in keys]

def rows(assets,F,en,verify=False):
    out=[]
    for a in assets:
        d=digest(a)
        sha=f'<details class="tdl-digest"><summary>SHA-256</summary><code>{d}</code></details>' if d else '<span class="small muted">'+('Checksum not supplied' if en else '未提供校验值')+'</span>'
        choose=f'<button class="tdl-verify-pick" type="button" data-tdl-pick="{esc(a["name"])}" hidden>{"Verify file" if en else "校验此文件"}</button>' if verify and d else ''
        out.append(f'<li class="tdl-file"><div class="tdl-file-info"><strong class="mono">{esc(a["name"])}</strong><span class="muted small">{esc(size(a["size"]))}</span></div><div class="tdl-file-links"><a class="tdl-file-download" href="{esc(F.release_download_url(a["url"]))}">{icon("download")}{"Download" if en else "下载"}</a><a href="{esc(a["url"])}">GitHub</a>{choose}</div>{sha}</li>')
    return '<ul class="tdl-files">'+''.join(out)+'</ul>' if out else ''

def track(id,title,desc,files,F,en,extra=''):
    return f'<section class="tdl-track" id="{id}"><div class="tdl-track-copy"><h2>{esc(title)}</h2><p>{esc(desc)}</p></div><div class="tdl-track-body">{rows(files,F,en,True)}{extra}</div></section>'

def verifier(assets,en):
    opts=''.join(f'<option value="{esc(a["name"])}" data-sha="{digest(a)}" data-size="{esc(a["size"])}"{" selected" if kind(a)=="jvm" else ""}>{esc(a["name"])}</option>' for a in assets if digest(a))
    if not opts:return '<section id="verify"><p>'+('No checksums are available.' if en else '没有发布校验值。')+'</p></section>'
    return f'''<section class="tdl-verify" id="verify" data-tdl-verify><div class="tdl-track-copy"><h2>{'Verify before running' if en else '运行前先校验'}</h2><p>{'Compare your local file with the SHA-256 recorded by GitHub for this release. No upload, execution or signature check. Browser limit: 64 MiB.' if en else '与本次发布 GitHub 记录的 SHA-256 对照。本地读取，不上传、不运行文件，也不是签名认证。浏览器上限 64 MiB。'}</p></div><div class="tdl-track-body"><div class="tdl-verify-controls" data-tdl-controls hidden><label>{'Release attachment' if en else '发布附件'}<select data-tdl-expected>{opts}</select></label><output data-tdl-expected-meta></output><label>{'Local file' if en else '本地文件'}<input type="file" data-tdl-file></label><div class="btn-row"><button type="button" class="btn btn-primary" data-tdl-check disabled>{'Compute SHA-256' if en else '计算 SHA-256'}</button><button type="button" class="btn" data-tdl-clear>{'Clear' if en else '清除'}</button></div><p data-tdl-result role="status" aria-live="polite"></p><code class="tdl-computed" data-tdl-computed hidden></code></div><p class="small muted" data-tdl-manual>{'For larger files or unsupported browsers, use a local tool and compare all 64 digits with the manifest.' if en else '大文件或浏览器不支持时，使用本机工具，并与附件清单中的完整 64 位摘要对照。'}</p>{code_block('sha256sum ./FILE\n# macOS: shasum -a 256 ./FILE\n# PowerShell: Get-FileHash -Algorithm SHA256 ./FILE','SHA-256')}</div></section>'''

def page(lang,href,F):
    en=lang=='en';r=F.LATEST;a=r['assets'];tag=esc(r['tag']);chan=('Prerelease' if en else '预发布') if r['prerelease'] else ('Stable release' if en else '正式发布')
    cli=pick(r,{'jvm'});native=pick(r,{'win','linux','multi'});android=pick(r,{'android'});sdk=pick(r,{'maven','sdk'});plug=pick(r,{'plugins'})
    nav=[('native','Native' if en else '原生产物'),('jvm','JVM CLI' if en else 'JVM 命令行'),('cli-builder','Command builder' if en else '命令生成器'),('android','Android JNI'),('sdk','JVM SDK / Maven'),('plugin-mods','Plugins' if en else '插件模块'),('verify','SHA-256'),('all-files','All files' if en else '全部附件')]
    navhtml=''.join(f'<a href="#{i}">{esc(t)}</a>' for i,t in nav)
    def missing(t):return f'<p class="tdl-unavailable">{esc(t)}</p>'
    prev=next((x for x in F.RELEASES if x['tag']!=r['tag'] and not x['prerelease'] and pick(x,{'linux'})),None)
    linux_extra=''
    if not pick(r,{'linux'}):
        linux_extra=missing('No standalone Linux archive in this release.' if en else '本版没有独立 Linux 原生软件包。')
        if prev:
            linux_extra+=f'<details class="tdl-previous"><summary>{"Previous stable Linux packages" if en else "历史稳定版 Linux 软件包"} · {esc(prev["tag"])}</summary><p class="small muted">{"Different version, not a current-release substitute." if en else "版本不同，并非当前版本的替代附件。"}</p>{rows(pick(prev,{"linux"}),F,en)}</details>'
    native_extra=linux_extra if native else missing('No native package attached to this release.' if en else '本次发布没有原生安装产物。')+linux_extra
    cli_extra=code_block(f'java -jar {cli[0]["name"]} --version\njava -jar {cli[0]["name"]} <url> -o out.bin -c 16\njava -jar {cli[0]["name"]} --batch tasks.txt --jobs 4','Java 17+') if cli else missing('No standalone CLI JAR in this release.' if en else '本次发布未附独立命令行 JAR。')
    android_extra=missing('No separate Android JNI archive in this release.' if en else '本次发布无独立 Android JNI 包。') if not android else ''
    maven=pick(r,{'maven'})
    sdk_extra=(code_block(f'unzip {maven[0]["name"]} -d "$HOME/.m2/repository"','Maven local')+code_block(f'repositories {{\n    mavenLocal()\n    mavenCentral()\n}}\ndependencies {{\n    implementation("dev.turbodl:turbodl-core:{F.LATEST_VERSION}")\n}}','build.gradle.kts')) if maven else missing('No offline Maven bundle attached.' if en else '本次发布未附离线 Maven 仓库。')
    return f'''<section class="tdl-download-head"><p class="tdl-release-label"><span class="mono">{tag}</span> · {chan} · {esc((r['published'] or '')[:10])} UTC</p><h1>{'Choose your delivery.' if en else '选择你的交付方式。'}</h1><p class="lead">{'Run a CLI, embed the SDK or add an optional module. Every listed file belongs to its stated release.' if en else '运行命令行、嵌入 SDK，或按需扩展插件。每个附件均对应明确的发布版本。'}</p><div class="tdl-download-meta"><a href="{esc(r['url'])}">{'Release notes' if en else '发布说明'}</a><a href="{href('changelog')}">{'Release history' if en else '历史版本'}</a><span>{len(a)} {'attachments' if en else '个附件'}</span></div></section>
<nav class="tdl-task-map" aria-label="{'Download by task' if en else '按任务下载'}">{navhtml}</nav>
{track('native','Native binaries' if en else '原生产物','Platform-specific archives attached to this release. Read release notes first.' if en else '本版实际发布的原生平台文件。使用前请阅读对应版本说明。',native,F,en,native_extra)}
{track('jvm','Standalone JVM CLI' if en else '独立 JVM 命令行','Requires Java 17+.' if en else '需要 Java 17+。',cli,F,en,cli_extra)}
{cli_builder(lang,cli[0],r["tag"]) if cli else '<section id="cli-builder"><p>'+('No current JVM CLI to generate a command for.' if en else '当前发行缺少 JVM CLI，无法生成本版命令。')+'</p></section>'}
{track('android','Android JNI','Native libraries for an Android host, not an installable APK.' if en else '供 Android 宿主项目集成的原生库，不是可安装 APK。',android,F,en,android_extra)}
{track('sdk','Embed the SDK' if en else '嵌入 SDK','Use the release-local Maven repository; the core does not require the plugin framework.' if en else '使用本地 Maven 仓库解析本版构件；核心不依赖插件框架。',sdk,F,en,sdk_extra)}
{track('plugin-mods','Optional modules' if en else '可选插件模块','Runtime, bootstrap, HLS, JavaScript loader and link parser artifacts.' if en else '运行时、基础装配、HLS、JavaScript 加载器与解析模块。',[x for x in plug if x['name'].endswith('.jar')],F,en,f'<a href="{href("plugins")}">'+('Plugin details' if en else '插件详情')+'</a>')}
{verifier(a,en)}
<section id="all-files" class="section tdl-asset-manifest"><h2>{'All release attachments' if en else '本版全部附件'} · {len(a)}</h2><p class="small muted">{'Project cache and GitHub originals; published digests are not signatures.' if en else '项目缓存入口与 GitHub 原始附件。发布摘要不是数字签名。'}</p><details><summary>{'Show every file' if en else '展开全部文件'} · {len(a)}</summary>{rows(a,F,en,True)}</details></section>
<section class="section tdl-relay"><h2>{'Browser link relay' if en else '浏览器链接中继'}</h2><p>{'Copy the current tab URL or a shell-specific CLI command for review. Local history is optional. Distributed separately from release assets.' if en else '复制当前标签页链接或对应 Shell 的 CLI 命令，运行前请核对。本地历史默认关闭；此扩展不计入 Release 附件。'}</p><div class="btn-row"><a class="btn btn-primary" href="{{ASSET:extensions/turbodl-link-relay.zip}}" download>{icon('download')}{'Extension ZIP' if en else '扩展 ZIP'}</a><a class="btn" href="https://developer.chrome.com/docs/extensions/get-started/tutorial/hello-world#load-unpacked">{'Load unpacked in Chrome' if en else 'Chrome 加载未打包扩展'}</a></div></section>
<section class="section"><h2>{'Previous versions' if en else '历史版本'}</h2><p>{'Find a specific tag with source notes and actual assets.' if en else '按标签查找对应版本说明及真实附件。'}</p><a class="btn" href="{href('changelog')}">{'Browse release history' if en else '查看发布历史'} · {len(F.RELEASES)}</a></section>'''

def history(lang,href,F):
    en=lang=='en';newest=F.LATEST;entries=[]
    for r in F.RELEASES:
        label=('Prerelease' if en else '预发布') if r['prerelease'] else ('Stable' if en else '正式版')
        summary='\n'.join(x.rstrip() for x in re.sub(r'\*\*|`','',r.get('summary') or '').splitlines())
        entries.append(f'''<details class="tdl-release-row" data-tdl-release data-channel="{'pre' if r['prerelease'] else 'stable'}" data-tag="{esc(r['tag'])}"{' open' if r['tag']==newest['tag'] else ''}><summary><span class="mono">{esc(r['tag'])}</span><span>{label}</span><time datetime="{esc(r['published'] or '')}">{esc((r['published'] or '')[:10])}</time><span>{len(r['assets'])} {'files' if en else '附件'}</span></summary><div class="tdl-release-body"><p>{'Release-note excerpt (original language)' if en else '发布说明摘要（原文）'}</p><p>{esc(summary)}</p><a href="{esc(r['url'])}">{'Full notes and files' if en else '完整说明与附件'}</a><details class="tdl-historical-files"><summary>{'File manifest' if en else '附件清单'} · {len(r['assets'])}</summary>{rows(r['assets'],F,en)}</details></div></details>''')
    return f'''<section class="tdl-download-head"><p class="tdl-release-label">RELEASE HISTORY</p><h1>{'Release history' if en else '发布历史'}</h1><p class="lead">{'The recorded GitHub releases, including prereleases. Attachment counts and dates come from the committed release snapshot.' if en else '本站发布快照中的正式版与预发布版，日期与附件均来自已保存的 GitHub 发布记录。'}</p><div class="tdl-download-meta"><a href="{href('download')}">{'Download current release' if en else '当前版本下载'} · {esc(newest['tag'])}</a><a href="{F.REPO}/releases">GitHub {'all releases' if en else '全部发布'}</a><a href="{F.REPO}/tags">{'Tags' if en else '标签'}</a></div></section><section data-tdl-history><div class="tdl-history-controls" hidden><label>{'Version' if en else '查找版本'}<input type="search" data-tdl-version placeholder="v0.8.3"></label><label>{'Channel' if en else '发布渠道'}<select data-tdl-channel><option value="all">{'All' if en else '全部'}</option><option value="stable">{'Stable' if en else '正式版'}</option><option value="pre">{'Prerelease' if en else '预发布'}</option></select></label><p data-tdl-count role="status"></p></div><div class="tdl-release-list">{''.join(entries)}</div><p hidden data-tdl-none>{'No matching release in this snapshot.' if en else '本快照内没有匹配版本。'}</p></section>'''
