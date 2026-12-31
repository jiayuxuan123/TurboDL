/* TurboDL site behaviour: light/dark theme toggle, scrolled header state,
   tabbed syntax-highlighted IDE window, modal navigation, copy controls,
   runtime switches, doc spy, and language prompt. */

(function () {
  "use strict";

  var root = document.documentElement;
  var systemDark = window.matchMedia
    ? window.matchMedia("(prefers-color-scheme: dark)")
    : { matches: false };
  var reducedMotion = window.matchMedia
    ? window.matchMedia("(prefers-reduced-motion: reduce)")
    : { matches: false };
  var lastTrigger = null;

  function all(scope, selector) {
    return Array.prototype.slice.call((scope || document).querySelectorAll(selector));
  }

  function effectiveDark() {
    var chosen = root.getAttribute("data-theme");
    if (chosen === "dark") return true;
    if (chosen === "light") return false;
    return systemDark.matches;
  }

  function syncTheme() {
    var dark = effectiveDark();
    var zh = root.lang && root.lang.indexOf("zh") === 0;
    all(document, "[data-theme-toggle]").forEach(function (button) {
      button.setAttribute("aria-pressed", dark ? "true" : "false");
      button.setAttribute(
        "aria-label",
        zh ? "深色主题" : "Dark theme"
      );
    });
    var bg=getComputedStyle(root).getPropertyValue("--bg").trim();var color=/^#[0-9a-f]{6}$/i.test(bg)?bg:(dark?"#121212":"#FFFFFF");
    all(document, 'meta[name="theme-color"]').forEach(function (meta) {
      meta.setAttribute("content", color);
    });
  }

  function initTheme() {
    all(document, "[data-theme-toggle]").forEach(function (button) {
      button.addEventListener("click", function () {
        var next = effectiveDark() ? "light" : "dark";
        root.classList.add("theme-switching");
        root.setAttribute("data-theme", next);
        try {
          localStorage.setItem("theme", next);
        } catch (_) {}
        syncTheme();
        void root.offsetHeight;
        window.requestAnimationFrame(function () {
          root.classList.remove("theme-switching");
        });
      });
    });
    if (systemDark.addEventListener) {
      systemDark.addEventListener("change", function () {
        var chosen = root.getAttribute("data-theme");
        if (chosen !== "light" && chosen !== "dark") syncTheme();
      });
    }
    syncTheme();root.setAttribute("data-theme-ready","");
  }

  function initHeaderScroll() {
    var header = document.querySelector("[data-site-header]");
    if (!header) return;
    function sync() {
      header.toggleAttribute("data-scrolled", window.scrollY > 10);
    }
    window.addEventListener("scroll", sync, { passive: true });
    sync();
  }

  function initCodeTabs() {
    all(document, "[data-code-tabs]").forEach(function (box) {
      var tabs = all(box, "[data-code-tab]");
      var panels = all(box, "[data-code-panel]");
      function activate(target, moveFocus) {
        var id = target.getAttribute("data-code-tab");
        tabs.forEach(function (t) {
          var on = t.getAttribute("data-code-tab") === id;
          t.setAttribute("aria-selected", on ? "true" : "false");
          t.setAttribute("tabindex", on ? "0" : "-1");
        });
        panels.forEach(function (p) {
          p.hidden = p.getAttribute("data-code-panel") !== id;
        });
        if (moveFocus) target.focus();
      }
      tabs.forEach(function (tab, i) {
        tab.setAttribute("tabindex", tab.getAttribute("aria-selected") === "true" ? "0" : "-1");
        tab.addEventListener("click", function () { activate(tab, false); });
        tab.addEventListener("keydown", function (event) {
          var next = -1;
          if (event.key === "ArrowRight") next = (i + 1) % tabs.length;
          else if (event.key === "ArrowLeft") next = (i - 1 + tabs.length) % tabs.length;
          else if (event.key === "Home") next = 0;
          else if (event.key === "End") next = tabs.length - 1;
          if (next >= 0) {
            event.preventDefault();
            activate(tabs[next], true);
          }
        });
      });
    });
  }

  function initDialog(dialog,openSelector,closeSelector){
    if(!dialog||typeof dialog.showModal!=='function')return false;
    var triggers=all(document,openSelector),opener=null;
    function close(){if(dialog.open)dialog.close();}
    triggers.forEach(function(b){b.addEventListener('click',function(){if(dialog.open||document.querySelector('dialog[open]'))return;try{dialog.showModal();document.dispatchEvent(new Event('turbodl:dialogchange'));opener=b;b.setAttribute('aria-expanded','true');document.body.classList.add('dialog-open');var first=dialog.querySelector('[autofocus],button,a[href]');if(first)first.focus({preventScroll:true});}catch(_){}});b.hidden=false;});
    all(dialog,closeSelector).forEach(function(b){b.addEventListener('click',close);});
    dialog.addEventListener('click',function(e){if(e.target===dialog){const r=dialog.getBoundingClientRect();if(e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom)close();}else if(e.target.closest&&e.target.closest('a[href^="#"]'))close();});
    dialog.addEventListener('cancel',function(e){e.preventDefault();close();});
    dialog.addEventListener('close',function(){triggers.forEach(function(b){b.setAttribute('aria-expanded','false');});if(!document.querySelector('dialog[open]'))document.body.classList.remove('dialog-open');if(opener&&opener.getClientRects().length)opener.focus({preventScroll:true});opener=null;document.dispatchEvent(new Event('turbodl:dialogchange'));});
    return true;
  }
  function initMenus(){
    var menu=document.getElementById('mobile-menu'),header=document.querySelector('[data-site-header]');
    if(initDialog(menu,'[data-menu-open]','[data-menu-close]')){header&&header.setAttribute('data-nav-ready','');var mq=matchMedia('(max-width:1060px)'),sync=function(){if(!mq.matches&&menu.open)menu.close();};if(mq.addEventListener)mq.addEventListener('change',sync);else mq.addListener&&mq.addListener(sync);}
    var doc=document.getElementById('doc-toc-dialog'),aside=document.querySelector('.doc-aside');
    if(initDialog(doc,'[data-doc-toc-open]','[data-doc-toc-close]')){aside&&aside.setAttribute('data-doc-ready','');var dm=matchMedia('(max-width:1060px)'),ds=function(){if(!dm.matches&&doc.open)doc.close();};if(dm.addEventListener)dm.addEventListener('change',ds);else dm.addListener&&dm.addListener(ds);}
  }
  function writeClipboard(text){
    function legacy(){return new Promise(function(resolve,reject){var area=document.createElement('textarea'),prior=document.activeElement;area.value=text;area.readOnly=true;area.style.cssText='position:fixed;left:0;top:0;opacity:0;pointer-events:none';document.body.append(area);area.select();try{if(!document.execCommand('copy'))throw Error('copy false');resolve();}catch(e){reject(e);}finally{area.remove();if(prior&&prior.focus)prior.focus({preventScroll:true});}});}
    try{if(navigator.clipboard&&navigator.clipboard.writeText)return Promise.resolve(navigator.clipboard.writeText(text)).catch(legacy);}catch(_){}return legacy();
  }
  function initCopyControls(){
    var zh=root.lang.indexOf('zh')===0,label=zh?'复制':'Copy',timers=new WeakMap(),ticket=new WeakMap();
    var live=document.createElement('p');live.className='copy-live';live.setAttribute('role','status');live.style.cssText='position:absolute;width:1px;height:1px;overflow:hidden;clip-path:inset(50%);white-space:nowrap';document.body.append(live);
    all(document,'[data-copy-code],[data-copy]').forEach(function(b){var isCode=b.hasAttribute('data-copy-code'),name=b.querySelector('.copy-label')||b.querySelector('span')||b;name.textContent=label;b.setAttribute('aria-label',isCode?(zh?'复制代码':'Copy code'):(zh?'复制命令或依赖坐标':'Copy command or dependency'));
      b.addEventListener('click',function(){var s;try{s=isCode?b.closest('[data-code-block]').querySelector('code'):document.querySelector(b.getAttribute('data-copy'));}catch(_){return;}if(!s)return;var raw=s.getAttribute('data-raw'),text=raw!==null?raw:(s.value||s.textContent||'');if(!isCode)text=text.trim();var n=(ticket.get(b)||0)+1;ticket.set(b,n);clearTimeout(timers.get(b));function tell(ok){if(ticket.get(b)!==n)return;name.textContent=ok?(zh?'已复制':'Copied'):(zh?'复制失败':'Copy failed');b.dataset.copyState=ok?'pass':'fail';live.textContent=ok?(zh?'已复制。':'Copied.'):(zh?'无法复制，请选择文本手动复制。':'Could not copy. Select the text to copy manually.');timers.set(b,setTimeout(function(){name.textContent=label;delete b.dataset.copyState;},2000));}writeClipboard(text).then(function(){tell(true);},function(){tell(false);});});
    });root.setAttribute('data-copy-ready','');
  }

  function initSwitches() {
    all(document, '[role="switch"]').forEach(function (control) {
      function render() {
        var on = control.getAttribute("aria-checked") === "true";
        var label = control.querySelector(".switch-label");
        if (label) label.textContent = control.getAttribute(on ? "data-on-label" : "data-off-label") || "";
      }
      render();
      control.addEventListener("click", function () {
        control.setAttribute("aria-checked", control.getAttribute("aria-checked") === "true" ? "false" : "true");
        render();
      });
    });
  }

  function initDocSpy(){
    const body=document.querySelector('.doc-body');if(!body)return;const links=all(document,'.toc a[href^="#"]'),map=new Map();for(const a of links){let id;try{id=decodeURIComponent(a.getAttribute('href').slice(1))}catch{continue}if(!map.has(id))map.set(id,[]);map.get(id).push(a)}
    const headings=all(body,'h2[id],h3[id],h4[id]').filter(h=>map.has(h.id));if(!headings.length)return;let frame=0,current=null;
    const mark=id=>{if(current===id)return;current=id;for(const [key,group]of map)for(const a of group){a.classList.toggle('active',key===id);if(key===id)a.setAttribute('aria-current','location');else a.removeAttribute('aria-current')}};
    const refresh=()=>{frame=0;const header=document.querySelector('[data-site-header]'),edge=(header&&getComputedStyle(header).position==='sticky'?header.getBoundingClientRect().height:0)+32;let active=headings[0];for(const h of headings){if(h.getBoundingClientRect().top<=edge)active=h;else break}mark(active.id)};
    const queue=()=>{if(!frame)frame=requestAnimationFrame(refresh)};const exact=()=>{let id;try{id=decodeURIComponent(location.hash.slice(1))}catch{return}if(map.has(id))mark(id);setTimeout(queue,180)};
    window.addEventListener('scroll',queue,{passive:true});window.addEventListener('resize',queue,{passive:true});window.addEventListener('hashchange',exact);if(location.hash)exact();else queue();
  }

  function initManualNav(){if(!window.matchMedia)return;function syncGroup(selector,query){var m=matchMedia(query),els=all(document,selector),sync=function(){els.forEach(function(el){el.open=m.matches;});};sync();if(m.addEventListener)m.addEventListener('change',sync);else m.addListener&&m.addListener(sync);}syncGroup('.manual-nav,.doc-nav-fold,.doc-side-inner>details.toc','(min-width:1061px)');syncGroup('details.footer-column','(min-width:901px)');}

  function initLanguageSuggestion() {
    var key = "turbodl.language";
    var current = document.documentElement.lang.split("-")[0];
    function remember(value) { try { localStorage.setItem(key, value); } catch (_) {} }
    all(document, "[data-site-language]").forEach(function (link) {
      link.addEventListener("click", function () { remember(link.dataset.siteLanguage); });
    });
    try { if (localStorage.getItem(key)) return; } catch (_) {}
    var languages = navigator.languages || [navigator.language || ""];
    var preferred = Array.prototype.map.call(languages, function (v) {
      return v.toLowerCase().split("-")[0];
    }).find(function (v) { return v === "en" || v === "zh"; });
    if (!preferred || preferred === current) return;
    var alternate = document.querySelector('link[rel="alternate"][hreflang="' + (preferred === "zh" ? "zh-CN" : "en") + '"]');
    var localLink = document.querySelector('[data-site-language="' + preferred + '"]');
    if (!alternate || !localLink) return;
    var target = new URL(localLink.href);
    if (target.origin !== location.origin) return;
    target.search = location.search;

    var chinese = preferred === "zh";
    var prompt = document.createElement("section");
    prompt.className = "language-prompt";
    prompt.setAttribute("role", "region");
    prompt.setAttribute("aria-labelledby", "language-prompt-title");
    prompt.lang = preferred;
    var title = document.createElement("h2");
    title.id = "language-prompt-title";
    title.textContent = chinese ? "切换到中文？" : "Switch to English?";
    var desc = document.createElement("p");
    desc.textContent = chinese ? "浏览器首选语言为中文，是否切换？" : "Your browser prefers English. Switch language?";
    var actions = document.createElement("div");
    actions.className = "language-prompt-actions";
    var accept = document.createElement("a");
    accept.href = target.href;
    accept.textContent = chinese ? "切换中文" : "Switch to English";
    accept.addEventListener("click", function () { remember(preferred); });
    var decline = document.createElement("button");
    decline.type = "button";
    decline.textContent = chinese ? "保持英文" : "Keep Chinese";
    decline.addEventListener("click", function () { remember(current); prompt.remove(); });
    actions.append(accept, decline);
    prompt.append(title, desc, actions);
    document.body.append(prompt);
  }

  function init() {
    root.classList.add("js");
    initTheme();
    initHeaderScroll();
    initCodeTabs();
    initMenus();
    // Locale is always manually selectable; no unsolicited language prompt.
    initCopyControls();
    initSwitches();
    initDocSpy();
    initManualNav();
    if (reducedMotion.matches) root.classList.add("reduce-motion");
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init);
  else init();
})();
;(()=>{'use strict';const zh=document.documentElement.lang.startsWith('zh'),tr=(en,cn)=>zh?cn:en;const lab=document.querySelector('[data-tdl-verify]');
if(lab){const $=s=>lab.querySelector(s),controls=$('[data-tdl-controls]'),expected=$('[data-tdl-expected]'),input=$('[data-tdl-file]'),button=$('[data-tdl-check]'),result=$('[data-tdl-result]'),computed=$('[data-tdl-computed]'),clear=$('[data-tdl-clear]'),meta=$('[data-tdl-expected-meta]');if(window.isSecureContext&&window.crypto?.subtle&&window.Blob?.prototype?.arrayBuffer){controls.hidden=false;let generation=0,busy=false;const cap=64*1024*1024;const info=()=>{const opt=expected.selectedOptions[0];return{size:Number(opt?.dataset.size),sha:String(opt?.dataset.sha||'').toLowerCase()}};function sync(){const d=info(),f=input.files[0];button.disabled=busy||!f||!Number.isSafeInteger(d.size)||d.size<0||d.size>cap||f.size!==d.size||!/^[a-f0-9]{64}$/.test(d.sha)}function reset(){generation++;computed.textContent='';computed.hidden=true;const d=info(),f=input.files[0];meta.textContent=expected.value+' · '+d.size.toLocaleString()+' B · SHA-256 '+d.sha;result.textContent=d.size>cap?tr('Over 64 MiB. Use a local checksum tool.','超过 64 MiB，请使用本机校验工具。'):!f?tr('Select a local file.','请选择本地文件。'):f.size!==d.size?tr('Size differs; file content was not read.','文件大小不一致，未读取内容。'):tr('Size matches. Ready to compute.','大小匹配，可以计算。');sync()}
expected.addEventListener('change',reset);input.addEventListener('change',()=>{const f=input.files[0],m=f&&Array.from(expected.options).find(o=>o.value===f.name);if(m)expected.value=m.value;reset()});clear.addEventListener('click',()=>{input.value='';reset()});document.querySelectorAll('[data-tdl-pick]').forEach(b=>{b.hidden=false;b.addEventListener('click',()=>{expected.value=b.dataset.tdlPick;input.value='';reset();lab.scrollIntoView({block:'start',behavior:'instant'});input.focus({preventScroll:true})})});
button.addEventListener('click',async()=>{const f=input.files[0],d=info();if(button.disabled||!f||busy)return;const ticket=++generation;busy=true;sync();result.textContent=tr('Computing locally…','正在本地计算…');try{const buf=await f.arrayBuffer();if(ticket!==generation)return;if(buf.byteLength!==d.size)throw Error('size');const bytes=new Uint8Array(await crypto.subtle.digest('SHA-256',buf));if(ticket!==generation)return;if(bytes.length!==32)throw Error('digest');const hex=Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('');computed.textContent=hex;computed.hidden=false;result.textContent=hex===d.sha?tr('Match: size and SHA-256 agree.','匹配：长度与 SHA-256 一致。'):tr('Mismatch: do not run this file.','摘要不匹配，请勿运行此文件。')}catch{if(ticket===generation)result.textContent=tr('Unable to hash the local file.','无法计算本地文件。')}finally{busy=false;sync()}});reset()}}
const history=document.querySelector('[data-tdl-history]');if(history){const $=s=>history.querySelector(s),q=$('[data-tdl-version]'),channel=$('[data-tdl-channel]'),count=$('[data-tdl-count]'),empty=$('[data-tdl-none]'),rows=Array.from(history.querySelectorAll('[data-tdl-release]'));history.querySelector('.tdl-history-controls').hidden=false;const apply=()=>{let n=0;const query=q.value.normalize('NFKC').trim().toLowerCase(),c=channel.value;for(const row of rows){row.hidden=!(row.dataset.tag.toLowerCase().includes(query)&&(c==='all'||row.dataset.channel===c));if(!row.hidden)n++}count.textContent=n+'/'+rows.length+' '+tr('releases','条发布');empty.hidden=n!==0};q.addEventListener('input',apply);channel.addEventListener('change',apply);apply()}
})();
;(()=>{'use strict';const code=document.querySelector('#td-config-code'),fields=[...document.querySelectorAll('[data-config-field]')],clear=document.querySelector('[data-config-reset]'),status=document.querySelector('[data-config-status]');if(!code||fields.length!==6||!clear)return;const zh=document.documentElement.lang.startsWith('zh');function sync(){const raw='TurboConfig(\n'+fields.map(b=>'    '+b.dataset.configField+' = '+(b.getAttribute('aria-checked')==='true')).join(',\n')+'\n)';code.textContent=raw;code.dataset.raw=raw;if(status)status.textContent=zh?'配置片段已更新（未执行下载）。':'Configuration snippet updated. Not executed.'}for(const b of fields)b.addEventListener('click',()=>queueMicrotask(sync));clear.addEventListener('click',()=>{for(const b of fields)if(b.getAttribute('aria-checked')!==(b.dataset.configDefault||'true'))b.click();sync()});sync()})();
;(()=>{'use strict';
 const dialog=document.querySelector('[data-site-finder]'),opens=[...document.querySelectorAll('[data-site-find-open]')];if(!dialog||!opens.length||typeof dialog.showModal!=='function')return;
 const input=dialog.querySelector('[data-site-find-input]'),status=dialog.querySelector('[data-site-find-status]'),list=dialog.querySelector('[data-site-find-list]'),close=dialog.querySelector('[data-site-find-close]');if(!input||!status||!list||!close)return;
 const zh=document.documentElement.lang.startsWith('zh'),norm=s=>String(s||'').normalize('NFKC').toLowerCase().trim();const records=Array.from(list.querySelectorAll('[data-search-entry]')).map((el,order)=>({el,order,a:el.querySelector('a'),title:norm(el.querySelector('strong')?.textContent),text:norm(el.textContent),featured:el.dataset.featured==='yes'}));
 const cap=12;let lastFocus=null,navigating=false,load='idle';const pagePaths=new Set(records.map(r=>new URL(r.a.href).pathname));
 function update(){const q=norm(input.value),terms=q?q.split(/\s+/):[],prior=document.activeElement;let rows=records.filter(r=>terms.length?terms.every(t=>r.text.includes(t)):r.featured);if(terms.length){const score=r=>(r.title===q?50:0)+(r.title.startsWith(q)?20:0)+terms.reduce((n,t)=>n+(r.title.includes(t)?4:0),0);rows.sort((a,b)=>score(b)-score(a)||a.order-b.order)}const shown=rows.slice(0,cap);records.forEach(r=>{r.el.hidden=true});shown.forEach(r=>{r.el.hidden=false;list.append(r.el)});if(prior&&list.contains(prior)){if(shown.some(r=>r.a===prior))prior.focus({preventScroll:true});else input.focus({preventScroll:true})}else list.scrollTop=0;
 status.textContent=terms.length?(rows.length?(zh?'匹配 '+rows.length+' 项':'Found '+rows.length+' matches')+(rows.length>cap?(zh?' · 显示前 '+cap+' 项，可细化关键词。':' · showing first '+cap+'; refine query.'):(zh?'。':'.')):(zh?'没有匹配入口；试试其他关键词。':'No matches. Try another keyword.')):(zh?'常用入口 · 搜索页面与文档章节。':'Common destinations · search pages and documentation sections.');if(load==='loading')status.textContent+=zh?' 正在载入章节索引。':' Loading section index.';if(load==='failed')status.textContent+=zh?' 章节索引暂不可用，仍可按页面搜索。':' Section index unavailable; page search still works.';
 }
 function loadTopics(){if(load!=='idle')return;load='loading';update();try{const base=new URL('.',new URL(dialog.dataset.base,location.href)),source=new URL(dialog.dataset.source,location.href);if(base.origin!==location.origin||source.origin!==location.origin||!source.pathname.startsWith(base.pathname))throw Error('source');fetch(source.href,{credentials:'omit',redirect:'error',cache:'no-cache'}).then(r=>{if(!r.ok)throw Error('index');return r.json()}).then(data=>{if(!Array.isArray(data)||data.length>2000)throw Error('index');for(const x of data){if(!x||typeof x.title!=='string'||typeof x.desc!=='string'||typeof x.path!=='string')continue;let url;try{url=new URL(x.path,base)}catch(_){continue}if(url.origin!==location.origin||!pagePaths.has(url.pathname)||!url.hash)continue;const el=document.createElement('li'),a=document.createElement('a'),title=document.createElement('strong'),desc=document.createElement('span');el.dataset.searchEntry='';a.href=url.href;title.textContent=x.title;desc.textContent=x.desc;a.append(title,desc);el.append(a);el.hidden=true;list.append(el);records.push({el,a,title:norm(x.title),text:norm(x.title+' '+x.desc),featured:false,order:records.length})}load='ready';if(dialog.open)update()}).catch(()=>{load='failed';if(dialog.open)update()})}catch(_){load='failed';update()}}
 function show(){if(dialog.open){input.focus();return}if(document.querySelector('dialog[open]'))return;lastFocus=document.activeElement;navigating=false;input.value='';update();try{dialog.showModal();document.dispatchEvent(new Event('turbodl:dialogchange'));document.body.classList.add('dialog-open');input.focus({preventScroll:true});loadTopics()}catch(_){lastFocus=null}}
 opens.forEach(b=>{b.addEventListener('click',show);b.hidden=false});close.addEventListener('click',()=>dialog.close());input.addEventListener('input',update);dialog.addEventListener('click',e=>{if(e.target===dialog){const r=dialog.getBoundingClientRect();if(e.clientX<r.left||e.clientX>r.right||e.clientY<r.top||e.clientY>r.bottom)dialog.close()}});dialog.addEventListener('close',()=>{if(!document.querySelector('dialog[open]'))document.body.classList.remove('dialog-open');if(!navigating&&lastFocus?.getClientRects().length)lastFocus.focus({preventScroll:true});lastFocus=null;navigating=false;document.dispatchEvent(new Event('turbodl:dialogchange'))});
 dialog.addEventListener('keydown',e=>{if(e.isComposing||e.keyCode===229)return;if(e.key==='Escape'){e.preventDefault();dialog.close();return}const links=Array.from(list.querySelectorAll('[data-search-entry]:not([hidden])>a'));if(!links.length)return;const i=links.indexOf(document.activeElement);if(e.key==='Enter'&&document.activeElement===input){e.preventDefault();links[0].click()}else if(e.key==='ArrowDown'||e.key==='ArrowUp'){if(i<0&&document.activeElement!==input)return;e.preventDefault();links[i<0?(e.key==='ArrowDown'?0:links.length-1):(i+(e.key==='ArrowDown'?1:-1)+links.length)%links.length].focus()}});
 list.addEventListener('click',e=>{const a=e.target.closest?.('a');if(!a||e.button!==0||e.ctrlKey||e.metaKey||e.altKey||e.shiftKey)return;navigating=true;dialog.close()});document.addEventListener('keydown',e=>{if(e.repeat||e.isComposing||e.altKey||!((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==='k'))return;if(!dialog.open&&e.target.closest?.('input,textarea,select,[contenteditable="true"],[role="textbox"]'))return;if(!dialog.open&&document.querySelector('dialog[open]'))return;e.preventDefault();show()});update();
})();
;(()=>{'use strict';const same=(a,b)=>JSON.stringify(a)===JSON.stringify(b);
function validate(value,s,path='$',errors=[]){const isObject=v=>v!==null&&typeof v==='object'&&!Array.isArray(v);const typeOk=s.type==='object'?isObject(value):s.type==='array'?Array.isArray(value):s.type==='string'?typeof value==='string':s.type==='integer'?Number.isSafeInteger(value):!s.type;if(!typeOk){errors.push(path+': '+s.type);return errors}if(s.enum&&!s.enum.some(x=>same(x,value)))errors.push(path+': enum');if(typeof value==='string'){if(s.minLength!==undefined&&[...value].length<s.minLength)errors.push(path+': minLength');if(s.pattern&&!new RegExp(s.pattern,'u').test(value))errors.push(path+': pattern');if(s.format==='uri'){try{const u=new URL(value);if(value.trim()!==value||!u.protocol)throw Error()}catch{errors.push(path+': uri')}}}if(Number.isSafeInteger(value)&&s.minimum!==undefined&&value<s.minimum)errors.push(path+': minimum');if(isObject(value)){const p=s.properties||{};for(const n of(s.required||[]))if(!Object.prototype.hasOwnProperty.call(value,n))errors.push(path+'.'+n+': required');for(const [k,v]of Object.entries(value)){if(Object.prototype.hasOwnProperty.call(p,k))validate(v,p[k],path+'.'+k,errors);else if(s.additionalProperties===false)errors.push(path+'.'+k+': additionalProperties')}}if(Array.isArray(value)){if(s.uniqueItems&&new Set(value.map(x=>JSON.stringify(x))).size!==value.length)errors.push(path+': uniqueItems');if(s.items)value.forEach((v,i)=>validate(v,s.items,path+'['+i+']',errors))}return errors}
const zh=document.documentElement.lang.startsWith('zh'),tr=(a,b)=>zh?b:a;
for(const el of document.querySelectorAll('[data-manifest-builder]')){const $=s=>el.querySelector(s),controls=$('[data-mb-form]'),out=$('[data-mb-output]'),status=$('[data-mb-status]'),actions=$('[data-mb-actions]'),copy=$('[data-mb-copy]'),download=$('[data-mb-download]'),generate=$('[data-mb-generate]');let schema;try{schema=JSON.parse($('[data-mb-schema]').textContent)}catch{continue}if(!controls||!out||!status||!actions||!copy||!download||!generate)continue;controls.hidden=false;actions.hidden=false;let generated='',epoch=0;const enable=on=>{copy.disabled=!on;download.disabled=!on};const dirty=()=>{epoch++;generated='';enable(false);status.textContent=tr('Draft changed. Generate again.','草稿已更改，请重新生成。')};controls.addEventListener('input',dirty);controls.addEventListener('change',dirty);
const get=n=>String(controls.querySelector('[data-mb-field="'+n+'"]')?.value||'').trim(),list=n=>get(n).split(/[\s,，]+/u).filter(Boolean);
generate.addEventListener('click',()=>{epoch++;generated='';enable(false);const api=get('api'),m={manifestVersion:schema.properties.manifestVersion.enum[0],id:get('id'),name:get('name'),version:get('version'),category:get('category'),turbodl:{apiMajor:Number(api.split('.')[0]),requiredApiVersion:api},entry:{language:get('language'),pluginClass:get('entry')}};const protocols=list('protocols'),capabilities=list('capabilities');if(protocols.length)m.protocols=protocols;if(capabilities.length)m.capabilities=capabilities;let errors;try{errors=validate(m,schema)}catch{status.textContent=tr('Schema check unavailable.','暂无法检查 Schema。');return}if(!m.entry.pluginClass)errors.push('$.entry.pluginClass: '+tr('non-empty entry required','入口不得为空'));out.value=JSON.stringify(m,null,2);if(errors.length){status.textContent=tr('Check these fields: ','请检查字段：')+errors.join(' · ');return}generated=out.value;status.textContent=tr('Draft matches the generated fields’ schema constraints. Not an install check.','草稿符合已生成字段的结构约束；未进行安装验证。');enable(true)});
copy.addEventListener('click',async()=>{if(!generated)return;const ticket=epoch;try{await navigator.clipboard.writeText(generated);if(ticket===epoch)status.textContent=tr('JSON copied.','已复制 JSON。')}catch{if(ticket===epoch){out.focus();out.select();status.textContent=tr('Select and copy the JSON manually.','请手动复制已选中的 JSON。')}}});
download.addEventListener('click',()=>{if(!generated)return;const url=URL.createObjectURL(new Blob([generated+'\n'],{type:'application/json'}));const a=document.createElement('a');a.href=url;a.download='turbodl-plugin.json';document.body.append(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(url),1000);status.textContent=tr('JSON created for download.','已生成 JSON 下载文件。')});enable(false)}
})();
;(()=>{'use strict';const zh=document.documentElement.lang.startsWith('zh'),tr=(a,b)=>zh?b:a;for(const root of document.querySelectorAll('.report-desk')){const fields=[...root.querySelectorAll('[data-report-field]')],out=root.querySelector('[data-report-output]'),copy=root.querySelector('[data-report-copy]'),clear=root.querySelector('[data-report-reset]'),status=root.querySelector('[data-report-status]');if(!fields.length||!out||!copy||!clear||!status)continue;let epoch=0;const warning=()=>fields.some(b=>/https?:\/\/|(?:cookie|token|authorization|password|secret|api[_-]?key|密码|提取码|密钥)\s*[:：=]/i.test(b.value));function sync(){epoch++;out.value=fields.map(b=>b.dataset.reportField+': '+b.value.trim()).join('\n');const suspect=warning(),empty=!fields.some(b=>b.value.trim());copy.disabled=suspect||empty;status.textContent=suspect?tr('Possible URL or credential. Remove it before copying.','可能含链接或凭证，移除后才能复制。'):''}fields.forEach(b=>b.addEventListener('input',sync));clear.addEventListener('click',()=>{fields.forEach(b=>b.value='');sync();fields[0].focus()});copy.addEventListener('click',async()=>{if(warning())return;const ticket=epoch;try{await navigator.clipboard.writeText(out.value);if(ticket===epoch)status.textContent=tr('Copied. Review redaction before publishing.','已复制，发布前再次检查脱敏。')}catch{if(ticket===epoch){out.focus();out.select();status.textContent=tr('Select and copy the report manually.','请手动复制选中的文本。')}}});root.querySelector('[data-report-fields]').hidden=false;root.querySelector('[data-report-controls]').hidden=false;sync()}
for(const box of document.querySelectorAll('[data-contribution-list]')){const items=[...box.querySelectorAll('[data-contribution-check]')],out=box.querySelector('[data-contribution-status]');const update=()=>{out.textContent=items.filter(i=>i.checked).length+' / '+items.length+' '+tr('checked','项已自查')};items.forEach(i=>i.addEventListener('change',update));update()}
})();
;(()=>{'use strict';const root=document.querySelector('[data-cli-builder]');if(!root)return;const $=s=>root.querySelector(s),zh=document.documentElement.lang.startsWith('zh'),tr=(a,b)=>zh?b:a;const fields=$('[data-cli-fields]'),url=$('[data-cli-url]'),name=$('[data-cli-name]'),conns=$('[data-cli-conns]'),http=$('[data-cli-http]'),adaptive=$('[data-cli-adaptive]'),shell=$('[data-cli-shell]'),size=$('[data-cli-size]'),sha=$('[data-cli-sha]'),json=$('[data-cli-json]'),timing=$('[data-cli-timing]'),out=$('[data-cli-output]'),status=$('[data-cli-status]'),copy=$('[data-cli-copy]'),reset=$('[data-cli-reset]');if(!fields||!out||!status||!copy||!reset||!url)return;
let command='',epoch=0;function literal(s,mode){return "'"+s.replaceAll("'",mode==='powershell'?"''":"'"+'"'+"'"+'"'+"'")+"'"}function fail(msg){command='';out.value='';copy.disabled=true;status.textContent=msg}function update(){epoch++;const raw=url.value.trim(),n=name.value.trim(),c=Number(conns.value),sz=size.value.trim(),hash=sha.value.trim(),mode=shell.value;if(!raw){fail(tr('Enter a permitted HTTP(S) URL.','请输入有权使用的 HTTP(S) 链接。'));return}let u;try{u=new URL(raw);if(!/^https?:$/.test(u.protocol)||!u.hostname||u.username||u.password||/[\u0000-\u0020\u007f"\\]/u.test(raw))throw Error()}catch{fail(tr('Invalid or credential-bearing URL.','无效链接或包含凭证。'));return}
if(!n||!/^([\p{L}\p{N}][\p{L}\p{N}._ -]{0,119})$/u.test(n)||/[. ]$/.test(n)||/^(?:CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])$/i.test(n.split(".")[0].trim())){fail(tr('Use a safe filename, not a path or reserved name.','请使用安全文件名，不输入路径或保留名称。'));return}
if(!Number.isSafeInteger(c)||c<1||c>256){fail(tr('Connections must be 1–256.','连接数应为 1–256。'));return}
if(sz&&(!/^\d{1,19}$/.test(sz)||BigInt(sz)>9223372036854775807n)){fail(tr('Known size must be an exact non-negative signed 64-bit byte count.','已知大小必须为准确的非负 64 位字节整数。'));return}
if(hash&&!/^[0-9a-fA-F]{64}$/.test(hash)){fail(tr('SHA-256 requires 64 hexadecimal digits.','SHA-256 必须为 64 位十六进制摘要。'));return}
if(!['auto','http1','http2'].includes(http.value)||!['default','downward','upward','off'].includes(adaptive.value)||!['posix','powershell'].includes(mode)){fail(tr('Invalid option.','选项无效。'));return}
const args=['java','-jar',literal(root.dataset.jar,mode),literal(raw,mode),'-o',literal(n,mode),'-c',String(c),'--http-policy',http.value];if(adaptive.value==='off')args.push('--no-adaptive');else if(adaptive.value!=='default')args.push('--adaptive','--adaptive-mode',adaptive.value);if(sz)args.push('--known-size',sz);if(hash)args.push('--sha256',hash.toLowerCase());if(timing.checked)args.push('--timing');else if(json.checked)args.push('--json');command=args.join(' ');out.value=command;copy.disabled=false;status.textContent=u.search||u.hash?tr('Review before copying: URL includes a query or fragment and may enter shell history.','复制前请检查：链接有查询或片段，可能进入终端历史。'):tr('Command generated locally. Review before running.','命令在本地生成，请审核后运行。')}
for(const e of fields.querySelectorAll('input,select')){e.addEventListener('input',update);e.addEventListener('change',update)}copy.addEventListener('click',async()=>{if(!command)return;const ticket=epoch;try{await navigator.clipboard.writeText(command);if(ticket===epoch)status.textContent=tr('Copied; review before running.','已复制，运行前请核对。')}catch{if(ticket===epoch){out.focus();out.select();status.textContent=tr('Select and copy manually.','请手动复制已选命令。')}}});reset.addEventListener('click',()=>{url.value='';name.value='download.bin';conns.value='16';http.value='auto';adaptive.value='default';shell.value='posix';size.value='';sha.value='';json.checked=true;timing.checked=false;update();url.focus()});fields.hidden=false;$('[data-cli-fallback]').hidden=true;update()})();
