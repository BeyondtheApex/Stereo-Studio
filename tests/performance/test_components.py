"""Control the single experimental variable and retain the original measurements."""
from copy import deepcopy
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/"tools/performance"))
import trends
import build_sdk
from performance import players as p
from bench import check_gpu_interval


class TimingIntervals(unittest.TestCase):
    def test_wrap_and_retired_slot(self):
        sample=dict(gpu_ms=".25",gpu_timestamp_bits=32,gpu_period_ns=1,
                    gpu_start_ticks=(1<<32)-100000,gpu_end_ticks=150000,
                    frame_start_ns=10000000000,retire_ns=10000500000)
        check_gpu_interval(0,sample)
        check_gpu_interval(1,dict(sample,gpu_start_ticks=0,gpu_end_ticks=250000))
        for bad in [dict(gpu_ms="nan"),dict(gpu_ms=-1),dict(gpu_period_ns=0),dict(gpu_end_ticks=300000),
                    dict(gpu_ms=1000,gpu_start_ticks=0,gpu_end_ticks=1000000000)]:
            with self.subTest(bad=bad),self.assertRaises(ValueError):
                check_gpu_interval(0,dict(sample,**bad))

    def test_disjoint_stages(self):
        row=dict(gpu_ms=1,skin_ms=.1,shadow_ms=.1,surface_ms=.1,filter_ms=.1,
                 style_ms=.1,read_ms=.1,display_ms=0,user_compute_ms=.1,
                 exposure_gpu_ms=.1,frozen_copy_ms=.1,frozen_replay_ms=.1)
        check_gpu_interval(0,row)
        with self.assertRaisesRegex(ValueError,'partition'):
            check_gpu_interval(0,dict(row,frozen_replay_ms=0))


def fixture(root):
    app=root/"base"
    (app/"spv").mkdir(parents=True)
    (app/"studio.exe").write_bytes(b"fixed")
    (app/"spv"/"test.spv").write_bytes(b"shader")
    (app/"SDL3.dll").write_bytes(b"platform")
    versions=[]
    for i in range(2):
        build=root/str(i)
        dst=build/"lib"/"bin"/"test"/"release"
        dst.mkdir(parents=True)
        for name in p.PHYSX:
            (dst/name).write_bytes((name+str(i)).encode())
            if i==0:
                (app/name).write_bytes((dst/name).read_bytes())
        sha=p.loads.sha(dst/"PhysX_64.dll")
        stamp=f"{i+1:040x} {sha}\n" if i==0 else build_sdk.record(f"{i+1:040x}",build_sdk.modules(dst))
        (build/"parity.txt").write_text(stamp,encoding="ascii")
        versions.append(build)
    source=root/"demo.ir.json"
    source.write_text("{}",encoding="utf8")
    plan=dict(inputs={source.name:p.loads.sha(source)},cases={"demo":{"path":source.name}})
    return app/"studio.exe",plan,versions


