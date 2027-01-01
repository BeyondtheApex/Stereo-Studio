"""Measure the observed CPU interval overlap and display age of realtime playback.

Reader-visible receipts omit skipped versions. Compute a lower bound on covered
recording time, without mislabeling it GPU execution or extrapolating skipped work.
"""
from __future__ import annotations
import argparse
import csv
import json
import math
from pathlib import Path
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from bench import distribution, require


def overlap(writes, draws):
    """Intersect two ordered, disjoint sets of half-open CPU time ranges."""
    i=j=covered=0
    hits=set()
    while i<len(writes) and j<len(draws):
        a,b=writes[i]
        c,d=draws[j]
        ns=max(0,min(b,d)-max(a,c))
        covered+=ns
        if ns:
            hits.add(j)
        if b<=d:
            i+=1
        if d<=b:
            j+=1
    return covered,len(hits)


def span(rows):
    return sum(stop-start for start,stop in rows)


def stats(rows, warmup=0, *, include_terminal=False):
    require(0<=warmup<len(rows)-(not include_terminal), "Insufficient realtime samples")
    draws=[]
    writes=[]
    observed=[]
    seen=None
    prior_tick=prior_skip=0
    identity=None
    start=int(rows[warmup]["frame_start_ns"])
    stop=int(rows[-1]["rt_draw_end_ns"])
    for i,row in enumerate(rows):
        require(None not in row and None not in row.values() and int(row["frame"])==i,
                f"Incomplete or out-of-order frame {i}")
        terminal=include_terminal and i==len(rows)-1 and row["presented"]=="0" and row["photo"]=="1"
        require(row["rt_active"]=="1" and (terminal or row["presented"]=="1") and int(row["rt_result"]) in range(4),
                f"Expected realtime display at {i}")
        epoch=(int(row["version"])>>40,int(row["sim_world"]),int(row["sim_generation"]))
        identity=identity or epoch
        require(identity==epoch, "Split measurements at world or epoch changes")
        begin=int(row["frame_start_ns"])
        left,right=int(row["rt_draw_start_ns"]),int(row["rt_draw_end_ns"])
        require(0<begin<=left<=right and (not i or int(rows[i-1]["rt_draw_end_ns"])<=begin),
                f"Invalid CPU drawing interval at {i}")
        if i>=warmup:
            draws.append((left,right))
        tick=int(row["tick"])
        steps=tick-prior_tick
        skip=int(row["rt_skipped_total"])
        require(tick==int(row["sim_tick"]) and steps==int(row["sim_steps"])>=0 and
                skip-prior_skip==max(0,steps-1) and (row["rt_result"]=="0")==bool(steps),
                f"Lost steps, duplicate skips or a mixed receipt at {i}")
        a,b=int(row["rt_step_start_ns"]),int(row["rt_ready_ns"])
        receipt=(tick,int(row["sim_sequence"]),a,b)
        if steps:
            require(0<a<=b<=left and (seen is None or seen[-1]<=a), f"Invalid writer timing at {i}")
            if i>=warmup:
                observed.append(row)
                if b>start and a<stop:
                    writes.append((max(a,start),min(b,stop)))
        elif seen is not None:
            require(receipt==seen, f"Reuse changed the writer interval at {i}")
        prior_tick,prior_skip,seen=tick,skip,receipt
    sample=rows[warmup:]
    steps=sum(int(row["sim_steps"]) for row in sample)
    starts=[int(r["frame_start_ns"]) for r in sample]
    dt=[(b-a)/1e6 for a,b in zip(starts,starts[1:])]
    def column(table,name):
        values=[float(r[name]) for r in table]
        # timeTick treats samples inside one nanosecond of a rational
        # boundary as that tick (OpenXR prediction times are integer ns).
        if name=="sim_age_ms":
            values=[0.0 if -1.000001e-6<=x<0 else x for x in values]
        require(all(math.isfinite(x) and x>=0 for x in values),f"Invalid {name}")
        return distribution(values) if values else None
    ns,hits=overlap(writes,draws)
    output=dict(version=1,scope="observed-realtime-cpu",frames=len(sample),warmup=warmup,
                steps=steps,fresh=len(observed),reused=len(sample)-len(observed),
                skipped=steps-len(observed),inputFull=sum(int(r["rt_input_full"]) for r in sample),
                startIntervalMs=distribution(dt) if dt else None,frameMs=column(sample,"frame_ms"),
                gpuMs=column(sample,"gpu_ms"),ageMs=column(sample,"sim_age_ms"),
                displayAgeMs=column(sample,"sim_display_age_ms"),lagTicks=column(sample,"rt_lag_ticks"),
                acquireMs=column(sample,"rt_acquire_ms"),signalMs=column(observed,"rt_signal_ms"),
                lateMs=column(observed,"rt_late_ms"),recordMs=span(draws)/1e6,
                observedWriterMs=span(writes)/1e6,coveredRecordMs=ns/1e6,drawsCovered=hits,
                recordLowerBound=ns/span(draws) if span(draws) else None,
                observedFraction=len(observed)/steps if steps else None)
    return output


