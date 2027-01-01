"""What shows the code getting worse although every link points the right way: sizes over time, the largest functions and those that grew, and variables several files share.
make.py calls health() for the map. The limits and the files they are for come from tools/sizes.py of the commit itself, the same as in ./check. The file history keeps the days already counted."""
import ast,collections,datetime,json,re,subprocess as sp,tempfile
from pathlib import Path
DAYS=35; WEEK=7
OLD=re.compile(r'(app|platform|prepare|runtime|tools|dm(?!/third_party)|android|linux(?!/third_party)|scripts)/.*\.(c|h|inc|cpp|py|java)$')   # also the folders from before the refactoring
SRC=('.c','.h','.inc','.S','.py','.java','.cs','.cpp','.mk'); BLOCK=8; PLAIN=re.compile(r'(//|#|\*|/\*|import |from \S+ import|package )')

def tests(tree):
    """Lines of the tests. The shipped code and what is over the limits come from tools/sizes.py"""
    return sum(p.read_text(errors='replace').count('\n') for p in tree.rglob('*') if p.suffix in SRC and p.is_file() and re.search(r'/(tests|jvmtest|test|fuzz)/',p.as_posix()) and 'third_party' not in p.parts)

def repeated(texts):
    """(lines that stand in a block of 8 equal lines somewhere else too, [[file, file, lines]] with the most). Blank lines, comments, imports and lone brackets don't count, and neither does indentation"""
    at=collections.defaultdict(list)
    for f,t in texts:
        rows=[(i,s) for i,l in enumerate(t.split('\n')) if len(s:=l.strip())>3 and not PLAIN.match(s)]
        for k in range(len(rows)-BLOCK+1): at[tuple(s for _,s in rows[k:k+BLOCK])].append((f,[i for i,_ in rows[k:k+BLOCK]]))
    lines,pairs=set(),collections.defaultdict(set)
    for places in at.values():
        if len(places)<2: continue
        for f,rows in places: lines.update((f,i) for i in rows)
        for f,rows in places[1:]: pairs[places[0][0],f].update(rows)
    return len(lines),[[a,b,len(v)] for (a,b),v in sorted(pairs.items(),key=lambda x:-len(x[1]))[:8]]

def exceptions(tree):
    """What the lists of accepted exceptions hold, None before there was such a list: code that names one game, and findings of the Python lint"""
    links,lint=tree/'tools/known_links.txt',tree/'tools/lint_python_baseline.tsv'
    return dict(single=links.read_text().count('\ngame ')+links.read_text().startswith('game ') if links.exists() else None,
                lint=sum(int(l.split('\t')[3]) for l in lint.read_text().splitlines() if l and l[0]!='#') if lint.exists() else None)

def unpack(repo,rev,to,*only):
    to.mkdir(parents=True); tar=sp.Popen(['git','-C',str(repo),'archive',rev,'--',*(only or ('.',':!*/src/main/res'))],stdout=sp.PIPE); sp.run(['tar','-x','-C',str(to)],stdin=tar.stdout,check=True); return to

def sized(tree,sizes,low=30):
    """Totals of a tree, and {(file name, function): lines} of its functions from 30 lines on"""
    keep=sizes.CODE,sizes.FUNCTION; sizes.CODE,sizes.FUNCTION=OLD,low
    try: texts=list(sizes.counted(tree)); lines=sum(t.count('\n') for _,t in texts); all_=sizes.measure(tree)
    finally: sizes.CODE,sizes.FUNCTION=keep
    fn={k:v for k,v in all_.items() if ' ' in k}; files=[v for k,v in all_.items() if ' ' not in k]
    again,pairs=repeated(texts)
    return dict(lines=lines,files=len(files),largest=max(files),functions=sum(v>sizes.FUNCTION for v in fn.values()),repeated=again,pairs=pairs,tests=tests(tree),profiles=len([*tree.glob('titles/*/game.tsv'),*tree.glob('dm/games/*/game.tsv')]),**exceptions(tree)),fn

def history(repo,rev,file,sizes,now):
    """One point a day: the last commit of the day on main, and today's. Also the functions as they were a week ago"""
    day={}
    for l in sp.check_output(['git','-C',str(repo),'log','--first-parent','--format=%cs %H',f'--since={DAYS} days ago',rev],text=True).split('\n'):
        if l: day.setdefault(*l.split())
    day=dict(sorted(day.items())); old=json.loads(file.read_text()) if file.exists() else {}
    limit=(datetime.date.today()-datetime.timedelta(WEEK)).isoformat(); then=max((d for d in day if d<=limit),default=min(day)); week=old.get('week',{}) if old.get('week',{}).get('commit')==day[then] else {}
    seen={}
    for d,c in day.items():
        if c==rev: seen[c]=now; continue
        if old.get('days',{}).get(c,{}).keys()>=now.keys()-{'pairs'} and (d!=then or week): seen[c]=old['days'][c]; continue
        with tempfile.TemporaryDirectory() as t: seen[c],fn=sized(unpack(repo,c,Path(t)/'tree'),sizes)
        if d==then: week=dict(commit=c,functions=fn)
    for c in seen: seen[c]={k:v for k,v in seen[c].items() if k!='pairs'}
    file.write_text(json.dumps(dict(days=seen,week=week)))
    return [dict(seen[c],day=d) for d,c in day.items()],then,week.get('functions',{})

