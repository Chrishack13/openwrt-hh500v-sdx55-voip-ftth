# HH500V SDX55 FXS Post-Unanswered-Call Ring Lockup — Forensic Investigation

> **Σύντομη Ελληνική Περίληψη**
> Μετά από μία **αναπάντητη** εισερχόμενη κλήση (`CANCEL` / `200 OK` / `487 Request Terminated` / `ACK` + `NO CARRIER`), η αναλογική θύρα FXS (ή η ίδια η συσκευή) μένει σε κολλημένη κατάσταση: ο αριθμός του καλούντα A (`698****80`) παραμένει παγωμένος στην οθόνη του τηλεφώνου για 3+ λεπτά και οι επόμενες κλήσεις **δεν χτυπούν** — ακόμα και μετά από `AT+ZVOICETYPE=0,0 -> 0,1` (`regs=2 opt=1`). Όταν γίνει νέα κλήση από τον καλούντα B (`697****54`), δεν χτυπάει και δεν αντικαθιστά το `698****80` στην οθόνη, αλλά αν σηκωθεί το ακουστικό ακολουθεί νεκρή σιγή 2–3 δευτερολέπτων και μετά συνδέεται ήχος με τον καλούντα B. Ένα σήκωμα/κατέβασμα ακουστικού (off-hook/on-hook) καθαρίζει την οθόνη (επιστρέφει σε ημερομηνία/ώρα) και επαναφέρει το κουδούνισμα. Ο έλεγχος δείχνει ότι το stock firmware δεν έχει κανένα GPIO/driver SLIC στον IPQ8072A και δεν υπάρχει κρυφή AT εντολή επαναφοράς. Παρακάτω τεκμηριώνονται όλα τα ευρήματα των 4 ελέγχων και το πλάνο διάγνωσης 5 λεπτών για αύριο χωρίς παρεμβολές.

---

## 1. Exact Symptom & Observed Timeline

| Step | Event | Handset LCD | Ringing | Audio / Line State |
| :--- | :--- | :--- | :--- | :--- |
| Baseline | Idle on-hook | Date / clock | Ready | Normal idle |
| Call #1 (answered) | Incoming call answered & hung up | Shows caller, clears on hangup | Normal | Clean bidirectional audio; subsequent calls ring normally |
| Call #1 (unanswered) | Caller A (`698****80`) rings, hangs up before answer -> `CANCEL` / `200 OK` / `487` / `ACK` + SDX55 `NO CARRIER` | **Freezes on `698****80` for 3+ min** | **Broken** | Line stuck in post-abort state |
| Reset attempt | `AT+ZVOICETYPE=0,0` -> `AT+ZVOICETYPE=0,1` (`regs=2`, `opt=1`) | Still frozen on `698****80` | **Still broken** | Proves `ZVOICETYPE` toggle does **not** reset SLIC/LCD |
| Call #2 (after toggle) | Incoming call | Still frozen on `698****80` | **Does not ring** | No ringing alert generated |
| Call #4 (Caller B) | Incoming call from Caller B (`697****54`) | **Does not overwrite `698****80`** | **Does not ring** | User lifts handset -> **2–3 s dead air**, then connects live audio to Caller B (`697****54`) |
| Recovery | Off-hook -> on-hook transition | **Clears to date / clock** | **Restored** | Normal idle & ringing resume |

---

## 2. Summary of the Four Forensic Audits

### 2.1 Audit 1 — Stock Firmware (`mtd18`) Reverse Engineering
- **Host SoC (IPQ8072A) has zero SLIC hardware control:** No SLIC GPIOs, SPI/I2C voice codec nodes, or kernel SLIC drivers exist on the IPQ8072A side. The FXS/SLIC is owned entirely by the closed-source Qualcomm SDX55 modem firmware.
- **No hidden AT reset command:** Exhaustive scan across all **1,031 extracted files + ELF binaries** in `mtd18` revealed no undocumented `AT+Z*` or proprietary command to hard-reset the SLIC linefeed or clear a latched CID state.
- **Architectural difference vs OpenWrt:** Stock firmware routed SIP directly over `rmnet_mhi_sw0` using Linux `nf_conntrack_sip` / `nf_nat_sip` helpers — there was **no Asterisk B2BUA** terminating and re-originating SIP dialogs toward the SDX55.
- **RIL call-state mapping:** `RIL_REQUEST_CURRENT_CALLSTATE` (request `179`) maps modem states as:
  - `0` = `NO CARRIER`
  - `1` = `RING`
  - `2` = `CONNECT`

