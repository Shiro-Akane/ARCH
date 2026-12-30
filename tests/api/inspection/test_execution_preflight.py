"""Run preparation shares production resolution and never creates driver output."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ARCH, ROOT = (Path(p).resolve() for p in sys.argv[1:3])
del sys.argv[1:3]
BASE = (ROOT / 'simulation/Sod/Sod.par').read_text()


def edit(text, **values):
    lines = [line for line in text.splitlines()
             if line.split('#', 1)[0].split('=', 1)[0].strip() not in values]
    return '\n'.join(lines) + '\n' + ''.join(f'{key}={value}\n' for key, value in values.items())


class ExecutionPreflight(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='arch-run-preflight-')
        self.addCleanup(self.tmp.cleanup)
        self.cwd = Path(self.tmp.name)

    def call(self, text, code=0, case='Sod', command='--check-run'):
        payload = text.encode('utf-8')
        before = sorted(self.cwd.rglob('*'))
        process = subprocess.run([str(ARCH), command, case, '--config-stdin',
                                  '--request-id', 'run-preparation'], input=payload,
                                 capture_output=True, timeout=360, cwd=self.cwd,
                                 env=dict(os.environ, OMP_NUM_THREADS='1'))
        self.assertEqual(process.returncode, code, (process.stdout[-6000:], process.stderr))
        self.assertEqual(before, sorted(self.cwd.rglob('*')), 'query created an output file')
        out = json.loads(process.stdout)
        self.assertEqual(out['identity'], dict(caseId=case, requestId='run-preparation',
                                              configRevision=hashlib.sha256(payload).hexdigest()))
        if command == '--check-run':
            self.assertEqual((out['schemaVersion'], out['version'], out['kind']),
                             ('1.0', '1', 'execution-preflight'))
            self.assertEqual(out['execution'], dict(meshConstruction='not_executed', timeStepping='not_executed'))
            self.assertEqual(out['status'], 'ok' if code == 0 else 'error')
            self.assertIsInstance(out['diagnostics'], list)
            if code:
                self.assertIsNone(out['data'])
                self.assertTrue(any(d['severity'] == 'error' for d in out['diagnostics']))
        return out

    def test_cpu_and_exact_crlf_identity(self):
        for text in [BASE, BASE.replace('\n', '\r\n')]:
            out = self.call(text)
            self.assertEqual(out['data'], dict(requestedBackend='cpu', resolvedBackend='cpu',
                                              linearSolver='none', fallbackReason=''))

    def test_setup_validation_and_unknown_case(self):
        out = self.call(edit(BASE, rho_left=-1), 3)
        self.assertTrue(any('positive densities/pressures' in d['message'] for d in out['diagnostics']))
        self.call(BASE, 3, case='NoSuchRegisteredCase')

    def test_missing_boundary_callback_rejects_check_and_run_before_output(self):
        text = edit(BASE, x1l_boundary_type='user', out_dir='rejected-output', log_dir='rejected-logs')
        error = "no physical boundary callback registered for case 'Sod'"
        out = self.call(text, 3)
        self.assertTrue(any(error in d['message'] for d in out['diagnostics']))
        config = self.cwd / 'missing-boundary.par'
        config.write_text(text)
        process = subprocess.run([str(ARCH), 'Sod', str(config)], capture_output=True,
                                 text=True, timeout=10, cwd=self.cwd)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn(error, process.stderr)
        self.assertEqual(list(self.cwd.iterdir()), [config])

    def test_explicit_cuda_rejects_unavailable_device(self):
        text = edit(BASE, compute_backend='cuda', cuda_device=2147483647,
                    out_dir='invalid-device', log_dir='invalid-device-logs')
        out = self.call(text, 3)
        error = next(d for d in out['diagnostics'] if d['severity'] == 'error')
        if error['code'] == 'CUDA_NOT_BUILT':
            self.assertEqual(error['parameterKey'], 'compute_backend')
            self.assertEqual(error['remediation'], dict(option='ARCH_ENABLE_CUDA', value='ON'))
            self.assertIn('-DARCH_ENABLE_CUDA=ON', error['message'])
        else:
            self.assertEqual(error['code'], 'CUDA_RUNTIME_UNAVAILABLE')
            self.assertEqual(error['parameterKey'], 'cuda_device')
            self.assertIn('cuda_device', error['message'])
            self.assertNotIn('remediation', error)
        config = self.cwd / 'invalid-device.par'
        config.write_text(text)
        process = subprocess.run([str(ARCH), 'Sod', str(config)], cwd=self.cwd,
                                 capture_output=True, text=True, timeout=360,
                                 env=dict(os.environ, OMP_NUM_THREADS='1'))
        self.assertNotEqual(process.returncode, 0)
        self.assertIn(error['message'], process.stderr)
        self.assertFalse((self.cwd / 'invalid-device').exists())
        self.assertFalse((self.cwd / 'invalid-device-logs').exists())

    def test_successful_cli_runs_setup_once_then_opens_logs(self):
        text = edit(BASE, out_dir='accepted-output', log_dir='accepted-logs', tmax=0, plt_dt=-1)
        selected = self.call(text)['data']
        config = self.cwd / 'successful.par'
        config.write_text(text)
        process = subprocess.run([str(ARCH), 'Sod', str(config)], cwd=self.cwd,
                                 capture_output=True, text=True, timeout=90,
                                 env=dict(os.environ, OMP_NUM_THREADS='1'))
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(process.stdout.count('[Problem] Sod shock tube:'), 1)
        self.assertTrue((self.cwd / 'accepted-output').is_dir())
        logs = self.cwd / 'accepted-logs'
        log = (logs / 'Sod_log.dat').read_text()
        self.assertEqual(log.count('[Dispatch] Initializing System...'), 1)
        self.assertIn('[Main] Problem created: Sod', log)
        plan = dict(line.split('=', 1) for line in (logs / 'Sod_backend_plan.txt').read_text().splitlines())
        self.assertEqual(plan['resolved'], selected['resolvedBackend'])
        self.assertEqual(plan['requested'], selected['requestedBackend'])

    def test_auto_reports_cpu_reason(self):
        out = self.call(edit(BASE, compute_backend='auto', cuda_device=2147483647))
        self.assertEqual(out['data']['requestedBackend'], 'auto')
        self.assertEqual(out['data']['resolvedBackend'], 'cpu')
        self.assertTrue(out['data']['fallbackReason'])

    def test_inspection_does_not_check_run_backend(self):
        self.call(edit(BASE, compute_backend='cuda', cuda_device=2147483647),
                  command='--inspect-config')

    def test_initial_preview_keeps_cpu_contract(self):
        out = self.call(edit(BASE, compute_backend='cuda', cuda_device=2147483647),
                        command='--preview')
        self.assertEqual(out['status'], 'ok')

    def test_invalid_utf8_config_retains_exact_identity(self):
        payload = BASE.encode() + b'\n# invalid byte: \xff\n'
        process = subprocess.run([str(ARCH), '--check-run', 'Sod', '--config-stdin',
                                  '--request-id', 'invalid-config'], input=payload,
                                 capture_output=True, timeout=10, cwd=self.cwd)
        self.assertEqual(process.returncode, 3)
        out = json.loads(process.stdout)
        self.assertEqual(out['identity'], dict(caseId='Sod', requestId='invalid-config',
            configRevision=hashlib.sha256(payload).hexdigest()))
        self.assertIsNone(out['data'])

    # Windows creates wide-character argv; only POSIX exposes raw invalid bytes.
    if os.name == 'posix':
        def test_invalid_utf8_identifier_still_emits_json(self):
            process = subprocess.run([os.fsencode(ARCH), b'--check-run', b'\xff',
                                      b'--config-stdin', b'--request-id', b'valid-id'],
                                     input=b'', capture_output=True, timeout=10, cwd=self.cwd)
            self.assertEqual(process.returncode, 3)
            out = json.loads(process.stdout)
            self.assertEqual(out['identity'], dict(caseId='', requestId='valid-id',
                configRevision=hashlib.sha256(b'').hexdigest()))
            self.assertIsNone(out['data'])

    def test_missing_cli_input_has_error_envelope(self):
        process = subprocess.run([str(ARCH), '--check-run', 'Sod'], capture_output=True,
                                 timeout=10, cwd=self.cwd)
        self.assertEqual(process.returncode, 3)
        out = json.loads(process.stdout)
        self.assertEqual(out['kind'], 'execution-preflight')
        self.assertEqual(out['identity']['caseId'], 'Sod')
        self.assertIsNone(out['data'])


if __name__ == '__main__':
    unittest.main()
