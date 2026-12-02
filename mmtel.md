# Technical Specification: mod_mmtel for FreeSWITCH MMTel/SCC AS

## 1. Overview
This document specifies the design and implementation plan for `mod_mmtel`, a stateful, high-performance FreeSWITCH C module. Operating strictly in the **Control Plane** (utilizing SIP `bypass_media=true`), `mod_mmtel` functions as an IMS MMTel AS and SCC AS. It consumes your custom `mod_diameter` API for Sh, Ro, and Rf interfaces and interfaces with Kamailio (acting as the S-CSCF) over the ISC interface. It orchestrates supplementary service logic, number normalization, MRFP interaction, and anchoring for Single Radio Voice Call Continuity (SRVCC).

---

## 2. Structural Architecture & Inter-Module Interaction

`mod_mmtel` sits atop the FreeSWITCH Core state machine, acting as the centralized repository of MMTel business logic while treating `mod_diameter` as an asynchronous south-bound infrastructure layer.

```
                  +-----------------------------------------+
                  |            Kamailio S-CSCF              |
                  +-----------------------------------------+
                                       │
                                       │ ISC Interface (SIP/SDP)
                                       ▼
                  +-----------------------------------------+
                  |         FreeSWITCH mod_sofia            |
                  +-----------------------------------------+
                                       │
                                       ▼ Native Channel Events
+---------------------------------------------------------------------------+
|                                mod_mmtel                                  |
|                                                                           |
|   +-------------------+  +-------------------+  +---------------------+   |
|   |  Service Engine   |  | Normalization/LNP |  |  Media Orchestrator |   |
|   | (TS 24.173 Logic) |  | (E.164 Engine)    |  | (H.248 / SIP-MRFP)  |   |
|   +-------------------+  +-------------------+  +---------------------+   |
|     │                      │                      │                       |
|     │ Internal API Call    │ Dialplan Hooks       │ re-INVITE (Early Media)
|     ▼                      ▼                      ▼                       |
+---------------------------------------------------------------------------+
      │
      │ mod_diameter API Triggers (Async)
      ▼
+---------------------------------------------------------------------------+
|                               mod_diameter                                |
+---------------------------------------------------------------------------+
      │                                             │
      ▼ Sh (Diameter)                               ▼ Ro / Rf (Diameter)
+---------------------------+                 +-----------------------------+
|     Home Subscriber       |                 |  Charging Systems (OCS/CDF) |
|      Server (HSS)         |                 +-----------------------------+
+---------------------------+
```

---

## 3. Core Engine Functional Blocks

### 3.1 Initial Filter Criteria (iFC) Execution & Profile Caching
When Kamailio routes a session over the ISC interface based on iFC, `mod_mmtel` intercepts the call execution loop at the `routing` state.
* **Profile Acquisition:** `mod_mmtel` fires an asynchronous event to `mod_diameter` requesting an Sh **User-Data-Request (UDR)** for the subscriber identity parsed from the `P-Asserted-Identity` header.
* **MMTel Service Profile Parsing:** The returned XML document (conforming to TS 29.328 schemas) contains the subscriber's active supplementary service settings (e.g., active forwarding targets, barring rules). `mod_mmtel` parses this data into a highly efficient session structure (`mmtel_session_profile_t`).

### 3.2 Number Normalization & Global Routing
Before evaluating supplementary services or launching outbound paths, incoming strings must be normalized according to international numbering rules (TS 22.173 / TS 24.229).
* **TEL URI & SIP URI Parsing:** `mod_mmtel` converts dialled digits into globally unique **E.164** formats.
* **Context Analysis:** Reads local routing parameters to transform local numbers (e.g., short codes, operator calls) into full public configurations using standard regex engines or fast prefix-tree lookups.
* **ENUM Queries:** Integrates asynchronous ENUM lookups if required by the operator to resolve a Tel URI into an infrastructure-routable SIP URI.