### 2.2 Audit 2 — Live SDX55 Modem & Asterisk Endpoint Audit
- **Baseband build:** `MDMVDFE1C2019` (`Part=357 version=2.0`).
- **Standard AT catalog (`AT$QCCLAC`):** Lists **337 commands**, and explicitly **omits `AT+Z*`** commands.
- **Live proprietary `AT+Z*` VoIP commands:** **6** live commands exist on the modem interface (including `AT+ZVOICETYPE`, `AT+ZCIDMODE`, `AT+ZSIPSRV`, `AT+ZSIPACC`).
- **QMI Voice service:** **52** QMI Voice messages exposed, including **`0x004e`** plus **14 unknown** vendor/undocumented message IDs.
- **Modem SIP TCP listener:** `192.168.3.50:5060/tcp` is **OPEN** (in addition to UDP transport used currently).
- **Current Asterisk `hh500v_fxs` endpoint config (`configs/asterisk/pjsip.conf`):**
  - `send_pai=false`
  - `send_rpid=false`
  - `100rel=no`
  - `timers=no`
  - `suppress_q850_reason_headers=yes`
  - UDP transport on `0.0.0.0:5060` (`direct_media=no`, `rtp_symmetric=yes`, `dtmf_mode=rfc4733`)

### 2.3 Audit 3 — SIP / PJSIP Timing & Signaling Audit
- **Ring-before-100-Trying anomaly:** SDX55 emits `AT1 RING` **24 ms *before*** sending SIP `100 Trying` back to Asterisk.
- **No `180 Ringing` ever emitted:** The SDX55 **never sends `180 Ringing`** on incoming `INVITE`s to `hh500v_fxs`.
- **`487 -> NO CARRIER` teardown timing outlier:**
  - Under `AT+ZCIDMODE=0`, Call #1 exhibited a **`+369 ms`** gap between SIP `487 Request Terminated` and modem `NO CARRIER`.
  - Subsequent calls and calls under `AT+ZCIDMODE=1` showed only **`+6..12 ms`** between `487` and `NO CARRIER`.
- **`ZVOICETYPE` toggle disproven as SLIC reset:** Cycling `AT+ZVOICETYPE=0,0 -> 0,1` re-registered SIP (`regs=2 opt=1`) but **failed** to clear the frozen `698****80` LCD or restore ringing on Call #2.

### 2.4 Audit 4 — Analog SLIC & ETSI EN 300 659-1 Physics
Under ETSI EN 300 659-1 (European analog CLI / Caller ID signaling):
- Caller ID is transmitted via FSK (or DTMF depending on mode) **on-hook** between ring bursts (after an RP-AS / DT-AS alerting signal, or with line polarity reversal).
- Once the handset decodes a Caller ID frame, its internal state machine expects either:
  1. An off-hook transition (call answered), or
  2. Clean line restoration / idle voltage + ring-end timeout.
- On an **aborted** ring cycle, if the SLIC leaves the loop in a non-idle linefeed state (e.g., stuck polarity reversal, lingering alerting DC bias, or aborted FSK burst), or if the handset/DECT base latches mid-CID, the handset can stay frozen on the previous caller number while refusing to process subsequent ring bursts until an off-hook/on-hook DC loop pulse resets the state machine.
- Crucially, the **2–3 second dead air on pickup of Call #4** (followed by real audio to Caller B `697****54`) strongly suggests one of two mechanisms:
  - The handset/DECT base was actually *off-hook-transitioning out of a stuck CID/ring state*, or
  - The SDX55 SLIC / SIP stack took 2–3 s to tear down or renegotiate media/SDP after emitting a delayed `200 OK` (measurable directly via `hh500v-voip-diag dump`).

---

## 3. Ranked Root-Cause Hypotheses

| Rank | Hypothesis | Supporting Evidence | What Disproves It |
| :--- | :--- | :--- | :--- |
| **H1 (Primary)** | **SDX55 `CANCEL`-without-`180` incomplete SLIC linefeed teardown** — Because SDX55 jumps straight to `AT1 RING` (24 ms before `100 Trying`) and never emits `180 Ringing`, a `CANCEL` aborts an internal alerting/CID state that the closed-source firmware fails to return to idle DC linefeed until an off-hook/on-hook loop event occurs. | `AT1 RING` before `100 Trying`; zero `180 Ringing`; `+369 ms` `487 -> NO CARRIER` outlier on `ZCIDMODE=0` Call #1; `ZVOICETYPE=0,0 -> 0,1` failed to clear lockup. | Unplugging RJ11 for 5 s clears the frozen LCD and restores ringing *without* lifting the handset (would shift blame to H3). |
| **H2 (Secondary)** | **Asterisk B2BUA vs direct-carrier SIP header/signaling trigger** — Stock firmware used `nf_conntrack_sip`/`nf_nat_sip` directly to Vodafone's SBC. Asterisk's `hh500v_fxs` dialog differs (`send_pai=false`, `send_rpid=false`, `100rel=no`, `timers=no`, `suppress_q850_reason_headers=yes`, UDP vs TCP, missing/different `Reason:` or `From` display name or `Expires:`). | Stock never ran Asterisk; Call #4 had 2–3 s dead air before audio (possible `200 OK`/SDP delay or header mismatch). | Raw `pjsip show history` comparison shows identical/irrelevant headers and reproduces with TCP/PAI/RPID/`100rel`/display-name enabled. |
| **H3 (Tertiary)** | **Handset / DECT base lockup on aborted CID / line state** — The connected handset/DECT base latches its display/ringer state machine on an interrupted ETSI EN 300 659-1 FSK CID frame and requires line disconnect or off-hook/on-hook to reset. | `698****80` stayed frozen for 3+ min and was **not** overwritten by Caller B (`697****54`); off-hook/on-hook instantly cleared LCD to date/clock and restored ringing. | Unplugging RJ11 for 5 s leaves the line non-ringing on the next call, OR a second corded analog phone reproduces the exact same non-ringing lockup. |

