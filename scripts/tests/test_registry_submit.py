import base64
import json
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS))

import submit_to_registry

# Linux refuses to start a process when one argument is longer than this (MAX_ARG_STRLEN, 32 pages).
MAX_ARG_STRLEN = 131072


class RegistryCommitTests(unittest.TestCase):
    def test_a_registry_larger_than_one_argument_is_sent_on_stdin(self):
        big = {"id": "other", "version": "1.0.0", "description": "x" * MAX_ARG_STRLEN, "platforms": {"linux-x86_64": {}}}
        entry = {"id": "csv-loader", "version": "1.0.0", "platforms": {"linux-x86_64": {"url": "u"}}}
        calls = []

        def run(argv, **kwargs):
            calls.append((argv, kwargs))
            return SimpleNamespace(stdout="abc\n", returncode=0)

        with mock.patch.object(submit_to_registry, "fetch_registry_json", return_value={"extensions": [big]}), \
                mock.patch.object(submit_to_registry.subprocess, "run", side_effect=run):
            submit_to_registry.create_registry_pr(entry)

        for argv, _ in calls:
            self.assertLess(max(len(a) for a in argv), MAX_ARG_STRLEN, argv[:4])

        (put,) = [(argv, kwargs) for argv, kwargs in calls if "PUT" in argv]
        body = json.loads(put[1]["input"])
        self.assertEqual(body["sha"], "abc")
        self.assertEqual(body["branch"], "update-csv-loader-1.0.0")
        committed = json.loads(base64.b64decode(body["content"]))
        self.assertEqual(sorted(e["id"] for e in committed["extensions"]), ["csv-loader", "other"])


if __name__ == "__main__":
    unittest.main()
