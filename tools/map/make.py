"""make.py --out FOLDER [--history FILE]: makes the live map of the code and its health from the commit of this checkout. .github/workflows/map.yml runs it for every push to main and puts
FOLDER on https://link-248.github.io/asterwake/. Everything on the page comes from the commit itself: modules, what each may use and its description (tools/modules.toml), links, files and sizes
(tools/arch.py, tools/sizes.py), the lists of accepted exceptions, the rules (docs/architecture.md) and the latest changes. The page itself asks GitHub whether main has moved on and how the
checks of its commit ended. By hand are only the names and layers of the drawing (layers.json; a module missing there is placed by its links), the numbers from before the restructure (start.json)
and the path of a game in page.html, and every name of code in it is looked up. For agents it writes map.md (modules, what they are for and may use) and map-files.txt (one line for each file).
Needs the last five weeks of Git history, the Android NDK, Python 3.11 and Chrome. FILE keeps the days already counted, without it they are counted again (two minutes instead of a half)."""
import argparse,collections,datetime,html,json,re,subprocess as sp,sys,tempfile,tomllib
from pathlib import Path
ap=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter); ap.add_argument('--out',type=Path,required=True); ap.add_argument('--history',type=Path)
ARGS=ap.parse_args(); HERE=Path(__file__).resolve().parent; REPO=HERE.parents[1]; OUT=ARGS.out.resolve(); URL='https://github.com/Link-248/asterwake'; START=json.loads((HERE/'start.json').read_text())
sys.path.insert(0,str(HERE)); import health; from private import found
git=lambda *a: sp.check_output(['git','-C',str(REPO),*a],text=True,errors='replace')
JAVA=re.compile(r'app/src/(?:main|ondevice)/java/dev/nxnative/android/(.+)\.java$')
AREAS={'app':'app: texts and layouts','docs':'documents','tools':'tools','titles':'titles','platform':'platform','third_party':'third-party code','.github':'GitHub','wiki':'wiki'}

LAYERS=json.loads((HERE/'layers.json').read_text())
def layers(program,rules):
    """The drawing's layers from the top down: as in layers.json, a new module just above what it uses. Falls back to the links alone when a module there would use one above it"""
    rows=[[m for m in r if m in rules] for r in LAYERS[program]]; rows=[r for r in rows if r]; at=lambda m: next((i for i,r in enumerate(rows) if m in r),None)
    for m in rules:   # from the bottom up, so what a module uses is there already
        if at(m) is None: rows.insert(min((at(u) for u in rules[m]['uses'] if at(u) is not None),default=len(rows)),[m])
    if all(at(m)<=at(u) for m in rules for u in rules[m]['uses']): return rows
    level={}
    for m in rules: level[m]=1+max((level[u] for u in rules[m]['uses']),default=-1)
    return [[m for m in rules if level[m]==i] for i in range(max(level.values()),-1,-1)]

def programs(tree,arch,sizes):
    out={}
    for name,rules in tomllib.loads((tree/'tools/modules.toml').read_text()).items():
        place,lines,links,wrong=arch.measure(name,tree,rules); files=collections.defaultdict(list)
        paths={'runtime':arch.runtime_links,'prepare':arch.prepare_links,'launcher':arch.launcher_links}[name](tree)[0] if name!='runtime' else {n:tree/f'{n}.c' for n in place}
        for f,m in place.items():
            p=next((q for q in (paths[f],Path(str(paths[f])[:-2]+'.cpp')) if q.exists()),None); text=p.read_text(errors='replace') if p else ''
            files[m].append([p.relative_to(tree).as_posix() if p else f,text.count('\n'),max([n for _,n in sizes.functions(p.name,text)] or [0]) if p else 0])
        out[name]=dict(order=list(reversed(rules)),rows=layers(name,rules),names={m:t for r in LAYERS[name] for m,t in r.items()},about={m:r['about'] for m,r in rules.items()},uses={m:r['uses'] for m,r in rules.items()},lines=lines,files={m:sorted(v,key=lambda x:-x[1]) for m,v in files.items()},
            links={f'{a}>{b}':sorted(v) for (a,b),v in links.items()},bad={f'{a}>{b}':sorted(v) for (a,b),v in wrong.items()},
            wrong=sum(map(len,wrong.values())),total=sum(map(len,links.values())))
    return out

def module(path,named):
    if m:=JAVA.match(path): return 'launcher '+(m[1].split('/')[0] if '/' in m[1] else named.get(m[1],'home'))
    p=path.split('/')
    return ' '.join(p[:2]) if p[0] in ('runtime','prepare') and len(p)>2 else AREAS.get(p[0],'main folder' if len(p)==1 else p[0])

