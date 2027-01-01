"""Deterministic regression tests. Synthetic distributions never enter the real ledger."""
from contextlib import redirect_stdout
from copy import deepcopy
import io
import json
from pathlib import Path
import shutil
import sys
import unittest
from tempfile import TemporaryDirectory
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/performance"))
import trends as t


def repeat(value, n=4):
    return [value]*n


def dist(old, twin, new, key="frame_p95"):
    return t.aggregate(*[[{key: x} for x in xs] for xs in (old, twin, new)])[key]


def series(samples, key="frame_p95", same=None, controls=None):
    result = []
    for i, sample in enumerate(samples):
        old, twin = controls[i] if controls else (repeat(samples[0]), repeat(samples[0]))
        v = dist(old, twin, repeat(sample), key)
        result.append(dict(binary=same[i] if same else str(i), values={key:v}))
    return result


def batch(i, *, old=6, value=6, cpu=None):
    spec = dict(case="mixed", frames=721, quality=t.loads.spec()["settings"], cpu="test")
    def point(tag, index, cost):
        values = {}
        for k in set(t.COLUMNS).difference(t.HOST):
            x = 0 if k in ("miss", "upload", "readback") else old
            y = 0 if x == 0 else cost
            values[k] = dist(repeat(x), repeat(x), repeat(y), k)
        if cpu is not None:
            values["cpu"] = dist(repeat(3), repeat(3), repeat(3 if tag=="A" else cpu),"cpu")
        source = f"../engine-work/perf/test{i}/results.json"
        return dict(binary=t.signature(index), tag=tag, values=values, batch=f"test{i}",
                    rounds=4, frames=676, at=f"2026-12-20T00:0{i}:00+00:00", source=source,
                    hash=t.signature(source), proof=t.signature(["data",i]),
                    frozen="../engine-work/perf/input/workload.json")
    return {"mixed": (spec,point("A",0,old),point("C",i,value))}


def ledger():
    return dict(version=t.VERSION,profiles={})


