#!/usr/bin/env python3
# Inside the container: 3000 random make.conf values, read by Portage and by alm.   makeconf.py SEED
import contextlib, io, random, subprocess, sys
random.seed(int(sys.argv[1])); from portage.util import getconfig
bits=['a','b ','\\\\','\\','\\"',"\\'",'$V','${V}','\\$','\n','\t','\\\n','#','$W','.','{','}','=','\\n']
L=['V="va l"',"W='w\\w'"]; n=0
def ok(t): # closed quotes and proper substitutions only
    open('/tmp/one','w').write('V="va l"\nW=\'w\\w\'\n'+t+'\nEND=1\n')
    try: d=getconfig('/tmp/one',expand={}); return d and d.get('END')=='1' and len(d)==4
    except Exception: return False
while n<3000:
    q=random.choice('"\'"'); t=''.join(random.choice(bits+["'"] if q=='"' else bits+['"']) for _ in range(random.randint(1,9)))
    l=f'Q{n}={q}{t}{q}'
    with contextlib.redirect_stderr(io.StringIO()):
        if not ok(l): continue
    L.append(l); n+=1
base=open('/etc/portage/make.conf').read(); open('/etc/portage/make.conf','w').write(base+'\n'+'\n'.join(L)+'\n')
open('/tmp/one','w').write('\n'.join(L)+'\n'); want=getconfig('/tmp/one',expand={}); bad=0
names=[f'Q{i}' for i in range(n)]
got=subprocess.run(['/src/build/alm','portageq','envvar']+names,capture_output=True,text=True).stdout
exp=''.join(want[k]+'\n' for k in names)
print('same' if got==exp else 'DIFFERENT', n)
if got!=exp:
    for k in names:
        g=subprocess.run(['/src/build/alm','portageq','envvar',k],capture_output=True,text=True).stdout[:-1]
        if g!=want[k]: print(repr(L[2+int(k[1:])]),repr(want[k]),repr(g)); bad+=1
        if bad>6: break
