"""Join solver, graphics and asynchronous output receipts by generation, never by frequency."""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from bench import distribution, require
if __package__:
    from . import intervals, realtime
else:
    from performance import intervals, realtime


def stats(values):
    data = list(values)
    return dict(n=len(data), **distribution(data)) if data else None


def identify(row):
    return (int(row["version"]) >> 40, int(row["sim_world"]), int(row["sim_generation"]))


def producer(row):
    return tuple(int(row[k]) for k in ("epoch", "world", "generation"))


def graphics_clock(frames, anchors):
    """No approximation across incompatible hardware clocks or ambiguous wraps."""
    require(len(anchors)==2 and {a["sample"] for a in anchors}=={"start","end"}, "Missing anchor")
    flags = {(int(f["gpu_calibrated"]), int(f["gpu_peer"]),
              int(f["gpu_timestamp_bits"]),float(f["gpu_period_ns"])) for f in frames}
    require(len(flags)==1, "Device configuration changed")
    shared, peer, bits, period = flags.pop()
    require(shared in (0,1) and peer in (0,1), "Invalid clock or queue mode")
    if not shared or not bits or not all(int(a["hz"]) for a in anchors):
        return None
    stamps = [{k:v if k=="sample" else int(v) for k,v in a.items()} for a in anchors]
    clock = intervals.Calibrated({"study":[dict(bits=bits, period_ns=period)], "clock":stamps})
    require(clock.host["start"] <= int(frames[0]["frame_start_ns"]) and
            int(frames[-1]["retire_ns"]) <= clock.host["end"]+clock.allowance,
            "Calibration does not cover the measured frames")
    return clock


def interval(clock, first, last, bits, period):
    return clock.interval(dict(first=int(first),last=int(last),bits=int(bits),period_ns=float(period)))


def measured_window(graphics, measured):
    """Gaps in the trace include unsampled work and display pacing."""
    lo,hi=graphics[0][0],graphics[-1][1]
    union=intervals.unite(graphics+intervals.clip(measured,lo,hi))
    covered=intervals.duration(union)
    gaps=[b[0]-a[1] for a,b in zip(union,union[1:])]
    require(covered+sum(gaps)==hi-lo,"Invalid union of recorded device ranges")
    return dict(windowMs=(hi-lo)/1e6,coveredMs=covered/1e6,uncoveredMs=sum(gaps)/1e6,
                uncoveredIntervalsMs=stats(t/1e6 for t in gaps))


def first_use(clock,frames,ready,graphics,warmup):
    """Time the observed dependency chain from the producer to the first
    presented use of a version. CPU submission can overlap graphics. Never
    add its duration to the GPU interval or charge reuse to a second solve.
    """
    # Keep device-to-device comparisons in unscaled device ticks. For the
    # CPU path only, fit an affine transform through both paired samples.
    # This removes linear drift without asserting a rate for any subinterval.
    origin=clock.host["start"]
    host_span=clock.host["end"]-origin
    require(clock.span>0,"No measured device clock span")
    def mapped(ns):
        return origin+round(ns*host_span/clock.span)
    seen=set()
    samples=defaultdict(list)
    raw=defaultdict(list)
    longest=None
    uncertain=negative=0
    for i,r in enumerate(frames):
        if not int(r["presented"]):
            continue
        key=identify(r)+(int(r["tick"]),)
        if key not in ready or key in seen:
            continue
        seen.add(key)
        if i<warmup:
            continue
        s,device_end=ready[key]
        # Device intervals are relative to the first paired host sample.
        a,b=graphics[i-warmup]
        begin,finish=mapped(a),mapped(b)
        start,host,draw,end=map(int,(s["start_ns"],s["ready_ns"],r["rt_draw_start_ns"],r["retire_ns"]))
        require(start<=host<=draw<=end,f"Invalid CPU chain at frame {i}")
        stages=dict(produce=host-start,readyToRecord=draw-host,recordToGpu=begin-draw,
                    graphics=finish-begin,gpuToRetire=end-finish)
        require(sum(stages.values())==end-start,f"Broken timing chain at frame {i}")
        released=host-mapped(device_end)
        raw["releaseToHost"].append((host-origin-device_end)/1e6)
        raw["recordToGpu"].append((origin+a-draw)/1e6)
        raw["gpuToRetire"].append((end-origin-b)/1e6)
        # Keep small signed residuals visible. Suppressing them would hide
        # insufficient calibration precision at low host/queue latencies.
        residual=min(released,stages["recordToGpu"],stages["gpuToRetire"])
        require(residual>=-clock.allowance,f"CPU and GPU samples contradict at frame {i}")
        uncertain+=int(residual<=clock.allowance)
        negative+=int(residual<0)
        durations={k:v/1e6 for k,v in stages.items()}
        durations.update(total=(end-start)/1e6,releaseToHost=released/1e6,
                         releaseToGraphics=(a-device_end)/1e6)
        for k,v in durations.items():
            samples[k].append(v)
        if not longest or longest["ms"]["total"]<durations["total"]:
            longest=dict(frame=i,epoch=key[0],world=key[1],generation=key[2],tick=key[3],
                         sequence=int(s["sequence"]),version=int(r["version"]),ms=durations)
    return dict(endpoint="host-retirement",firstUses=len(samples.get("total",())),
                alignment="linear-between-anchors",nearClockBound=uncertain,negativeResidual=negative,
                allowanceNs=clock.allowance,uncorrectedMs={k:stats(v) for k,v in raw.items()},
                ms={k:stats(v) for k,v in samples.items()},longest=longest)


