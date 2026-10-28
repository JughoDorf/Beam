"""Measurement regression: socket loss before recvfrom must not look like clean forwarding."""
import importlib.util
from pathlib import Path
import socket
import unittest

spec = importlib.util.spec_from_file_location('beam_relay', Path(__file__).with_name('impairment_relay.py'))
relay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(relay)


def packet(sequence):
    return b'\x90\x00'+sequence.to_bytes(2, 'big')+bytes(1404)


class Measurement(unittest.TestCase):
    def test_feedback_trace_excludes_identity_and_query_credentials(self):
        metrics = relay.feedback_metrics('/beam/network?epoch=secret&channel=private&rtt=3&frames=59&lost=1&decode_us=500&poor=1')
        self.assertEqual(metrics, {'rtt':3, 'frames':59, 'lost':1, 'decode_us':500, 'poor':1})
        self.assertNotIn('secret', str(metrics))
        self.assertIsNone(relay.feedback_metrics('/beam/network?hello=1&epoch=secret'))
        self.assertIsNone(relay.feedback_metrics('/beam/network?frames=999999999&lost=1'))

    def test_sequence_wrap_gap_duplicate_and_late_packet(self):
        observed = relay.RtpSequence()
        for sequence in (65534, 65535, 0, 3, 1, 3, 4):
            observed.observe(packet(sequence))
        self.assertEqual(observed.gaps, 2)
        self.assertEqual(observed.duplicates, 1)
        self.assertEqual(observed.reordered, 1)
        self.assertEqual(observed.packets, 7)

    def test_encrypted_or_short_input_is_unknown(self):
        observed = relay.RtpSequence()
        observed.observe(b'encrypted fixture')
        observed.observe(b'\x90\x00')
        self.assertEqual(observed.unrecognized, 2)
        self.assertIsNone(observed.last)
        self.assertEqual(observed.packets, 0)

    def test_burst_can_be_lost_before_any_forwarding_counter(self):
        def burst(size):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                actual = relay.configure_receive_buffer(receiver, size)
                receiver.bind(('127.0.0.1', 0))
                receiver.settimeout(.05)
                for sequence in range(64):
                    sender.sendto(packet(sequence), receiver.getsockname())
                received = 0
                while True:
                    try:
                        receiver.recvfrom(65536)
                        received += 1
                    except socket.timeout:
                        break
                return actual, received
        small, lost = burst(4096)
        large, received = burst(1024 * 1024)
        self.assertLess(lost, 64)
        self.assertGreater(large, small)
        self.assertEqual(received, 64)


if __name__ == '__main__':
    unittest.main()