SCHEDULE_COLUMNS = set("offered_ns taken_ns locked_ns installed_ns observations notifications timers "
                       "input_wait_ns timer_wait_ns submits queue_lock_ns queue_submit_ns sdk_wait_ns "
                       "host_wait_ns queries waits timeouts".split())


def schedule_profile(rows, steps, warmup):
    """Measure whole steps and the first CPU draw using each installed input.

    Queue and SDK counters are nested inside a solver call. Do not sum them
    with the elapsed solver duration. Reused and skipped inputs are distinct
    from the first visible receipt of a poll.
    """
    begin = int(rows[warmup]["frame_start_ns"])
    end = int(rows[-1]["rt_draw_end_ns"])
    first_draw = {}
    for row in rows:
        first_draw.setdefault(int(row["tick"]), int(row["rt_draw_start_ns"]))
    durations = {}
    counts = dict(steps=0, inputs=0, displayed=0, displayedInputs=0)
    def record(name, ns):
        require(ns >= 0, f"Negative realtime duration {name}")
        durations.setdefault(name, []).append(ns/1e6)
    last = last_input = last_taken = last_drawn = last_used = 0
    for row in steps:
        t = row["tick"]
        offered, taken = row["offered_ns"], row["taken_ns"]
        start, solved, ready = row["start_ns"], row["solved_ns"], row["ready_ns"]
        locked, installed, finish = row["locked_ns"], row["installed_ns"], row["return_ns"]
        source_start = int(rows[row["source_frame"]]["frame_start_ns"])
        require(all(row[k] >= 0 for k in SCHEDULE_COLUMNS) and
                row["notifications"] <= row["observations"] and row["timeouts"] <= row["waits"] and
                (not row["waits"] or row["queries"]) and
                (row["submits"] or not (row["queue_lock_ns"] or row["queue_submit_ns"])),
                f"Inconsistent producer accounting at {t}")
        require((not offered and not taken and not last_input and not row["source_frame"]) or
                (source_start <= offered <= taken <= start and last_input <= offered and
                 (taken == last_taken if offered == last_input else last_taken <= taken)),
                f"Invalid observation handoff at {t}")
        require((not ready and not locked and not installed) or
                (ready and ready <= locked <= installed <= finish and installed <= first_draw.get(t,finish)),
                f"Invalid receipt install at {t}")
        park = row["input_wait_ns"]+row["timer_wait_ns"]
        require(not last or park <= start-last, f"Input wait crosses solver work at {t}")
        # Skip partial attempts for distributions. The main interval report
        # still measures their actual overlap and counts cancellations.
        if ready and begin <= start and finish <= end:
            counts["steps"] += 1
            for key in ("observations","notifications","timers","submits","queries","waits","timeouts"):
                counts[key] = counts.get(key,0)+row[key]
            for key in ("input_wait","timer_wait","queue_lock","queue_submit","sdk_wait","host_wait"):
                record(key,row[key+"_ns"])
            record("start_late", max(0,start-row["deadline_ns"]))
            record("solver", solved-start)
            record("signal", ready-solved)
            record("receipt_lock", locked-ready)
            record("commit", installed-locked)
            record("return", finish-installed)
            record("start_to_install", installed-start)
            if offered:
                record("input_age", start-offered)
                if offered != last_used:
                    last_used = offered
                    counts["inputs"] += 1
                    record("offer_to_take", taken-offered)
                    record("take_to_start", start-taken)
            if t in first_draw:
                counts["displayed"] += 1
                record("install_to_draw", first_draw[t]-installed)
                if offered and offered != last_drawn:
                    counts["displayedInputs"] += 1
                    record("offer_to_draw", first_draw[t]-offered)
        if t in first_draw:
            last_drawn = offered
        last, last_input, last_taken = finish, offered, taken
    return dict(scope="whole-published-steps", counts=counts,
                ms={k:dict(n=len(v),**distribution(v)) for k,v in durations.items()})