def device(frames, steps, raw, anchors, warmup=0):
    """Union of timestamped submissions. Do not count host waits, holes or unsupported spans."""
    require(frames and 0<=warmup<len(frames), "Missing device timing window")
    require(len(steps)==len(raw), "Truncated device records")
    clock = graphics_clock(frames, anchors)
    report = dict(scope="timestamped-submission-intervals",available=False,
                  secondQueue=bool(int(frames[0]["gpu_peer"])),warmup=warmup)
    columns = "index total epoch world generation tick sequence source_frame submits".split()
    groups = defaultdict(list)
    totals = Counter()
    ready = {}
    seen = set()
    require(len({("publication_kind" in g,"summary_start" in g) for g in raw})<=1,
            "Inconsistent producer trace versions")
    for i,(s,g) in enumerate(zip(steps,raw,strict=True)):
        require(int(s["index"])==i and int(s["total"])==len(steps) and
                all(int(s[k])==int(g[k]) for k in columns), f"Wrong device attempt at {i}")
        key = producer(s)+(int(s["tick"]),)
        require(key not in seen, f"Repeated attempt {key}")
        seen.add(key)
        recorded = g["sdk_intervals"].split()
        calls,measured,available = (int(g[k]) for k in ("sdk_waits","sdk_timed","sdk_available"))
        require(0<=len(recorded)==available<=measured<=calls and available in (0,measured),
                f"Inconsistent timing coverage at {i}")
        complete = bool(g["publication_start"])
        require(complete==bool(g["publication_end"]), f"Incomplete publication at {i}")
        # Older recordings start inside the summary. Do not credit a
        # pre-summary interval to a submission whose prefix was not sampled.
        legacy = "publication_kind" not in g
        kind = g.get("publication_kind","tail" if complete else "")
        split = g.get("summary_start","")
        require(legacy==("summary_start" not in g) and bool(kind)==complete and
                (legacy or kind in ("","scene","rigid")) and (kind=="scene")==bool(split),
                f"Inconsistent publication range at {i}")
        require(int(g["submits"])>=calls+int(complete),f"Unaccounted submissions at {i}")
        totals.update(sceneBatches=int(kind=="scene"),rigidBatches=int(kind=="rigid"),
                      legacyTails=int(kind=="tail"))
        totals.update(submitted=int(g["submits"]),sdkCalls=calls,timed=measured,available=available,
                      missingRanges=measured-available,untimed=calls-measured,
                      publicationIntervals=int(complete),interrupted=int(not int(s["ready_ns"])))
        require(int(g["calibrated"]) in (0,1),f"Invalid device calibration at {i}")
        if not clock or not int(g["calibrated"]):
            totals["unmapped"]+=available+int(complete)
            continue
        totals["mapped"]+=available+int(complete)
        def read(a,b):
            return interval(clock,a,b,g["bits"],g["period_ns"])
        ms = 0
        for item in recorded:
            a,b = item.split("-")
            pair = read(a,b)
            groups["sdk"].append(pair)
            totals["zeroLength"] += int(pair[0]==pair[1])
            ms += pair[1]-pair[0]
        require(not available or abs(float(g["sdk_ms"])*1e6-ms)<=2*available+1,
                f"Raw timestamps differ from solver counters at {i}")
        if complete:
            p = read(g["publication_start"],g["publication_end"])
            groups["publication"].append(p)
            if kind=="scene":
                a = read(g["publication_start"],split)
                b = read(split,g["publication_end"])
                require(p[0]==a[0]<=a[1]==b[0]<=b[1]==p[1],f"Split outside publication at {i}")
                groups["direct"].append(a)
                groups["tail"].append(b)
            elif kind=="rigid":
                groups["direct"].append(p)
            else:
                groups["tail"].append(p)
            if int(s["ready_ns"]):
                ready[key]=(s,p[1])
    totals["otherSubmissions"]=totals["submitted"]-totals["sdkCalls"]-totals["publicationIntervals"]
    require(totals["otherSubmissions"]>=0, "More measured submissions than queue calls")
    totals["unmappedSubmissions"]=totals["submitted"]-totals["mapped"]
    require(totals["unmappedSubmissions"]==totals["otherSubmissions"]+totals["missingRanges"]+
            totals["untimed"]+totals["unmapped"],"Inconsistent unmeasured submissions")
    report["counts"]=dict(totals)
    if not clock:
        return dict(report,reason="No common calibrated device time domain")
    graphics=[]
    for i,r in enumerate(frames):
        first,last = interval(clock,r["gpu_start_ticks"],r["gpu_end_ticks"],
                              r["gpu_timestamp_bits"],r["gpu_period_ns"])
        require(abs((last-first)-float(r["gpu_ms"])*1e6)<3, f"Wrong graphics time at {i}")
        key=identify(r)+(int(r["tick"]),)
        if key in ready:
            producer_row,finish=ready[key]
            require(int(r["sim_sequence"])==int(producer_row["sequence"]) and finish<=first,
                    f"Frame {i} consumed the wrong or an unready publication")
        require(int(r["frame"])==i and int(r["frame_start_ns"])<=int(r["retire_ns"]),
                f"Invalid graphics receipt at {i}")
        if i>=warmup:
            graphics.append((first,last))
    report.update(timestampBits=clock.bits, periodNs=clock.duration_ns, clockBoundNs=clock.max_skew,
                  hostDriftNs=clock.drift, graphicsIntervals=len(graphics))
    if not groups["sdk"] and not groups["publication"]:
        return dict(report,reason="No comparable producer intervals")
    gfx=intervals.unite(graphics)
    require(gfx, "No elapsed graphics interval")
    groups["measured"]=groups["sdk"]+groups["publication"]
    for role in ("sdk","direct","tail","publication","measured"):
        window=intervals.clip(groups[role],gfx[0][0],gfx[-1][1])
        report[role]=intervals.overlap(gfx,window) if groups[role] else None
    report["coverage"]=measured_window(gfx,groups["measured"])
    report["chain"]=first_use(clock,frames,ready,graphics,warmup)
    report["available"]=True
    return report

