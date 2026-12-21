import cv2,numpy as np,sys
z=lambda i,x,y:cv2.resize(i[y-48:y+172,x-48:x+282],None,fx=2,fy=2,interpolation=cv2.INTER_NEAREST)
o=sys.argv[1]; I=[cv2.imread(f) for f in sys.argv[2:]]
cv2.imwrite(o,np.vstack([np.hstack([z(i,x,y) for i in I]) for x,y in ((1400,1900),(2060,970),(2560,1880),(600,1800))]))
cv2.imwrite(o.replace('.png','-full.jpg'),cv2.resize(I[0],None,fx=.3,fy=.3,interpolation=cv2.INTER_AREA))
