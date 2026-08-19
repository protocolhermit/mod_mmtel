"""Shared test fixture loading -- not a test module itself (no test_ prefix)."""
import os

import xcap

FIXTURE_PATH = os.path.join(os.path.dirname(__file__), "..", "testdata", "huawei_sample.xml")


def load_fixture():
    with open(FIXTURE_PATH, "rb") as f:
        return xcap.parse(f.read().decode("utf-8"))


def fixture_services():
    return xcap.find(load_fixture(), ".//xcap:MMTelServices")
