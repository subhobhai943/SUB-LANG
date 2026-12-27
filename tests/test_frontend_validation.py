#!/usr/bin/env python3
"""Known-answer tests for control-flow validation and delimited call syntax."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = '.exe' if os.name == 'nt' else ''


class FrontendValidation(unittest.TestCase):
    def check_source(self, source):
        return subprocess.run(
            [str(ROOT / ('sub' + EXE)), '--check', '--stdin', '--filename', 'validation.sb'],
            input=source, encoding="utf-8", capture_output=True, timeout=15,
        )

    def test_invalid_control_flow(self):
        cases = [
            ('break', "'break' is only valid"),
            ('continue', "'continue' is only valid"),
            ('return 42', "'return' is only valid"),
            ('if true { break }', "'break' is only valid"),
            ('while false {}\nbreak', "'break' is only valid"),
            ('for i in range(1) {}\ncontinue', "'continue' is only valid"),
            ('switch 1 { case 1: continue }', "'continue' is only valid"),
            ('switch 1 { case 1: break }\nbreak', "'break' is only valid"),
            ('while false { fn bad() { break } }', "'break' is only valid"),
            ('for i in range(1) { fn bad() { continue } }', "'continue' is only valid"),
            ('switch 1 { case 1: fn bad() { break } }', "'break' is only valid"),
        ]
        for source, message in cases:
            with self.subTest(source=source):
                result = self.check_source(source + '\n')
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(message, result.stderr)
                self.assertIn('--> validation.sb:', result.stderr)

    def test_valid_control_flow(self):
        cases = [
            'while false { continue\nbreak }',
            'do { continue } while false',
            'for i in range(1) { break }',
            'switch 1 { case 1: break }',
            'while false { switch 1 { case 1: continue } }',
            'fn f() { while true { return 1 } }',
            'while false { fn f() { while true { break } }\ncontinue }',
            'switch 1 { case 1: fn f() { return 1 }\nbreak }',
        ]
        for source in cases:
            with self.subTest(source=source):
                result = self.check_source(source + '\n')
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_range_arity_rejected_by_all_tools(self):
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / 'invalid.sb'
            for args in ('', '0, 6, 2', '0, 6, 2, 3'):
                source.write_text('for i in range(' + args + ') { println(i) }\n')
                for tool, options in [('subi', []), ('sub', ['python']), ('subc', ['-o', str(Path(td) / 'out')])]:
                    with self.subTest(args=args, tool=tool):
                        result = subprocess.run([str(ROOT / (tool + EXE)), str(source), *options],
                                                encoding="utf-8", capture_output=True, timeout=15)
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn('expects 1 or 2 arguments', result.stderr)
                self.assertFalse((Path(td) / 'invalid.py').exists())
                self.assertFalse((Path(td) / ('out' + EXE)).exists())

    def test_malformed_lists_still_rejected(self):
        for source in ('println(,)', 'println(1,,)', 'println(1; 2)',
                       'println(1\n2)', 'fn f(,) {}', 'fn f(a,,) {}',
                       'fn f(a; b) {}', 'fn f(a\nb) {}', 'println(1,', 'fn f(a,'):
            with self.subTest(source=source):
                self.assertNotEqual(self.check_source(source + '\n').returncode, 0)

    def test_multiline_known_output(self):
        result = subprocess.run(
            [str(ROOT / ('subi' + EXE)), str(ROOT / 'tests/conformance/29_multiline_calls.sb')],
            encoding="utf-8", capture_output=True, timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, '15\n42\n1\n2\n3\ndone\n')


if __name__ == '__main__':
    unittest.main()
