#!/usr/bin/env python3
"""Offline rejection checks for the hosted interruption evidence assertions."""

import copy
import importlib.util
from pathlib import Path
import re
import tempfile
import unittest
from unittest.mock import Mock, patch

from firmware_fixture import NativeNode

spec = importlib.util.spec_from_file_location('fwu_smoke', Path(__file__).with_name('fwu-smoke.py'))
smoke = importlib.util.module_from_spec(spec)
spec.loader.exec_module(smoke)
spec = importlib.util.spec_from_file_location('fwu_link', Path(__file__).parent / 'support/fwu-link.py')
link = importlib.util.module_from_spec(spec)
spec.loader.exec_module(link)

spec = importlib.util.spec_from_file_location('ftp_link', Path(__file__).parent / 'support/lossy-link.py')
ftp_link = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ftp_link)


class LiteControlTrace(unittest.TestCase):
    def setUp(self):
        self.stats = dict(activation_requests=0, control_trace=[], control_trace_omitted=0)
        self.sender = dict(source=19, destination=16, sport=44, dport=13)
        self.receiver = dict(source=16, destination=19, sport=13, dport=44)

    def test_control_trace_preserves_identity_status_and_loss_without_body(self):
        request = bytes.fromhex('01000500 00000123 00000006 00000001') + bytes(8)
        request += bytes.fromhex('00040000') + b'6789'
        reply = bytes.fromhex('01010501') + request[4:16] + bytes(8)
        reply += bytes.fromhex('00380000') + bytes(56)
        link.observe_control(self.stats, self.sender, request, 210, 49, 0)
        link.observe_control(self.stats, self.receiver, reply, 215, 101, 6)
        event = dict(elapsed_ms=210, direction='request', client_port=44, opcode='START_FLASHING',
                     status=0, request_id=0x123, transfer_id=6, generation=1,
                     encoded_bytes=49, dropped_bytes=0)
        self.assertEqual(self.stats['control_trace'], [
            event, dict(event, elapsed_ms=215, direction='reply', status=1,
                        encoded_bytes=101, dropped_bytes=6)])
        self.assertEqual(self.stats['activation_requests'], 1)

    def test_dropped_activation_count_survives_trace_eviction(self):
        activation = bytes.fromhex('01000500 00000001') + bytes(20)
        status = bytes.fromhex('01000300 00000002') + bytes(20)
        link.observe_control(self.stats, self.sender, activation, 0, 49, 49)
        for n in range(link.CONTROL_TRACE_LIMIT):
            link.observe_control(self.stats, self.sender, status, n, 45, 0)
        self.assertEqual(self.stats['control_trace_omitted'], 1)
        self.assertEqual(self.stats['activation_requests'], 1)

    def test_identical_status_retry_keeps_both_observations(self):
        status = bytes.fromhex('01000300 00000001') + bytes(20)
        link.observe_control(self.stats, self.sender, status, 10, 45, 45)
        link.observe_control(self.stats, self.sender, status, 210, 45, 0)
        self.assertEqual([(event['opcode'], event['request_id'], event['dropped_bytes'])
                          for event in self.stats['control_trace']],
                         [('STATUS', 1, 45), ('STATUS', 1, 0)])

    def test_trace_excludes_blocks_short_frames_and_unrelated_traffic(self):
        status = bytes.fromhex('01000300 00000001') + bytes(20)
        for header, payload in ((self.sender, status[:27]), (self.sender, b'\x02' + status[1:]),
                                (self.sender, b'\x01\x00\x02' + status[3:]), (self.receiver, status),
                                (dict(self.sender, destination=1), status),
                                (dict(self.sender, dport=10), status)):
            link.observe_control(self.stats, header, payload, 0, 45, 0)
        self.assertEqual(self.stats['control_trace'], [])

    def test_trace_retains_the_latest_controls_and_counts_omissions(self):
        for number in range(1, link.CONTROL_TRACE_LIMIT + 4):
            payload = bytes.fromhex('01000300') + number.to_bytes(4, 'big') + bytes(20)
            link.observe_control(self.stats, self.sender, payload, number, 45, 0)
        self.assertEqual(self.stats['control_trace_omitted'], 3)
        self.assertEqual([event['request_id'] for event in self.stats['control_trace']],
                         list(range(4, link.CONTROL_TRACE_LIMIT + 4)))


