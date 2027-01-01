"""Numerical controls for the stereo lens report. No player or assets required."""
import math
import unittest

import numpy as np

from focus_reel import mtf,projection,stereo_metrics


class LensReference(unittest.TestCase):
    def test_oblique_view_shift(self):
        s,c=math.sin(.6),math.cos(.6)
        a=np.array([[1,0,0,0],[0,3*c,3*s,0],[0,0,1,0],[0,-s,c,0]])
        a[1]+=.7*a[3]
        a*=4.3
        self.assertAlmostEqual(projection(a,300),450.)

    def test_frequency(self):
        # The normalized transfer of a circular pupil at half the cutoff.
        self.assertAlmostEqual(mtf(.5),2./3.-math.sqrt(3.)/(2.*math.pi))
        self.assertTrue(np.array_equal(mtf([0.,1.,2.]),[1.,0.,0.]))

    def test_two_pixel_reprojection(self):
        h,w=100,120
        left=np.eye(4)
        left[2]=[0.,0.,10/9.9,-1./9.9]
        left[3]=[0.,0.,1.,0.]
        right=left.copy()
        right[0,3]=4./w
        v={f"{eye}_vp_{i}{j}":m[i,j] for i in range(4) for j in range(4)
           for eye,m in (("left",left),("right",right))}
        v.update(near_m=.1,far_m=10.,focus_m=1.,
                 left_eye_x=0.,left_eye_y=0.,left_eye_z=0.,
                 right_eye_x=-4./w,right_eye_y=0.,right_eye_z=0.)
        z=np.ones((h,w))
        grid=np.arange(h*w,dtype=float).reshape(h,w)
        signal=[grid,np.roll(grid,2,axis=1)]
        sanity=stereo_metrics(v,signal,[grid,signal[1]+2.],[z,z],.01)
        self.assertAlmostEqual(sanity["stereoClearRms"],0.)
        self.assertAlmostEqual(sanity["stereoLensRms"],2.)
        self.assertGreater(sanity["stereoMixedSamples"],0)
        self.assertEqual(sanity["stereoInteriorSamples"]+sanity["stereoMixedSamples"],sanity["stereoSamples"])
        self.assertAlmostEqual(sanity["stereoFocusedDeltaShare"]+sanity["stereoMixedDeltaShare"],1.)
        with self.assertRaisesRegex(ValueError,"depth-matched"):
            stereo_metrics(v,signal,signal,[z,z+.02],.01)


if __name__=="__main__":
    unittest.main()
