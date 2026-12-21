"""Compare 8 merged ISP frames with the RAW burst photo of the same scene: isp-merge.py DIR"""
import sys,cv2,numpy as np
D=sys.argv[1]; W,H=4160,3120
def nv(k,i):
    d=np.fromfile(f'{D}/isp{k}.nv12','u1',W*H*3//2,offset=i*(W*H*3//2)); y=(d[:W*H].reshape(H,W).astype('f4')-16)/219; uv=(d[W*H:].reshape(H//2,W//2,2).astype('f4')-128)/224; return y,uv
def merge(k,ref):
    sm=lambda y:cv2.resize(y,(W//4,H//4),interpolation=cv2.INTER_AREA); Y,C=nv(k,ref); g=cv2.GaussianBlur(sm(Y),(0,0),1); bp=lambda a:a-cv2.GaussianBlur(a,(0,0),9); sy=np.zeros_like(Y); sc=np.zeros_like(C); w=np.zeros_like(Y); sh=[]
    for i in range(8):
        y,c=nv(k,i)
        if i!=ref:
            h=cv2.GaussianBlur(sm(y),(0,0),1); (dx,dy),_=cv2.phaseCorrelate(bp(g),bp(h),cv2.createHanningWindow(g.shape[::-1],cv2.CV_32F)); M=np.array([[1,0,dx],[0,1,dy]],'f4')
            try: _,M=cv2.findTransformECC(bp(g),bp(h),M,cv2.MOTION_AFFINE,(3,60,1e-6),None,3)
            except cv2.error: print('no match',i); continue
            F=M.copy(); F[:,2]=M[:,2]*4+1.5*(M[:,0]+M[:,1]-1); sh.append(F[:,2].round(1).tolist()); fl=cv2.WARP_INVERSE_MAP; y=cv2.warpAffine(y,F,(W,H),flags=cv2.INTER_CUBIC|fl,borderMode=cv2.BORDER_REPLICATE)
            G=F.copy(); G[:,2]=F[:,2]/2; c=cv2.warpAffine(c,G,(W//2,H//2),flags=cv2.INTER_LINEAR|fl,borderMode=cv2.BORDER_REPLICATE)
        d=cv2.GaussianBlur(np.abs(cv2.GaussianBlur(y,(0,0),1.5)-cv2.GaussianBlur(Y,(0,0),1.5)),(0,0),3); q=np.clip(2-d/.02,0,1) if i!=ref else np.ones_like(d); sy+=y*q; w+=q; sc+=c*cv2.resize(q,(W//2,H//2),interpolation=cv2.INTER_AREA)[...,None]
    print('shift',sh,'weight',w.mean().round(2)); return sy/w,sc/cv2.resize(w,(W//2,H//2),interpolation=cv2.INTER_AREA)[...,None]
def rgb(y,c):
    c=cv2.resize(c,(W,H)); u,v=c[...,0],c[...,1]; return (np.clip(np.dstack([y+1.8556*u,y-.1873*u-.4681*v,y+1.5748*v]),0,1)*255).round().astype('u1')
def clean(y,c):
    g=cv2.resize(y,(W//2,H//2),interpolation=cv2.INTER_AREA); b=lambda a:cv2.blur(a,(17,17)); mg=b(g); vg=b(g*g)-mg*mg; o=[]
    for k in range(2):
        p=c[...,k]; a=(b(g*p)-mg*b(p))/(vg+1e-4); o.append(b(a)*g+b(b(p)-a*mg))
    return y,np.dstack(o)
raw=cv2.imread(f'{D}/raw.jpg'); ims={'raw8':raw}
for k,n in ((0,'isp filt'),(1,'isp plain')):
    ims[n+' x1']=rgb(*nv(k,3)); m=merge(k,3); ims[n+' x8']=rgb(*m); ims[n+' x8 chroma']=rgb(*clean(*m))
s=.2; small=lambda im:cv2.cvtColor(cv2.resize(im,None,fx=s,fy=s,interpolation=cv2.INTER_AREA),cv2.COLOR_BGR2GRAY); base=small(raw)
q=cv2.blur(np.abs(cv2.Laplacian(cv2.GaussianBlur(base,(0,0),1),cv2.CV_32F)),(90,60)); q[:80]=0;q[-80:]=0;q[:,:100]=0;q[:,-100:]=0; ty,tx=np.unravel_index(q.argmax(),q.shape); q2=q.copy(); q2[q2==0]=1e9; fy,fx=np.unravel_index(q2.argmin(),q2.shape); rows=[]
for n,im in ims.items():
    g=small(im); cr=[]
    for y,x in ((ty,tx),(fy,fx)):
        r=cv2.matchTemplate(g,base[ty-40:ty+40,tx-60:tx+60],cv2.TM_CCOEFF_NORMED); _,v,_,(px,py)=cv2.minMaxLoc(r); X=int((px+60+x-tx)/s);Y=int((py+40+y-ty)/s); X=np.clip(X,280,im.shape[1]-280);Y=np.clip(Y,200,im.shape[0]-200); cr.append(im[Y-200:Y+200,X-280:X+280])
    L=cv2.cvtColor(cr[1].astype('f4')/255,cv2.COLOR_BGR2LAB); hp=(L-cv2.GaussianBlur(L,(0,0),12)).std((0,1)).round(2); e=cv2.cvtColor(cr[0],cv2.COLOR_BGR2GRAY).astype('f4'); e=np.hypot(cv2.Sobel(e,5,1,0),cv2.Sobel(e,5,0,1))/8
    print(f'{n:20s} match {v:.2f} flat Lab {L.mean((0,1)).round(1)} noise {hp} edge p99 {np.percentile(e,99):.1f}'); row=np.hstack(cr).copy(); cv2.putText(row,n,(10,36),0,1,(0,0,255),2); rows.append(row)
cv2.imwrite(f'{D}/crops.png',np.vstack([rows[i] for i in (0,3,6,1,4)])); h=[cv2.resize(ims[n],(1000,750),interpolation=cv2.INTER_AREA) for n in ('raw8','isp plain x8 chroma')]; cv2.imwrite(f'{D}/full.jpg',np.hstack(h))
