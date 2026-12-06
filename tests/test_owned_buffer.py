import gc
import unittest

import numpy as np

from _andcc_buffers import OwnedNumericBuffer, live_allocations


class OwnedBufferTests(unittest.TestCase):
    def test_view_is_writable_and_zero_copy(self):
        buffer = OwnedNumericBuffer(4)
        view = buffer.view()
        view[:] = [1.0, 2.0, 3.0, 4.0]
        self.assertEqual(buffer.sum(), 10.0)
        self.assertFalse(view.flags.owndata)

    def test_view_keeps_native_storage_alive(self):
        buffer = OwnedNumericBuffer(3)
        view = buffer.view()
        view[:] = 7.0
        del buffer
        gc.collect()
        np.testing.assert_array_equal(view, np.array([7.0, 7.0, 7.0], dtype=np.float32))
        view[1] = 11.0
        self.assertEqual(float(view.sum()), 25.0)

    def test_storage_releases_when_last_view_dies(self):
        baseline = live_allocations()
        buffer = OwnedNumericBuffer(2)
        view = buffer.view()
        self.assertEqual(live_allocations(), baseline + 1)
        del buffer
        gc.collect()
        self.assertEqual(live_allocations(), baseline + 1)
        del view
        gc.collect()
        self.assertEqual(live_allocations(), baseline)


if __name__ == "__main__":
    unittest.main()