class ComponentTests(unittest.TestCase):
    def test_templates_and_modules_are_measured_together(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,builds=fixture(folder)
            root=app.parent/"spv"
            old=root/"test.spv"
            key=p.loads.sha(old)
            module=root/".studio"/"renderer"/(key+".spv")
            module.parent.mkdir(parents=True)
            old.rename(module)
            record=root/"templates.json"
            record.write_text(json.dumps(dict(entries=dict(test=dict(module=key)))),encoding="utf8")
            out=folder/"stage"
            bins,sdk=p.stage(out,app,None,folder,plan,builds)
            self.assertIn("spv/templates.json",bins["A"])
            self.assertIn("spv/.studio/renderer/"+key+".spv",bins["A"])
            p.check_staged(out,bins,sdk,plan)
            (out/"bin/spv/templates.json").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError,"Runtime data"):
                p.check_staged(out,bins,sdk,plan)
            module.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError,"Damaged deployed shader"):
                p.player(app)

    def test_stage_and_repeat_controls(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,builds=fixture(folder)
            out=folder/"stage"
            bins,sdk=p.stage(out,app,None,folder,plan,builds)
            data=dict(players=bins,caseSources={"demo":plan["inputs"]["demo.ir.json"]},physx=sdk)
            for tag in "ACBBCA":
                exe,_,_=p.activate(out,data,"demo",tag,plan)
                self.assertEqual(p.player(exe),bins[tag])
                self.assertEqual(p.executable(bins[tag]),p.loads.sha(app))
            p.check_staged(out,bins,sdk,plan)
            (out/"players"/"C"/"PhysXCommon_64.dll").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError,"PhysX library"):
                p.check_staged(out,bins,sdk,plan)

    def test_adapter_only_keeps_each_sdk_file_and_the_executable_fixed(self):
        with TemporaryDirectory() as td:
            root=Path(td)
            app,plan,builds=fixture(root)
            pair=[build/"lib/bin/test/release" for build in builds]
            for i,source in enumerate(pair):
                for module in p.PHYSX:
                    (source/module).write_bytes((app.parent/module).read_bytes())
                (source/p.PROVIDER).write_bytes(f"provider{i}".encode())
                modules={k:p.loads.sha(source/k) for k in (*p.PHYSX,p.PROVIDER)}
                (source/"provider.json").write_text(json.dumps(dict(revision="a"*40, modules=modules)))
            (app.parent/p.PROVIDER).write_bytes((pair[0]/p.PROVIDER).read_bytes())
            with self.assertRaises(ValueError):
                p.stage(root/"api",app,None,root,plan,provider_transition=pair)
            out=root/"stage"
            bins,sdk=p.stage(out,app,None,root,plan,adapter_builds=pair)
            self.assertEqual(p.varied(sdk),(p.PROVIDER,))
            self.assertEqual(p.kind(sdk),"adapter")
            self.assertEqual(set(p.components(bins["A"],sdk)),{p.PROVIDER})
            p.check_staged(out,bins,sdk,plan)
            for tag in "ACB":
                p.activate(out,dict(players=bins,physx=sdk,caseSources={"demo":plan["inputs"]["demo.ir.json"]}),
                           "demo",tag,plan)
                self.assertEqual(p.player(out/"bin/studio.exe"),bins[tag])
            data=dict(players=bins,physx=sdk,deployment="installed",args=dict(reverse=True))
            p.installed(out,data,prepare=True)
            p.installed(out,data)
            for name in bins["C"]:
                changed={**bins["C"],name:"1"*64}
                with self.subTest(file=name),self.assertRaises(ValueError):
                    p.check_components(dict(bins,C=changed),sdk)
            for key,value in (("revision","1"*40),("dll","1"*64),("adapter",sdk["A"]["adapter"])):
                changed={**sdk["C"],key:value}
                with self.subTest(key=key),self.assertRaises(ValueError):
                    p.check_components(bins,dict(sdk,C=changed))
            with self.assertRaises(ValueError):
                p.check_components(dict(bins,C=bins["A"]),dict(sdk,C=sdk["A"]))
            (out/"bin"/p.PHYSX[-1]).write_bytes(b"edited")
            with self.assertRaises(ValueError):
                p.check_staged(out,bins,sdk,plan)

    def test_dll_change_requires_an_independent_control_and_pin(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,builds=fixture(folder)
            out=folder/"stage"
            bins,sdk=p.stage(out,app,None,folder,plan,builds)
            with self.assertRaisesRegex(ValueError,"DLL"):
                p.check_components(bins,None)
            for key in ("studio.exe","spv/test.spv","SDL3.dll"):
                trial=deepcopy(bins)
                trial["C"][key]=trends.signature(key+"changed")
                with self.subTest(key=key),self.assertRaisesRegex(ValueError,"SDK comparison"):
                    p.check_components(trial,sdk)
            for field,value in (("revision","unknown"),("dll","a"*64),("revision",sdk["A"]["revision"])):
                pin=deepcopy(sdk)
                pin["C"][field]=value
                with self.subTest(field=field),self.assertRaises(ValueError):
                    p.check_components(bins,pin)
            (builds[1]/"parity.txt").write_text("2"*40+" "+"7"*64,encoding="ascii")
            with self.assertRaisesRegex(ValueError,"obsolete"):
                p.sdk_identity(builds[1])
            (app.parent/"PhysXCommon_64.dll").write_bytes(b"wrong baseline")
            with self.assertRaisesRegex(ValueError,"Baseline"):
                p.stage(folder/"retry",app,None,folder,plan,builds)

    def test_release_pin_rejects_each_stale_or_missing_module(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,(old,new)=fixture(folder)
            with self.assertRaisesRegex(ValueError,"obsolete"):
                build_sdk.verify_release(old)
            with self.assertRaisesRegex(ValueError,"PhysX-Vulkan"):
                build_sdk.verify_release(new, "3"*40)
            self.assertFalse(build_sdk.needs_clean_build(folder/"empty"))
            self.assertTrue(build_sdk.needs_clean_build(old))
            self.assertFalse(build_sdk.needs_clean_build(new))
            dst,_,hashes=build_sdk.verify_release(new, f"{2:040x}")
            self.assertEqual(hashes,{name:p.loads.sha(dst/name) for name in p.PHYSX})
            for name in p.PHYSX:
                path=dst/name
                data=path.read_bytes()
                path.write_bytes((app.parent/name).read_bytes())
                self.assertTrue(build_sdk.needs_clean_build(new))
                with self.subTest(name=name),self.assertRaisesRegex(ValueError,"obsolete"):
                    p.stage(folder/"trial",app,None,folder,plan,[old,new])
                path.unlink()
                self.assertTrue(build_sdk.needs_clean_build(new))
                with self.subTest(name=name),self.assertRaises(ValueError):
                    build_sdk.verify_release(new)
                path.write_bytes(data)
            self.assertFalse(build_sdk.needs_clean_build(new))
            stamp=new/"parity.txt"
            lines=stamp.read_text(encoding="ascii").splitlines()
            for bad in (lines[:-1],lines+[lines[-1]],lines[:1]+lines[2:]+lines[1:2]):
                stamp.write_text("\n".join(bad)+"\n",encoding="ascii")
                with self.assertRaisesRegex(ValueError,"obsolete"):
                    build_sdk.verify_release(new)
            self.assertFalse((folder/"trial").exists())

    def test_fixed_installs_are_checked_and_swapped_without_replacing_files(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,builds=fixture(folder)
            alt=app.with_name("other.exe")
            alt.write_bytes(b"candidate")
            for swap in (False,True):
                for component in (False,True):
                    with self.subTest(swap=swap,sdk=component):
                        out=folder/f"{swap}-{component}"
                        bins,sdk=p.stage(out,app,None if component else alt,folder,plan,builds if component else None)
                        data=dict(players=bins,caseSources={"demo":plan["inputs"]["demo.ir.json"]},
                                  physx=sdk,deployment="installed",args={"reverse":swap})
                        p.installed(out,data,prepare=True)
                        def stamps():
                            return {f:(f.stat().st_ino,f.stat().st_mtime_ns) for f in (out/"bin").rglob("*") if f.is_file()}
                        before=stamps()
                        for tag in "ACBBCA":
                            exe,_,_=p.activate(out,data,"demo",tag,plan)
                            self.assertEqual(exe.parent.name,str(int((tag=="C")!=swap)))
                            self.assertEqual(p.player(exe),p.expected_files(data,tag))
                        self.assertEqual(stamps(),before)
                        p.installed(out,data)
                        (p.launch_path(out,data,"C").parent/"PhysXCommon_64.dll").write_bytes(b"old")
                        with self.assertRaisesRegex(ValueError,"installed package"):
                            p.installed(out,data)
                        with self.assertRaisesRegex(ValueError,"Changed player"):
                            p.activate(out,data,"demo","C",plan)

    def test_swap_after_prime_and_wrong_stereo_proof(self):
        with TemporaryDirectory() as tmp:
            folder=Path(tmp)
            app,plan,builds=fixture(folder)
            other=app.with_name("test.exe")
            other.write_bytes(b"test")
            bins,sdk=p.stage(folder/"stage",app,other,folder,plan)
            self.assertIsNone(sdk)
            p.check_staged(folder/"stage",bins,None,plan)
            (folder/"stage"/"bin"/"SDL3.dll").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError,"Runtime data"):
                p.check_staged(folder/"stage",bins,None,plan)
            report=folder/"verified.json"
            import json
            report.write_text(json.dumps(dict(exclude_from_trends=True,workload=p.loads.identity(plan),
                                              players={})),encoding="utf8")
            with self.assertRaisesRegex(ValueError,"Wrong programs"):
                p.check_stereo(report,bins,None,["demo"],plan)


if __name__=="__main__":
    unittest.main()
