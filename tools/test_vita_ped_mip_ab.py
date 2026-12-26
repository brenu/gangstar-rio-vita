import unittest
from vita_ped_mip_ab import mode_reports, summarize

class ComparisonTests(unittest.TestCase):
    def test_mode_report_follows_its_performance_window(self):
        log=b'RIO_PERF_RELEASE frames=200\nRIO_PED_MIP_MODE mode=256 previous_256_draws=0 previous_hybrid_draws=10\nRIO_PERF_RELEASE frames=220\nRIO_PED_MIP_MODE mode=256 previous_256_draws=11 previous_hybrid_draws=0\n'
        r=mode_reports(log)
        self.assertEqual(r[0],{'mode':'256','draws_256':0,'draws_hybrid':10})
        self.assertEqual(r[1]['draws_256'],11)

    def test_weighted_fps_and_partial_window_rejection(self):
        r={'frames':200,'gameplay_frames':200,'frame_us':25000,'fps':40,'worst_us':30000,'over50ms':0,'over100ms':0}
        other={**r,'frames':250,'gameplay_frames':250,'frame_us':20000,'fps':50}
        self.assertEqual(summarize([r,other])['fps'],45)
        for partial in ({**r,'gameplay_frames':199},{**r,'gameplay_frames':0},{**r,'frames':0}):
            with self.assertRaises(ValueError):summarize([r,partial])

if __name__=='__main__':unittest.main()
