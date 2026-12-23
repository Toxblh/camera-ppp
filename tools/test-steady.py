"""Synthetic hand shake with rolling shutter over a real photo: how well is it measured and removed?"""
#   python tools/test-steady.py PHOTO.jpg NOISE; build-mac/steady is tools/test-steady.c with src/steady.c
import numpy as np,cv2,subprocess,sys
W,H,N=2048,1518,150; rho=.97; img=cv2.imread(sys.argv[1],0); img=cv2.resize(img,(4112,3024)); rng=np.random.default_rng(3)
def noise(sig,amp):
    x=rng.normal(size=(N+60)*8); k=np.exp(-np.arange(-200,201)**2/(2*(sig*8)**2)); x=np.convolve(x,k,'same')[200:200+(N+2)*8]; return amp*x/x.std()
# 8 poses per frame: walking bounce, fast tremor, slow drift, a pan in the middle
t=np.arange((N+2)*8)/8; pan=np.clip((t-70)/30,0,1); pan=pan*pan*(3-2*pan)*520
P=np.c_[noise(6,22)+noise(1.2,5)+pan,noise(5,20)+9*np.sin(t*2*np.pi/15)+noise(1.2,4),noise(6,.008)+noise(1.5,.002)]
yy,xx=np.mgrid[0:H,0:W].astype('f4'); ox,oy=xx-W/2,yy-H/2
def shot(n):
    r=((np.arange(H)/H-.5)*rho+n+1)*8; p=np.stack([np.interp(r,np.arange(len(P)),P[:,k]) for k in range(3)],1).astype('f4'); c,s=np.cos(-p[:,2:3]),np.sin(-p[:,2:3]); X=ox-p[:,0:1];Y=oy-p[:,1:2]
    f=cv2.remap(img,c*X-s*Y+2056-260,s*X+c*Y+1512,cv2.INTER_LINEAR,borderMode=cv2.BORDER_REFLECT).astype('f4'); return np.clip(f*.6+20+rng.normal(size=f.shape).astype('f4')*float(sys.argv[2]),0,255).astype('u1')
F=[shot(n) for n in range(N)]; Q=np.stack([cv2.resize(f,(W//4,H//4),interpolation=cv2.INTER_AREA) for f in F]); Q.tofile('build-mac/st.raw')
true=P[8::8][:N]; true=true-true[0]
# the gyroscope: all of the shake 5 % too strong, 1 ms late and with a drift, but nothing of the pan and of a slow shift
G9=np.stack([[np.interp((n+1+(k/8-.5)*rho-.03)*8,np.arange(len(P)),(P[:,a]-(pan if a==0 else 0))*1.05+(.3 if a<2 else 1e-4)*np.arange(len(P))) for a in range(3)] for n in range(N) for k in range(9)]).astype('f4'); G9.tofile('build-mac/st.gyro')
TR=np.stack([[np.interp((n+1+(k/8-.5)*rho)*8,np.arange(len(P)),P[:,a]) for a in range(3)] for n in range(N) for k in range(9)]).reshape(N,9,3)-P[8]
def rows(f,K,win,size=(960,540)):
    w,h=size; u,v=np.meshgrid((np.arange(w)+.5)/w-.5,(np.arange(h)+.5)/h-.5); X=u*win[0];Y=v*win[1]; t=np.clip((Y+K[4,1])/H+.5,0,1)*8; i=np.minimum(t.astype(int),7); t=(t-i)[...,None]; q=K[i]*(1-t)+K[i+1]*t; c,s=np.cos(q[...,2]),np.sin(q[...,2]); return cv2.remap(f,(c*X-s*Y+q[...,0]+W/2).astype('f4'),(s*X+c*Y+q[...,1]+H/2).astype('f4'),cv2.INTER_LINEAR)
def warp(f,A,B,C,win,size=(960,540)):
    w,h=size; u,v=np.meshgrid((np.arange(w)+.5)/w-.5,(np.arange(h)+.5)/h-.5); X=u*win[0];Y=v*win[1]; t=np.clip((Y+B[1])/H*rho,-1,1)[...,None]; q=np.where(t<0,B+(A-B)*(-t),B+(C-B)*t); c,s=np.cos(q[...,2]),np.sin(q[...,2]); return cv2.remap(f,(c*X-s*Y+q[...,0]+W/2).astype('f4'),(s*X+c*Y+q[...,1]+H/2).astype('f4'),cv2.INTER_LINEAR)
def judge(G,name):
    J=[];K=[];R=[]; p=None; prev=None
    for g in G:
        g=cv2.GaussianBlur(g,(0,0),1)
        if p is not None:
            q=cv2.goodFeaturesToTrack(p,300,.01,10); n,s,_=cv2.calcOpticalFlowPyrLK(p,g,q,None,winSize=(25,25),maxLevel=4); k=s.ravel()==1; q=q[k].reshape(-1,2);d=(n[k].reshape(-1,2)-q)*2; m=np.median(d,0); ok=abs(d-m).max(1)<30; y=q[ok,1]/540-.5; sh=np.polyfit(y,d[ok,0],1)[0]; J.append(m);K.append(sh)
        p=g
    J=np.array(J); a=np.diff(J,axis=0); print(f'{name:11s} shake (frame-to-frame change of speed) rms {np.sqrt((a**2).mean()):.2f} px, jelly (top against bottom) rms {np.sqrt(np.mean(np.square(K))):.2f} px')
for name,k,sg in (('off',1,0),('standard',.9,6),('strong',.8,11),('gyro',.9,6),('gyro strong',.8,11)):
    r2=min(.035,(1-k)*.16); lx=max(W*(1-k)/2-3-r2*W*k*.28,1); ly=max((H-W*k*1080/1920)/2-3-r2*W*k*.5,1); ly=min(ly,lx*1.6)
    o=np.array([l.split() for l in subprocess.run(['build-mac/steady','build-mac/st.raw',str(W//4),str(H//4),str(lx),str(ly),str(r2),str(sg or 1)]+(['build-mac/st.gyro'] if name[0]=='g' else []),capture_output=True,text=True).stdout.splitlines()],'f8'); M,S,K=o[:,:3],o[:,3:6],o[:,6:].reshape(-1,9,3)
    if name=='off':
        e=np.diff(M,axis=0)-np.diff(true,axis=0); print('measured movement, error per frame rms: x %.2f y %.2f px, roll %.3f deg; true movement rms %.1f px'%(*np.sqrt((e[:,:2]**2).mean(0)),np.degrees(np.sqrt((e[:,2]**2).mean())),np.sqrt((np.diff(true,axis=0)[:,:2]**2).mean())))
    win=(W*k,W*k*1080/1920); G=[]
    for n in range(1,N-1): z=np.zeros(3); G.append(rows(F[n],K[n]-S[n],win) if name[0]=='g' else warp(F[n],*( (z,z,z) if name=='off' else (M[n-1]-S[n],M[n]-S[n],M[n+1]-S[n])),win))
    judge(G,name)
    if name[0]=='g': judge([rows(F[n],TR[n]-S[n],win) for n in range(1,N-1)],'at best')
