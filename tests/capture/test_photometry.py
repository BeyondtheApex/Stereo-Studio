"""Synthetic controls for the independent optical and sensor measurements."""
from __future__ import annotations

import unittest

import numpy as np

import photometry as p


def scene(h=5,w=7):
    y,x=np.mgrid[0:h,0:w]
    return np.stack([x/8,y/8,(x+y)/16],axis=-1).astype(np.float16)


def sensor(cfa="RGGB",gain=(1.,1.,1.),well=0):
    return dict(cfa=cfa,gain=gain,sensor=dict(fullWellElectrons=well),
                exposureEV=0,whiteLevel=16383,blackLevel=512,readNoise=0.)


def mosaic(src,config):
    gain=np.array(config["gain"])
    pixels=src.astype(np.float64)
    if config["sensor"]["fullWellElectrons"]:
        pixels=np.minimum(pixels,1.)
    codes=np.rint(np.clip(pixels*gain,0,1)*15871+512).astype(np.uint16)
    out=np.zeros(src.shape[:2],dtype=np.uint16)
    for idx,c in enumerate(config["cfa"]):
        y,x=divmod(idx,2)
        out[y::2,x::2]=codes[y::2,x::2,"RGB".index(c)]
    return out


class Optical(unittest.TestCase):
    def test_asymmetric_kernel_clamps_at_the_boundary(self):
        src=scene()
        shifted=p.convolve(src,p.kernel([(2,-1,3)]))
        np.testing.assert_array_equal(shifted[0,0],src[0,2])
        np.testing.assert_array_equal(shifted[-1,-1],src[-2,-1])
        np.testing.assert_array_equal(shifted[2,4],src[1,6])

    def test_large_shift_does_not_allocate_padding(self):
        src=scene()
        shifted=p.convolve(src,p.kernel([(-8192,8192,2),(0,0,0)]))
        np.testing.assert_array_equal(shifted,np.broadcast_to(src[-1,0],src.shape))

    def test_bad_kernels(self):
        for taps in ([],[(0,0,0)],[(0,1,-3)],[(0,1,float("inf"))],[(.2,1,2)],[(0,0,1)]*65,
                     [(0,1,1.e-100),(1,0,1.)],[(0,0,float("nan"))]):
            with self.assertRaises(ValueError):
                p.kernel(taps)

    def test_tie_to_even_and_signed_half_steps(self):
        # Pick two adjacent values whose lower mantissa LSB is odd.
        lo=1+2.**-10
        hi=1+2.**-9
        src=np.array([[[lo,-lo,2.**-24],[hi,-hi,2.**-23]]],dtype=np.float16)
        taps=p.kernel([(0,0,1),(1,0,1)])
        midpoint=p.convolve(src,taps)
        nearest=midpoint.astype(np.float16)
        np.testing.assert_array_equal(nearest[0,0],src[0,1])
        exact=p.lens_metrics(nearest,src,taps)
        self.assertEqual((exact["maxHalfUlp"],exact["differentFromTowardZero"]),(0,3))
        native=p.lens_metrics(src,src,taps)
        self.assertEqual((native["belowNearest"],native["aboveNearest"]),(2,1))
        self.assertEqual((native["maxHalfUlp"],native["differentFromTowardZero"]),(1,0))

    def test_invariant_flat_field(self):
        src=np.full((4,5,3),.75,dtype=np.float16)
        proof=p.lens_metrics(src,src,p.kernel([(0,0,3),(1,0,1)]))
        self.assertEqual(proof["maxHalfUlp"],0)
        self.assertEqual(p.measure_region(src)["lumaLaplacianRms"],0.)

    def test_locked_clock_and_shutter(self):
        row=dict(index=0,timeSeconds=1.,version=12,timing=dict(physicsTick=1),shutter=dict(taps=[1]))
        p.paired(row,dict(row,exposureEV=-1))
        for change in (dict(timing=dict(physicsTick=2)),dict(version=14),dict(shutter=dict(taps=[1,2]))):
            with self.assertRaises(ValueError):
                p.paired(row,dict(row,**change))


