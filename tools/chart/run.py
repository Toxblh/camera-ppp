#!/usr/bin/env python3
"""Show colours on this screen, read them back through the phone (/tmp/ppp-cells). run.py OUT.npz"""
import json,os,subprocess,sys,time,urllib.request,numpy as np
PH=os.environ['PPP_HOST']; T=np.dtype([('t','<i8'),('us','<f4'),('gain','<f4'),('settle','<f4'),('front','<f4'),('c','<f4',(48,64,3))])
def call(p,d=None): return json.loads(urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:8765'+p,json.dumps(d).encode() if d is not None else None)).read())
def show(**k):
    i=call('/set',k)
    for _ in range(100):
        if call('/seen')>=i: return
        time.sleep(.05)
    sys.exit('страница с таблицей не открыта')
def ssh(c): return subprocess.run(['ssh',PH,c],capture_output=True).stdout
if __name__=='__main__':
    off=[]
    for _ in range(5): a=time.time(); b=float(ssh('date +%s.%N')); off.append((time.time()-a,b-(a+time.time())/2))
    off=min(off)[1]; print('clock offset %.3f s'%off)
    g=[.12,.2,.3,.4,.5,.6,.7,.8,.9,1]; L=[('white',(1,1,1))]+[('grey',(v,v,v)) for v in g]
    for v in (1,.6): L+=[('r',(v,0,0)),('g',(0,v,0)),('b',(0,0,v)),('c',(0,v,v)),('m',(v,0,v)),('y',(v,v,0))]
    rng=np.random.default_rng(5); L+=[('mix',tuple(np.round(rng.uniform(.08,1,3),3))) for _ in range(24)]+[('black',(0,0,0)),('white',(1,1,1))]
    ssh('rm -f /tmp/ppp-cells; touch /tmp/ppp-cells; ~/git/camera-ppp/tools/run.sh'); time.sleep(7); W=[]
    for n,(k,c) in enumerate(L): show(bg=c,kind='flat'); t0=time.time()+.9; time.sleep(2.6); W.append((t0,time.time())); print(f'\r{n+1}/{len(L)} {k}   ',end='',flush=True)
    show(kind='aim',msg='Готово'); raw=ssh('cat /tmp/ppp-cells; rm -f /tmp/ppp-cells; ~/git/camera-ppp/tools/quit.sh'); D=np.frombuffer(raw[:len(raw)//T.itemsize*T.itemsize],T); t=D['t']/1e6-off; R=[]; ok=[]
    for (a,b) in W: s=D[(t>a)&(t<b)&(D['settle']==0)]; ok.append(len(s)); R.append((s['c']/(s['us']*s['gain'])[:,None,None,None]).mean(0)*1e5 if len(s) else np.full((48,64,3),np.nan)); 
    np.savez(sys.argv[1],kind=[k for k,_ in L],rgb=[c for _,c in L],cells=R,n=ok,top=[float(D['c'].max())]); print('\nframes per colour',min(ok),max(ok))