def input_progress(rows, steps, warmup):
    """Follow the first published step of each distinct sample to the first
    selected tick at or beyond it. An intervening snapshot may incorporate
    another input. This measures simulation progress, not pixel response.
    Called only after both streams and their monotonicity were checked.
    """
    begin=int(rows[warmup]["frame_start_ns"])
    end=int(rows[-1]["rt_draw_end_ns"])
    cursor=warmup
    last=None
    all_ms=[]
    same=[]
    newer=[]
    pending=0
    for step in steps:
        sample=step["offered_ns"]
        if not sample or sample==last or sample<begin or not step["ready_ns"] or step["return_ns"]>end:
            continue
        last=sample
        while cursor<len(rows) and int(rows[cursor]["tick"])<step["tick"]:
            cursor+=1
        if cursor==len(rows):
            pending+=1
            continue
        draw=rows[cursor]
        elapsed=(int(draw["rt_draw_start_ns"])-sample)/1e6
        all_ms.append(elapsed)
        receipt=steps[int(draw["tick"])-1]
        (same if sample==receipt["offered_ns"] else newer).append(elapsed)
    def timing(values):
        return dict(n=len(values),**(distribution(values) if values else {}))
    return dict(scope="input-to-first-draw-at-or-beyond",pending=pending,
                reachedMs=timing(all_ms),sameInputMs=timing(same),newerInputMs=timing(newer))