def cadence(frames):
    """Count actual requests, including events coincident with the newest due deadline."""
    if "cadence_cycle" not in frames[0]:
        return None
    cycle = last = missed = periodic = events = combined = 0
    rates, delay = set(), []
    for i, f in enumerate(frames):
        current, ordinal, skipped = (int(f[k]) for k in ("cadence_cycle","cadence_ordinal","cadence_skipped"))
        hz, late = float(f["cadence_hz"]), float(f["cadence_late_ms"])
        event = bool(int(f["camera_key"]) or int(f["camera_action"]))
        events += int(event)
        if current:
            require(current>=cycle and int(f["photo"]) and int(f["presented"]) and
                    0<hz<math.inf and 0<=late<=1000/hz+1e-4 and skipped>=0,
                    f"Invalid periodic request at {i}")
            if current!=cycle:
                last, rate = -1, hz
            require(rate==hz and ordinal==last+1+skipped, f"Lost periodic deadline at {i}")
            cycle, last = current, ordinal
            rates.add(hz)
            periodic += 1
            missed += skipped
            combined += int(event)
            delay.append(late)
        else:
            require(ordinal==skipped==hz==late==0, f"Stale deadline at {i}")
    return dict(ratesHz=sorted(rates),periodic=periodic,missed=missed,
                eventFrames=events,coincident=combined,sampleDelayMs=stats(delay))


