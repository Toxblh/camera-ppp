"""Colour matrix, neutral point and shading rest of the OV8858 from one burst of the reference scene."""
import numpy as np,cv2,glob,yaml,os,sys
from scipy.optimize import least_squares
T=os.path.dirname(os.path.abspath(__file__)); H,W=2432,3232; BL=4.0
r=np.mean([np.fromfile(x,'u1').reshape(H,W).astype('f4') for x in sorted(glob.glob(sys.argv[1]+'/*.raw'))],0)-BL
a=np.dstack([r[0::2,0::2],(r[0::2,1::2]+r[1::2,0::2])/2,r[1::2,1::2]])/239
S=[q for q in yaml.safe_load(open(T+'/ov8858.yaml'))['algorithms'] if 'LensShadingCorrection' in q][0]['LensShadingCorrection']['sets']; s=min(S,key=lambda s:abs(s['ct']-2856)); h,w=a.shape[:2]
yy,xx=np.mgrid[0:h,0:w].astype('f4')
for c,t in enumerate((s['r'],(np.array(s['gr'])+s['gb'])/2,s['b'])): a[:,:,c]*=cv2.remap((np.array(t,'f4')/1024).reshape(17,17),xx*16/(w-1),yy*16/(h-1),cv2.INTER_LINEAR)
ref=cv2.imread(sys.argv[2])[:,:,::-1]; g=(np.clip(a[:,:,1]/np.percentile(a[:,:,1],99),0,1)**(1/2.2)*255).astype('u1'); rg=cv2.cvtColor(ref,cv2.COLOR_RGB2GRAY)
sf=cv2.SIFT_create(12000); k1,d1=sf.detectAndCompute(rg,None); k2,d2=sf.detectAndCompute(g,None); m=[p for p,q in cv2.BFMatcher().knnMatch(d1,d2,k=2) if p.distance<.75*q.distance]
P=np.float32([k1[x.queryIdx].pt for x in m]);Q=np.float32([k2[x.trainIdx].pt for x in m]); Hm,inl=cv2.findHomography(P,Q,cv2.RANSAC,8); print('matches',len(m),'inliers',int(inl.sum()))
R=cv2.warpPerspective(ref,Hm,(w,h),flags=cv2.INTER_AREA); ok=cv2.warpPerspective(np.full(rg.shape,255,'u1'),Hm,(w,h)); cl=cv2.createCLAHE(3,(8,8)); ds=cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_MEDIUM); fl=cv2.GaussianBlur(cv2.medianBlur(ds.calc(cl.apply(g),cl.apply(cv2.cvtColor(R,cv2.COLOR_RGB2GRAY)),None),5),(0,0),4)
R=cv2.remap(R,xx+fl[:,:,0],yy+fl[:,:,1],cv2.INTER_LINEAR); ok=cv2.remap(ok,xx+fl[:,:,0],yy+fl[:,:,1],cv2.INTER_NEAREST); R=R/255.; R=np.where(R<=.04045,R/12.92,((R+.055)/1.055)**2.4).astype('f4')
B=lambda x,s:cv2.GaussianBlur(x,(0,0),s); A=B(a,8);R=B(R,8); L=B(g.astype('f4'),0.1); flat=B(L*L,12)-B(L,12)**2
M=(cv2.erode(ok,np.ones((51,51)))>0)&(flat<90)&(R.max(2)<.9)&(R.min(2)>.004)&(A[:,:,1]<.85)&(A[:,:,1]>.01); ys,xs=np.nonzero(M); c=(R/R.sum(2,keepdims=True))[ys,xs]; key=(c[:,0]*25).astype(int)*100+(c[:,2]*25).astype(int); rng=np.random.default_rng(1); idx=[]; wt=[]
for u in np.unique(key):
    i=np.nonzero(key==u)[0]
    if len(i)>60: j=rng.choice(i,min(len(i),700),False); idx.append(j); wt.append(np.full(len(j),8/np.sqrt(len(j))))
i=np.concatenate(idx); wt=np.concatenate(wt)[:,None]; X=A[ys[i],xs[i]]; Y=c[i]; YL=np.log(R@np.array([.2126,.7152,.0722]))[ys[i],xs[i]]; r2=(((xs[i]-w/2)**2+(ys[i]-h/2)**2)/((w/2)**2+(h/2)**2))
Yw=np.array([.2126,.7152,.0722])
def model(p): q=(X-p[13:16])*np.exp(np.c_[p[9]*r2+p[10]*r2**2,0*r2,p[11]*r2+p[12]*r2**2]); return q@p[:9].reshape(3,3).T
PR=np.array([1.423,-.348,-.24,-.297,1.077,-.634,-.082,-.351,2.452])
def res(p): q=np.maximum(model(p),1e-5); return np.r_[((q/q.sum(1,keepdims=True)-Y)*40*wt).ravel(),(p[:9].sum()-3)*5,p[9:13]*.5,p[13:16]*2500,(p[:9]-PR)*1.2,(np.log(q@Yw)-p[16]-p[17]*YL)*2*wt[:,0]]
p0=np.r_[1.4,-.35,-.24,-.3,1.1,-.63,-.08,-.35,2.45,[0]*8,1]; f=least_squares(res,p0,loss='soft_l1'); q=np.maximum(model(f.x),1e-5); e=np.abs(q/q.sum(1,keepdims=True)-Y).max(1); keep=e<.07
print('n',len(X),'kept',keep.mean().round(2),'bins',len(idx),'chroma err',np.median(e).round(4)); X,Y,YL,r2,wt=X[keep],Y[keep],YL[keep],r2[keep],wt[keep]; f=least_squares(res,f.x); p=f.x; q=np.maximum(model(p),1e-5); print('err',np.median(np.abs(q/q.sum(1,keepdims=True)-Y),0).round(4))
C=p[:9].reshape(3,3); n=np.linalg.solve(C,np.ones(3)); Mx=C*n[None]; Mx/=Mx.sum(1,keepdims=True); wall=A[int(h*.3):int(h*.35),int(w*.4):int(w*.6)].mean((0,1)); print('neutral',(n/n[1]).round(3),'wall r/g b/g',(wall/wall[1]).round(3),'\nM',Mx.round(3),'\nshade',p[9:13].round(3),'offset DN',(p[13:16]*239).round(2))
# Colours alone leave the matrix free to make brightness of twice the green less the whole of the blue: three times the noise, and it passes for texture. So once
# more, neutral point and shading as found, with a price on the noise that reaches the brightness. The colours hardly notice.
n=n/n[1]; Z=(X-p[13:16])*np.exp(np.c_[p[9]*r2+p[10]*r2**2,0*r2,p[11]*r2+p[12]*r2**2])/n; full=lambda t: np.c_[t.reshape(3,2),1-t.reshape(3,2).sum(1)]
def chroma(M): q=np.maximum(Z@M.T,1e-5); return q/q.sum(1,keepdims=True)-Y
noise=lambda M: np.sqrt(((Yw@M)**2/n**2).sum()); say=lambda t,M: print(t,'chroma err',np.median(np.linalg.norm(chroma(M),axis=1)).round(4),'noise in the brightness, plain green being 1:',noise(M).round(2)); say('before:',Mx)
Mx=full(least_squares(lambda t:np.r_[(chroma(full(t))*40*wt).ravel(),220*(Yw@full(t))/n,66*(full(t)/n).ravel()],Mx[:,:2].ravel(),loss='soft_l1').x); say('after:',Mx); print(Mx.round(3))
np.savez(T+'/front.npz',M=Mx,n=n,shade=p[9:13],wall=wall/wall[1])