---

## 4. Passive Diagnostic Tool (`scripts/hh500v-voip-diag`)

A strictly **non-ringing, read-only** diagnostic script is provided at `scripts/hh500v-voip-diag`. It uses Asterisk's in-memory `res_pjsip_history` to capture raw SIP exchanges on both `vodafone_trunk` and `hh500v_fxs` without modifying state or originating calls.

```sh
# Before daytime test calls (enables & clears in-memory history)
hh500v-voip-diag on

# After answered / unanswered calls (read-only redacted dump)
hh500v-voip-diag dump

# Cleanup when done
hh500v-voip-diag off
```

All `Authorization:`, `Proxy-Authorization:`, `WWW-Authenticate:`, `Proxy-Authenticate:` headers and password fields are redacted, and 9–12 digit phone numbers are masked to `XXX****XX`.

---

## 5. Exact 5-Minute Daytime Disjoint Elimination Test Matrix

Run during daytime hours only (real external calls required). Record exact timestamps for each step.

| Test | Action | What It Measures / Isolates | Decision Outcome |
| :--- | :--- | :--- | :--- |
| **Test 1 — RJ11 Disconnect Test** *(Highest value, 30 s)* | Reproduce frozen `698****80` after 1 unanswered call. **Without lifting the handset**, unplug the RJ11 cable from the HH500V for **5 seconds**, plug it back in, and place a second call. | Cleanly separates **H3 (handset/DECT latch)** from **H1 (SDX55 SLIC latch)**. | - LCD clears & Call #2 rings -> **H3 strongly implicated** (try Test 4 corded phone).<br>- LCD clears but Call #2 still doesn't ring -> **H1 confirmed** (SDX55 SLIC stuck internally). |
| **Test 2 — Passive SIP Capture** *(Answered vs Unanswered)* | Run `hh500v-voip-diag on`. Place **1 answered** real call, run `hh500v-voip-diag dump > /tmp/answered.txt`. Run `hh500v-voip-diag clear`. Place **1 unanswered** real call + **1 follow-up call** (lift handset on follow-up if silent), run `hh500v-voip-diag dump > /tmp/unanswered.txt`. | Compares exact raw SIP headers between **Vodafone SBC -> Asterisk** and **Asterisk -> SDX55**, AND captures exact **`200 OK` timestamp delay** during the 2–3 s dead-air pickup. | Identifies whether `200 OK` is delayed 2–3 s by SDX55 or Asterisk, and reveals exact header deltas (`P-Asserted-Identity`, `Reason`, `Supported: 100rel`, `Expires`, `From` display name). |
| **Test 3 — Targeted Signaling & Domain Matrix** | Only after Tests 1–2, test **one variable at a time**:<br>1. `AT+ZVOICETYPE=1,0 -> 0,1` (true domain switch VoIP <-> VoLTE, not `0,0 -> 0,1`)<br>2. `AT+ZCIDMODE=0` vs `AT+ZCIDMODE=1`<br>3. `hh500v_fxs` SIP toggles: `send_pai=yes`, `send_rpid=yes`, `From` display name, `100rel=yes`, `Expires:`, and **TCP `5060`** (`192.168.3.50:5060/tcp` is open). | Tests whether a full modem voice-domain reset clears SLIC state, or whether a specific SIP signaling/transport parameter prevents the lockup. | Any single variable that eliminates the post-`CANCEL` lockup becomes the production fix. |
| **Test 4 — Hardware Check & Fallback** *(If Tests 1–3 point to unfixable closed-source SDX55 bug)* | 1. Swap in a **second corded analog phone**.<br>2. Measure **Tip–Ring DC and AC voltage** (idle vs frozen vs ringing) with a multimeter.<br>3. If SDX55 baseband bug is unfixable in software, plan an **external SIP ATA fallback** (e.g., Grandstream **HT801**) on LAN directly registered to Asterisk. | Rules out handset hardware fault with certainty and quantifies physical Tip–Ring linefeed state. | Confirms physical fault in SDX55 SLIC/baseband; HT801 bypasses SDX55 FXS entirely while keeping HH500V FTTH + OpenWrt + Asterisk intact. |

---

## 6. Safety & Redaction Notes

- Zero passwords, SIP secrets, public WAN IPs, or real subscriber phone numbers are stored in this document or emitted by `scripts/hh500v-voip-diag`.
- Example masked caller numbers used throughout: `698****80` (Caller A) and `697****54` (Caller B).
- Do **not** automate ring tests during quiet hours; `scripts/hh500v-voip-diag` is strictly passive and will never originate calls.
