"""Align out-of-process samples with measured frame windows, without interpolating counters."""
import csv
import math
import statistics
import subprocess
import time
from contextlib import contextmanager

values=('core_mhz','vram_mhz','usage_pct','gpu_w','board_w','edge_c','hotspot_c','mv')


def ready(path):
    # Delay startup until a complete first sample has been flushed.
    with path.open('rb') as f:
        return f.readline().endswith(b'\n') and f.readline().endswith(b'\n')


@contextmanager
def monitor(exe,dest,interval,gpu=None):
    args=[str(exe),'--pipe','--interval-ms',str(interval),'--samples','360000']
    if gpu:args+=['--gpu',gpu]
    log=dest.with_suffix('.log')
    with dest.open('xb') as f,log.open('xb') as errors:
        proc=subprocess.Popen(args,stdin=subprocess.PIPE,stdout=f,stderr=errors)
        try:
            # First sample loads the driver. Keep that cost outside player startup.
            start=time.monotonic()
            while not ready(dest):
                if proc.poll() is not None:raise RuntimeError(f'GPU sampler startup failed, see {log}')
                if time.monotonic()-start>20:raise TimeoutError('GPU sampler did not start')
                time.sleep(.02)
            yield
            if proc.poll() is not None:raise RuntimeError(f'GPU sampler ended before the run, see {log}')
        finally:
            proc.stdin.close()
            try:proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=10)
        if proc.returncode:raise RuntimeError(f'GPU sampler failed, see {log}')


def load(path):
    with path.open(encoding='utf-8-sig',newline='') as f:return list(csv.DictReader(f))


def summary(frame_file,clock_file,warmup,device):
    records=load(frame_file)[warmup:]
    if not records or 'frame_start_ns' not in records[0]:
        raise ValueError('Missing frame_start_ns, use a current player and leave measured frames')
    names=clock_file.with_suffix('.log').read_text(encoding='utf8',errors='replace').splitlines()
    if [name for name in names if name.startswith('device=')]!=[device]:raise ValueError(f'ADLX device {names} does not match Vulkan {device}')
    starts=[int(r['frame_start_ns']) for r in records]
    if any(b<=a for a,b in zip(starts,starts[1:])):raise ValueError('Frame clock reversed')
    duration=float(records[-1]['frame_ms'])
    if starts[0]<0 or not math.isfinite(duration) or duration<0:raise ValueError('Invalid frame time')
    stop=starts[-1]+round(duration*1e6)
    metrics=load(clock_file)
    if not metrics:raise ValueError('Empty ADLX log')
    last=0
    samples=[]
    for s in metrics:
        if None in s or None in s.values() or not all(k in s for k in ('start_ns','end_ns','driver_ms',*values)):
            raise ValueError('Malformed sensor record')
        a,b=int(s['start_ns']),int(s['end_ns'])
        if any(s[k] and not math.isfinite(float(s[k])) for k in values):
            raise ValueError('Nonfinite sensor data')
        if a<last or b<a:raise ValueError('Sensor clock reversed')
        if a>=starts[0] and b<=stop:samples.append(s)
        last=b
    result={'count':len(samples),'startNs':starts[0],'stopNs':stop}
    if not samples:return result
    times=[int(s['start_ns']) for s in samples]
    result['medianReadMs']=statistics.median((int(s['end_ns'])-int(s['start_ns']))*1e-6 for s in samples)
    if len(times)>1:
        result['maxIntervalMs']=max(b-a for a,b in zip(times,times[1:]))*1e-6
    result['driverStamps']=len({s['driver_ms'] for s in samples if s['driver_ms']})
    for key in values:
        data=[float(s[key]) for s in samples if s[key]!='']
        if data:result[key]={'count':len(data),'min':min(data),'median':statistics.median(data),'max':max(data)}
    return result
