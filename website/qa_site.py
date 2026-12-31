#!/usr/bin/env python3
"""Offline website regression gate. No network access or data mutations."""
import argparse, hashlib, json, re, subprocess
from collections import Counter
from html.parser import HTMLParser
from pathlib import Path, PurePosixPath
from urllib.parse import urlsplit, urljoin, unquote

class Page(HTMLParser):
    def __init__(self, source):
        super().__init__(convert_charrefs=True)
        self.ids=[]; self.links=[]; self.active=[]; self.h1=0; self.forms=0; self.lang=''; self.alt={}; self.can=[]; self.finders=[]; self.noindex=False
        self.feed(source)
    def handle_starttag(self, tag, attrs):
        a=dict(attrs)
        if 'id' in a: self.ids.append(a['id'])
        if tag=='h1': self.h1+=1
        if tag=='html': self.lang=a.get('lang','')
        if tag=='form': self.forms+=1
        if tag=='meta' and a.get('name')=='robots': self.noindex='noindex' in a.get('content','').lower()
        if tag=='link' and 'hreflang' in a: self.alt[a['hreflang']]=a.get('href')
        if tag=='link' and a.get('rel')=='canonical': self.can.append(a.get('href'))
        if 'data-site-finder' in a: self.finders.append((a.get('data-base',''),a.get('data-source','')))
        active=tag in {'script','img','iframe','audio','video','source','object','embed'} or (tag=='link' and bool(set(a.get('rel','').split()) & {'stylesheet','preconnect','dns-prefetch','preload','prefetch','modulepreload'}))
        for attr in ('href','src','poster'):
            if attr in a:
                value=a[attr]; self.links.append((tag,attr,value))
                if active and (value.startswith('//') or urlsplit(value).scheme in {'http','https'}): self.active.append((tag,attr,value))
        if active and re.search(r'(?:https?:)?//',a.get('srcset',''),re.I): self.active.append((tag,'srcset',a['srcset']))