class TrendTests(unittest.TestCase):
    def test_preview_keeps_the_ledger_out_of_pairwise_control(self):
        args=["trends.py","import","results.json","--frozen","frozen","--cpu","test",
              "--base","baseline","--candidate","new","--preview"]
        stream=io.StringIO()
        with patch.object(sys,"argv",args),patch.object(t,"read_batch",return_value=batch(1)), \
             patch.object(t.results_store,"read",side_effect=AssertionError), \
             patch.object(t.results_store,"write",side_effect=AssertionError),redirect_stdout(stream):
            t.main()
        report=json.loads(stream.getvalue())
        self.assertEqual(report["profiles"]["mixed"]["revision"],"new")
        self.assertEqual(report["failures"],[])

    def test_explicit_solver_transition(self):
        p=t.players
        def package(id_):
            files={k:id_*64 for k in (*p.PHYSX,p.PROVIDER)}
            files.update({"studio.exe":"4"*64, "SDL3.dll":"5"*64})
            return files, dict(revision=id_*40, dll=id_*64, provider=id_*64)
        base, prior=package("1")
        next_, current=package("2")
        bins=dict(A=base,B=base,C=next_)
        sdk=dict(A=prior,C=current)
        p.check_components(bins,sdk)
        self.assertEqual(set(p.components(next_,sdk)), {*p.PHYSX,p.PROVIDER})
        self.assertEqual(set(p.components(next_)), set(p.PHYSX))
        for key in ("SDL3.dll", "studio.exe", p.PROVIDER, "PhysX_64.dll"):
            with self.subTest(file=key),self.assertRaises(ValueError):
                p.check_components(dict(bins,C={**next_,key:"3"*64}),sdk)
        for missing in ("A","C","both"):
            partial=deepcopy(sdk)
            for label in (("A","C") if missing=="both" else (missing,)):
                del partial[label]["provider"]
            with self.subTest(missing=missing),self.assertRaises(ValueError):
                p.check_components(bins,partial)

    def test_provider_slot_installation(self):
        from test_components import fixture
        p=t.players
        with TemporaryDirectory() as directory:
            root=Path(directory)
            app,plan,builds=fixture(root)
            sources=[b/"lib/bin/test/release" for b in builds]
            for i,src in enumerate(sources):
                (src/p.PROVIDER).write_bytes(f"provider{i}".encode())
                modules={k:p.loads.sha(src/k) for k in (*p.PHYSX,p.PROVIDER)}
                (src/"provider.json").write_text(json.dumps(dict(revision=f"{i+1:040x}",modules=modules)))
            shutil.copy2(sources[0]/p.PROVIDER, app.parent)
            for reverse in (False,True):
                stage=root/f"stage-{reverse}"
                bins,sdk=p.stage(stage,app,None,root,plan,provider_transition=sources)
                spec=dict(players=bins,physx=sdk,deployment="installed",args=dict(reverse=reverse))
                p.installed(stage,spec,prepare=True)
                self.assertEqual(p.launch_path(stage,spec,"A"),p.launch_path(stage,spec,"B"))
                for tag in ("A","C"):
                    adapter=p.launch_path(stage,spec,tag).parent/p.PROVIDER
                    self.assertEqual(p.loads.sha(adapter),sdk[tag]["provider"])
                    content=adapter.read_bytes()
                    adapter.unlink()
                    with self.subTest(reverse=reverse,tag=tag),self.assertRaises(ValueError):
                        p.installed(stage,spec)
                    adapter.write_bytes(content)
                p.installed(stage,spec)
            (sources[1]/p.PROVIDER).write_bytes(b"wrong adapter")
            with self.assertRaises(ValueError):
                p.stage(root/"invalid",app,None,root,plan,provider_transition=sources)

    def test_adapter_only_is_not_a_solver_or_sdk_change(self):
        control=batch(1)
        spec,first,last=control["mixed"]
        spec.update(component="adapter",player="f"*64,fixedSdk=dict(revision="d"*40,dll="e"*64))
        for index,point in enumerate((first,last)):
            point["stereo"]=dict(source="../engine-work/perf/proof/verified.json",hash="b"*64)
            point["component"]=dict(**spec["fixedSdk"],adapter=str(index+1)*64)
            t.validate_point(point,spec)
            for kind in ("solver","physx"):
                with self.subTest(kind=kind),self.assertRaises(ValueError):
                    t.validate_point(point,dict(spec,component=kind))
        with self.assertRaises(ValueError):
            t.insert(ledger(),control,"before","after")
        profile=t.insert(ledger(),control,"before","after","adapter-test")["profiles"]["adapter-test/mixed"]
        self.assertEqual(profile["spec"]["component"],"adapter")
        for field in ("revision","dll"):
            changed=deepcopy(last)
            changed["component"][field]="3"*len(changed["component"][field])
            with self.subTest(field=field),self.assertRaises(ValueError):
                t.validate_point(changed,spec)

    def test_solver_transition_has_its_own_cohort(self):
        control=batch(1)
        spec,first,last=control["mixed"]
        spec.update(component="solver",player="f"*64)
        for index,point in enumerate((first,last)):
            point["stereo"]=dict(source="../engine-work/perf/proof/verified.json",hash="b"*64)
            point["component"]=dict(revision=str(index+1)*40,dll=str(index+2)*64,provider=str(index+3)*64)
            t.validate_point(point,spec)
        with self.assertRaises(ValueError):
            t.insert(ledger(),control,"before","after")
        profile=t.insert(ledger(),control,"before","after","solver-test")["profiles"]["solver-test/mixed"]
        self.assertEqual(profile["spec"]["component"],"solver")
        with self.assertRaises(ValueError):
            t.validate_point(last,dict(spec,component="physx"))
        del last["component"]["provider"]
        with self.assertRaises(ValueError):
            t.validate_point(last,spec)
        t.validate_point(last,dict(spec,component="physx"))

    def test_local_performance_ledger(self):
        with TemporaryDirectory() as folder, redirect_stdout(io.StringIO()):
            path = Path(folder) / "perf" / "results.json"
            self.assertEqual(t.results_store.read(path), {})
            t.publish(batch(1), "base", "candidate", ledger=path)
            saved = t.results_store.read(path)
            self.assertEqual(set(saved), {"performance", "updated"})
            self.assertEqual(saved["performance"]["profiles"]["mixed"]["points"][-1]["revision"], "candidate")
            self.assertEqual(list(path.parent.iterdir()), [path])

    def test_isolated_evidence_location(self):
        work = ROOT/"isolated-work"
        path = work/"perf"/"test"/"results.json"
        with patch.object(t, "WORK", work):
            ref = t.source_path(path)
            self.assertEqual(ref, "../engine-work/perf/test/results.json")
            self.assertEqual(t.evidence_file(ref), path.resolve())
            with self.assertRaises(ValueError):
                t.source_path(ROOT/"external"/"results.json")
            with self.assertRaises(ValueError):
                t.evidence_file("../engine-work/../external/results.json")

    def test_small_changes_accumulate(self):
        points=series([6,6.06,6.12,6.18,6.24])
        c=t.changes(points,"frame_p95")
        self.assertEqual(c["flag"],"drift")
        self.assertAlmostEqual(c["slope"],.06)
        self.assertLess(c["step"],c["threshold"])
        self.assertGreater(c["delta"],c["threshold"])
        self.assertEqual(t.changes(points[:3],"frame_p95")["flag"],"stable")

    def test_retains_a_saving_after_the_short_window(self):
        samples=[10,7,7.01]+[7.01+.02*i for i in range(1,15)]
        points=series(samples)
        c=t.changes(points,"frame_p95")
        self.assertEqual(c["flag"],"drift")
        self.assertLess(c["delta"],0)
        self.assertLess(c["step"],c["threshold"])
        self.assertEqual(c["lostGain"]["basis"],7.01)
        self.assertAlmostEqual(c["lostGain"]["delta"],.28)
        self.assertEqual(c["lostGain"]["binaries"],["1","2"])
        # An isolated dip, a reused executable and a machine-wide shift
        # must not become false erosion of a genuine optimization.
        short=[10,7,7.01,7.12,7.21,7.32]
        for trial in (series([10,10,7,9.9,9.9,9.9]),
                      series(short,same=["a","b","b","c","d","e"]),
                      series([10,7,7.01,7.01,7,7.41]),
                      series(short,controls=[(repeat(10 if i==0 else v+3),repeat(10))
                                             for i,v in enumerate(short)])):
            self.assertNotIn("lostGain",t.changes(trial,"frame_p95"))
        self.assertIn("lostGain",t.changes(series(short),"frame_p95"))

    def test_only_distinct_executables_count(self):
        points=series([6,6.1,6.2,6.3],same=["base","b","b","b"])
        c=t.changes(points,"frame_p95")
        self.assertFalse(c["trend"])
        self.assertEqual(c["builds"],2)
        self.assertEqual(c["previous"],6)
        points=series([6,6.03,6.06,6.09,5.5],same=["base","b","c","d","b"])
        c=t.changes(points,"frame_p95")
        self.assertFalse(c["trend"])
        self.assertEqual(c["flag"],"improved")
        self.assertEqual(c["previous"],6.09)

    def test_noisy_baseline_is_not_a_permanent_blind_spot(self):
        controls=[(repeat(6), [6.01,6.01,6.02,8])]*5
        points=series([6,6.06,6.12,6.18,6.24],controls=controls)
        self.assertEqual(t.changes(points,"frame_p95")["flag"],"drift")
        self.assertEqual(points[-1]["values"]["frame_p95"]["noise"],2)
        one=series([6,6.5],controls=controls)
        self.assertEqual(t.changes(one,"frame_p95")["flag"],"review")

    def test_machine_slowdown_demands_review(self):
        rising=[6,6.1,6.2,6.3,6.4]
        controls=[(repeat(x),repeat(x)) for x in rising]
        points=series(rising,controls=controls)
        self.assertEqual(t.changes(points,"frame_p95")["flag"],"review")
        points=series([6,6.4])
        points[-1]["values"]["frame_p95"]=dist(repeat(6),repeat(6),[6,6,6,10])
        self.assertEqual(t.changes(points,"frame_p95")["flag"],"stable")

    def test_noise_and_direction_and_absolute_minimum(self):
        points=series([6,6.4])
        points[-1]["values"]["frame_p95"]=dist(repeat(6),repeat(6),[6.5,6.5,6,6])
        self.assertEqual(t.changes(points,"frame_p95")["flag"],"review")
        self.assertEqual(t.changes(series([0,.1],"upload"),"upload")["flag"],"stable")
        self.assertEqual(t.changes(series([0,1],"upload"),"upload")["flag"],"regression")

    def test_cpu_can_regress_with_unchanged_graphics(self):
        book=t.insert(ledger(),batch(1,cpu=3.3),"ref","one")
        c=book["profiles"]["mixed"]["change"]
        self.assertEqual(c["cpu"]["flag"],"regression")
        self.assertEqual(c["gpu"]["flag"],"stable")
        self.assertEqual(c["cache"]["flag"],"missing")
        with self.assertRaisesRegex(ValueError,"mixed/cpu"):
            t.inspect(book,True,quiet=True)
        out=io.StringIO()
        with redirect_stdout(out):
            self.assertEqual(t.inspect(book,as_json=True),["mixed/cpu"])
        self.assertEqual(json.loads(out.getvalue())["profiles"]["mixed"]["regression"],["cpu"])

    def test_parallel_cpu_time_does_not_consume_the_main_thread_budget(self):
        data=batch(1)
        for point in data["mixed"][1:]:
            for k in ("intervalCpu","frame_p99","frame_worst"):
                point["values"][k]=dist(repeat(9),repeat(9),repeat(9),k)
        book=t.insert(ledger(),data,"ref","one")
        out=io.StringIO()
        with redirect_stdout(out):
            self.assertFalse(t.inspect(book,True,reserve=30,as_json=True))
        result=json.loads(out.getvalue())["profiles"]["mixed"]
        self.assertTrue(result["tailShortfall"])
        self.assertNotIn("intervalCpu",result["headroomMs"])
        self.assertGreater(result["headroomMs"]["busy"],0)
        self.assertLess(result["headroomMs"]["frame_p99"],0)
        with self.assertRaisesRegex(ValueError,"headroom frame_p99"):
            t.inspect(book,True,reserve=30,tail=True,quiet=True)
        for k in ("intervalMain","gpu"):
            for point in data["mixed"][1:]:
                point["values"][k]=dist(repeat(9),repeat(9),repeat(9),k)
            book=t.insert(ledger(),data,"ref","one")
            with self.assertRaisesRegex(ValueError,"headroom "+k):
                t.inspect(book,True,reserve=30,quiet=True)

    def test_declared_budget_is_independent_of_delta(self):
        book=t.insert(ledger(),batch(1,old=8,value=8),"ref","one")
        self.assertFalse(t.inspect(book,True,quiet=True))
        with self.assertRaisesRegex(ValueError,"headroom"):
            t.inspect(book,True,reserve=30,quiet=True)
        high=t.insert(ledger(),batch(1,old=12,value=12),"ref","one")
        with self.assertRaisesRegex(ValueError,"frame budget"):
            t.inspect(high,True,quiet=True)

    def test_gate_catches_accumulation_without_step_spike(self):
        book=ledger()
        for i in range(1,5):
            t.insert(book,batch(i,value=6+i*.06),"ref","ver"+str(i))
        with self.assertRaisesRegex(ValueError,"mixed/frame_p95"):
            t.inspect(book,True,quiet=True)

    def test_refuse_rebase_changed_workload_and_duplicate(self):
        book=t.insert(ledger(),batch(1),"ref","one")
        with self.assertRaisesRegex(ValueError,"Duplicate"):
            t.insert(book,batch(1),"ref","one")
        bad=batch(2)
        bad["mixed"][0]["quality"]["rate"]=60
        with self.assertRaisesRegex(ValueError,"workload"):
            t.insert(book,bad,"ref","two")
        bad=batch(2)
        bad["mixed"][1]["binary"]=t.signature("substitute")
        with self.assertRaisesRegex(ValueError,"rebase"):
            t.insert(book,bad,"ref","two")
        replay=batch(2)
        replay["mixed"][2]["at"]="2026-11-19T00:00:00+00:00"
        with self.assertRaisesRegex(ValueError,"Out-of-order"):
            t.insert(book,replay,"ref","two")

    def test_new_host_counters_have_their_own_proof(self):
        book=t.insert(ledger(),batch(1),"ref","one")
        t.insert(book,batch(2,cpu=3),"ref","two")
        points=book["profiles"]["mixed"]["points"]
        self.assertNotIn("cpu",points[1]["values"])
        self.assertEqual(points[0]["values"]["cpu"]["origin"]["source"],points[-1]["source"])
        self.assertFalse(t.inspect(book,True,quiet=True))
        t.insert(book,batch(3),"ref","three")
        with self.assertRaisesRegex(ValueError,"missing cpu"):
            t.inspect(book,True,quiet=True)

    def test_tampered_ledger_and_invalid_distributions(self):
        book=t.insert(ledger(),batch(1),"ref","one")
        bad=deepcopy(book)
        bad["profiles"]["mixed"]["change"]["frame_p95"]["flag"]="improved"
        with self.assertRaisesRegex(ValueError,"verdict"):
            t.inspect(bad,quiet=True)
        for x in (float("nan"), -1, float("inf"), None, True):
            with self.assertRaises(ValueError):
                dist(repeat(1),repeat(1),repeat(x))
        with self.assertRaises(ValueError):
            dist(repeat(1),repeat(1),repeat(1,3))
        with self.assertRaises(ValueError):
            t.aggregate([{"cpu":1}]*4,[{"cpu":1}]*4,[{"gpu":1}]*4)
        with patch.object(t.loads,"sha",return_value=t.signature("changed")):
            with self.assertRaisesRegex(ValueError,"Changed"):
                t.inspect(book,evidence=True,quiet=True)

    def test_replay_checks_raw_against_the_record(self):
        raw=batch(1)
        book=t.insert(ledger(),raw,"ref","one")
        with patch.object(t.loads,"sha",return_value=raw["mixed"][2]["hash"]), \
             patch.object(t,"read_batch",return_value=raw):
            t.inspect(book,evidence=True,quiet=True)
            raw["mixed"][2]["proof"]=t.signature("changed file")
            with self.assertRaisesRegex(ValueError,"raw results"):
                t.inspect(book,evidence=True,quiet=True)

    def test_reject_foreign_scene_and_scheduling(self):
        # Reject settings drift before attempting to interpret a frame.
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            raw=folder/"results.json"
            spec={"settings":t.loads.spec()["settings"],"cases":{"rigid":{"path":"rigid.ir.json"}}}
            control={"studio.exe":t.signature("A"),"a.dll":t.signature("lib")}
            test=dict(control)
            test["studio.exe"]=t.signature("C")
            msg=dict(workload=t.loads.identity(spec),players=dict(A=control,B=control,C=test),
                     args={"cases":["rigid"]},rounds=4,settings=deepcopy(spec["settings"]),
                     sources={k:t.signature("ir") for k in "ABC"})
            def check(match):
                raw.write_text(json.dumps(msg),encoding="utf8")
                with patch.object(t.loads,"validate",return_value=spec):
                    with self.assertRaisesRegex(ValueError,match):
                        t.read_batch(raw,folder,"test")
            msg["exclude_from_trends"]=True
            check("Diagnostic")
            del msg["exclude_from_trends"]
            msg["capture_mode"]="host-diagnostic"
            check("Diagnostic")
            del msg["capture_mode"]
            msg["settings"]["size"]="1280x720"
            check("settings")
            msg["settings"]=spec["settings"]
            msg["sources"]["C"]=t.signature("other")
            check("scenes")
            msg["sources"]["C"]=msg["sources"]["A"]
            test["a.dll"]=t.signature("other")
            check("DLL")
            test["a.dll"]=control["a.dll"]
            msg["rounds"]=3
            check("rounds|runs")
            msg["rounds"]=4
            (folder/"rigid.ir.json").write_text("{}",encoding="utf8")
            check("Mismatched IR")
            (folder/"rigid.ir.json").write_text('{"world":{"physics":[]}}',encoding="utf8")
            msg["sources"]={k:t.loads.sha(folder/"rigid.ir.json") for k in "ABC"}
            spec["cases"]["rigid"].update(flags=[],frames=721)
            msg["workload"]=t.loads.identity(spec)
            msg["runs"]=[dict(case="rigid",version="A",rep=0,log="rigid-A-00",
                              source=msg["sources"]["A"],
                              command=[str(folder/"bin"/"studio.exe"),"--program",str(folder/"active.ir.json"),
                                       "--workers","2",str(folder/"rigid-A-00"/"frame.csv")])]
            check("scheduling")

    def test_cpu_interval_has_separate_scope(self):
        line=("host_interval first=45 frames=676 available=1 process_user_100ns=4056000 "
              "process_kernel_100ns=2704000 process_cycles=3380000000 main_user_100ns=1352000 "
              "main_kernel_100ns=676000 main_cycles=676000000 page_faults=259 "
              "initial_resident_bytes=1048576 final_resident_bytes=2097152 "
              "initial_private_bytes=1048576 final_private_bytes=4194304")
        row=t.interval(line,45,676)
        self.assertEqual(row.keys(),t.INTERVAL.keys())
        nested=line.replace("available=1","available=1 scope_version=2")
        scopes=set()
        self.assertEqual(t.interval(nested,45,676,scopes),row)
        self.assertEqual(scopes,{2})
        with self.assertRaisesRegex(ValueError,"Mixed host interval"):
            t.interval(line,45,676,scopes)
        for bad in (nested.replace("version=2","version=3"),
                    nested.replace("main_cycles=676","main_cycles=7676"),
                    nested.replace("main_user_100ns=1352000","main_user_100ns=4056001"),
                    nested.replace("main_kernel_100ns=676000","main_kernel_100ns=2704001"),
                    "host_interval first=45 frames=676 available=0 scope_version=2"):
            with self.subTest(bad=bad),self.assertRaises(ValueError):
                t.interval(bad,45,676,set())
        self.assertEqual(row["intervalCpu"],1)
        self.assertAlmostEqual(row["intervalMain"],.3)
        self.assertEqual(row["intervalCycles"],5)
        self.assertEqual(row["intervalMainCycles"],1)
        self.assertEqual(row["intervalResident"],2)
        self.assertEqual(row["intervalPrivate"],4)
        self.assertEqual(row["intervalFaults"],259)
        self.assertEqual(t.interval("",45,676),{})
        self.assertEqual(t.interval("host_interval first=45 frames=676 available=0",45,676),{})
        for bad in (line.replace("45","44"),line+" frames=676",line+"\n"+line,line.replace("259","nan")):
            with self.assertRaises(ValueError):
                t.interval(bad,45,676)
        raw={k:{i:dict(frame_p95=4) for i in range(4)} for k in "ABC"}
        raw["C"][0].update(row)
        with self.assertRaises(ValueError):
            t.compare_interval(raw)
        for values in raw["C"].values():
            values.update(row)
        duplicate=deepcopy(raw)
        unmatched=t.compare_interval(raw)
        self.assertEqual(unmatched["C"]["intervalCpu"]["value"],1)
        self.assertTrue(all(set(v)=={"frame_p95"} for v in raw["C"].values()))
        for tag in "AB":
            for values in duplicate[tag].values():
                values.update(row)
        self.assertEqual(t.compare_interval(duplicate),{})
        self.assertTrue(all("intervalCpu" in v for v in duplicate["C"].values()))

    def test_sampling_scope_cannot_rebase_or_mix(self):
        book=t.insert(ledger(),batch(1),"ref","one")
        new=batch(2)
        new["mixed"][0]["hostScopeVersion"]=2
        with self.assertRaisesRegex(ValueError,"CPU sampling scope"):
            t.insert(book,new,"ref","two")
        t.insert(book,new,"ref","two","nested")
        text=io.StringIO()
        with redirect_stdout(text):
            t.inspect(book,as_json=True)
        output=json.loads(text.getvalue())["profiles"]
        self.assertEqual(output["mixed"]["hostScopeVersion"],1)
        self.assertEqual(output["nested/mixed"]["hostScopeVersion"],2)
        book["profiles"]["mixed"]["spec"]["hostScopeVersion"]=3
        with self.assertRaisesRegex(ValueError,"sampling scope"):
            t.inspect(book,quiet=True)

    def test_separate_histories_never_replace_the_old_anchor(self):
        book=t.insert(ledger(),batch(1),"ref","one")
        prior=deepcopy(book["profiles"]["mixed"])
        new=batch(2,value=7)
        new["mixed"][1]["binary"]=t.signature("other-ref")
        t.insert(book,new,"instrumented-ref","two","steady")
        self.assertEqual(book["profiles"]["mixed"],prior)
        series=book["profiles"]["steady/mixed"]
        self.assertEqual(series["points"][0]["revision"],"instrumented-ref")
        self.assertEqual(series["points"][1]["alerts"]["frame_p95"],"regression")
        with self.assertRaisesRegex(ValueError,"steady/mixed/frame_p95"):
            t.inspect(book,True,quiet=True)
        with self.assertRaisesRegex(ValueError,"Invalid cohort"):
            t.insert(book,batch(3),"ref","three","../alt")

    def test_balanced_schedule(self):
        rows=list(t.schedule(["rigid","mixed"],4))
        self.assertEqual(len(rows),24)
        reverse=list(t.schedule(["rigid","mixed"],4,reverse=True))
        for i in range(0,len(rows),3):
            self.assertEqual(reverse[i:i+3],rows[i:i+3][::-1])
        for case in ("rigid","mixed"):
            orders=["".join(k for c,k,r in rows if r==i and c==case) for i in range(4)]
            self.assertEqual(sorted(orders),["ABC","BAC","CAB","CBA"])
        for count in (0,1,2,3,5):
            with self.assertRaises(ValueError):
                list(t.schedule(["rigid"],count))
        with self.assertRaises(ValueError):
            list(t.schedule(["mixed","mixed"],4))


if __name__ == "__main__":
    unittest.main()
