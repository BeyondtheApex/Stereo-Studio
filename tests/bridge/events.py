"""Use the same contract modules and GPU plan for simulation and external control."""
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

src = Path(__file__).resolve().parent
gpu = src.parent / "gpu/renderer"
root = src.parents[1]
node, exe, module, output = sys.argv[1:]
folder = Path(output).resolve()
folder.mkdir(parents=True, exist_ok=True)
os.environ["VK_ADD_LAYER_PATH"] = str(Path(os.environ["VULKAN_SDK"]) / "Bin")
for name in ["Produce", "Events", "EventWorld"]:
    program = (gpu if name == "Produce" else src) / (name + ".ts")
    args = ["--runtime", program] if name == "EventWorld" else ["--renderer", program, "--shaders", gpu / "shaders.json"]
    subprocess.run([node, root / "authoring/build.mjs", *args, "--out", folder / (name + ".ir.json")],
                   cwd=folder, check=True, timeout=70)
program = json.loads((folder / "Events.ir.json").read_text(encoding="utf8"))
program["pipelines"].reverse()
(folder / "reorder.json").write_text(json.dumps(program), encoding="utf8")
program["pipelines"][0]["event"] = "local.unknown"
(folder / "unknown.json").write_text(json.dumps(program), encoding="utf8")
subprocess.run([exe, folder, module], cwd=folder, check=True, timeout=60)

# Real independent process. Discovery and subscription use the same client
# and named transport as the interactive application.
sys.path.insert(0, str(root / 'tools'))
from control import Client

channel = "events_" + uuid.uuid4().hex
child = subprocess.Popen([exe, folder, module, channel], cwd=folder)
previous = None
try:
    for i in range(2):
        with Client(channel, timeout=10) as client:
            epoch, ports = client.ports()
            fire = ports['local.fire']
            assert fire['writable'] and fire['stride'] == 4
            if previous:
                assert client.receipt(epoch, previous)['result'] == 'stale'
            packet = client.send(epoch, fire, (41 + i).to_bytes(4, 'little'))
            assert packet['result'] == 'queued', packet
            previous = packet['receipt']['ticket']
            reply = client.receipt(epoch, previous)
            assert reply['result'] == 'applied' and reply['receipt']['tick'] > 0, reply
            client.write((json.dumps(dict(version=client.version, id=client.sequence, op='status'))+'\n').encode())
            assert client.read()['result'] == 'duplicate'
            assert client.request('subscribe', intervalMs=25)['result'] == 'applied'
            pulse = client.read()
            assert not pulse['id'] and pulse['status']['bus']['delivered'] == i + 1, pulse
            assert client.request("unsubscribe")["result"] == 'applied'
            assert client.request("port", port=fire["port"], epoch=epoch + 1)["result"] == 'stale'
            if not i:
                # One small write, more status replies than fit in the 16 KiB
                # pipe. The owner must continue stepping while the reader stalls.
                base = client.sequence
                batch = b"".join(client.message('status') for _ in range(64))
                assert len(batch) < 4096
                client.write(batch)
                packets = [client.read()]
                time.sleep(0.30)
                packets.extend(client.read() for _ in range(63))
                assert [p['id'] for p in packets] == list(range(base + 1, base + 65))
                assert all(p['result'] == 'snapshot' for p in packets)
                assert sum(len(json.dumps(p, separators=(',', ':'))) for p in packets) > 16384
                steps = [p['status']['sample']['tick'] for p in packets]
                assert all(t <= u for t, u in zip(steps, steps[1:]))
                assert max(u - t for t, u in zip(steps, steps[1:])) >= 6, steps
                assert all(abs(p['status']['sample']['simulationSeconds'] - t / 120) < 1e-8
                           for p, t in zip(packets, steps))
                print('ipc slow client', len(packets), 'replies, ticks', steps[0], steps[-1])
                stalled = reply['receipt']['tick']
            else:
                assert reply['receipt']['tick'] > stalled + 12
                time.sleep(0.06)
    assert child.wait(timeout=15) == 0
finally:
    if child.poll() is None:
        child.terminate()
        child.wait(timeout=10)
