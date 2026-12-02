# SPDX-License-Identifier: GPL-3.0-or-later
#
# mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
# Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

"""Shared test fixture loading -- not a test module itself (no test_ prefix)."""
import os

import xcap

FIXTURE_PATH = os.path.join(os.path.dirname(__file__), "..", "testdata", "protocolhermit_sample.xml")


def load_fixture():
    with open(FIXTURE_PATH, "rb") as f:
        return xcap.parse(f.read().decode("utf-8"))


def fixture_services():
    return xcap.find(load_fixture(), ".//xcap:MMTelServices")
