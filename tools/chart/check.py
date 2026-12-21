import numpy as np,sys
z=np.load(sys.argv[1]); C=z['cells']; rgb=z['rgb']; k=z['kind']; print('frames',z['n'].min(),z['n'].max(),'top DN %.0f'%z['top'][0])
w=C[0][:,:,1]; b=C[list(k).index('black')][:,:,1]; print('white g map (12x8):'); print((w[::6,::5]/np.nanmax(w)).round(2)); 
s=(slice(16,30),slice(24,42)); M=np.array([np.nanmedian(c[s].reshape(-1,3),0) for c in C]); bl=M[list(k).index('black')]; print('white',M[0].round(1),'last white',M[-1].round(1),'black',bl.round(2)); M=M-bl
lin=lambda v:np.where(v<=.04045,v/12.92,((v+.055)/1.055)**2.4); L=lin(rgb); g=k=='grey'; print('grey: drive, linear, measured g/white'); print(np.c_[rgb[g][:,0],L[g][:,0],M[g][:,1]/M[0][1]].round(4))
A=np.linalg.lstsq(L,M,rcond=None)[0].T; e=M-L@A.T; print('screen P3 -> sensor matrix\n',(A/A[1].sum()).round(3),'\nresidual rms % of white',(np.sqrt((e**2).mean(0))/M[0]*100).round(2)); print('screen white r/g b/g',(M[0]/M[0][1]).round(3))