def grew(now,then):
    """[function, file, lines then, lines now]: the same file name and function, or a name that stands once in both. What is only found on one side is left out"""
    short=lambda k: (k.split(' ')[0].split('/')[-1],k.split(' ')[1]); a,names=collections.defaultdict(list),collections.defaultdict(list); again=collections.Counter(k.split(' ')[1] for k in now)
    for k,v in then.items(): a[short(k)].append(v); names[k.split(' ')[1]].append(v)
    out=[]
    for k,v in now.items():
        f,n=k.split(' '); was=a.get(short(k)) or (names[n] if n in names and again[n]==1 else [])
        if len(was)==1 and v>was[0]: out.append([n,f,was[0],v])
    return sorted(out,key=lambda x:x[2]-x[3])

def shared(tree,objects,tool,launcher,prepare,place):
    """{program: {module: [variables several files can change, how many of them other modules use, the most used ones [name, file, files that use it]]}}
    C: variables a compiled file offers and another one takes. Java: static fields that are neither final nor private. Python: a variable of a file that another file sets"""
    own,use={},collections.defaultdict(set); part=lambda s: place.get(s) or s.split('/')[1]; module_of=lambda p: place[p.relative_to(tree).as_posix()]
    for s,o in objects.items():
        for l in sp.check_output([tool('llvm-objdump'),'-t',o],text=True).splitlines():
            if not (m:=re.match(r'[0-9a-f]+ (.{7}) (\S+)\s+[0-9a-f]+\s+(?:\.hidden )?(\S+)$',l)): continue
            flags,section,name=m.groups()
            if section=='*UND*': use[name].add(s)
            elif 'O' in flags and flags[0]!='l' and re.match(r'\.(bss|data)\b(?!\.rel\.ro)',section): own[name]=s
    out=dict(runtime=collections.defaultdict(list),launcher=collections.defaultdict(list),prepare=collections.defaultdict(list))
    for n,s in own.items():
        if use[n]: out['runtime'][part(s)].append([n,s,len(use[n]),any(part(u)!=part(s) for u in use[n])])
    text={p:p.read_text(errors='replace') for p in launcher.values()}
    for (c,p) in launcher.items():
        for n in re.findall(r'(?m)^    (?!private)(?:public |protected )?(?:volatile )?static (?!final|class|interface|enum|record|abstract|\{)(?:volatile )?[\w<>\[\], .?]+? (\w+)(?: ?=|;)',text[p]):
            by=[q for q,t in text.items() if q!=p and re.search(rf'\b{c}\.{n}\b',t)]
            if by: out['launcher'][module_of(p)].append([n,p.relative_to(tree).as_posix(),len(by),any(module_of(q)!=module_of(p) for q in by)])
    by=collections.defaultdict(set)
    for p in prepare.values():
        for x in ast.walk(ast.parse(p.read_text())):
            for t in (x.targets if isinstance(x,ast.Assign) else [x.target] if isinstance(x,ast.AugAssign) else []):
                if isinstance(t,ast.Attribute) and isinstance(t.value,ast.Name) and t.value.id in prepare and prepare[t.value.id]!=p: by[t.value.id,t.attr].add(p)
    for (m,n),q in by.items(): out['prepare'][module_of(prepare[m])].append([n,prepare[m].relative_to(tree).as_posix(),len(q),any(x.parent!=prepare[m].parent for x in q)])
    return {p:{m:[len(v),sum(x[3] for x in v),[x[:3] for x in sorted(v,key=lambda x:(-x[2],x[0]))[:6]]] for m,v in sorted(d.items(),key=lambda x:-len(x[1]))} for p,d in out.items()}

def health(repo,rev,file,tree,sizes,objects,tool,launcher,prepare,place):
    now,fn=sized(tree,sizes); days,then,before=history(repo,rev,file,sizes,now); names=lambda k: [k.split(' ')[1],k.split(' ')[0]]
    return dict(days=days,since=then,largest=[[*names(k),v] for k,v in sorted(fn.items(),key=lambda x:-x[1])[:12]],grew=grew(fn,before)[:12],shared=shared(tree,objects,tool,launcher,prepare,place),now=now)