def frozen(frames):
    """Follow each progressive job through submitted stages. Tail GPU work is separate."""
    jobs, stages, costs = {}, Counter(), []
    held, live, copied = [], [], []
    resume = 0
    for i, f in enumerate(frames):
        version = int(f["frozen_version"])
        begin, end, cap = (int(f[k]) for k in ("frozen_first","frozen_next","frozen_budget_us"))
        paused, rejected = int(f["frozen_paused"]), int(f["frozen_rejected"])
        size, snapshot = int(f["frozen_held_bytes"]), int(f["frozen_copy_bytes"])
        count = int(f["frozen_live"])
        require(size>=0 and count>=0 and snapshot>=0 and (not size or count) and
                (not rejected or (not snapshot and int(f["photo"]))), f"Invalid snapshot counters at {i}")
        held.append(size)
        live.append(count)
        stages.update(paused=paused,rejected=rejected)
        if version:
            require(version in jobs and jobs[version]==begin and 0<=begin<end<=3 and
                    not paused and cap>=0, f"Unmatched progressive replay at {i}")
            jobs[version]=end
            stages.update(batches=1,passes=end-begin,completed=int(end==3))
            ms=float(f["frozen_replay_ms"])
            if ms>=0:
                require(math.isfinite(ms), f"Invalid progressive time at {i}")
                costs.append(ms)
            if cap:
                require(ms>=0 and i>=resume, f"Unpaid progressive work at {i}")
                # CSV rounds device values. Verify a lower bound on the actual charge.
                periods=max(1,math.ceil((ms*1000-.001)/cap))
                resume=i+periods
                stages["overBudget"]+=int(periods>1)
        else:
            require(begin==end==cap==0, f"Orphan stage at {i}")
        if snapshot:
            original=int(f["version"])
            require(original not in jobs and int(f["photo"]) and count, f"Repeated frozen version at {i}")
            jobs[original]=0
            copied.append(snapshot)
    return dict(requested=len(jobs),liveAtLastSubmission=live[-1],peakLive=max(live),peakHeldBytes=max(held),
                copiedBytes=sum(copied),copyMs=stats(float(f["frozen_copy_ms"]) for f in frames
                    if int(f["frozen_copy_bytes"]) and float(f["frozen_copy_ms"])>=0),
                replayMs=stats(costs),stages=dict(stages),notFullySubmitted=sum(x!=3 for x in jobs.values()))


def frequency(times):
    return (len(times)-1)*1e9/(times[-1]-times[0]) if len(times)>1 and times[-1]>times[0] else None


def delivery(frames, trace):
    """Join every requested sample or explicit gap to its host acknowledgement.

    In-flight counts start at the source frame and end after the manifest flush.
    The foreground window ends at the last draw return, before shutdown drains.
    """
    fired = [f for f in frames if int(f["photo"])]
    versions = {int(f["version"]) for f in fired}
    require(len(fired)==len(versions), "Repeated request version")
    cut = int(frames[-1]["rt_draw_end_ns"])
    require(cut >= int(frames[-1]["frame_start_ns"]) > 0, "No final foreground draw time")
    requested = [int(f["frame_start_ns"]) for f in fired]
    index = previous = 0
    counts, spans = Counter(), defaultdict(list)
    acknowledged, delivered = [], []
    for row in trace:
        status, count = row["status"], int(row["count"])
        require(status in {"written","failed","cancelled","invalid","dropped","gaps"} and
                0<count<=len(fired)-index and int(row["index"])==index and
                (count==1 or status in ("dropped","gaps")), f"Unmatched output index {index}")
        original, last = fired[index], fired[index+count-1]
        require(all(int(row[k])==int(original[k]) for k in ("frame","version","tick")) and
                int(row["last_frame"])==int(last["frame"]), f"Wrong source sample at {index}")
        offered, queued, began, done = (int(row[k]) for k in
                                    ("submitted_ns","admitted_ns","writer_start_ns","completed_ns"))
        start = requested[index]
        require(0<start<=offered<=began<=done and requested[index+count-1]<=done and previous<=began and
                (offered<=queued<=began if queued else status in ("dropped","invalid","gaps")) and
                (not queued or status in ("written","failed","cancelled")), f"Invalid output time at {index}")
        acknowledged.extend([done]*count)
        if status=="written":
            require(int(row["bytes"])>0, f"Empty output at {index}")
            delivered.append(done)
            for key,ns in (("sourceToWriter",offered-start),("admission",queued-offered),
                           ("queued",began-queued),("write",done-began),("total",done-start)):
                spans[key].append(ns/1e6)
        counts[status]+=count
        previous=done
        index+=count
    require(index==len(fired), "Missing asynchronous output receipts")
    released=peak=0
    for issued,start in enumerate(requested,1):
        while released<len(acknowledged) and acknowledged[released]<=start:
            released+=1
        peak=max(peak,issued-released)
    online=[end for end in delivered if end<=cut]
    return dict(scope="source-frame-to-manifest-flush",requests=index,status=dict(counts),
                peakUnacknowledged=peak,unacknowledgedAtLastDraw=sum(a>cut for a in acknowledged),
                writtenByLastDraw=len(online),writtenAfterLastDraw=len(delivered)-len(online),
                requestHz=frequency(requested),foregroundWriteHz=frequency(online),
                delayMs={k:stats(v) for k,v in spans.items()},cadence=cadence(frames),frozen=frozen(frames))


