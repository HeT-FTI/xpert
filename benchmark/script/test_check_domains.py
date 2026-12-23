import contextlib
import io
import subprocess
import unittest
from unittest.mock import patch

import check_domains


VALID = """\
BENCHMARK_START
MODULE|xpert|cases=2
UNIT|ns_per_call
REPEAT|rule|1
RESULT|rule|2
REPEAT|bayes|1
RESULT|bayes|3
BENCHMARK_END
"""


class CheckDomainsTest(unittest.TestCase):
    def setUp(self):
        patcher = patch.object(check_domains, "EXPECTED", {"rule", "bayes"})
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_complete_run_passes(self):
        self.assertEqual(check_domains.validate(VALID), [])

    def test_missing_and_duplicate_results_fail(self):
        self.assertTrue(check_domains.validate(VALID.replace("RESULT|bayes|3\n", "")))
        self.assertTrue(check_domains.validate(VALID + "RESULT|rule|2\n"))

    def test_failed_case_and_zero_repeats_fail(self):
        self.assertTrue(check_domains.validate(VALID + "CASE_ERROR| rule\n"))
        self.assertTrue(check_domains.validate(VALID.replace("REPEAT|rule|1", "REPEAT|rule|0")))

    def test_unexpected_unit_and_misordered_markers_fail(self):
        self.assertTrue(check_domains.validate(VALID + "UNIT|ms\n"))
        self.assertTrue(check_domains.validate(VALID.replace("BENCHMARK_START\n", "") + "BENCHMARK_START\n"))
        reversed_case = VALID.replace("REPEAT|rule|1\nRESULT|rule|2", "RESULT|rule|2\nREPEAT|rule|1")
        self.assertTrue(check_domains.validate(reversed_case))

    def test_nonzero_exit_fails_even_with_complete_output(self):
        result = subprocess.CompletedProcess(["benchmark"], 1, VALID, "")
        with (
            patch("sys.argv", ["check_domains.py", "--", "benchmark"]),
            patch.object(check_domains.subprocess, "run", return_value=result),
            contextlib.redirect_stdout(io.StringIO()),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            self.assertEqual(check_domains.main(), 1)


if __name__ == "__main__":
    unittest.main()
