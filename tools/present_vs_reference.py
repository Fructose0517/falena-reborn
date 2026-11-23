"""Compare frames dumped by `probe.sh --present-dump S,D` (present-frames.bin)
with a reference decode of the movie on screen, made with the bundled ffmpeg:
  ffmpeg -i MOVIE.PSS -t 20 -map 0:v:0 -f rawvideo -pix_fmt rgb24 ref.rgb
Usage: present_vs_reference.py present-frames.bin ref.rgb  (640x448 movies)
Reports which reference frame each presented frame shows, how many vsyncs each
is held, and the worst 16x16-block difference. Analysis aid only.
"""
import sys,struct,numpy as np
ref=np.memmap(sys.argv[2],np.uint8,'r').reshape(-1,448,640,3)
d=np.memmap(sys.argv[1],np.uint8,'r'); pos=0; out=[]
small=lambda a: a[::8,::8].astype(np.int16)
RS=[small(r) for r in ref]
j=None; ticks=[]
while pos+16<=len(d):
    tick,w,h=struct.unpack_from('<QII',d,pos); pos+=16
    f=np.asarray(d[pos:pos+w*h*4]).reshape(h,w,4)[:,:,:3]; pos+=w*h*4
    fs=small(f)
    rng=range(len(RS)) if j is None else range(max(0,j-3),min(len(RS),j+5))
    bd,bj=min((np.abs(fs-RS[k]).mean(),k) for k in rng)
    exact=np.abs(f.astype(np.int16)-ref[bj]).max() if (w,h)==(640,448) else -1
    out.append((tick,bj,exact)); j=bj
seq=[o[1] for o in out]
print('ticks',out[0][0],'..',out[-1][0],'frames',len(out),'size',w,h)
print('ref frames',seq[0],'..',seq[-1])
bad=[o for o in out if o[2]!=0]
print('non-exact frames',len(bad), bad[:10])
steps=[b-a for a,b in zip(seq,seq[1:])]
from collections import Counter
print('ref step histogram',Counter(steps))
runs=[];c=1
for a,b in zip(seq,seq[1:]):
    if a==b: c+=1
    else: runs.append(c); c=1
runs.append(c); print('vsyncs per movie frame',Counter(runs))
pos=0; worst=[]
from collections import Counter
hist=Counter()
for i,(tick,bj,_) in enumerate(out):
    pos=i*(16+640*448*4)+16
    f=np.asarray(d[pos:pos+640*448*4]).reshape(448,640,4)[:,:,:3].astype(np.int16)
    diff=np.abs(f-ref[bj]).mean(-1)
    if i<2: hist.update(np.abs(f-ref[bj]).ravel().tolist())
    blk=diff.reshape(28,16,40,16).mean(axis=(1,3))
    worst.append((blk.max(),i,np.unravel_index(blk.argmax(),blk.shape)))
print('pixel diff histogram (2 frames)',sorted(hist.items()))
worst.sort(reverse=True); print('worst 16px blocks',[(round(float(a),2),i,tuple(int(x) for x in b)) for a,i,b in worst[:5]])
print('median worst block',round(float(np.median([w[0] for w in worst])),2))