def changes(rev,progs,tree):
    named={n:m for m,r in tomllib.loads((tree/'tools/modules.toml').read_text())['launcher'].items() for n in r.get('files',())}; out=[]
    for c in git('log','-10','--no-merges','--format=\x01%h\x02%cI\x02%s','--numstat',rev).split('\x01')[1:]:
        head,*rest=c.strip().split('\n'); h,when,title=head.split('\x02'); add=cut=0; where=collections.Counter()
        for l in filter(None,rest):
            a,d,f=l.split('\t'); f=re.sub(r'\{.*? => (.*?)\}',r'\1',f).replace('//','/').split(' => ')[-1]; a,d=(int(x) if x.isdigit() else 0 for x in (a,d)); add+=a; cut+=d; where[module(f,named)]+=a+d
        out.append([h,when,'(title only on GitHub)' if found(title) else title,add,cut,[m for m,_ in where.most_common()]])
    return out

def rules(tree):
    text=(tree/'docs/architecture.md').read_text().split('## Where a change goes')[1].split('\n## ')[0]
    inline=lambda s: re.sub(r'\[([^]]+)\]\([^)]*\)',r'\1',re.sub(r'`([^`]+)`',r'<code>\1</code>',re.sub(r'\*\*(.+?)\*\*',r'<b>\1</b>',html.escape(s,quote=False))))
    return [inline(m) for m in re.findall(r'(?m)^\d+\. (.+)$',text)]

def path_of_a_game(template,tree,url):
    """The hand-written part with every name of code as a link to its source; stops when one is not in the code any more"""
    head,part=template.split('<h2 id="flow">'); part,tail=part.split('</main>'); lost=[]; files={p.name:p for d in ('app','runtime','prepare','platform') for p in (tree/d).rglob('*') if p.is_file()}
    def name(n):
        if '=' in n or n=='job.json': return n
        c,_,f=n.partition('.'); p=files.get(n) or files.get(c+'.java')
        if '*' in n:
            if any(Path(x).match(n) for x in files): return n
        elif p and (n in files or not f or re.search(rf'\b{f}\(',p.read_text())): return f'<a target="_blank" rel="noopener" href="{url}/{p.relative_to(tree).as_posix()}">{n}</a>'
        lost.append(n); return n
    part=re.sub(r'<code>([^<]+)</code>',lambda m: '<code>'+', '.join(name(n.strip()) for n in m[1].split(','))+'</code>',part)
    if lost: raise SystemExit('page.html names code that is gone: '+', '.join(lost))
    return f'{head}<h2 id="flow">{part}</main>{tail}'

def first_sentence(text):
    """What a file says about itself: the first sentence of its first comment"""
    lines=text.split('\n'); k=0
    while k<len(lines) and (not lines[k].strip() or re.match(r'#!|#\s*(include|if|ifn?def|define|pragma|endif)\b|(import|from|package) |@',lines[k])): k+=1
    rest='\n'.join(lines[k:k+12])
    m=re.match(r'/\*+(.*?)(?:\*/|\Z)|"""(.*?)(?:"""|\Z)|((?://[^\n]*(?:\n|\Z))+|(?:#[^\n]*(?:\n|\Z))+)',rest,re.S)
    if not m: return ''
    t=' '.join(re.sub(r'(?m)^\s*(?://+|\*+|#+) ?','',m[1] or m[2] or m[3]).split()); t=re.split(r'(?<=[a-z0-9)])[.;] ',t+' ')[0].strip().rstrip('.')
    return t if len(t)<=170 else t[:167].rsplit(' ',1)[0]+' ...'

def says(path):
    text=first_sentence(path.read_text(errors='replace')) if path.exists() else ''
    return '' if found(text) else text

