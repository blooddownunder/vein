"""Check Xcode simulator selection and teardown without touching a developer's devices."""
import json
import subprocess
import unittest
from unittest.mock import patch

import simulator


class SimulatorTests(unittest.TestCase):
    def setUp(self):
        self.runtime = "com.apple.CoreSimulator.SimRuntime.iOS-26-3"
        self.type = "com.apple.CoreSimulator.SimDeviceType.iPhone-17"
        self.inventory = {
            "devices": {},
            "runtimes": [
                {"identifier": self.runtime, "version": "26.3", "isAvailable": True,
                 "supportedDeviceTypes": [{"identifier": "com.apple.CoreSimulator.SimDeviceType.iPad-Air"},
                                          {"identifier": self.type}]},
                {"identifier": "com.apple.CoreSimulator.SimRuntime.iOS-26-4", "version": "26.4", "isAvailable": False,
                 "supportedDeviceTypes": [{"identifier": self.type}]},
            ],
        }

    def test_runtime_without_existing_phones(self):
        self.assertEqual(simulator.iphone(self.inventory), (self.type, self.runtime))
        self.inventory["runtimes"][0].pop("supportedDeviceTypes")
        with self.assertRaisesRegex(RuntimeError, "iOS 26"):
            simulator.iphone(self.inventory)

    def test_failed_build_deletes_only_new_phone(self):
        model = "com.apple.CoreSimulator.SimDeviceType.iPhone-16"
        self.inventory["devices"][self.runtime] = [
            {"name": "Personal", "deviceTypeIdentifier": model, "isAvailable": True, "udid": "personal"},
        ]
        new = "1F1812E2-0D3C-445C-AD80-CEAD1C82D9AA"
        with patch.object(subprocess, "check_output", side_effect=[json.dumps(self.inventory), new]) as output, \
             patch.object(subprocess, "run", side_effect=[subprocess.CalledProcessError(1, "xcodebuild"), None, None]) as run:
            with self.assertRaises(subprocess.CalledProcessError):
                simulator.simulator("display", ["xcodebuild"])
        self.assertEqual(output.call_args.args[0], ["xcrun", "simctl", "create", "Vein pairing test", model, self.runtime])
        build, shutdown, delete = [c.args[0] for c in run.call_args_list]
        self.assertIn(f"platform=iOS Simulator,id={new}", build)
        self.assertEqual(shutdown, ["xcrun", "simctl", "shutdown", new])
        self.assertEqual(delete, ["xcrun", "simctl", "delete", new])

    def test_stalled_boot_restarts_only_the_test_phone_before_pairing(self):
        new = "1F1812E2-0D3C-445C-AD80-CEAD1C82D9AA"
        boot = ["xcrun", "simctl", "bootstatus", new, "-b"]
        shutdown = ["xcrun", "simctl", "shutdown", new]
        for stuck in (False, True):
            first = subprocess.TimeoutExpired(boot, 600)
            retry = subprocess.TimeoutExpired(boot, 600) if stuck else None
            with self.subTest(stuck=stuck), \
                 patch.object(subprocess, "check_output", side_effect=[json.dumps(self.inventory), new]), \
                 patch.object(subprocess, "run", side_effect=[None, first, None, retry, None, None]) as run, \
                 patch.object(simulator, "run_viewer") as viewer:
                if stuck:
                    with self.assertRaises(subprocess.TimeoutExpired):
                        simulator.simulator("display", ["xcodebuild"])
                    viewer.assert_not_called()
                else:
                    simulator.simulator("display", ["xcodebuild"])
                    viewer.assert_called_once()
                self.assertEqual([c.args[0] for c in run.call_args_list[1:]],
                                 [boot, shutdown, boot, shutdown, ["xcrun", "simctl", "delete", new]])
                for call in (run.call_args_list[1], run.call_args_list[3]):
                    self.assertEqual(call.kwargs, {"check": True, "timeout": 600})