class LiteActivationEvidence(unittest.TestCase):
    def setUp(self):
        # CSP 1 capture with unrelated STATUS lookups omitted.
        self.status = dict(transfer_id='2', generation='1')
        early = dict(direction='request', opcode='START_FLASHING', client_port=37, request_id=130,
                     transfer_id=2, generation=1, status=0, dropped_bytes=0)
        verify = dict(early, opcode='VERIFY', client_port=39, request_id=132)
        final = dict(early, client_port=33, request_id=134)
        self.trace = [early, dict(early, direction='reply', status=1),
                      verify, dict(verify, direction='reply'), final, dict(final, direction='reply')]
        self.stats = dict(activation_requests=2, control_trace=self.trace)

    def check(self, unknown=False):
        smoke.check_lite_controls(self.stats, self.status, self.status, unknown)

    def test_delivered_refusal_then_verify_retry_then_one_activation(self):
        self.trace.insert(2, dict(self.trace[2], dropped_bytes=6))
        self.trace.insert(4, dict(self.trace[3], opcode='STATUS'))
        self.check()

    def test_unknown_allows_lost_or_late_reply_but_acceptance_requires_delivery(self):
        self.check(unknown=True)
        for change in ({'dropped_bytes': 6}, {'status': 11}):
            with self.subTest(change=change):
                original = self.trace[-1]
                self.trace[-1] = dict(original, **change)
                self.check(unknown=True)
                with self.assertRaises(AssertionError):
                    self.check()
                self.trace[-1] = original
        self.trace.pop()
        self.check(unknown=True)
        with self.assertRaises(AssertionError):
            self.check()

    def test_missing_dropped_wrong_session_or_uncorrelated_events_fail(self):
        for index, event in enumerate(self.trace):
            for change in (None, {'client_port': 40}, {'request_id': 1}, {'transfer_id': 9},
                           {'generation': 2}, {'status': 7}, {'dropped_bytes': 1}):
                with self.subTest(index=index, change=change), self.assertRaises(AssertionError):
                    trace = self.trace.copy()
                    if change is None:
                        trace.pop(index)
                    else:
                        trace[index] = dict(event, **change)
                    smoke.check_lite_controls(dict(self.stats, control_trace=trace),
                                              self.status, self.status, False)
        with self.assertRaises(AssertionError):
            smoke.check_lite_controls(self.stats, dict(self.status, generation='2'), self.status, False)

    def test_activation_retry_fails_even_if_dropped_or_evicted(self):
        self.stats['activation_requests'] = 3
        self.trace.append(dict(self.trace[4], dropped_bytes=6))
        with self.assertRaises(AssertionError):
            self.check(unknown=True)
        self.trace.pop()
        with self.assertRaises(AssertionError):
            self.check()

    def test_early_verification_cannot_substitute_for_verification_after_refusal(self):
        self.trace[:4] = self.trace[2:4] + self.trace[:2]
        with self.assertRaises(AssertionError):
            self.check()