### 3.3 Media Orchestration: MRFP Integration for RBT and Announcements
Per 3GPP specs, the MMTel AS must not anchor user media natively unless rendering specific in-band processing. It acts as an **MRFC** (Media Resource Function Controller) to command an external **MRFP** (Media Resource Function Processor / e.g., an independent FreeSWITCH media cluster or dedicated H.248 engine).
* **Default State (Bypass):** Media passes end-to-end via Kamailio/RTPEngine without touching FreeSWITCH.
* **Early Media Announcements & Network Ringing:**
  1. When an announcement (e.g., "The number is busy") or customized Local Ringback Tone (LBT) is required, `mod_mmtel` pauses the call bridge.
  2. It generates an outbound SIP `INVITE` towards the MRFP pool, negotiating an SDP offer.
  3. It sends a `183 Session Progress` containing the MRFP's SDP parameters upstream to the originating UE, enabling asymmetric early media.
  4. Once the announcement completes, `mod_mmtel` drops the MRFP leg and sends a new re-INVITE to re-establish the end-to-end user-plane media bypass path.

---

## 4. 3GPP MMTel Supplementary Services Matrix

`mod_mmtel` exposes explicit handlers for the **TS 24.6xx** service ecosystem, invoking billing updates over `mod_diameter` (Ro for immediate credit authorization, Rf for final event tracking):

| Service Block | 3GPP Specification | Implementation Mechanism in `mod_mmtel` |
| :--- | :--- | :--- |
| **OIP / OIR** | TS 24.607 | Analyzes `P-Asserted-Identity`. If the caller profile mandates Identity Restriction (`OIR`), the module strips or replaces the display names and sets the `Privacy: id` header before egress routing. |
| **TIP / TIR** | TS 24.608 | Operates exactly like OIP/OIR but acts on the backward 200 OK responses to conceal or validate the true connected-party identity. |
| **CDIV (Forwarding)** | TS 24.604 | If an Sh lookup indicates active Call Forwarding (CFU/CFB/CFNR), or an outbound leg returns a `486 Busy` or `408 Timeout`, `mod_mmtel` catches the failure state, updates the SIP `History-Info` headers, adjusts Ro charging structures, and alters the target destination. |
| **ACR / CB** | TS 24.611 | Intercepts incoming requests. Blocks session setup immediately if the caller identity is private and Anonymous Communication Rejection (ACR) is enabled, or if the number matches an active Outgoing/Incoming Barring rule. Triggers an MRFP announcement leg. |
| **CW (Waiting)** | TS 24.615 | If a user is active in a session and a new call arrives, `mod_mmtel` reads the service status. Instead of sending a `486 Busy`, it sends an alerting `180 Ringing` containing a custom `Alert-Info` header indicating Call Waiting to the UE. |
| **CONF (Multi-party)**| TS 24.605 | When an ad-hoc conference is instantiated, `mod_mmtel` steps out of bypass mode. It routes all participants to an MRFP conference room, mixing the media streams externally while managing individual participant signaling legs. |
| **ECT (Transfer)** | TS 24.629 | Processes explicit SIP `REFER` frames. Validates access rights, sets up the new cross-leg dialogs, and securely binds the transferred parties without interrupting the primary charging session. |
| **MWI** | TS 24.606 | Generates out-of-dialog SIP `NOTIFY` requests containing `application/simple-message-summary` payloads to prompt the UE when voicemail states change. |
| **AoC** | TS 24.647 | Consumes charging rates provided by the `mod_diameter` Ro interface response and injects inline `Info-Package` or specialized charging headers to display real-time call cost metrics on the handset. |

---

## 5. SCC AS & SRVCC (Single Radio Voice Call Continuity) Architecture

To enable Seamless Voice Call Continuity (TS 23.237 / TS 24.237), `mod_mmtel` implements a distinct component functioning as a **Service Centralization and Continuity Application Server (SCC AS)**.

