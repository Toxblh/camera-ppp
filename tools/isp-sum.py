"""Noise and colour of averaged ISP frames against averaged RAW frames, all developed by the same simple code: isp-sum.py DIR"""
import sys,re,glob,cv2,numpy as np
D=sys.argv[1]; W,H=2080,1560; T=np.loadtxt(f'{D}/tab.txt',max_rows=17); LS=np.loadtxt(f'{D}/tab.txt',skiprows=17).reshape(3,17,17).astype('f4')
FW,FH=4160,3120; x0,y0=(FW-W)//2,(FH-H)//2
def lens(fw):
    yy,xx=np.mgrid[0:H,0:W].astype('f4'); mx=(xx+x0)/fw*16; my=(yy+y0)/FH*16; return np.dstack([cv2.remap(LS[c],mx,my,cv2.INTER_LINEAR) for c in range(3)])
L=lens(FW); log={}
for l in open(f'{D}/log'):
    m=re.match(r'\S+/(\S+) frames (\d+) flat (\d) pedestal (\d+) us (\S+) gain (\S+) wb (\S+) (\S+) ccm (.*)',l)
    if m: log[m[1]]=dict(flat=int(m[3]),ped=int(m[4]),gain=float(m[6]),wb=np.array([float(m[7]),1,float(m[8])]),M=np.array(m[9].split(),float).reshape(3,3))
