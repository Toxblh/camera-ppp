import numpy as np,cv2,glob,sys
f=sorted(glob.glob(sys.argv[1]+'/*.raw')); H,W=2432,3232
F=np.stack([np.fromfile(x,'u1').reshape(H,W) for x in f]).astype('f4'); r=F.mean(0); print(len(f),'pct',np.percentile(r,[0,.01,.1,1,50,99]).round(1))
P=dict(R=(0,0),Gr=(0,1),Gb=(1,0),B=(1,1)); ch={k:r[y::2,x::2] for k,(y,x) in P.items()}
for k,(y,x) in P.items():
    s=F[:,y::2,x::2]; var=((s[1:]-s[:-1])**2).mean(0)/2; c=cv2.blur(var,(24,24))[12::24,12::24].ravel(); a=cv2.blur(ch[k],(24,24))[12::24,12::24].ravel(); b=np.digitize(a,np.arange(14,150,6)); X=[];Y=[]
    for i in np.unique(b):
        if (b==i).sum()>20: X.append(np.median(a[b==i]));Y.append(np.percentile(c[b==i],25))
    p=np.polyfit(X,Y,1); print(k,'floor',np.percentile(ch[k],[.01,.5]).round(1),'var/DN %.2f, zero at %.1f'%(p[0],-p[1]/p[0]))
bl=float(sys.argv[2]) if len(sys.argv)>2 else 16; g=(ch['Gr']+ch['Gb'])/2-bl; z=lambda q:cv2.resize(q.astype('f4'),(12,9),interpolation=cv2.INTER_AREA)
G=z(g); print('r/g\n',(z(ch['R']-bl)/G).round(2)); print('b/g\n',(z(ch['B']-bl)/G).round(2)); print('g\n',G.round(0))