### 5.1 Remote Leg Anchoring
For users flagged as SRVCC-eligible via Sh user profiles, `mod_mmtel` acts as a strict Back-to-Back User Agent (B2BUA) rather than a loose proxy. It maintains two tightly coupled, distinct dialog loops:
1. **Access Leg:** The signaling channel linking the AS to the subscriber over the current network (e.g., LTE/VoLTE).
2. **Remote Leg:** The signaling channel linking the AS to the core network and the distant party.

### 5.2 Handover Execution Flow (LTE to 2G/3G CS Domain)
When a mobile device moves out of 4G/5G coverage, the network triggers an SRVCC handover to the CS domain.

```
UE (Originating)           MME/MSC Server            mod_mmtel (SCC AS)         Remote Party
   │                            │                             │                       │
   │◄========= VoLTE Session Running (Anchored at AS) =======►│                       │
   │                            │                             │                       │
   │───[Low 4G Signal]─────────►│                             │                       │
   :                            │─── SIP INVITE (STN-SR) ────►│                       │
   :                            │    Target: Session Transfer │                       │
   :                            │    Number                   │                       │
   :                            │                             │                       │
   :                            │                             │─── SIP re-INVITE ────►│
   :                            │                             │    (Update SDP to     │
   :                            │                             │     CS Media GW)      │
   :                            │                             │◄─── 200 OK ───────────│
   :                            │◄─── 200 OK ─────────────────│                       │
   │◄========= CS Voice Session Established via MGW ==========►│                       │
   │                            │                             │                       │
   │                             ───[Tear down old 4G leg]───►│                       │
```

1. **STN-SR Routing:** The MSC Server serving the target 2G/3G network issues a standard SIP `INVITE` directed to the **Session Transfer Number for SRVCC (STN-SR)**, which Kamailio routes to `mod_mmtel`.
2. **Dialog Identification:** `mod_mmtel` catches the target STN-SR, extracts the subscriber's identity, and identifies the currently active 4G Access Leg inside its runtime state table.
3. **Leg Swapping (The Asynchronous Switch):**
   * The module sends a non-blocking `re-INVITE` down the **Remote Leg** to the distant party. This updates the remote user-plane destination to target the Media Gateway (CS-MGW) deployed by the target 2G/3G network.
   * Media parameters are adjusted instantly without dropping the session context.
4. **Access Leg Tear Down:** Once the CS domain connection acknowledges success with a `200 OK`, `mod_mmtel` drops the old, failing 4G LTE Access Leg by dispatching an outbound `BYE`.

---

## 6. Development Milestones & Implementation Blueprint

### Phase 1: Engine Initialization & Number Normalization Engine
* Register the core `mod_mmtel` initialization hooks within the FreeSWITCH runtime ecosystem.
* Write the E.164 normalization logic using optimized native C regular expressions.
* Create unit test suites validating string formatting and conversion parameters.

### Phase 2: Inter-Module Sh Mapping & Profile Caching
* Write the C state handlers that bind `mod_mmtel` variables to the outbound API exposed by `mod_diameter`.
* Implement the thread-safe `mmtel_session_profile_t` structure. 
* Parse incoming Sh XML payloads using the native `switch_xml_t` engine, mapping values directly to supplementary service toggle switches.

### Phase 3: Supplementary Service Implementation (CDIV, OIP/OIR, Barring)
* Develop the session state logic handling Caller ID blocking and privacy injection.
* Implement call state conditional branches (e.g., routing failures, busy status verification) to actuate Call Forwarding loops.
* Wire charging triggers into your `mod_diameter` Ro interface hook to check real-time account balances before initiating forwarding loops.

### Phase 4: MRFC Capabilities & SCC AS/SRVCC Development
* Implement the SIP `183 Session Progress` early media generation logic to support asymmetric MRFP ringback tones and network audio notifications.
* Build the state architecture required to manage decoupled Access and Remote dialog legs.
* Develop the STN-SR string mapping parser and execution routines needed to swap session media vectors dynamically during an SRVCC handover.
* Integrate full Rf offline charging event recording to finalize billing records upon session termination.

