#!/bin/bash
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

# Print the SIP ladder, Diameter exchange and policy-hook HTTP requests of a sandbox pcap.
# Usage: pcap_summary.sh file.pcap
# Ports: SIP 5061-5065 (sipp), 5075 (reg), 5080 (isc), 5081 (i2-msc), 5090 (term/S-CSCF stand-in);
#        Diameter 3868 (HSS/OCS peer) <-> 3869 (FreeSWITCH); hook HTTP 8088.
P="$1"; [ -f "$P" ] || { echo "usage: $0 file.pcap" >&2; exit 2; }
D=(); for p in 5061 5062 5063 5064 5065 5075 5080 5081 5090; do D+=(-d "udp.port==$p,sip"); done
D+=(-d tcp.port==3868,diameter -d tcp.port==3869,diameter -d tcp.port==8088,http)
echo "== SIP (time  src->dst  message  Call-ID[:8]  CSeq)"
tshark -r "$P" "${D[@]}" -Y sip -T fields -e frame.time_relative -e udp.srcport -e udp.dstport \
	-e sip.Method -e sip.Status-Line -e sip.Call-ID -e sip.CSeq 2>/dev/null |
	awk -F'\t' '{m=($4!=""?$4:$5); printf "%8.3f  %s->%s  %-28s %s  %s\n",$1,$2,$3,m,substr($6,1,8),$7}'
echo "== Diameter (time  app  cmd  R/A  CC-Request-Type  Result-Code)"
tshark -r "$P" "${D[@]}" -Y diameter -T fields -e frame.time_relative -e diameter.applicationId \
	-e diameter.cmd.code -e diameter.flags.request -e diameter.CC-Request-Type -e diameter.Result-Code 2>/dev/null |
	awk -F'\t' '{printf "%8.3f  app=%s cmd=%s %s cc-type=%s rc=%s\n",$1,$2,$3,($4==1?"REQ":"ANS"),$5,$6}'
echo "== Policy-hook HTTP (:8088)"
tshark -r "$P" "${D[@]}" -Y 'http.request or http.response' -T fields -e frame.time_relative -e http.request.method \
	-e http.response.code 2>/dev/null | awk -F'\t' '{printf "%8.3f  %s %s\n",$1,$2,$3}'
