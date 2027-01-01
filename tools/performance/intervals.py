"""Unwrap one calibrated Vulkan device epoch and compare unions of measured intervals."""
import math

def require(ok,*why):
    if not ok:
        raise RuntimeError(' '.join(map(str,why)))

def unite(pairs):
    out=[]
    for a,b in sorted(pairs):
        require(a<=b,"Invalid duration",a,b)
        if a==b:continue
        if out and a<=out[-1][1]:
            out[-1]=(out[-1][0],max(b,out[-1][1]))
        else:
            out.append((a,b))
    return out

def clip(group,lo,hi):
    return unite((max(a,lo),min(b,hi)) for a,b in group if b>lo and a<hi)

def intersect(left,right):
    result=[]
    i=j=0
    while i<len(left) and j<len(right):
        a,b=left[i]
        c,d=right[j]
        if max(a,c)<min(b,d):result.append((max(a,c),min(b,d)))
        if b<=d:i+=1
        if d<=b:j+=1
    return result

def duration(group):return sum(b-a for a,b in group)
def overlap(left,right):
    both=intersect(left,right)
    l,r,o=map(duration,(left,right,both))
    return dict(left_ms=l/1e6,right_ms=r/1e6,intersection_ms=o/1e6,
                left_pct=100*o/l if l else None,right_pct=100*o/r if r else None,
                shorter_pct=100*o/min(l,r) if min(l,r) else None,
                union_pct=100*o/(l+r-o) if l+r>o else None)

def only(entries):
    require(len(entries)==1,'Expected unique entry',len(entries))
    return entries[0]

def indexed(entries,field):
    result={r[field]:r for r in entries}
    require(len(result)==len(entries),'Duplicate event',field)
    return result

class Calibrated:
    def __init__(self,events):
        self.mode=mode=only(events['study'])
        self.duration_ns=period=mode['period_ns']
        self.bits=bits=mode['bits']
        require(math.isfinite(period) and period>0 and 1<=bits<=64,'No device ticks')
        self.mask=(1<<bits)-1
        clocks=indexed(events['clock'],'sample')
        require(set(clocks)=={'start','end'},'Missing clock sample')
        require(all(c['hz']>0 and c['bound_ns']>=0 for c in clocks.values()),'Invalid calibration frequency or error')
        self.origin=clocks['start']['tick']&self.mask
        self.host={k:round(c.get('host',c.get('qpc'))*1e9/c['hz']) for k,c in clocks.items()}
        self.max_skew=max(c['bound_ns'] for c in clocks.values())
        for k,c in clocks.items():
            require(c['start_ns']-c['bound_ns']-2<=self.host[k]<=c['finish_ns']+c['bound_ns']+2,
                    'Host/QPC epoch mismatch',k,c,self.host[k])
        elapsed=self.host['end']-self.host['start']
        require(0<elapsed<self.mask/2*period,'Ambiguous timestamp wrap',elapsed)
        self.span=self.delta(clocks['end']['tick'])
        self.drift=self.span-elapsed
        self.allowance=self.max_skew+abs(self.drift)+period
    def delta(self,tick):
        v=(tick-self.origin)&self.mask
        require(v<=(self.mask>>1),'Wrap or timestamp before calibration',tick,self.origin)
        return round(v*self.duration_ns)
    def interval(self,r):
        require(r['bits']==self.bits and math.isclose(r['period_ns'],self.duration_ns,rel_tol=1e-6),
                'Timestamp precision mismatch',r)
        first,last=self.delta(r['first']),self.delta(r['last'])
        require(first<=last<=self.span+self.allowance,'Out of bounds tick pair',r,self.span)
        return first,last