## 8. High-Availability (HA) Clustered Architecture

To support horizontal scaling where Kamailio distributes traffic across a pool of FreeSWITCH nodes, `mod_mmtel` must decouple transient call state from persistent subscriber state. Subsequent calls from the same subscriber must be able to hit any FreeSWITCH node in the cluster seamlessly.

### 8.1 Distributed State Management (The Cache Layer)
The FreeSWITCH core memory pool handles the real-time SIP dialog state for an active call. However, MMTel subscriber profiles and registration states must NOT be held exclusively in the local RAM of a single node. 
* **Redis Cluster Integration:** `mod_mmtel` will integrate a non-blocking Redis client (e.g., `hiredis` with `libevent` or FreeSWITCH's native event loop).
* **Profile Caching Strategy:** When Node A pulls an Sh profile for a subscriber, it writes the serialized `mmtel_session_profile_t` to the Redis cluster with a Time-To-Live (TTL). If the next call hits Node B, Node B reads the profile instantly from Redis (sub-millisecond latency) instead of triggering a new Sh User-Data-Request (UDR) to the HSS, saving network overhead.

### 8.2 SIP Load Balancing (Kamailio's Role)
Kamailio sits in front of the FreeSWITCH cluster acting as the S-CSCF (or bridging the ISC interface).
* Kamailio uses the `dispatcher` module to load-balance initial `INVITE` requests across the FreeSWITCH pool using algorithms like Round-Robin, Call-Load, or Hash-based routing.
* Because `mod_mmtel` shares subscriber state via Redis, strict session-affinity (sticky routing) is **not** required for standard MMTel features, allowing true elastic scaling.

---

## 9. Third-Party Registration (Registration State Awareness)

In IMS (TS 24.229), the AS needs to know if a user is currently registered to the network before attempting to terminate a call to them, or to apply specific offline/unregistered forwarding rules (CFNRc).

### 9.1 SIP REGISTER Ingestion
`mod_mmtel` must implement a SIP `REGISTER` event handler. 
1. When a user registers, the S-CSCF (Kamailio) performs the authentication.
2. Based on the Initial Filter Criteria (iFC), the S-CSCF sends a **Third-Party SIP REGISTER** request over the ISC interface to the MMTel AS.
3. `mod_mmtel` parses this request. It extracts the Contact header, the GRUU (Globally Routable User Agent URI), and the expiration time.

### 9.2 Registration State Storage
1. `mod_mmtel` serializes this registration data and writes it to the shared Redis cluster:
   * `Key: reg:impu:sip:user@domain.com`
   * `Value: { "state": "registered", "contact": "...", "expires": 1690000000, "scscf_uri": "sip:kamailio.core.net" }`
2. `mod_mmtel` responds to Kamailio with a `200 OK`.
3. If a call arrives for this user at *any* FreeSWITCH node in the cluster, the node queries Redis. If the user is registered, it routes the call toward the S-CSCF for termination. If unregistered, it executes the "Call Forwarding on Not Reachable" (CFNRc) logic or routes to the MRFP for an announcement.

---

## 10. IMS Numbering & Identity Management

A telco-grade MMTel AS must support the complex identity structures defined in 3GPP TS 23.228 and TS 29.328. `mod_mmtel` will implement a dedicated Identity Resolution Engine.

### 10.1 IMPI and IMPU Handling
* **IMPI (IP Multimedia Private Identity):** The secret, hardware-tied identity (e.g., SIM card IMSI). Used for authentication. `mod_mmtel` generally does not route based on IMPI, but must store it if provided in the Sh profile for billing correlation (Ro/Rf).
* **IMPU (IP Multimedia Public Identity):** The public address (SIP URI or TEL URI). A single IMPI can have multiple IMPUs (e.g., a business number and a personal number on the same phone).
* **Implicit Registration Sets:** When the AS receives a Third-Party `REGISTER` for one IMPU, the Sh profile or the SIP `P-Associated-URI` header will indicate other IMPUs that share the same registration state. `mod_mmtel` must update the Redis cluster to mark all implicitly registered IMPUs as active.

### 10.2 Wildcard IMPU Support
Enterprise SIP trunks and PBXs use Wildcard IMPUs (e.g., `sip:+1212555*@domain.com`).
* **Storage:** When parsing the Sh XML profile, `mod_mmtel` identifies wildcard indicators.
* **Regex Engine Hook:** During inbound call processing, `mod_mmtel` extracts the `Request-URI`. It runs a fast C-based regex engine (like PCRE, which is native to FreeSWITCH) against the cached Wildcard IMPUs to find a match.
* **Alias Routeing Indicator:** Ensures that calls to a specific number falling within a wildcard range are treated under the enterprise's unified billing and supplementary service profile.

### 10.3 Number Normalization & Formatting (E.164)
To ensure supplementary services (like Call Barring) trigger correctly regardless of how the user dials the number, `mod_mmtel` forces strict normalization before executing service logic.
* **Global format conversion:** Automatically converts local dialing (e.g., `020 7946 0000` in the UK) into global E.164 format (`+442079460000`).
* **Tel URI to SIP URI Mapping:** Translates `tel:+1234567890` into `sip:+1234567890@ims.operator.com;user=phone`.
* **Handling `rn` (Routing Number) and `npdi` (Number Portability):** Parses these specific SIP URI parameters to ensure ported numbers are routed correctly and billing records reflect the ported destination.

---

## 11. Module Scalability Check-list (C-Code Guidelines)

To ensure `mod_mmtel` does not become a bottleneck in the FreeSWITCH cluster:
1. **No Blocking DB Calls:** All Redis queries and Diameter requests must use asynchronous callbacks. If a Redis query is made, the FreeSWITCH thread is parked (`CS_HIBERNATE`) and woken up when the data is ready.
2. **Lockless Data Structures:** When caching frequently used routing trees (like internal normalization rules) in local RAM, use Read-Copy-Update (RCU) mechanisms or FreeSWITCH's `switch_core_hash` with read/write locks heavily biased toward read performance.
3. **Pipelining:** Use Redis pipelining when writing bulk updates (e.g., updating an Implicit Registration Set containing 50 numbers) to reduce network RTT.

## 12. Regulatory & Security Compliance (Carrier Mandatory)

Commercial telecom networks legally require features for emergency routing and state security. `mod_mmtel` must implement these strictly to pass operator acceptance testing.

### 12.1 Lawful Interception (LI) - TS 33.107 / TS 33.108
`mod_mmtel` must integrate with the operator's Lawful Interception Gateway (LIG) without alerting the targeted user.
* **X-Interfaces Integration:** The module must support the X1 (Admin), X2 (IRI - Intercept Related Information), and X3 (CC - Content of Communication) interfaces.
* **Control Plane Replication (IRI):** If an interception warrant is active (checked via the subscriber's private profile), `mod_mmtel` must silently mirror all SIP signaling events (INVITE, BYE, Supplementary Service changes) over a secure IPsec tunnel to the LIG.
* **User Plane Bypass Override:** For targeted users, `mod_mmtel` drops `bypass_media=true`. It anchors the media dynamically to replicate the RTP stream to the LIG (X3 interface) before bridging it end-to-end.

### 12.2 Emergency Services (VoLTE E911 / eCall) - TS 23.167
While Kamailio (E-CSCF) handles core emergency routing, the MMTel AS must support priority sessions.
* **Resource Preemption (MPS):** Supports Multimedia Priority Service (MPS). If the SIP header `Resource-Priority` is present, `mod_mmtel` must place the session at the front of the processing queue and bypass standard barring rules (e.g., OCB).
* **Anonymous Emergency Call Handling:** Must allow unauthenticated users (e.g., SIM-less VoLTE calls) to establish emergency sessions without triggering standard Sh/Ro lookups.

---

## 13. Advanced Mobility & Multi-Device Ecosystems

Modern users expect a single number to ring across their smartphone, smartwatch, and tablet simultaneously (e.g., Apple Watch cellular plans). Commercial MMTel nodes handle this natively.

### 13.1 Multi-Device Forking (Shared Number)
* **Parallel Ringing State Machine:** When an inbound call arrives for a single IMPU (Public Identity) mapped to multiple registered physical devices (Contact URIs), `mod_mmtel` executes parallel SIP forking.
* **Dialog State Synchronization:** If the user answers on their smartwatch, `mod_mmtel` immediately sends SIP `CANCEL` requests (with `Reason: SIP;cause=200;text="Call completed elsewhere"`) to the smartphone and tablet to clear the missed call notifications natively.

### 13.2 Roaming Architecture (LBO & RAVEL)
To support optimal media routing when users roam into foreign networks (VPLMN):
* **Transit Routing Function (TRF):** `mod_mmtel` must parse roaming headers (`P-Visited-Network-ID`). If optimal routing is required, the AS modifies the session to ensure media does not trombon back to the Home Network unnecessarily, saving transit bandwidth costs.

---

## 14. Value-Added Services (VAS) & Revenue Protection

### 14.1 STIR/SHAKEN & Nuisance Call Blocking (Robocall Mitigation)
To meet modern FCC and international anti-spam mandates:
* **Identity Verification:** `mod_mmtel` acts as the Authentication Service (STI-AS) or Verification Service (STI-VS). It reads the `Identity` and `Date` SIP headers, validates the cryptographic token using external certificate caches (via an asynchronous HTTP/REST call), and passes the verification result (`verstat`) to the handset.
* **Dynamic Analytics Routing:** Routes calls flagged as "Spam Likely" directly to MRFP voicemail without ringing the user's device, based on analytics thresholds stored in Redis.

### 14.2 Personalized Ringback Tones (PRBT)
A major revenue driver in Asian and Middle Eastern markets (ProtocolHermit/ZTE strength).
* **Pre-Answer Media Injection:** Instead of a standard `180 Ringing`, `mod_mmtel` queries the called party's Sh profile for a PRBT media code.
* **MRFP Orchestration:** It bridges the caller to the MRFP via early media (`183 Session Progress`), plays the specific music/advertisement track, and seamlessly cuts over to the user-plane media once a `200 OK` is received from the called party.

---

## 15. Legacy Network Interworking (IM-SSF)

Operators migrating from 3G to 4G/5G often maintain legacy intelligent network (IN) billing systems that do not speak Diameter Ro.
* **CAMEL/INAP Wrapper:** While `mod_diameter` handles modern billing, `mod_mmtel` should expose an internal event hook for an **IP Multimedia Service Switching Function (IM-SSF)**. This allows a parallel module to translate MMTel SIP events into legacy MAP/CAP/INAP SS7 messages via SIGTRAN, allowing the operator to keep their legacy prepaid charging systems active while deploying VoLTE.

---

## 16. Geo-Redundancy & Disaster Recovery (DR)

Building on the HA architecture in Section 8, commercial nodes guarantee 99.999% uptime across geographic failures.
* **Cross-Datacenter State Replication:** Active calls in routing state and third-party registration sets in Redis must be asynchronously replicated to a DR site.
* **Split-Brain SIP Handling:** If the ISC link between the primary S-CSCF and the primary FreeSWITCH cluster fails, Kamailio routes to the secondary datacenter. `mod_mmtel` at the DR site must be able to read the replicated Redis cache, reconstruct the SIP dialog state, and seamlessly take over mid-call supplementary service events (like Call Waiting or Transfer) without dropping the underlying media path.
