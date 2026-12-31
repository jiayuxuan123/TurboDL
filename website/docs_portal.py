"""Task-led documentation index, all actual routes remain visible without JS."""
from sitekit import esc

def page(lang,href,F):
    en=lang=='en';t=lambda a,b:a if en else b
    docs={d['key']:d for d in F.DOC_PAGES}
    routes=[('doc-readme','Integrate the engine','集成下载引擎','SDK, CLI and API','SDK、命令行与 API'),('doc-plugins','Author a plugin','编写插件','Interfaces and lifecycle','接口与生命周期'),('doc-convention','Compatibility & safety','兼容性和安全','Contracts and version negotiation','接口契约与版本协商'),('doc-js','JavaScript host ABI','JavaScript 宿主 ABI','Capabilities and script boundaries','能力与脚本边界'),('doc-arch','Loader internals','加载器架构','Runtime ownership and unload','运行时归属与卸载'),('doc-manifest','Manifest reference','清单字段参考','Schema, fields and examples','Schema、字段和示例'),('doc-market','Publish & discover','发布与发现','GitHub topic and manifest','GitHub topic 与清单')]
    menu=''.join(f'<a href="{href(key)}"><strong>{esc(t(a,b))}</strong><span>{esc(t(c,d))}</span></a>' for key,a,b,c,d in routes)
    def row(d):
        key=d['key'];source=(d.get('src_zh') if not en and d.get('src_zh') else d.get('src_en')) or 'docs/plugins/turbodl-plugin.schema.json'
        fallback='' if en or d.get('src_zh') or key=='doc-manifest' else t('Original text','原始文档')
        return f'<li><a href="{href(key)}"><div><strong>{esc(d["title"][lang])}</strong><p>{esc(d["blurb"][lang])}</p></div><div class="tdl-doc-source"><code>{esc(source)}</code><small>{esc(fallback)}</small></div></a></li>'
    groups=''.join(f'<section id="manual-{group}" class="tdl-manual-group"><h2>{esc(label[lang])}</h2><ul class="tdl-doc-list">'+''.join(row(d) for d in F.DOC_PAGES if d['group']==group)+'</ul></section>' for group,label in F.DOC_GROUPS.items())
    return f'''<section class="tdl-manual-mast"><div><p class="tdl-kicker">{t('Documentation / source-backed','文档 / 源文件生成')}</p><h1>{t('Engineering manual','工程手册')}</h1><p class="lead">{t('Start with your task. Every page is rendered from the repository or its exact JSON schema.','从实际任务开始。每一页来自仓库原始文档或 JSON Schema。')}</p><div class="btn-row"><button class="btn btn-primary" type="button" data-site-find-open hidden>{t('Search pages and sections','查找页面与章节')}</button><a class="btn" href="{href('download')}">{t('Download SDK','下载 SDK')}</a></div></div><nav class="tdl-manual-tasks" aria-label="{t('Common documentation tasks','常用文档任务')}">{menu}</nav></section><div class="tdl-manual-index"><nav aria-label="{t('Document categories','文档分类')}"><a href="#manual-docs">{t('Documentation','文档')}</a><a href="#manual-legal">{t('Terms and policies','协议与说明')}</a><a href="{F.BLOB}/PERF.md">{t('Performance ledger','性能记录')}</a></nav><div>{groups}</div></div>'''
