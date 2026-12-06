import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).with_name('gradle-network-retry.sh').resolve()

class GradleNetworkRetry(unittest.TestCase):
    def invoke(self, outcomes, start='google'):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'outcomes').write_text('\n'.join(outcomes) + '\n')
            (root / 'gradlew').write_text('''#!/bin/sh
printf '%s|%s\\n' "$KYTY_MAVEN_CENTRAL_ROUTE" "$*" >> calls
n=$(wc -l < calls)
outcome=$(sed -n "${n}p" outcomes)
case "$outcome" in
  success) exit 0;;
  429) echo 'Received status code 429 from server: Too Many Requests' >&2; exit 17;;
  503) echo 'Received status code 503 from server' >&2; exit 18;;
  timeout) echo 'Read timed out' >&2; exit 19;;
  test) echo 'ExampleTest > regression FAILED' >&2; exit 23;;
  *) echo 'Could not find method foo()' >&2; exit 24;;
esac
''')
            (root / 'sleep').write_text('#!/bin/sh\nexit 0\n')
            (root / 'gradlew').chmod(0o700)
            (root / 'sleep').chmod(0o700)
            env = dict(os.environ, PATH=str(root) + os.pathsep + os.environ['PATH'],
                       GITHUB_ENV=str(root / 'env'), KYTY_MAVEN_CENTRAL_ROUTE=start)
            run = subprocess.run(['bash', str(SCRIPT), '--no-daemon', 'help'], cwd=root,
                                 env=env, capture_output=True, text=True, timeout=10)
            calls = (root / 'calls').read_text().splitlines() if (root / 'calls').exists() else []
            saved = (root / 'env').read_text() if (root / 'env').exists() else ''
            return run.returncode, calls, saved

    def test_success(self):
        self.assertEqual(self.invoke(['success']), (0, ['google|--console=plain --no-daemon help'], 'KYTY_MAVEN_CENTRAL_ROUTE=google\n'))

    def test_429_switches_repository(self):
        rc, calls, saved = self.invoke(['429', 'success'], 'central')
        self.assertEqual(rc, 0)
        self.assertEqual([c.split('|')[0] for c in calls], ['central', 'google'])
        self.assertEqual(saved, 'KYTY_MAVEN_CENTRAL_ROUTE=google\n')

    def test_bounded_retry(self):
        rc, calls, saved = self.invoke(['429', '503', 'timeout'])
        self.assertEqual(rc, 19)
        self.assertEqual([c.split('|')[0] for c in calls], ['google', 'central', 'google'])
        self.assertEqual(saved, '')

    def test_test_failure_not_retried(self):
        rc, calls, saved = self.invoke(['test', 'success'])
        self.assertEqual((rc, len(calls), saved), (23, 1, ''))

    def test_configuration_failure_not_retried(self):
        rc, calls, saved = self.invoke(['config', 'success'])
        self.assertEqual((rc, len(calls), saved), (24, 1, ''))

    def test_invalid_route(self):
        self.assertEqual(self.invoke(['success'], 'invalid'), (2, [], ''))

if __name__ == '__main__':
    unittest.main()