def complete(rows, steps, warmup=0, *, progress=False, include_terminal=False):
    """Reconcile the independent fixed-step stream with the displayed receipts.

    All spans share the monotonic CPU clock. Report an intersection with CPU
    recording, never infer device execution. Keep publication waits and cancelled
    attempts separate from producer work on successfully published steps.
    """
    result=stats(rows,warmup,include_terminal=include_terminal)
    require(steps,"No realtime attempts captured")
    expected=(int(rows[0]["version"])>>40,int(rows[0]["sim_world"]),int(rows[0]["sim_generation"]))
    begin=int(rows[warmup]["frame_start_ns"])
    end=int(rows[-1]["rt_draw_end_ns"])
    first=int(rows[0]["frame_start_ns"])
    draws=[(int(r["rt_draw_start_ns"]),int(r["rt_draw_end_ns"])) for r in rows[warmup:]]
    columns=set("index total epoch world generation tick sequence source_frame deadline_ns "
                "start_ns solved_ns ready_ns return_ns".split())
    extended = "offered_ns" in steps[0]
    schedule = []
    if extended:
        columns.update(SCHEDULE_COLUMNS)
    shown={int(r["tick"]) for r in rows}
    periods={k:[] for k in ("solve","signal","commit","published","attempt","cancelled",
                             "displayed","skipped","pending")}
    def add(group,a,b):
        start=max(begin,a)
        stop=min(end,b)
        if start<stop:
            periods[group].append((start,stop))
    accepted={}
    last=first
    previous_sequence=None
    last_source=0
    for i,step in enumerate(steps):
        require(set(step)==columns and all(v is not None for v in step.values()),
                f"Invalid writer columns at {i}")
        s={k:int(v) for k,v in step.items()}
        if extended:
            schedule.append(s)
        require(s["index"]==i and s["total"]==len(steps),
                f"Writer trace truncated, reordered or over capacity at {i}")
        require((s["epoch"],s["world"],s["generation"])==expected,"Wrong writer world or epoch")
        tick=s["tick"]
        source=s["source_frame"]
        a,b,c,d=s["start_ns"],s["solved_ns"],s["ready_ns"],s["return_ns"]
        require(tick==i+1 and last_source<=source<len(rows) and
                int(rows[source]["frame_start_ns"])<=a and last<=a<=d,
                f"Out-of-order writer step or input at {tick}")
        last=d
        last_source=source
        add("attempt",a,d)
        if not c:
            require(i+1==len(steps) and (not b or a<=b<=d),"Only a final interrupted step may be unpublished")
            add("cancelled",a,d)
            continue
        require(a<=b<=c<=d and (previous_sequence is None or s["sequence"]>previous_sequence),
                f"Invalid solver, signal, or receipt timing at {tick}")
        previous_sequence=s["sequence"]
        accepted[tick]=(s["sequence"],source,a,c)
        add("solve",a,b)
        add("signal",b,c)
        add("commit",c,d)
        add("published",a,c)
        group="displayed" if tick in shown else "skipped" if tick<int(rows[-1]["tick"]) else "pending"
        add(group,a,c)
    for i,r in enumerate(rows):
        tick=int(r["tick"])
        if tick:
            observed=tuple(int(r[k]) for k in ("sim_sequence","rt_source_frame","rt_step_start_ns","rt_ready_ns"))
            require(accepted.get(tick)==observed,f"Frame {i} does not match writer step {tick}")
    def coverage(ranges):
        covered,hits=overlap(ranges,draws)
        return dict(ms=span(ranges)/1e6,coveredMs=covered/1e6,draws=hits,
                    fraction=covered/span(draws) if span(draws) else None)
    costs={k:coverage(v) for k,v in periods.items()}
    visible=result["coveredRecordMs"]
    total=costs["published"]["coveredMs"]
    require(abs(costs["displayed"]["coveredMs"]-visible)<1e-9,
            "Reader timing disagrees with displayed writer intervals")
    result["writer"]=dict(scope="complete-realtime-cpu",attempts=len(steps),published=len(accepted),
                          cancelled=len(steps)-len(accepted),notYetDisplayed=len(accepted)-int(rows[-1]["tick"]),
                          hiddenRecordMs=max(0,total-visible),ranges=costs)
    if extended:
        result["writer"]["schedule"] = schedule_profile(rows,schedule,warmup)
        if progress:
            result["writer"]["progress"] = input_progress(rows,schedule,warmup)
    return result


def read_steps(path):
    with path.open(encoding="utf-8-sig",newline="") as stream:
        return list(csv.DictReader(stream))


def main():
    arg=argparse.ArgumentParser(description=__doc__)
    arg.add_argument("metrics",type=Path)
    arg.add_argument("--warmup",type=int,default=0)
    arg.add_argument("--output",type=Path)
    arg.add_argument("--steps",type=Path,help="Complete --profile <metrics>.steps.csv for the same epoch")
    a=arg.parse_args()
    with a.metrics.open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    result=complete(rows,read_steps(a.steps),a.warmup,progress=True) if a.steps else stats(rows,a.warmup)
    raw=json.dumps(result,indent=2,allow_nan=False)
    if a.output:
        a.output.write_text(raw+"\n",encoding="utf8")
    print(raw)


if __name__=="__main__":
    try:
        main()
    except (OSError,KeyError,TypeError,ValueError) as ex:
        sys.exit(str(ex))