def epochs(frames, steps, warmup):
    """Validate absolute ordinals before rebasing each epoch for the CPU accounting."""
    runs, attempts = {}, defaultdict(list)
    prior = prior_step = None
    for i,f in enumerate(frames):
        key=identify(f)
        require(int(f["frame"])==i and key[0]>0 and int(f["version"])==(key[0]<<40)+i,
                f"Invalid frame version at {i}")
        if key!=prior:
            require(prior is None or key[0]>prior[0], "Realtime epoch regressed")
            runs[key]=[]
            prior=key
        runs[key].append(f)
    for i,s in enumerate(steps):
        key=producer(s)
        require(int(s["index"])==i and int(s["total"])==len(steps) and key in runs and
                (prior_step is None or key[0]>=prior_step[0]), f"Orphan or reordered writer attempt at {i}")
        prior_step=key
        attempts[key].append(s)
    reports=[]
    for key,block in runs.items():
        base=int(block[0]["frame"])
        local_steps=[]
        for i,s in enumerate(attempts[key]):
            source=int(s["source_frame"])
            # No live observation has been installed yet in this epoch.
            initial=not source and not int(s.get("offered_ns",0))
            require(initial or base<=source<base+len(block), "Input belongs to another epoch")
            local_steps.append(dict(s,index=str(i),total=str(len(attempts[key])),
                                    source_frame="0" if initial else str(source-base)))
        local_rows=[]
        for i,f in enumerate(block):
            source=int(f["rt_source_frame"])
            require(not source or base<=source<=i+base, "Displayed source belongs to another epoch")
            local_rows.append(dict(f,frame=str(i),rt_source_frame=str(source-base if source else 0)))
        skipped=min(max(0,warmup-base),len(block))
        # Always validate the full stream, even if this epoch is warmup only.
        offset=skipped if skipped<len(block) else 0
        if local_steps:
            cpu=realtime.complete(local_rows,local_steps,offset,include_terminal=True)
        else:
            require(not any(int(f["tick"]) for f in block), "Missing writer stream")
            cpu=realtime.stats(local_rows,offset,include_terminal=True)
        reports.append(dict(epoch=key[0],world=key[1],generation=key[2],first=base,rows=len(block),
                            samples=len(block)-skipped,displayed=sum(int(f["presented"]) for f in block),
                            cpu=cpu if skipped<len(block) else None))
    return reports


def report(metrics, warmup=0):
    source=Path(metrics)
    def read(suffix=""):
        return realtime.read_steps(Path(str(source)+suffix))
    frames,steps=read(),read(".steps.csv")
    require(frames and 0<=warmup<len(frames), "Empty trace or invalid warmup")
    cpu=epochs(frames,steps,warmup)
    gpu=device(frames,steps,read(".device.csv"),read(".calibration.csv"),warmup)
    outputs=read(".outputs.csv") if Path(str(source)+".outputs.csv").exists() else []
    displays=[int(f["frame_start_ns"]) for f in frames if int(f["presented"])]
    return dict(version=1,scope="realtime-joined",samples=len(frames),displays=len(displays),
                displayStartHz=frequency(displays),steadyStartFrame=warmup,epochs=cpu,device=gpu,
                output=delivery(frames,outputs))


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metrics",type=Path)
    parser.add_argument("--warmup",type=int,default=0,
                        help="Only trim CPU/GPU intervals. Outputs and cadence cover the whole run.")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    result=json.dumps(report(args.metrics,args.warmup),indent=2,allow_nan=False)
    if args.output:
        with args.output.open("x",encoding="utf-8") as out:
            out.write(result+"\n")
    else:
        print(result)


if __name__=="__main__":
    main()
