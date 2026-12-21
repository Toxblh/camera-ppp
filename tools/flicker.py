"""Row brightness of every viewfinder frame (/tmp/ppp-rows): what pulses, and where from?"""
import numpy as np,sys
D=np.fromfile(sys.argv[1],np.dtype([('t','<i8'),('us','<f4'),('gain','<f4'),('settle','<f4'),('fix','<f4'),('r','<u2',192)])); D=D[20:]; t=D['t']/1e6; r=D['r'].astype('f8'); print(len(D),'frames, fps %.2f'%(1/np.diff(t).mean()),'exposures',sorted(set(D['us'].round().astype(int).tolist())),'gain %.2f..%.2f'%(D['gain'].min(),D['gain'].max()),'changes',int((np.diff(D['us']*D['gain'])!=0).sum()))
m=r.mean(1); s=np.convolve(np.pad(m,7,'edge'),np.ones(15)/15,'valid'); q=m/s-1; print('raw frame brightness: frame to frame %.2f%%, worst %.1f%%'%(np.diff(m).std()/m.mean()*100,abs(q).max()*100)); z=m*D['fix']; qs=z/np.convolve(np.pad(z,7,'edge'),np.ones(15)/15,'valid')-1; print('shown after levelling: %.2f%%, worst %.1f%%'%(np.diff(z).std()/z.mean()*100,abs(qs).max()*100))
# bands: each frame against the mean picture
b=r/np.median(r,0); b=b/b.mean(1,keepdims=True); b=b[:, :]; print('bands across the frame: rms %.2f%%'%(b.std(1).mean()*100)); L=8*10.519e-6; x=np.arange(192)*L; best=[]
for f in np.arange(40,400,2): c=abs((( b-1)*np.exp(-2j*np.pi*f*x)).mean(1)).mean(); best.append((c,f))
best.sort(reverse=True); print('strongest band frequencies Hz',[(int(f),round(c*200,2)) for c,f in best[:6]])
