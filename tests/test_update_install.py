"""在临时目录用假系统命令验证 macOS 安装助手的替换和回退，不修改真实应用。"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'assets/updater/install-macos.sh'


class InstallTests(unittest.TestCase):
    def run_install(self, failure=''):
        with tempfile.TemporaryDirectory(prefix="velix test ' ") as temp:
            root = Path(temp)
            target = root / 'Installed Velix.app'
            payload = root / 'payload.app'
            work = root / 'work'
            work.mkdir()
            for app, marker in [(target, 'old'), (payload, 'new')]:
                exe = app / 'Contents/MacOS/Velix'
                exe.parent.mkdir(parents=True)
                exe.write_text(marker)
                exe.chmod(0o755)
            commands = root / 'bin'
            commands.mkdir()
            mocks = {
                'hdiutil': 'if [ "$1" = attach ]; then /bin/cp -R "$TEST_PAYLOAD" "${@: -1}/Velix.app"; fi',
                'codesign': '[ "$TEST_FAILURE" != verify ]',
                'ditto': '[ "$TEST_FAILURE" != copy ] && /bin/cp -R "$1" "$2"',
                'open': '[ "$TEST_FAILURE" != launch ] || [ "$(cat "$TEST_TARGET/Contents/MacOS/Velix")" = old ]',
                'osascript': 'exit 0',
                'mv': 'if [ "$TEST_FAILURE" = install ] && [[ "$1" == */.velix-update.*/Velix.app ]]; then exit 1; fi\n/bin/mv "$@"',
            }
            for name, content in mocks.items():
                path = commands / name
                path.write_text('#!/bin/bash\n' + content + '\n')
                path.chmod(0o755)
            env = dict(os.environ, PATH=str(commands) + ':' + os.environ['PATH'],
                       TEST_PAYLOAD=str(payload), TEST_TARGET=str(target), TEST_FAILURE=failure)
            result = subprocess.run(['bash', str(SCRIPT), str(root / 'package.dmg'), str(target),
                                     '2147483647', str(work)], env=env, timeout=10)
            self.assertEqual(result.returncode == 0, not failure)
            self.assertEqual((target / 'Contents/MacOS/Velix').read_text(), 'old' if failure else 'new')
            self.assertFalse(list(root.glob('.velix-update.*')))
            if not failure:
                backups = list(root.glob('.Velix-previous-*.app'))
                self.assertEqual(len(backups), 1)
                self.assertEqual((backups[0] / 'Contents/MacOS/Velix').read_text(), 'old')

    def test_install_and_retain_previous(self):
        self.run_install()

    def test_failures_restore_previous(self):
        for failure in ['verify', 'copy', 'install', 'launch']:
            with self.subTest(failure=failure):
                self.run_install(failure)


if __name__ == '__main__':
    unittest.main()