class Sensor(unittest.TestCase):
    def test_margin_uses_the_worst_eye_and_surfaces_missing_measurements(self):
        frame=dict(index=3,frame=42,seconds=1.2)
        left=dict(frame,eye="left",sensor=dict(peakMarginEV=.61,peakSite=dict(x=2,y=3)))
        right=dict(frame,eye="right",forecast=dict(peakMarginEV=.24,peakSite=dict(x=5,y=1)))
        proof=dict(views=[right,left])
        self.assertTrue(p.assess_margin(proof,.24))
        self.assertEqual(proof["worstPeak"]["eye"],"right")
        self.assertEqual(proof["worstPeak"]["site"]["x"],5)
        self.assertFalse(p.assess_margin(proof,.25))
        self.assertTrue(p.assess_margin(dict(views=[frame]),None))
        with self.assertRaises(ValueError):
            p.assess_margin(dict(views=[frame,left]),.25)
        with self.assertRaises(ValueError):
            p.assess_margin(dict(views=[dict(right,forecast=dict(peakMarginEV=None))]),.25)

    def test_one_site_highlight_in_crosstalk_and_empty_image(self):
        config=sensor(cfa="GRBG",gain=(1.25,1.,.75),well=24000)
        config["exposureEV"]=-1.
        config["sensor"]["response"]=[.8,.15,.05,.1,.8,.1,.25,.25,.5]
        src=np.zeros((41,33,3),dtype=np.float16)
        empty=p.exposure_guide(src,config)
        self.assertIsNone(empty["peakSite"])
        self.assertIsNone(empty["peakMarginEV"])
        src[31,14,0]=16.                  # Blue site, measured via red response.
        guide=p.exposure_guide(src,config)
        self.assertEqual(guide["peakSite"],dict(x=14,y=31,channel="B",limit="well"))
        self.assertEqual(guide["predictedAtEitherLimit"],1)
        self.assertIsNone(guide["evForPercentileAtLimit"])
        self.assertAlmostEqual(guide["evForPeakAtLimit"],-2.)
        self.assertAlmostEqual(guide["peakMarginEV"],-1.)
        src[6,13,0]=8.                    # Red site, gain pushes it to the ADC first.
        config["exposureEV"]=-3.25
        guide=p.exposure_guide(src,config)
        self.assertEqual(guide["peakSite"],dict(x=13,y=6,channel="R",limit="adc"))
        self.assertEqual(guide["predictedAtEitherLimit"],0)
        self.assertAlmostEqual(guide["peakMarginEV"],.25)
        for bad in (dict(cfa="XRGG"),dict(gain=[1,2]),dict(gain=[1,float('nan'),1])):
            with self.assertRaises(ValueError):
                p.exposure_guide(src,dict(config,**bad))

    def test_odd_mosaic_sizes_and_all_orders(self):
        src=scene()
        for cfa in ("RGGB","GRBG","GBRG","BGGR"):
            config=sensor(cfa)
            raw=mosaic(src,config)
            stats=p.sensor_metrics(src,raw,config,np.eye(3),100.)
            self.assertEqual(stats["samples"],35)
            self.assertEqual(stats["unclippedCells"],6)
            self.assertEqual(stats["maxAbsDeltaCodes"],0)
            raw[2,2]+=1
            with self.assertRaises(ValueError):
                p.sensor_metrics(src,raw,config,np.eye(3),100.)

    def test_sensor_saturation_and_adc_saturation_differ(self):
        src=np.ones((8,8,3),dtype=np.float16)
        config=sensor(gain=(.5,1.,2.),well=24000)
        stats=p.sensor_metrics(src,mosaic(src,config),config,np.eye(3),100.)
        self.assertEqual((stats["predictedAtFullWell"],stats["predictedAtAdcLimit"]),(64,48))
        self.assertEqual(stats["evForPercentileAtLimit"],-1)
        self.assertEqual(stats["unclippedCells"],0)
        self.assertIsNone(stats["meanDeltaCodes"])

    def test_black_frame_has_no_exposure_target(self):
        src=np.zeros((3,3,3),dtype=np.float16)
        config=sensor()
        stats=p.sensor_metrics(src,mosaic(src,config),config,np.eye(3),99.9)
        self.assertIsNone(stats["evForPercentileAtLimit"])
        self.assertEqual(stats["codeAtOrBelowBlack"],9)


if __name__=="__main__":
    unittest.main()
