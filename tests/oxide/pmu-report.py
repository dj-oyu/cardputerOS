from pathlib import Path
import csv,re,statistics as st,sys
d=Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).with_name("pmu")
out=Path("build/oxide/report")
out.mkdir(parents=True,exist_ok=True)
names=["base","array","direct","repeat"]
routes=["ping","method","field"]
def save(name,head,rows):
    with (out/(name+".csv")).open("w",newline="") as f:
        w=csv.writer(f)
        w.writerow(head.split())
        w.writerows(rows)
def avg(xs):return tuple(map(st.mean,zip(*xs)))
def diff(x,y):return (x/y-1)*100
allrows=[]
groups={}
cal=[]
rotations=[0,1,2,3,3,2,1,0]
runs=8
for run,r in enumerate(rotations[:runs]):
    s=(d/f'hw{run}.txt').read_text()
    assert 'pmu-ok' in s
    checks=re.findall(r'^cal ([\d,]+)',s,re.M)
    assert len(checks)==5
    for c in checks:cal.append([run,*map(int,c.split(','))])
    lines=re.findall(r'^pmu (\d+) (\d+) (\w+) ([\d, ]+)',s,re.M)
    assert len(lines)==96
    for rotation,j,k,t in lines:
        assert int(rotation)==r
        j=int(j)
        assert k in routes and len(t.split())==4
        for m,v in enumerate(t.split()):
            ins,cyc,exc,ticks,freq=map(int,v.split(','))
            assert freq==19200000 and min(ins,cyc,ticks)>0
            slot=(m-r)%4
            item=ins/64,cyc/64,ticks*1e6/freq/64,exc,cyc*freq/ticks/1e6
            key=(k,run//4,j,slot,m)
            assert key not in groups
            groups[key]=item
            allrows.append((run,r,k,j,slot,names[m],*item))
save("raw","run rotation route batch slot variant insn cycles us exceptions MHz",allrows)
save("cal","run insn cycles exceptions ticks freq",cal)
print('MHz',st.median(x[4] for x in groups.values()),'exception blocks',sum(x[3]>0 for x in groups.values()))
summary=[]
paired=[]
for k in routes:
    keys=sorted({key[:-1] for key in groups if key[0]==k})
    series=[[groups[key+(m,)] for key in keys] for m in range(4)]
    for m,a in enumerate(series):
        ins,cyc,us,exc,mhz=avg(a)
        summary.append([k,names[m],len(a),round(ins,2),round(cyc,2),round(us,4),round(cyc/ins,4),round(mhz,2),sum(x[3] for x in a)])
    for x,y in [(0,1),(1,2),(0,2),(0,3)]:
        a,b=series[x],series[y]
        # The two series have the same request positions, including GC phases.
        for field,n in enumerate(['insn','cycles','us']):
            change=[diff(v[field],u[field]) for u,v in zip(a,b)]
            delta=[v[field]-u[field] for u,v in zip(a,b)]
            pairs=[(u,v) for u,v in zip(a,b) if u[3]==v[3]==0]
            paired.append([k,names[x],names[y],n,round(st.mean(delta),4),round(diff(avg(b)[field],avg(a)[field]),4),
                round(st.median(delta),4),round(st.median(change),4),sum(c<0 for c in change),len(pairs),
                round(st.median(diff(v[field],u[field]) for u,v in pairs),4) if pairs else ''])
save('summary','route stage blocks insn cycles us cpi MHz exceptions',summary)
save('paired','route before after metric mean_delta percent median_delta paired_percent wins clean_blocks clean_paired_percent',paired)