def main():
    ap=argparse.ArgumentParser(); ap.add_argument('--baseline',default='HEAD'); ap.add_argument('--out',default='docs'); args=ap.parse_args()
    repo=Path(__file__).resolve().parents[1]; out=repo/args.out; errors=[]; checks=Counter()
    def check(cond,kind,*info):
        checks[kind]+=1
        if not cond: errors.append((kind,*info))
        return bool(cond)
    def git(*argv): return subprocess.check_output(['git','-C',str(repo),*argv],text=True,encoding='utf-8')
    def relsafe(name):
        return isinstance(name,str) and bool(name) and not any(c in name for c in ('\\',':','\0')) and not name.startswith('/') and all(p not in ('','.','..') for p in name.split('/'))
    manifest=json.loads((out/'.site-manifest.json').read_text(encoding='utf-8'))
    if not isinstance(manifest,list): raise ValueError('Invalid site manifest')
    check(len(set(manifest))==len(manifest),'manifest-unique')
    for n in manifest:
        if not check(relsafe(n),'manifest-path',n): continue
        p=out/n
        check(p.is_file() and not p.is_symlink() and p.resolve().is_relative_to(out.resolve()),'manifest-file',n)
        check(not any(x.startswith('.') for x in PurePosixPath(n).parts) or n in {'.nojekyll','.site-asset-history.json'},'manifest-hidden',n)
    root=out.resolve(); existing={str(p.relative_to(out)) for p in out.rglob('*') if p.is_file() and not p.is_symlink()}; safe_cache={}; index_cache={}
    pages={str(p.relative_to(out)):Page(p.read_text(encoding='utf-8')) for p in out.rglob('*.html') if p.is_file() and not p.is_symlink()}
    baseline=[n[5:] for n in git('ls-tree','-r','--name-only',args.baseline,'docs').splitlines() if n.startswith('docs/') and n.endswith('.html')]
    oldids=0
    for n in baseline:
        if not check(n in pages,'baseline-page',n): continue
        old=Page(git('show',f'{args.baseline}:docs/{n}')); oldids+=len(old.ids)
        for i in old.ids: check(i in pages[n].ids,'baseline-id',n,i)
    for name,p in pages.items():
        check(name in manifest,'manifest-page',name); check(p.h1==1,'h1',name,p.h1); check(len(p.ids)==len(set(p.ids)),'unique-id',name); check(not p.forms,'no-form',name); check(not p.active,'no-remote-active',name,p.active)
        if name=='404.html': check(p.noindex,'404-noindex',name)
        else:
            pair=name[3:] if name.startswith('zh/') else 'zh/'+name
            if check(pair in pages,'language-pair',name,pair):
                q=pages[pair]; check(p.lang==('zh-CN' if name.startswith('zh/') else 'en'),'html-lang',name,p.lang)
                check(len(p.can)==1 and p.can[0]==p.alt.get(p.lang),'canonical',name,p.can,p.alt)
                check(len(q.can)==1 and q.can[0]==p.alt.get(q.lang),'alt-target',name,pair)
                check(p.alt==q.alt and p.alt.get('x-default')==p.alt.get('en'),'alt-reciprocal',name)
        for mount in ('/','/TurboDL/','/versions/qa/'):
            aliases=[name,name[:-10]] if name.endswith('index.html') else [name]
            for alias in aliases:
                url='https://qa.invalid'+mount+alias
                def target(value,base=url):
                    u=urlsplit(urljoin(base,value)); path=u.path
                    if u.netloc!='qa.invalid' or not path.startswith(mount): return None,None
                    dest=unquote(path[len(mount):]); dest=dest+'index.html' if not dest or dest.endswith('/') else dest
                    if not relsafe(dest): return None,None
                    if dest not in existing and dest+'/index.html' in existing:dest+='/index.html'
                    if dest not in safe_cache:safe_cache[dest]=(out/dest).resolve().is_relative_to(root)
                    if not safe_cache[dest]: return None,None
                    return dest,unquote(u.fragment)
                for tag,attr,value in p.links:
                    scheme=urlsplit(value).scheme.lower()
                    check(scheme!='javascript','no-javascript-url',name,value)
                    if scheme or value.startswith('//'): continue
                    dest,fragment=target(value)
                    if not check(dest is not None and dest in existing,'internal-link',name,mount,alias,value,dest): continue
                    if fragment and dest in pages: check(fragment in pages[dest].ids,'fragment',name,mount,value,fragment)
                for base,source in p.finders:
                    base_url=urljoin(urljoin(url,base),'.'); check(base_url=='https://qa.invalid'+mount,'finder-base',name,mount,base)
                    dest,_=target(source)
                    if not check(dest is not None and dest in existing,'finder-source',name,mount,source): continue
                    if dest not in index_cache:index_cache[dest]=json.loads((out/dest).read_text(encoding='utf-8'))
                    records=index_cache[dest]; check(isinstance(records,list),'finder-json',name,dest)
                    if not isinstance(records,list): continue
                    seen=set()
                    for rec in records:
                        if not check(isinstance(rec,dict) and all(isinstance(rec.get(k),str) and rec[k] for k in ('title','desc','path')),'finder-record',name,rec): continue
                        dst,frag=target(rec['path'],base_url)
                        check(bool(dst in pages and frag and frag in pages[dst].ids and pages[dst].lang==p.lang),'finder-heading',name,mount,rec['path'])
                        check((dst,frag) not in seen,'finder-unique',name,rec['path']); seen.add((dst,frag))
    pattern=re.compile(r'\.([0-9a-f]{8})\.(?:css|js|json)$')
    for p in (out/'assets').rglob('*'):
        if not p.is_file() or p.is_symlink(): continue
        m=pattern.search(p.name)
        if m: check(hashlib.sha256(p.read_bytes()).hexdigest()[:8]==m.group(1),'fingerprint',str(p.relative_to(out)))
        if p.suffix=='.css':
            text=p.read_text(encoding='utf-8'); check(not re.search(r'(?:url\(\s*["\x27]?|@import\s+["\x27])(?:https?:)?//',text,re.I),'css-remote',str(p.relative_to(out)))
    print(f'Pages: {len(pages)} / baseline {len(baseline)}; baseline IDs preserved: {oldids}; checks: {sum(checks.values())}; errors: {len(errors)}')
    print(dict(sorted(checks.items())))
    for err in errors[:30]: print('FAIL',err)
    return 1 if errors else 0
if __name__=='__main__': raise SystemExit(main())
