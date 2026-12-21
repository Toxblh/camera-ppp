#!/usr/bin/env python3
"""fps.py FILE.mp4: duration, frame count, gaps"""
import subprocess,sys,json
r=json.loads(subprocess.run(['ffprobe','-v','error','-print_format','json','-show_streams','-show_entries','packet=pts_time,stream_index',sys.argv[1]],capture_output=True,text=True).stdout)
for s in r['streams']: print(s['codec_type'],s['codec_name'],s.get('width'),s.get('height'),s.get('avg_frame_rate'),s.get('bit_rate'),'dur',s.get('duration'),'tags',[d.get('rotation') for d in s.get('side_data_list',[])], s.get('color_space'),s.get('color_range'))
v=[s['index'] for s in r['streams'] if s['codec_type']=='video'][0]; t=sorted(float(p['pts_time']) for p in r['packets'] if p['stream_index']==v); g=[b-a for a,b in zip(t,t[1:])]
print('frames',len(t),'fps %.2f'%((len(t)-1)/(t[-1]-t[0])),'max gap %.0f ms'%(max(g)*1e3),'gaps>50ms',sum(x>.05 for x in g))
