"""Negative controls for source drift, layer coverage and actual queue ownership."""
import json
import os
from pathlib import Path
import tempfile
import unittest

import submission_audit as audit
import submission_sites as sites
from tools import api_dump


class SynchronizationTests(unittest.TestCase):
    def test_clocked_pool_ownership(self):
        from renderer import session_api
        markers = ("display=90 fixed=15 echo=90 overlay=90 event=3 exact=1 progressive=3 "
                   "duplicates=1 occupied=1 deferred=3 cancel=1 expired=6 reorder=1 reset=1\n"
                   "stage=1 rollback=8 cancelled=1 old_reader=1 stale_after_swap=2\n"
                   "pins=3 busy=1 resume=1 replacement=1\n"
                   "grow=3 shrink=3 rejected=1 cancelled=1 blocked_reuse=0 read_after_retire=2")
        names = []
        for kind in ("Instance", "Device", "Semaphore", "Fence", "Buffer", "Image", "ImageView",
                     "DescriptorSetLayout", "DescriptorPool", "PipelineLayout", "ShaderModule"):
            names.extend(["Create"+kind, "Destroy"+kind])
        names.extend(["AllocateMemory", "FreeMemory", "CreateGraphicsPipelines", "DestroyPipeline"])
        names.extend(["CreateCommandPool"]*135 + ["AllocateCommandBuffers"]*134)
        names.extend(["BeginCommandBuffer", "CmdPipelineBarrier2", "CmdPipelineBarrier2",
                      "EndCommandBuffer", "ResetCommandPool", "QueueSubmit2"]*397)
        names.extend(["DestroyCommandPool"]*135 + ["QueueWaitIdle", "DeviceWaitIdle"])
        def parse(events, log=markers):
            lines = (s for event in events for s in
                     ("Thread 0, Time 42 us", f"vk{event}() returns VkResult VK_SUCCESS (0):"))
            return session_api.audit(lines, log)
        self.assertEqual(parse(names)["vkQueueSubmit2"], 397)
        for lost in ("DestroyCommandPool", "QueueSubmit2", "ResetCommandPool", "DestroyImage", "FreeMemory"):
            trial = names.copy()
            trial.remove(lost)
            self.assertRaises(ValueError, parse, trial)
        self.assertRaises(ValueError, parse, ["QueueWaitIdle", *names[:-2], "DeviceWaitIdle"])
        self.assertRaises(ValueError, parse, names, markers.replace("read_after_retire=2", "read_after_retire=1"))
        self.assertRaises(ValueError, parse,
                          ["CreateCommandPool", "AllocateCommandBuffers", "DestroyCommandPool", *names])

    def test_isolated_layer_and_replay(self):
        with tempfile.TemporaryDirectory() as td:
            root=Path(td)
            lib=root/"test.dll"
            lib.write_bytes(b"fixture")
            (root/api_dump.MANIFEST).write_text(json.dumps({"layer":{
                "name":"VK_LAYER_LUNARG_api_dump","library_path":lib.name,"api_version":"1.4.370"}}))
            env={"STUDIO_API_DUMP_DIR":str(root),"VK_LAYER_PATH":"validation",
                 "VK_ADD_LAYER_PATH":"retained"}
            self.assertEqual(audit.trace_tool(root),[])
            for mode in audit.MODES:
                trace=root/mode
                trace.mkdir()
                child=audit.compact_environment(trace,env)
                self.assertEqual(child["VK_LAYER_PATH"],str(root.resolve())+os.pathsep+"validation")
                self.assertEqual(child["VK_ADD_LAYER_PATH"],"retained")
                self.assertEqual(env["VK_LAYER_PATH"],"validation")
            self.assertEqual(len(audit.trace_tool(root)),len(audit.MODES))
            lib.write_bytes(b"different")
            audit.compact_environment(root/audit.MODES[0],env)
            with self.assertRaisesRegex(AssertionError,"Different"):
                audit.trace_tool(root)
            (root/audit.MODES[0]/"layer.json").unlink()
            with self.assertRaisesRegex(AssertionError,"Incomplete"):
                audit.trace_tool(root)
            with self.assertRaises(FileNotFoundError):
                api_dump.configure(root,{"STUDIO_API_DUMP_DIR":str(root/"missing")})

    def test_drift_without_line_number_churn(self):
        code='''// vkQueueSubmit(...)
        const char* log="vkQueueSubmit";
        /* submit()
           wait() */
        #if OLD
        PFN_vkQueueSubmit2 fn;
        #endif
        vkQueueSubmit(queue,1,&info,fence);
        queue.wait(point);
        '''
        names={"vkQueueSubmit2","vkQueueSubmit","vkDeviceWaitIdle"}
        def scan(source):
            return list(sites.locate(source,names,"src"))
        control=scan(code)
        self.assertEqual(control,[(6,"PFN_vkQueueSubmit2"),(8,"vkQueueSubmit"),(9,"wait")])
        expected=sites.reviewed("| `src/app.cpp` | `PFN_vkQueueSubmit2 vkQueueSubmit wait` | reviewed |")
        sites.verify({"src/app.cpp":scan("\n"+code)},expected)
        for broken in (code+"vkDeviceWaitIdle(device);",code.replace("queue.wait","release"),
                       "vkQueueSubmit();"+code,code+"query|=VK_QUERY_RESULT_WAIT_BIT;"):
            with self.assertRaises(ValueError):
                sites.verify({"src/app.cpp":scan(broken)},expected)
        with self.assertRaises(ValueError):
            sites.verify({"src/app.cpp":control,"src/untracked.cpp":scan(code)},expected)

    def test_only_confirmed_multiview_padding_can_be_unavailable(self):
        pad="gpu_tick_padding point=8 sites=4 stride=2 holes=3\n"
        ticks="gpu_ticks point=8 first=10 last=11\n"
        self.assertEqual(audit.padded_reads(pad+ticks),1)
        self.assertEqual(audit.padded_reads(ticks),0)
        for log in (pad,pad+pad+ticks,pad+ticks+pad+ticks,pad+ticks.replace("8","7"),
                    pad.replace("stride=2","stride=1")+ticks,pad.replace("holes=3","holes=5")+ticks):
            with self.assertRaises(AssertionError):
                audit.padded_reads(log)
        def sample(tid=4,result="VK_NOT_READY"):
            return ["Thread 4, Frame 0, Time 0 us:","vkCreateInstance() returns VkResult VK_SUCCESS (0):",
                    f"Thread {tid}, Frame 0, Time 1 us:",f"vkGetQueryPoolResults() returns VkResult {result} (1):",
                    "Thread 4, Frame 0, Time 2 us:","vkDestroyInstance() returns void:"]
        totals,_,_=audit.read_layer(sample(),1)
        self.assertEqual(totals["vkGetQueryPoolResults"],1)
        for lines,n in ((sample(),0),(sample(),2),(sample(5),1),(sample(result="VK_ERROR_DEVICE_LOST"),1),
                        (sample(result="VK_SUCCESS"),1)):
            with self.assertRaises(AssertionError):
                audit.read_layer(lines,n)

    def test_independent_layer_result_and_lifetime(self):
        calls=["vkCreateInstance","vkCreateFence","vkQueueSubmit","vkWaitForFences",
               "vkDestroyFence","vkDestroyInstance"]
        def layer(names):
            return [line for t,name in enumerate(names) for line in
                    (f"Thread 4, Frame 0, Time {t} us:",f"{name}() returns VkResult VK_SUCCESS (0):")]
        totals,threads,main=audit.read_layer(layer(calls))
        self.assertEqual(main,4)
        self.assertEqual(audit.submit_count(threads[main]),1)
        self.assertEqual(totals["vkWaitForFences"],1)
        for broken in (layer(calls[:-1]),layer(calls[:4]+calls[5:]),layer(calls)[:-1],layer(calls)[1:]):
            with self.assertRaises((ValueError,AssertionError)):
                audit.read_layer(broken)
        failed=layer(calls)
        failed[5]=failed[5].replace("VK_SUCCESS","VK_ERROR_DEVICE_LOST")
        with self.assertRaises(AssertionError):
            audit.read_layer(failed)

    def test_wsi_batches_have_real_waits(self):
        receipt="gpu_wsi_retire count=17 reset=0 result=0"
        def driver(site):
            lock=2 if site=="vkQueuePresentKHR" else 0
            return f"gpu_driver queue=0 site={site} begin_ns=1 locked_ns={lock} end_ns=3 has_result=1 result=0"
        submit="gpu_submit queue=0 source=render waits=1 signals=2 result=0 return_ns=8"
        log="\n".join(["gpu_wsi extension=VK_KHR_swapchain_maintenance1 present_fences=1",
                        *([driver("vkAcquireNextImageKHR"),submit,driver("vkQueuePresentKHR")]*17),
                        driver("vkWaitForFences"),receipt,"gpu_global begin_ns=9"])
        self.assertEqual(audit.inspect_window(log)["retired"],17)
        for bad in (log.replace(receipt,""),log.replace("count=17","count=18"),
                    log.replace("count=17","count=16"),log.replace(driver("vkWaitForFences"),""),
                    log.replace(receipt,receipt+"\n"+receipt),log.replace("begin_ns=9","begin_ns=2"),
                    log.replace("present_fences=1","present_fences=0"),
                    log.replace(driver("vkWaitForFences")+"\n"+receipt,
                                receipt+"\n"+driver("vkWaitForFences")),
                    log.replace(receipt+"\ngpu_global begin_ns=9","gpu_global begin_ns=9\n"+receipt),
                    log.replace(receipt,receipt.replace("result=0","result=2"))):
            with self.assertRaises(AssertionError):
                audit.inspect_window(bad)

    def test_owner_not_inferred_from_query_count(self):
        def submit(n,start,locked,end):
            return dict(owner="sim",call=n,begin_ns=start,locked_ns=locked,end_ns=end)
        cold,one,two=submit(1,1,2,3),submit(2,5,6,9),submit(3,7,10,14)
        events=audit.host_intervals([cold,two,one])
        step=dict(tick=1,start_ns=4,return_ns=15,submits=2,queue_lock_ns=4,queue_submit_ns=7)
        self.assertEqual(audit.check_writer(events,[step]),1)
        for key in ("submits","queue_lock_ns","queue_submit_ns","return_ns"):
            with self.subTest(field=key),self.assertRaises(AssertionError):
                audit.check_writer(events,[{**step,key:1}])
        for broken in ([cold,two],[cold,one,one],[cold,one,submit(3,6,8,14)]):
            with self.assertRaises(AssertionError):
                audit.host_intervals(broken)


if __name__=="__main__":
    unittest.main()