class RecoverySession(unittest.TestCase):
    def setUp(self):
        self.image = bytes((index * 17 + 3) & 255 for index in range(131089))
        self.idle = dict(state='idle', transfer_id='0', generation='0', total_size='0',
                         received='0', committed='0', expected_crc32='00000000',
                         actual_crc32='00000000', swap_scheduled='no')
        self.replayed = dict(self.idle, state='receiving', transfer_id='2', generation='1',
                             total_size='131089', expected_crc32='d6bea7f1',
                             sha256='ee4c95c36dbe4e78f0146daf77eb9feaa14f13cc173cab30cc4824724101f75e')
        self.interruption = dict(checkpoint='erase-1', begin_transfer_id=2)

    def test_idle_or_exact_replayed_begin_after_either_erase(self):
        smoke.check_lite_precondition(self.idle, self.image)
        for checkpoint in ('erase-1', 'erase-80'):
            interruption = dict(self.interruption, checkpoint=checkpoint)
            smoke.check_lite_precondition(self.idle, self.image, interruption)
            smoke.check_lite_precondition(self.replayed, self.image, interruption)

    def test_replayed_begin_is_rejected_without_an_erase_interruption(self):
        for interruption in (None, dict(self.interruption, checkpoint='write-512'),
                             dict(self.interruption, checkpoint='write-65536')):
            with self.subTest(interruption=interruption), self.assertRaises(AssertionError):
                smoke.check_lite_precondition(self.replayed, self.image, interruption)

    def test_every_replayed_begin_field_is_checked(self):
        for field in self.replayed:
            with self.subTest(field=field), self.assertRaises(AssertionError):
                changed = dict(self.replayed, **{field: 'wrong'})
                smoke.check_lite_precondition(changed, self.image, self.interruption)
        for field in self.replayed:
            with self.subTest(missing=field), self.assertRaises(AssertionError):
                changed = dict(self.replayed)
                del changed[field]
                smoke.check_lite_precondition(changed, self.image, self.interruption)

    def test_restart_requires_zero_identity_and_session_fields(self):
        for field in self.idle:
            with self.subTest(field=field), self.assertRaises(AssertionError):
                smoke.check_lite_precondition(dict(self.idle, **{field: 'wrong'}), self.image)

    def test_status_capture_includes_digest_and_ignores_prompt_colours(self):
        target = Mock()
        text = '\r\n'.join(f'{key}: {value}' for key, value in self.replayed.items())
        text += '\r\n\x1b[38;5;36mkfsw-gnd-uhf# \x1b[0m'
        target.command.side_effect = lambda command, pattern: re.search(pattern, text)
        self.assertEqual(smoke.lite_status(target), self.replayed)

    def block(self, stats, blocks, transfer, generation, offset, length):
        payload = bytearray(28 + length + 8)
        payload[:4] = b'\x01\x00\x02\x00'
        for start, value in ((8, transfer), (12, generation), (16, offset)):
            payload[start:start + 4] = value.to_bytes(4, 'big')
        payload[24:26] = length.to_bytes(2, 'big')
        link.observe_request(stats, blocks, payload)

    def coverage(self):
        stats = dict(blocks=0, resent=0, sessions={}, begins=[])
        blocks = set()
        self.block(stats, blocks, 2, 1, 640, 160)
        for offset in range(0, len(self.image), 160):
            self.block(stats, blocks, 9, 1, offset, min(160, len(self.image) - offset))
        return stats, blocks

    def test_completed_session_has_exact_coverage_despite_stale_traffic_and_retries(self):
        stats, blocks = self.coverage()
        self.block(stats, blocks, 9, 1, 0, 160)
        self.assertEqual(stats['blocks'], 821)
        self.assertEqual(stats['resent'], 1)
        self.assertEqual(smoke.check_lite_blocks(stats, dict(transfer_id='9', generation='1'),
                                                len(self.image)), '9:1')

    def test_missing_extra_wrong_length_or_wrong_session_blocks_fail(self):
        stats, _ = self.coverage()
        for mutation in ('missing', 'extra', 'length', 'session', 'generation', 'duplicate'):
            with self.subTest(mutation=mutation), self.assertRaises(AssertionError):
                changed = copy.deepcopy(stats)
                observations = changed['sessions']['9:1']
                if mutation == 'missing':
                    observations.pop(4)
                elif mutation == 'extra':
                    observations.append([len(self.image), 160])
                elif mutation == 'length':
                    observations[-1][1] += 1
                elif mutation in ('session', 'generation'):
                    changed['sessions']['9:2' if mutation == 'generation' else '8:1'] = observations
                    del changed['sessions']['9:1']
                else:
                    observations.append(observations[0])
                smoke.check_lite_blocks(changed, dict(transfer_id='9', generation='1'), len(self.image))

    def test_conflicting_retry_lengths_are_retained_and_rejected(self):
        stats, blocks = self.coverage()
        self.block(stats, blocks, 9, 1, 0, 159)
        with self.assertRaises(AssertionError):
            smoke.check_lite_blocks(stats, dict(transfer_id='9', generation='1'), len(self.image))

    def test_begin_identity_is_recorded_once_across_retries(self):
        stats = dict(begins=[])
        payload = b'\x01\x00\x01\x00' + bytes(4) + (2).to_bytes(4, 'big') + bytes(58)
        for _ in range(3):
            link.observe_request(stats, set(), payload)
        self.assertEqual(stats['begins'], [2])

    def test_missing_file_probe_cannot_change_even_a_valid_empty_session(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'candidate.bin'
            path.write_bytes(self.image)
            source = Mock()
            with patch.object(smoke, 'lite_status', side_effect=[self.idle, self.replayed]), \
                    self.assertRaisesRegex(AssertionError, 'Missing-file probe changed'):
                smoke.lite_transfer(source, Mock(), path, len(self.image), False, self.interruption)
            self.assertEqual(len(source.command.call_args_list), 1)
            self.assertIn('missing-image.bin', source.command.call_args.args[0])

    def test_interrupted_ftp_accepts_only_the_precise_unknown_outcome(self):
        message = ('FTP put 16 firmware.bin: outcome-unknown; reconcile image and boot status, '
                   'do not retry\n')
        self.assertIsNotNone(re.search(smoke.INTERRUPTED_FTP_TERMINAL, message))
        for wrong in (message.replace('16', '17'), message.replace('put', 'get'),
                      message.replace('firmware.bin', 'other.bin'),
                      message.replace('do not retry', 'retry'), 'FTP put: PASS\n'):
            with self.subTest(message=wrong):
                self.assertIsNone(re.search(smoke.INTERRUPTED_FTP_TERMINAL, wrong))

    def test_completed_session_cannot_use_an_empty_handle(self):
        for field in ('transfer_id', 'generation'):
            status = dict(transfer_id='9', generation='1')
            status[field] = '0'
            with self.subTest(field=field), self.assertRaises(AssertionError):
                smoke.check_lite_blocks({'sessions': {}}, status, len(self.image))


class FtpReplayBarrier(unittest.TestCase):
    def setUp(self):
        from firmware_fixture import wire

        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.ready = Path(work.name) / 'bridge.ready'
        self.stats = Path(work.name) / 'stats.json'
        self.output = {10: bytearray(), 11: bytearray()}
        self.addCleanup(setattr, wire, 'csp_version', wire.csp_version)
        wire.csp_version = 2

        def encode(header, payload):
            payload += wire.crc32(payload)
            return wire.kiss_encode(header + payload + wire.crc32(payload))

        # A two-byte DATA block containing both KISS escape values, plus an RDP trailer.
        data = bytes.fromhex('010a0000 00000009 00000000 00000002 00000000 00000002 c0db')
        self.block = encode(wire.csp_header(16, 19, 9, 35, 3), data + bytes(5))
        self.reply = encode(wire.csp_header(19, 16, 35, 9, 3), bytes(5))

    def replay(self, *chunks, stalled=False, interrupted=False):
        import sys
        from io import StringIO

        selector = Mock()
        endpoints = Mock()
        routes = {}
        queue = iter(chunks)
        empty = False

        def register(fd, events, data):
            routes[fd] = (Mock(fileobj=fd, data=data), events)

        def poll(timeout=None):
            nonlocal empty
            if empty:
                self.assertTrue(self.ready.is_file())
                raise KeyboardInterrupt
            self.assertFalse(self.ready.exists())
            self.assertEqual(timeout, 0)
            item = next(queue, None)
            if item is None:
                if interrupted:
                    raise KeyboardInterrupt
                empty = True
                return []
            source, data = item
            endpoints.read.side_effect = [data]
            return [routes[source]]

        def write(destination, data):
            self.assertFalse(self.ready.exists())
            if stalled:
                return 0
            self.output[destination].extend(data[:3])
            return min(3, len(data))

        selector.register.side_effect = register
        selector.select.side_effect = poll
        endpoints.write.side_effect = write
        argv = ['lossy-link.py', '--left', 'target', '--right', 'source', '--replay-pending',
                '--ready-file', str(self.ready), '--ftp-stats', str(self.stats)]
        with (patch.object(sys, 'argv', argv), patch.object(sys, 'path', sys.path.copy()),
              patch.object(sys, 'stderr', StringIO()), patch.object(ftp_link, 'random'),
              patch.object(ftp_link, 'os', endpoints),
              patch.object(ftp_link, 'open_endpoint', side_effect=[10, 11]),
              patch.object(ftp_link.selectors, 'DefaultSelector', return_value=selector)):
            ftp_link.main()

    def test_replay_forwards_split_frames_and_retries_before_ready(self):
        import json

        split = self.block.index(b'\xdb') + 1
        self.replay((11, self.block[:split]), (10, self.reply[:5]),
                    (11, self.block[split:] + self.block), (10, self.reply[5:]))
        self.assertTrue(self.ready.is_file())
        self.assertEqual(self.output, {10: self.block * 2, 11: self.reply})
        observed = json.loads(self.stats.read_text())
        self.assertEqual(observed['requests']['9']['blocks'], [[0, 2]])
        self.assertEqual((observed['resent'], observed['dropped']), (1, 0))

    def test_empty_first_poll_needs_no_traffic(self):
        self.replay()
        self.assertTrue(self.ready.is_file())

    def test_interruption_before_empty_poll_never_signals_ready(self):
        self.replay((11, self.block), interrupted=True)
        self.assertEqual(self.output[10], self.block)
        self.assertFalse(self.ready.exists())

    def test_read_failure_or_eof_never_signals_ready(self):
        for data, error in ((OSError('disconnected'), OSError), (b'', EOFError)):
            with self.subTest(error=error), self.assertRaises(error):
                self.replay((11, data))
            self.assertFalse(self.ready.exists())

    def test_stalled_write_never_signals_ready(self):
        with self.assertRaises(OSError):
            self.replay((11, self.block), stalled=True)
        self.assertFalse(self.ready.exists())

    def test_failed_stats_publication_never_signals_ready(self):
        self.stats.mkdir()
        with self.assertRaises(OSError):
            self.replay((11, self.block))
        self.assertFalse(self.ready.exists())


class FtpRequestEvidence(unittest.TestCase):
    def setUp(self):
        self.size = 131089
        self.crc = 0xd6bea7f1
        self.header = dict(source=19, destination=16, dport=9)
        self.stats = dict(blocks=0, resent=0, requests={})
        self.blocks = set()

    def observe(self, request=9, offset=0, length=192, opcode=10, **changes):
        fields = dict(total=self.size, crc=self.crc, path=b'', flags=0, status=0)
        fields.update(changes)
        payload = bytearray(24)
        payload[:4] = bytes((1, opcode, fields['flags'], fields['status']))
        for start, value in ((4, request), (8, offset), (12, fields['total']), (16, fields['crc'])):
            payload[start:start + 4] = value.to_bytes(4, 'big')
        payload[20:22] = len(fields['path']).to_bytes(2, 'big')
        payload[22:24] = length.to_bytes(2, 'big')
        payload += fields['path'] + bytes(length)
        ftp_link.observe_ftp(self.stats, self.blocks, self.header, payload)

    def coverage(self):
        self.observe(opcode=8, length=0, flags=1, path=b'firmware.bin')
        for offset in range(0, self.size, 192):
            self.observe(offset=offset, length=min(192, self.size - offset))

    def test_exact_completed_request_with_stale_blocks_and_retries(self):
        self.coverage()
        for offset in range(0, 4 * 192, 192):
            self.observe(request=2, offset=offset)
        self.observe()
        self.assertEqual(self.stats['blocks'], 687)
        self.assertEqual(self.stats['resent'], 1)
        self.assertEqual(smoke.check_ftp_blocks(self.stats, 9, self.size), '9')
        self.assertEqual(self.stats['requests']['9']['blocks'][-1], [130944, 145])

    def test_selected_request_cannot_be_chosen_by_complete_coverage(self):
        self.coverage()
        self.observe(request=10)
        with self.assertRaises(AssertionError):
            smoke.check_ftp_blocks(self.stats, 10, self.size)

    def test_missing_extra_duplicate_conflicting_or_malformed_blocks_fail(self):
        self.coverage()
        for mutation in ('missing', 'extra', 'duplicate', 'length', 'malformed', 'metadata', 'path'):
            with self.subTest(mutation=mutation), self.assertRaises(AssertionError):
                changed = copy.deepcopy(self.stats)
                request = changed['requests']['9']
                if mutation == 'missing':
                    request['blocks'].pop(4)
                elif mutation == 'extra':
                    request['blocks'].append([self.size, 1])
                elif mutation == 'duplicate':
                    request['blocks'].append(request['blocks'][0])
                elif mutation == 'length':
                    request['blocks'][-1][1] += 1
                elif mutation == 'malformed':
                    request['malformed'] += 1
                elif mutation == 'metadata':
                    request['metadata'][0]['total_size'] += 1
                else:
                    request['paths'] = ['other.bin']
                smoke.check_ftp_blocks(changed, 9, self.size)

    def test_conflicting_retries_and_candidate_metadata_fail(self):
        for changes in (dict(length=191), dict(total=self.size+1), dict(crc=self.crc+1),
                        dict(path=b'wrong'), dict(flags=1), dict(status=1)):
            with self.subTest(changes=changes):
                self.setUp()
                self.coverage()
                self.observe(**changes)
                with self.assertRaises(AssertionError):
                    smoke.check_ftp_blocks(self.stats, 9, self.size)

    def test_malformed_block_observations_are_rejected(self):
        self.coverage()
        for block in (None, {}, [0], [0, 192, 1], ['0', 192], [False, 192]):
            with self.subTest(block=block), self.assertRaises(AssertionError):
                changed = copy.deepcopy(self.stats)
                changed['requests']['9']['blocks'][0] = block
                smoke.check_ftp_blocks(changed, 9, self.size)

    def test_extended_put_candidate_is_bound_to_the_same_request(self):
        self.coverage()
        self.stats['requests']['9']['paths'].clear()
        self.observe(opcode=19, flags=1, length=12, path=b'firmware.bin')
        self.assertEqual(smoke.check_ftp_blocks(self.stats, 9, self.size), '9')
        # With the PIN after the options.
        self.observe(opcode=19, flags=1, length=16, path=b'firmware.bin')
        self.assertEqual(smoke.check_ftp_blocks(self.stats, 9, self.size), '9')

    def test_wrong_endpoints_do_not_provide_coverage(self):
        for field in ('source', 'destination', 'dport'):
            with self.subTest(field=field):
                self.setUp()
                self.header[field] += 1
                self.coverage()
                with self.assertRaises(AssertionError):
                    smoke.check_ftp_blocks(self.stats, 9, self.size)

    def test_truncated_protocol_block_is_retained_as_malformed(self):
        self.coverage()
        payload = b'\x01\x0a\x00\x00' + (9).to_bytes(4, 'big')
        ftp_link.observe_ftp(self.stats, self.blocks, self.header, payload)
        with self.assertRaises(AssertionError):
            smoke.check_ftp_blocks(self.stats, 9, self.size)

    def test_completed_client_status_is_independent_of_bridge_coverage(self):
        source = Mock()
        source.command.side_effect = lambda command, pattern: re.search(
            pattern, 'FTP client request 9: idle bytes 131089/131089 rate 1200 B/s last_error 0\r\n')
        self.assertEqual(smoke.completed_ftp_request(source, self.size), 9)
        self.assertEqual(source.command.call_args.args[0], 'ftp status client')

    def test_invalid_or_incomplete_client_status_is_rejected(self):
        good = 'FTP client request 9: idle bytes 131089/131089 rate 1200 B/s last_error 0\r\n'
        for text in (good.replace('request 9', 'request 0'), good.replace('idle', 'active'),
                     good.replace('131089/', '131088/'), good.replace('/131089', '/131090'),
                     good.replace('last_error 0', 'last_error -5')):
            with self.subTest(text=text), self.assertRaises(AssertionError):
                source = Mock()
                source.command.side_effect = lambda command, pattern, text=text: re.search(pattern, text)
                smoke.completed_ftp_request(source, self.size)


class ReconnectionPing(unittest.TestCase):
    def test_one_lost_ping_requires_a_subsequent_success(self):
        source = Mock()
        source.command.side_effect = [['csp ping: node 16 did not answer'], ['CSP ping 16: success']]
        self.assertEqual(smoke.reconnection_ping(source), 2)
        self.assertEqual(source.command.call_count, 2)

    def test_persistent_unreachability_fails_after_three_transactions(self):
        source = Mock()
        source.command.return_value = ['csp ping: node 16 did not answer']
        with self.assertRaises(AssertionError):
            smoke.reconnection_ping(source)
        self.assertEqual(source.command.call_count, 3)

    def test_a_missing_shell_response_fails_without_more_commands(self):
        source = Mock()
        source.command.side_effect = AssertionError('missing shell response')
        with self.assertRaisesRegex(AssertionError, 'missing shell response'):
            smoke.reconnection_ping(source)
        self.assertEqual(source.command.call_count, 1)


class InterruptedEvidence(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        self.flash = self.work / 'flash.bin'
        self.geometry = dict(size=128, start=32, end=96, offset=48, sector=16,
                             guards=[(0, 32), (96, 112)])
        self.baseline = smoke.seed_flash(self.flash, self.geometry)
        self.expected = b'\xff' * 16 + self.baseline[48:96]
        data = bytearray(self.baseline)
        data[32:96] = self.expected
        self.flash.write_bytes(data)

    def compare(self):
        return smoke.compare_flash(self.flash, self.baseline, self.geometry,
                                   self.expected, self.work, 'interrupted')

    def test_exact_partial_erase_and_legitimate_store_changes(self):
        data = bytearray(self.flash.read_bytes())
        data[112:] = b'\x00' * 16
        self.flash.write_bytes(data)
        self.assertTrue(self.compare()['guards_unchanged'])
        self.assertEqual((self.work / 'flash-interrupted.bin').read_bytes(), data)

    def test_guard_corruption_fails_and_keeps_snapshot(self):
        for offset in (0, 31, 96, 111):
            with self.subTest(offset=offset):
                data = bytearray(self.baseline)
                data[32:96] = self.expected
                data[offset] ^= 1
                self.flash.write_bytes(data)
                with self.assertRaisesRegex(AssertionError, 'guard changed'):
                    self.compare()
                self.assertEqual((self.work / 'flash-interrupted.bin').read_bytes(), data)

    def test_wrong_erase_extent_and_prefix_corruption_fail(self):
        for offset in (32, 47, 48, 95):
            with self.subTest(offset=offset):
                data = bytearray(self.baseline)
                data[32:96] = self.expected
                data[offset] ^= 1
                self.flash.write_bytes(data)
                with self.assertRaisesRegex(AssertionError, 'secondary slot differs'):
                    self.compare()

    def test_short_flash_fails(self):
        self.flash.write_bytes(self.flash.read_bytes()[:-1])
        with self.assertRaisesRegex(AssertionError, 'Flash size changed'):
            self.compare()

    def node(self):
        node = NativeNode('/unused', self.work)
        node.log = self.work / 'node.log'
        node.log.write_text('@READY old\n@SERVICES ok failures=0\nuart_1 connected to pseudotty: old\n')
        node.process = Mock()
        node.process.poll.return_value = None
        return node

    def test_stale_startup_does_not_establish_restart(self):
        node = self.node()
        offset = len(node.log.read_text())
        with node.log.open('a') as log:
            log.write('@HIL_CUT erase offset=4096\n')
        with self.assertRaisesRegex(AssertionError, 'missing @READY'):
            node.wait('@READY ', offset, timeout=.01)
        with node.log.open('a') as log:
            log.write('@READY new\n')
        self.assertEqual(node.wait('@READY new', offset)[0], '@READY new')

    def test_sender_stopped_before_lite_reset(self):
        target = self.node()
        target.process.poll.return_value = 1  # Bound the test if early termination regresses.
        target.command = Mock()
        source = Mock(log=self.work / 'sender.log')
        source.log.write_text('Upload stopped (-116)\n')
        source.send.return_value = 0
        with self.assertRaisesRegex(AssertionError, r'before reset.*Upload stopped .*116'):
            smoke.interrupt_upload(source, target, 'lite', self.work / 'candidate.bin',
                                   'write-16', self.geometry, self.baseline, self.work, Mock())
        source.command.assert_called_once_with('param set fwu_lite_timeout_ms 2000',
                                               r'fwu_lite_timeout_ms = 2000\b')
        source.wait.assert_not_called()

    def test_checkpoint_already_logged_wins_over_sender_stop(self):
        node = self.node()
        offset = len(node.log.read_text())
        with node.log.open('a') as log:
            log.write('@HIL_CUT write offset=65536\n')
        self.assertEqual(node.wait(r'offset=(\d+)', offset, abort=lambda: 'stopped')[1], '65536')

    def ftp_interruption(self):
        node = self.node()
        path = self.work / 'candidate.bin'
        path.write_bytes(bytes(range(32)))
        target = Mock(log=node.log, flash=self.flash)
        observations = iter(('@HIL_CUT write offset=16\n', 'native_sim_reboot: Restarting process.',
                             '@READY new', '@SERVICES ok failures=0',
                             'uart_1 connected to pseudotty: /dev/pts/1'))
        target.wait.side_effect = lambda pattern, *args, **kwargs: re.search(pattern, next(observations))
        target.command.side_effect = [None, ['state: idle\nreceived: 0\nswap_scheduled: no']]
        source = Mock()
        source.send.return_value = 0
        outcome = ('FTP put 16 firmware.bin: outcome-unknown; reconcile image and boot status, '
                   'do not retry\n')
        source.wait.side_effect = lambda pattern, *args, **kwargs: re.search(pattern, outcome)
        with patch.object(smoke, 'stop'):
            return smoke.interrupt_upload(source, target, 'ftp', path, 'write-16', self.geometry,
                                          self.baseline, self.work, Mock())

    def test_unknown_ftp_outcome_still_requires_exact_partial_flash(self):
        data = bytearray(self.baseline)
        data[32:96] = b'\xff' * 64
        data[48:64] = bytes(range(16))
        self.flash.write_bytes(data)
        self.assertIn('outcome-unknown', self.ftp_interruption()['sender'])
        (self.work / 'interruption.json').unlink()
        data[63] ^= 1
        self.flash.write_bytes(data)
        with self.assertRaisesRegex(AssertionError, 'secondary slot differs'):
            self.ftp_interruption()
        self.assertFalse((self.work / 'interruption.json').exists())

    def test_only_a_refused_activation_counts_before_verify(self):
        receiving = 'state: receiving\ntransfer_id: 7\ngeneration: 2\nswap_scheduled: no\n'
        for response in ('Could not resolve this node\'s owned transfer (-116)\nImage activation failed (-116)',
                         'Image activation failed (-116)', 'Image activation outcome-unknown',
                         'Image activation refused: wrong pin', 'Node 16 activation accepted'):
            with self.subTest(response=response):
                source = Mock()
                source.command.side_effect = lambda _, pattern, response=response, **kw: re.search(pattern, response + '\n')
                target = Mock()
                target.command.return_value = [receiving]
                with self.assertRaisesRegex(AssertionError, 'premature activation'):
                    smoke.check_lite_refusal(source, target)
                source.command.assert_called_once()
        source = Mock()
        source.command.return_value = ['Image activation failed (-22)\n']
        target = Mock()
        target.command.side_effect = [[receiving], [receiving.replace('transfer_id: 7', 'transfer_id: 8')]]
        with self.assertRaisesRegex(AssertionError, 'changed the lite session'):
            smoke.check_lite_refusal(source, target)

    def test_lite_activation_is_sent_once_after_verify_even_with_unknown_outcome(self):
        path = self.work / 'candidate.bin'
        path.write_bytes(bytes(32))
        idle = ('state: idle\ntransfer_id: 0\ngeneration: 0\ntotal_size: 0\nreceived: 0\n'
                'committed: 0\nexpected_crc32: 00000000\nactual_crc32: 00000000\nswap_scheduled: no')
        receiving = 'state: receiving\ntransfer_id: 7\ngeneration: 2\nswap_scheduled: no\n'
        for outcome in ('Node 16 activation accepted; swap scheduled: no',
                        'Image activation outcome-unknown; reconcile'):
            with self.subTest(outcome=outcome):
                source = Mock()
                source.command.side_effect = [None, ['Upload complete'], None,
                                              ['Image activation failed (-22)\n'], None, [outcome]]
                target = Mock()
                target.command.side_effect = [[idle], [idle], ['', 'receiving', '32', '32'],
                                              [receiving], [receiving], None, None]
                _, before, unknown = smoke.lite_transfer(source, target, path, 32, False, lossy=True)
                self.assertEqual(before['transfer_id'], '7')
                self.assertEqual(unknown, 'outcome-unknown' in outcome)
                commands = [call.args[0] for call in source.command.call_args_list]
                self.assertEqual(commands[-4:], ['param set fwu_lite_timeout_ms 2000',
                                                 'fwu_lite flash 16 1234', 'fwu_lite validate 16',
                                                 'fwu_lite flash 16 1234'])
                self.assertEqual(target.command.call_args_list[-1].args[0], 'fwu_lite status')

    def test_wrong_or_missing_checkpoint_cannot_reach_recovery(self):
        for observation in ('@HIL_CUT erase offset=32\n', '@HIL_CUT write offset=16\n', None):
            with self.subTest(observation=observation):
                node = self.node()
                target = Mock(log=node.log)
                source = Mock()
                source.send.return_value = 0
                if observation is None:
                    target.wait.side_effect = AssertionError('missing checkpoint')
                else:
                    target.wait.return_value = re.search(
                        r'@HIL_CUT (erase|write) offset=(\d+)\n', observation)
                with patch.object(smoke, 'stop'), self.assertRaises(AssertionError):
                    smoke.interrupt_upload(source, target, 'ftp', self.work / 'candidate.bin',
                                           'erase-1', self.geometry, self.baseline, self.work, Mock())
                source.wait.assert_not_called()
                self.assertEqual(target.command.call_count, 1)


if __name__ == '__main__':
    unittest.main()
