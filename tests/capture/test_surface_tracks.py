"""Controls for the optional atlas correspondence pass."""
from types import SimpleNamespace
import unittest
import numpy as np
import surface_tracks as m
from skin_reel import sample,witness,check_regions


class SurfaceMatches(unittest.TestCase):
    def test_protected_hand_must_be_present_and_unmodified(self):
        totals=dict(leftHandRms=.01,leftHandChanged=172,rightHandRms=0.,rightHandChanged=0)
        check_regions(totals,["leftHand"],["rightHand"])
        with self.assertRaisesRegex(ValueError,"unexpected material change"):
            check_regions(totals,[],["leftHand"])
        with self.assertRaisesRegex(ValueError,"no confirmed material change"):
            check_regions(totals,["rightHand"],[])
        totals["rightHandRms"]=None
        with self.assertRaisesRegex(ValueError,"missing control pixels"):
            check_regions(totals,["leftHand"],["rightHand"])

    def test_peak_retains_sparse_source_ids_and_both_eyes(self):
        shots=[dict(frame=10,timeSeconds=1.0),dict(frame=20,timeSeconds=1.25)]
        row=dict(frame=20,kind="right",deltaPeak=.05,pairs=84,
                 peakFromX=1,peakFromY=2,peakToX=3,peakToY=4)
        peak=witness([row],shots)
        self.assertEqual(peak["start"],dict(frame=10,seconds=1.,eye="right",x=1,y=2))
        self.assertEqual(peak["end"],dict(frame=20,seconds=1.25,eye="right",x=3,y=4))
        row["kind"]="stereo"
        peak=witness([row],shots)
        self.assertEqual(peak["start"],dict(frame=20,seconds=1.25,eye="left",x=1,y=2))
        self.assertEqual(peak["end"]["eye"],"right")
        row.update(kind="left",frame=10)
        with self.assertRaisesRegex(ValueError,"no preceding capture"):
            witness([row],shots)

    def test_repeated_charts_reject_different_finger_hand_and_ties(self):
        uv=np.array([[.2,.32],[.2,.32],[.2,.32],[.2,.32]])
        a=m.Chart(np.array([0,0,1,1]),uv,np.zeros(4),np.zeros(4),np.zeros((4,2)),
                  np.array([[0.,0.,0.],[.02,0.,0.],[.02,0.,0.],[.04,0.,0.]]))
        order=[2,0,3,1]
        b=m.Chart(a.key[order],a.uv.copy(),a.control.copy(),a.material.copy(),a.pixel.copy(),
                  a.world[order]+np.array([.0001,0.,0.]))
        i,j=m.nail_pairs(a,b,.001)
        np.testing.assert_array_equal(i,[0,1,2,3])
        np.testing.assert_array_equal(j,[1,3,0,2])
        b.world[1]=b.world[3]
        i,j=m.nail_pairs(a,b,.001)
        np.testing.assert_array_equal(i,[2,3])
        b.uv[:]=.7
        self.assertEqual(len(m.nail_pairs(a,b,.012)[0]),0)

    def test_bad_constant_chart_cannot_materialize_quadratic_pairs(self):
        n=1050
        a=m.Chart(np.ones(n),np.ones((n,2)),np.zeros(n),np.zeros(n),np.zeros((n,2)),np.zeros((n,3)))
        with self.assertRaisesRegex(ValueError,"budget"):
            m.nail_pairs(a,a,.001)

    def test_change_outside_mask_and_wrong_depth(self):
        size=(16,16)
        z=np.ones(size,dtype=np.float32)
        def part(value):
            return SimpleNamespace(channels={key:SimpleNamespace(pixels=data)
                for key,data in dict(R=value,G=value,B=value,Z=z.copy()).items()})
        initial=np.full(size,.3,dtype=np.float16)
        weight=np.zeros_like(initial)
        weight[2:-2,2:-2]=1.
        target=initial+.01*weight
        a,b,mask=part(initial),part(target),part(weight)
        good=sample(a,b,mask)
        self.assertEqual(good["outsideBeyondOneUlp"],0)
        self.assertGreater(good["deltaRms"],.009)
        mask.channels["G"].pixels=np.zeros_like(initial)
        tagged=sample(a,b,mask,True)
        self.assertEqual(tagged["leftHandSamples"],0)
        self.assertEqual(tagged["rightHandChanged"],144)
        self.assertEqual(tagged["nailChanged"],144)
        mask.channels["G"].pixels[0,0]=1
        with self.assertRaisesRegex(ValueError,"coverage"):
            sample(a,b,mask,True)
        target[0,0]=.75
        self.assertEqual(sample(a,b,mask)["outsideBeyondOneUlp"],1)
        mask.channels["Z"].pixels[0,0]=.99
        with self.assertRaisesRegex(ValueError,"depth mismatch"):
            sample(a,b,mask)

    def test_geometry_confirmation_and_failed_projection(self):
        h,w=100,80
        z=np.ones((h,w),dtype=np.float32)
        camera=np.eye(4)
        camera[2]=[0,0,10/9.9,-1/9.9]
        camera[3]=[0,0,1,0]
        view={f"left_vp_{i}{j}":camera[i,j] for i in range(4) for j in range(4)}
        view.update(near_m=.1,far_m=10.)
        x,y=np.arange(60),np.arange(60)
        p=m.positions(view,"left",x,y,z)
        np.testing.assert_allclose(p[:,0],(x+.5)*2/w-1)
        np.testing.assert_allclose(p[:,2],1.)
        wrong=p.copy()
        wrong[:5,0]+=.011
        wrong[5,0]+=.027
        wrong[6,0]+=.0001
        uv=np.stack([x,y],axis=1)
        a=m.pack(uv,x,y,uv,p)
        b=m.pack(uv,x,y,uv,wrong)
        self.assertEqual(m.pair(a,b,world_limit=.001)["unconfirmed"],6)
        self.assertEqual(m.pair(a,b,world_limit=.024)["unconfirmed"],1)
        with self.assertRaisesRegex(ValueError,"missing geometry"):
            m.pair(a,m.pack(uv,x,y,uv),world_limit=.001)

    def test_half_tile_decode(self):
        y,x=np.mgrid[:16,:16]
        uv=np.stack([x+2031.26,y+2029.73],axis=-1).astype(np.float32)
        tile=np.floor(uv/64.)
        z=np.ones(x.shape,dtype=np.float32)
        data=dict(Z=z,R=(1.+tile[:,:,0]+32*tile[:,:,1])/16.,G=uv[:,:,0]/64%1,B=uv[:,:,1]/64%1)
        channels={k:SimpleNamespace(pixels=a if k=="Z" else a.astype(np.float16)) for k,a in data.items()}
        chart=m.decode(channels,z,z,x,y)
        self.assertEqual(len(chart.key),196)
        a,b=chart.pixel.T
        self.assertLess(np.abs(chart.uv-uv[b,a]).max(),.032)
        with self.assertRaisesRegex(ValueError,"changed Z"):
            m.decode(channels,z,z+.001,x,y)
        channels["R"].pixels[:]=100.      # Deliberately clipped legacy probe.
        with self.assertRaisesRegex(ValueError,"saturated"):
            m.decode(channels,z,z,x,y)

    def test_unique_bins_and_pixel_motion(self):
        signal=np.arange(100,dtype=np.float32)
        uv=np.stack([signal+.03,signal+.09],axis=-1)
        pixel=np.stack([signal,signal*0.],axis=-1).astype(int)
        a=m.pack(uv,signal,signal,pixel)
        b=m.pack(uv+.03,signal,signal+.25,pixel+4)
        result=m.pair(a,b)
        self.assertEqual(result["pairs"],100)
        self.assertEqual(result["peakToX"]-result["peakFromX"],4)
        self.assertAlmostEqual(result["skinRms"],.25)
        self.assertAlmostEqual(result["clearRms"],0.)
        self.assertEqual(m.pair(a,b,.01)["pairs"],0)
        uv[:4]=uv[5]
        c=m.pack(uv,signal,signal,pixel)
        self.assertEqual(m.pair(c,b)["pairs"],95)


if __name__=="__main__":
    unittest.main()