TITLES={'runtime':('Game process','runtime/{m}, C'),'launcher':('Launcher','app/src/main/java/dev/nxnative/android/{m}, Java (part of prepare: app/src/ondevice)'),'prepare':('Preparation','prepare/{m}, Python')}
def for_agents(tree,progs,rev,when,rules_text,well):
    out=['# Asterwake code map for agents',f'main {rev[:9]}, {when}. Made from the code by tools/map whenever main changes: do not edit. Paths are in the checkout; read them there or with `git show {rev[:9]}:<path>`.','',
         '**To place a change:** find the module by its task below, work in it, use only what it may use. **To find a file:** `grep -i <word> map-files.txt` (https://link-248.github.io/asterwake/map-files.txt: module, path, lines, longest function, what it says it is for). **Before the commit:** `./check quick`.','']
    lines=[]
    for p in ('launcher','prepare','runtime'):
        d=progs[p]; out+=[f'## {TITLES[p][0]} ({TITLES[p][1].replace("{m}","<module>")})',f'Top may use what is below. Wrong links now: {d["wrong"]}.','']
        for m in d['order']:
            by=[a for a in d['order'] if f'{a}>{m}' in d['links'] and a!=m]
            out.append(f'- **{m}**: {d["about"][m]}. {len(d["files"][m])} files, {d["lines"][m]} lines. May use: {", ".join(d["uses"][m]) or "nothing"}. Used by: {", ".join(by) or "nothing"}.')
            known={f[0]:f for f in d['files'][m]}
            if p=='runtime': known|={q:[q,x.read_text(errors='replace').count('\n'),0] for x in (tree/'runtime'/m).glob('*') if x.suffix in ('.h','.inc','.S') for q in [x.relative_to(tree).as_posix()]}
            lines+=[f'{p} {m}\t{q}\t{n}\t{f or "-"}\t{says(tree/q)}' for q,n,f in sorted(known.values())]
        out.append('')
    out+=['## Rules for every change (docs/architecture.md)','',*(f'{i}. '+html.unescape(re.sub(r'</?code>','`',re.sub(r'</?b>','**',r))) for i,r in enumerate(rules_text,1)),'']
    at=lambda x: f'{x[0]} ({x[1]})'
    out+=['## Where the code is hard to change','','Functions with the most lines: '+', '.join(f'{at(x)} {x[2]}' for x in well['largest'])+'.',
          f'Functions that grew most since {well["since"]}: '+(', '.join(f'{at(x)} {x[2]} to {x[3]}' for x in well['grew']) or 'none')+'.','',
          'Variables that several files can change, by module. Do not add to them: pass the value, or keep it in one file.','',
          *(f'- **{p} {m}**: {n}, {o} of them used by other modules. Most used: {", ".join(f"{x[0]} ({x[1]}, {x[2]} other files)" for x in top[:4])}.' for p,d in well['shared'].items() for m,(n,o,top) in d.items() if n>=5),'']
    (OUT/'map.md').write_text('\n'.join(out)); (OUT/'map-files.txt').write_text('\n'.join(lines)+'\n')

def make(rev):
    template=(HERE/'page.html').read_text()
    with tempfile.TemporaryDirectory() as t:
        tree=health.unpack(REPO,rev,Path(t)/'tree'); sys.path.insert(0,str(tree/'tools')); import android_objects,arch,sizes
        compiled={}; compile_host=android_objects.compile_host   # once for the links and the shared variables
        def once(root,out,**how):
            if not compiled: compiled.update(compile_host(root,Path(t)/'objects',**how))
            return compiled
        android_objects.compile_host=once
        template=path_of_a_game(template,tree,f'{URL}/blob/{rev}')
        progs=programs(tree,arch,sizes); now={}; well=health.health(REPO,rev,ARGS.history or OUT.parent/'map-history.json',tree,sizes,compiled,android_objects.tool,arch.launcher_links(tree)[0],arch.prepare_links(tree)[0],{f[0]:m for p in progs.values() for m,v in p['files'].items() for f in v}); now.update(ship=well['now']['lines'],big=well['now']['files'],**{k:well['now'][k] for k in ('largest','functions','tests','repeated','profiles','lint')},single=len(arch.single_games(tree))); now['switches']=(tree/'docs/env_switches.tsv').read_text().count('\nDM_')
        same=collections.defaultdict(list)
        for p in progs.values():
            for f in (f for v in p['files'].values() for f in v): same[f[0].split('/')[-1]].append(f[1])
        text=rules(tree); log=changes(rev,progs,tree); data=dict(programs=progs,now=now,start=START,rules=text,changes=log,health=well,big=[[q.split('/')[-1],n,max(same.get(q.split('/')[-1],[0]))] for q,n in START['big']],commit=rev,made=datetime.datetime.now(datetime.timezone.utc).isoformat())
        for_agents(tree,progs,rev,log[0][1],text,well)
    page=OUT/'index.html'; page.write_text(template.replace('/*DATA*/null',json.dumps(data,ensure_ascii=False).replace('</','<\\/')))
    import check_page
    if not check_page.check(page): raise SystemExit('the page did not pass check_page.py')
    (OUT/'map-now.js').write_text(f'window.MAP_NOW={json.dumps(data["made"])}')   # an open page looks at this once a minute
    return {p:f"{v['wrong']} wrong of {v['total']}" for p,v in progs.items()}

if __name__=='__main__': OUT.mkdir(parents=True,exist_ok=True); print(make(git('rev-parse','HEAD').strip()))
