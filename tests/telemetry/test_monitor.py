"""No driver, player, SDK or third-party packages required."""
import csv
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'tools'))
from telemetry import monitor


class SensorWindow(unittest.TestCase):
    def setUp(self):
        root=tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.csv=Path(root.name)/'sensors.csv'
        self.device='device=Test'
        self.csv.with_suffix('.log').write_text(self.device+'\n')
        self.frame=self.csv.with_name('frames.csv')
        self.frame.write_text('frame_start_ns,frame_ms\n500000,0.5\n1000000,1\n2000000,1\n')
        self.columns=['start_ns','end_ns','driver_ms',*monitor.values]

    def put(self,*rows):
        with self.csv.open('w',newline='') as f:
            writer=csv.writer(f)
            writer.writerow(self.columns)
            for a,b,t,v in rows:
                writer.writerow([a,b,t,v]+['']*(len(monitor.values)-1))
        return monitor.summary(self.frame,self.csv,1,self.device)

    def test_boundaries_and_unsupported_counters(self):
        stats=self.put((999999,1000000,1,99),(1000000,1250000,2,0),
                       (2000000,2125000,2,200),(2500000,3000000,3,''),
                       (3000000,3000001,4,99))
        self.assertEqual(stats['count'],3)
        self.assertEqual(stats['driverStamps'],2)
        self.assertEqual(stats['core_mhz'],dict(count=2,min=0,max=200,median=100))
        self.assertNotIn('gpu_w',stats)
        self.assertEqual(stats['maxIntervalMs'],1)
        self.assertEqual(stats['medianReadMs'],.25)
        self.assertEqual((stats['startNs'],stats['stopNs']),(1000000,3000000))

    def test_no_interpolation(self):
        self.assertEqual(self.put((0,4000000,1,100)),dict(startNs=1000000,stopNs=3000000,count=0))
        self.assertNotIn('maxIntervalMs',self.put((2000000,2000010,2,20)))

    def test_invalid_time_and_mismatch(self):
        for rows in [(),((7,6,0,0),),((0,6,0,0),(5,8,1,0)),((3,4,0,'inf'),),((3,4,0,'nan'),)]:
            with self.subTest(rows=rows),self.assertRaises(ValueError):
                self.put(*rows)
        for name in ['device=Other','device=Test\ndevice=Test','']:
            self.csv.with_suffix('.log').write_text(name)
            with self.subTest(name=name),self.assertRaisesRegex(ValueError,'does not match'):
                self.put((0,1,0,0))

    def test_unusable_frame_windows(self):
        for data in ['0,1\n','0,1\n4,1\n3,1\n','0,1\n1,nan\n','0,1\n1,-1\n']:
            self.frame.write_text('frame_start_ns,frame_ms\n'+data)
            with self.subTest(data=data),self.assertRaises(ValueError):
                self.put((1,2,0,0))

    def test_partial_writes(self):
        for data in ['',','.join(self.columns)+'\n','start_ns,end_ns\n0,1']:
            self.csv.write_text(data)
            self.assertFalse(monitor.ready(self.csv))
        self.csv.write_text(','.join(self.columns)+'\n0,1,2\n')
        self.assertTrue(monitor.ready(self.csv))
        with self.assertRaisesRegex(ValueError,'Malformed'):
            monitor.summary(self.frame,self.csv,1,self.device)


if __name__=='__main__':
    unittest.main()
