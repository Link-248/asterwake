"""check_page.py [page]: opens the map page in Chrome without a window, at phone, tablet and desktop width, compares the drawn modules and links with the data and selects every module.
Ends with an error if the page's script stops, a map or a table is empty, or a number is missing. make.py runs it, and only a page that passes takes the place of the old one."""
import os,re,subprocess as sp,sys,tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
CHROME=os.environ.get('CHROME','/Applications/Google Chrome.app/Contents/MacOS/Google Chrome')
WALK='''<script>
window.onerror=(m,s,l,c)=>{document.documentElement.dataset.error=m+' ('+l+':'+c+')'};
addEventListener('load',()=>{const bad=[];let seen=0;
 try{for(const p in P){
  const id='m-'+p,root=document.getElementById(id),want=P[p].order;
  for(const key of ['Before','Now']){
   [...root.querySelectorAll('button.v')].find(x=>x.dataset.view===key.toLowerCase()).click();const isNow=key==='Now',mods=Object.keys(isNow?P[p].lines:S[p].lines).filter(m=>want.includes(m)),n=root.querySelectorAll('g.mod').length,vis=()=>[...root.querySelectorAll('path')],red=vis().filter(x=>x.classList.contains('bad')).length;
   if(n!==mods.length||n<4)bad.push(id+' '+key+': '+n+' modules drawn, '+mods.length+' expected');
   const rs=[...root.querySelectorAll('rect')].map(x=>x.getBBox()),W=root.querySelector('svg').viewBox.baseVal.width;if(rs.some(b=>b.x<8||b.x+b.width>W-8))bad.push(id+' '+key+': a box touches the edge');
   for(const q of vis()){const L=q.getTotalLength();for(let f=.02;f<.99;f+=.02){const c=q.getPointAtLength(L*f);if(c.x<0||c.x>W||rs.some(b=>c.x>b.x+1&&c.x<b.x+b.width-1&&c.y>b.y+1&&c.y<b.y+b.height-1)){bad.push(id+' '+key+': a line runs behind a box or out of the picture');break}}}
   if(isNow&&root.dataset.up!=='0')bad.push(id+': '+root.dataset.up+' allowed links are drawn upwards');
   if(vis().length<3)bad.push(id+' '+key+': no links');
   if((red>0)!==((isNow?P[p]:S[p]).wrong>0))bad.push(id+' '+key+': red lines do not fit the number of wrong links');
   for(let i=0;i<n;i++){const g=root.querySelectorAll('g.mod')[i];g.dispatchEvent(new MouseEvent('click',{bubbles:true}));const t=root.querySelector('.det').textContent;
    if(!/Used by/.test(t)||isNow&&(!/files, [\\d,]+ lines/.test(t)||!root.querySelector('.det a[href*="/blob/"]'))||/undefined|NaN/.test(t))bad.push(id+' '+key+': module '+i+' says '+t.slice(0,80));seen++;g.dispatchEvent(new MouseEvent('click',{bubbles:true}))}
   for(const t of root.querySelectorAll('g.mod')){const o=t.querySelector('rect').getBBox();for(const x of t.querySelectorAll('text')){const r=x.getBBox();if(r.x+r.width>o.x+o.width)bad.push(id+' '+key+': text runs out: '+x.textContent)}}
  }}
  if(document.querySelectorAll('.tile').length!==4||document.querySelectorAll('.bar').length<8)bad.push('tiles or bars are missing');
  for(const [i,n] of [['nums',9],['log',8],['big',10],['shared',5],['checks',9],['again',1]])if(document.querySelectorAll('#'+i+' tr').length<n)bad.push('table '+i+' is empty');
  if(document.querySelectorAll('#trend path[d^=M]').length!==12||document.querySelectorAll('#fnbig .fn').length<5)bad.push('code health is empty');
  if(document.querySelectorAll('#rulelist li').length<5)bad.push('no rules');
  if(!/map made \\d/.test(document.getElementById('asof').textContent))bad.push('no date');
  if(/undefined|NaN|\\[object/.test(document.querySelector('main').innerText))bad.push('undefined or NaN on the page');
  for(const t of document.querySelectorAll('.wrap'))if(t.scrollWidth>t.clientWidth+1)bad.push('table cut off: '+t.firstChild.id+' '+t.scrollWidth+' of '+t.clientWidth);
  if(document.documentElement.scrollWidth>innerWidth+1)bad.push('wider than the screen: '+document.documentElement.scrollWidth+' of '+innerWidth);
 }catch(e){bad.push('script: '+e.message)}
 document.documentElement.dataset.walk=seen+' modules selected at width '+innerWidth;document.documentElement.dataset.bad=bad.join(' | ')});
</script>'''
def look(t,w):
    """What the walk says at one width. A window is at least 500 wide, so the phone's width comes from a frame"""
    g=Path(t)/f'frame{w}.html'; g.write_text(f'<iframe id=f style="border:0;width:{w}px;height:3000px" src="page.html"></iframe><script>f.onload=()=>setTimeout(()=>{{const d=f.contentDocument.documentElement.dataset;document.title="R:"+(d.error||"")+"#"+(d.bad??"the walk did not end")+"#"+(d.walk||"")}},500)</script>')
    r=sp.run([CHROME,'--headless=new','--disable-gpu','--allow-file-access-from-files',f'--user-data-dir={t}/u{w}',f'--window-size={max(w,500)+20},3200','--virtual-time-budget=6000','--dump-dom',g.as_uri()],capture_output=True,text=True,timeout=90)
    m=re.search(r'<title>R:(.*?)#(.*?)#(.*?)</title>',r.stdout,re.S); ok=bool(m and not m[1] and not m[2] and m[3])
    print('ok: '+m[3] if ok else f'BROKEN at width {w}: '+(' '.join(filter(None,m.groups())) if m else 'the page did not load')); return ok
def check(page):
    with tempfile.TemporaryDirectory() as t, ThreadPoolExecutor() as pool:
        (Path(t)/'page.html').write_text(Path(page).read_text().replace('<body>','<body>'+WALK,1)); return all(list(pool.map(lambda w: look(t,w),(360,390,720,1280))))
if __name__=='__main__': sys.exit(not check((sys.argv+['asterwake-map.html'])[1]))