WB,M=log['flat']['wb'],log['flat']['M']; Yw=np.array([.2126,.7152,.0722]); film=lambda m:Yw@m+1.15*(m-Yw@m)
def isp(n,k):
    p=log[n]; a=np.fromfile(f'{D}/{n}-{k}.u32','u4').reshape(H*3//2,W).astype('f4')/k; y=(a[:H]-16)/219; uv=(cv2.resize(a[H:].reshape(H//2,W//2,2),(W,H))-128)/224; u,v=uv[...,0],uv[...,1]
    r=np.dstack([y+1.5748*v,y-.1873*u-.4681*v,y+1.8556*u]); t=T[:,2 if p['flat'] else 1]/1023; r=np.interp(r,t,T[:,0]/4095).astype('f4')   # RGB, linear, 1 = 4095
    if p['flat']: r=(r-p['ped']/4095*L)*p['wb']
    else: r=r@np.linalg.inv(film(p['M'])).T-p['ped']/4095*L*p['wb']
    return r/p['gain']
def raw(files):
    s=0
    for f in files:
        a=np.fromfile(f,'u1').reshape(3120,4208).astype('f4'); s=s+a
    s=s/len(files); b=s.copy()                                                                    # RGGB
    for y,x in ((0,9),(0,25),(13,2),(13,18),(16,1),(16,17),(29,10),(29,26)):
        q=s; b[y::32,x::32]=np.mean([np.roll(q,(i,j),(0,1))[y::32,x::32] for i in (-1,1) for j in (-1,1)],0)
    b=np.clip((b-15.7)/239.3,-.1,1); q=((b+.1)*50000).astype('u2'); c=cv2.cvtColor(q,cv2.COLOR_BayerBG2RGB).astype('f4')/50000-.1; c=c[(3120-H)//2:(3120+H)//2,(4208-W)//2:(4208+W)//2]
    return c*L*WB/float(re.search(r'gain (\S+)',open(f'{D}/raw.jpg.raw/00.txt').read())[1])
import itertools
def tone(l): l=np.clip(l@M.T*K,0,None); l=l/(1+l*.25); l=np.clip(l,0,1); return np.where(l<.0031308,12.92*l,1.055*l**(1/2.4)-.055).astype('f4')
F_=sorted(glob.glob(f'{D}/raw.jpg.raw/*.raw')); R=raw(F_); R1,R2=raw(F_[::2]),raw(F_[1::2]); g=lambda a,s:cv2.GaussianBlur(a[...,1],(0,0),s)
# where each picture lies on the RAW one
def place(l):
    f=lambda a:(lambda q:q-cv2.GaussianBlur(q,(0,0),25))(g(a,1.5)).astype('f4'); a,b=f(R),f(l); P=[];Q=[]; n=160
    for y in range(120,H-n-120,80):
        for x in range(120,W-n-120,80):
            t=a[y:y+n,x:x+n]
            if t.std()<.004: continue
            r=cv2.matchTemplate(b[y-100:y+n+100,x-100:x+n+100],t,cv2.TM_CCOEFF_NORMED); _,v,_,(px,py)=cv2.minMaxLoc(r)
            if v<.7 or not(0<px<200 and 0<py<200): continue
            q=r[py-1:py+2,px-1:px+2]; sx=.5*(q[1,0]-q[1,2])/(q[1,0]-2*q[1,1]+q[1,2]); sy=.5*(q[0,1]-q[2,1])/(q[0,1]-2*q[1,1]+q[2,1]); P.append((x+n/2-.5,y+n/2-.5)); Q.append((x+n/2-.5+px+sx-100,y+n/2-.5+py+sy-100))
    m,k=cv2.estimateAffine2D(np.float32(P),np.float32(Q),ransacReprojThreshold=1,maxIters=20000,confidence=.9999); print('blocks',len(P),int(k.sum())); return m.astype('f4')
def mtf(l,m):
    w=cv2.warpAffine(l[...,1],m,(W,H),flags=cv2.INTER_CUBIC|cv2.WARP_INVERSE_MAP); n=256; h=np.outer(np.hanning(n),np.hanning(n)); fy,fx=np.meshgrid(np.fft.fftfreq(n),np.fft.fftfreq(n),indexing='ij'); f=np.hypot(fy,fx); x=np.zeros((n,n));q=np.zeros((n,n))
    for y0,x0 in itertools.product(range(100,900,128),range(200,1000,128)):
        T_=[np.fft.fft2((a-a.mean())*h) for a in (w[y0:y0+n,x0:x0+n],R1[y0:y0+n,x0:x0+n,1],R2[y0:y0+n,x0:x0+n,1])]; x+=(T_[0]*np.conj(T_[1]+T_[2])/2).real; q+=(T_[1]*np.conj(T_[2])).real
    return [x[(f>=a)&(f<b)].sum()/q[(f>=a)&(f<b)].sum() for a,b in ((.01,.03),(.06,.09),(.12,.16),(.18,.24))]
sm=cv2.GaussianBlur(R,(0,0),12); K=.45/np.percentile(sm[...,1],70); G=sm[...,1]; d=cv2.GaussianBlur(np.abs(g(R,1)-G),(0,0),20); d[:150]=d[-150:]=9; d[:,:150]=d[:,-150:]=9
def fl(lo,hi): m=(G>np.percentile(G,lo))&(G<np.percentile(G,hi)); return m&(d<np.percentile(d[m],35))
masks=[fl(50,90),fl(3,15)]; out={}; pl={}
def show(n,l,m,t=None):
    o=tone(l); out[n]=o; a=cv2.cvtColor(o,cv2.COLOR_RGB2LAB); hp=a-cv2.GaussianBlur(a,(0,0),8); s=f'{n:12s}'
    for k,t_ in zip(masks,('mid','dark')):
        k=cv2.warpAffine(k.astype('u1'),cv2.invertAffineTransform(m),(W,H),flags=cv2.WARP_INVERSE_MAP|cv2.INTER_NEAREST)>0 if m is not None else k; s+=f' {t_} Lab {a[k][:,0].mean():.1f} {a[k][:,1].mean():.1f} {a[k][:,2].mean():.1f} noise '+'/'.join('%.2f'%x for x in hp[k].std(0))+' '
    if m is not None: s+=' detail '+' '.join('%.2f'%x for x in mtf(l,m))
    print(s,flush=True)
show('raw x1',raw(F_[3:4]),None); show('raw x8',R,None)
for n in log:
    big=isp(n,64); m=place(big); pl[n]=m
    if n=='flat': print('placement',m.round(3).tolist())
    a=cv2.warpAffine(cv2.GaussianBlur(big,(0,0),12),m,(W,H),flags=cv2.INTER_LINEAR|cv2.WARP_INVERSE_MAP); k=(d<np.percentile(d,40)); fit=[np.polyfit(G_[k][::50],a_[k][::50],1) for G_,a_ in ((sm[...,c],a[...,c]) for c in range(3))]; print(n,'against RAW: slope',[round(f[0],3) for f in fit],'black off by, of 4095:',[round(f[1]*4095*log[n]['gain']/WB[i],1) for i,f in enumerate(fit)])
    for k in (1,8,16,32,64): show(f'{n} x{k}',isp(n,k),m)
np.save(f'{D}/crops.npy',out,allow_pickle=True); np.save(f'{D}/place.npy',pl,allow_pickle=True)
