# Bringing AirPods Pro 2 Wideband Voice (HFP/eSCO & mSBC) to FreeBSD 15.1 — Kernel Fixes, DSP, and Live KMSAN/KASAN Validation

Stock FreeBSD 15.1 ships with Netgraph Bluetooth building blocks (`ng_ubt`, `ng_hci`, `ng_btsocket`, `ng_l2cap`) written in the era of legacy Bluetooth 1.x–2.x SCO links. While A2DP music playback works via third-party tools like `virtual_oss`, two-way voice (Hands-Free Profile / Headset Profile) against modern Bluetooth headsets—such as **Apple AirPods Pro 2**—hits a wall of missing kernel primitives, flow-control deadlocks, USB isochronous bugs, and uninitialized-memory leaks.

This tutorial documents the full root-cause investigation, kernel and userspace implementation, configuration, and hardware verification on an ASUS ROG Flow X13 (`flowx13`) with an Intel AX200 (`0x8087:0x0029`) controller running **FreeBSD 15.1-RELEASE-p7** across **GENERIC**, **GENERIC-KASAN**, and **GENERIC-KMSAN**.

---

## Architecture Overview

Voice audio flows across two independent Bluetooth channels managed in tandem:

```text
+-------------------------------------------------------------------+
| Userspace audio apps (Zoom/Firefox/ffmpeg/oss_test) -> /dev/dsp.bthfp
+-------------------------------------------------------------------+
                                ^   |
                                |   v  cuse(3) OSS full-duplex device
+-------------------------------------------------------------------+
| bthfpd                                                            |
|  - SDP lookup (HFP 0x111E / HSP 0x1108)                           |
|  - RFCOMM AT SLC (BRSF, BAC mSBC/CVSD, CIND, BCS/BCC codec negot.)|
|  - mSBC 16 kHz / CVSD 8 kHz encoder + decoder                     |
|  - RX Voice DSP (100 Hz HPF + soft expander gate), TX fade-out    |
|  - Live SIGUSR1 (mSBC) / SIGUSR2 (CVSD) switching                 |
+-------------------------------------------------------------------+
        |  RFCOMM (ch 7)                    ^  SEQPACKET SCO/eSCO
        v  AT control                       v  60B / 48B air packets
+-------------------+               +-------------------------------+
|  ng_btsocket_rfcomm               |  ng_btsocket_sco (SO_SCO_*)   |
+-------------------+               +-------------------------------+
        | acl hook                          ^  sco hook (rc.d/bluetooth)
        v                                   v
+-------------------------------------------------------------------+
| ng_hci (eSCO Setup_Synchronous_Connection 0x0428, event 0x2C)     |
+-------------------------------------------------------------------+
        | drv hook
        v
+-------------------------------------------------------------------+
| ng_ubt_hfp (split IF0/IF1 xfers, dev.ubt.N.isoc_alt sysctl)       |
+-------------------------------------------------------------------+
        | USB Interrupt/Bulk (IF0) & Isochronous (IF1 alt 0..6)
        v
   Intel AX200 (ubt0) <==== BR/EDR ACL + eSCO ====> AirPods Pro 2
```

---

## Every Bug We Found (and How We Fixed It)

### 1. `ng_hci` Lacked eSCO (`0x0428` / `0x2C`)
Stock `ng_hci` only issued legacy `Add_SCO_Connection` (`0x0407`) and handled `Connection_Complete` (`0x03`). Modern headsets like AirPods Pro 2 negotiate eSCO (`Setup_Synchronous_Connection`, `0x0428`) and report completion via `Synchronous_Connection_Complete` (`0x2C`) with negotiated `link_type`, `rx_packet_length`, `tx_packet_length`, and `air_mode` (`0x02` CVSD, `0x03` transparent mSBC).
- **Fix**: Added eSCO command/event opcodes, `NGM_HCI_LP_ESCO_CON_REQ` / `NGM_HCI_LP_ESCO_CON_RSP` Netgraph messages, transparent voice handling (`NG_HCI_VOICE_TRANSPARENT = 0x0003`), and `SO_SCO_VOICE` / `SO_SCO_ESCO_INFO` socket options on `ng_btsocket_sco`.

### 2. `ng_hci` SCO TX Flow-Control Deadlock
When a USB Bluetooth controller reports `sco_flow_control == 0` in `Read_Buffer_Size`, it does **not** emit `Number_Of_Completed_Packets` events for SCO handles. Stock `ng_hci` still decremented `sco_free` on every transmitted SCO packet until it hit `0` (after ~6 packets), permanently stalling SCO TX.
- **Fix**: Respect `sco_flow_control == 0` in `ng_hci` and pace SCO TX continuously via `CLOCK_MONOTONIC` in `bthfpd` rather than stalling on missing controller credits.

### 3. `ng_btsocket_sco` TX Duplicate Packets & RX Use-After-Free Hazard
- `ng_btsocket_sco_send2()` previously duplicated `sb_mb` with `m_dup()` without advancing or dropping each sent record, retransmitting copies of packet `0`. Fixed by dequeuing/dropping each sent record (`sbdroprecord_locked()`).
- `ng_btsocket_sco_data_input()` stripped the HCI SCO header with `m_adj(m, sizeof(*hdr))` and then dereferenced `hdr->length` / `hdr->con_handle`. Fixed by extracting header fields *before* `m_adj()`.

### 4. USB Interface 1 ISOC Altsetting & `POLLHUP` on Reconnect (`ng_ubt_hfp`)
Stock `ng_ubt` hardcoded USB Interface 1 to altsetting `5` (`49`-byte packets) at attach time unless patched and rebuilt, and tore down Interface 0 transfers if Interface 1 needed switching. Furthermore, leaving `dev.ubt.0.isoc_alt` active across HCI reset or eSCO teardown caused immediate `POLLHUP` (`revents=0x11`) when opening a new eSCO connection.
- **Fix (`ng_ubt_hfp`)**: Split USB Interface 0 and Interface 1 `usbd_transfer_setup()` allocations, exposed runtime `dev.ubt.N.isoc_alt` and `NGM_UBT_NODE_SET_ISOC_ALT`, kept `UBT_ISOC_NFRAMES = 32`, and had `bthfpd` bounce `dev.ubt.N.isoc_alt` cleanly through `0 -> target` before `connect(SCO)` and reset to `0` on eSCO close.

### 5. `/etc/rc.d/bluetooth` Never Plumbed the `sco` Hook
Stock `/etc/rc.d/bluetooth` connected `${dev}hci:raw` and `${dev}l2cap:ctl`, leaving `${dev}hci:sco` unconnected.
- **Fix**: Added `ngctl connect ${dev}hci: btsock_sco: sco ${dev}sco` in [`patches/0002-rc.d-bluetooth-sco-hook.patch`](../patches/0002-rc.d-bluetooth-sco-hook.patch) (and also ensured it in [`bthfpd.in`](../ports/audio/freebsd-bt-hfp-kmod/files/bthfpd.in) `prestart`).

### 6. Intel AX200 SSP/SC Rejection (`0x0c Command Disallowed`)
With FreeBSD's `/etc/rc.d/bluetooth` enabling Page Scan (`Scan_Enable = 0x2`), Intel AX200 firmware rejects `Write_Simple_Pairing_Mode(1)` (`0x0c56`) and `Write_Secure_Connections_Host_Support(1)` (`0x0c7a`) with status `0x0c` (`Command Disallowed`).
- **Fix**: Both `btssp-pair` and `bthfpd` read `Scan_Enable`, temporarily set `Scan_Enable = 0`, enable SSP + Secure Connections, and restore `Scan_Enable`.

### 7. `ng_btsocket_l2cap` BR/EDR Encryption Gap
Setting `SO_L2CAP_ENCRYPTED` in `ng_btsocket_l2cap.c` only pauses for encryption on BLE (`ATT`/`SMP`) links, not BR/EDR. AirPods Pro 2 reject unencrypted RFCOMM channel 7 connections with `ECONNREFUSED`.
- **Fix**: `bthfpd` (`ensure_acl_encrypted()`) explicitly issues `HCI_Authentication_Requested` (`0x0411`) and `HCI_Set_Connection_Encryption` (`0x0413`) over the open ACL connection handle before opening RFCOMM.

### 8. Quiet AirPods Volume (`AT+VGS=5`), Background Noise, and Live Switching
- **Volume**: AirPods Pro 2 default to `AT+VGS=5` (~33% speaker gain) upon SLC setup. `bthfpd` proactively pushes `+VGS: 13` and `+VGM: 15` once SLC finishes (and boosts once if the headset reports `AT+VGS < 10`).
- **Noise & Glitch Mitigation**: In [`usr.sbin/bthfpd/dsp.c`](../usr.sbin/bthfpd/dsp.c), we implemented a pure C11 Voice DSP chain for the received mic stream: a 2nd-order `100 Hz` Butterworth high-pass filter plus a soft quadratic downward expander noise gate (`thresh = 260.0` ~ `-42 dBFS`, `floor_gain = 0.08` ~ `-22 dB`, bypassable with `-N`). Combined with a 2-frame TX pre-buffer watermark, smooth linear underrun fade-out, and linear resampler for mismatched OSS sample rates, background noise and underrun clicks disappeared while retaining `0` SCO buffer overflows.
- **Zero-Disconnect Runtime Switching**: Switching between HFP 1.7 wideband (`16 kHz mSBC`) and HSP/HFP narrowband (`8 kHz CVSD`) no longer drops RFCOMM or ACL. Sending `SIGUSR1` (mSBC 16 kHz) or `SIGUSR2` (CVSD 8 kHz) tears down only the eSCO handle, bounces `isoc_alt`, runs `AT+BCS`/`AT+BCC` (in HFP), and re-opens eSCO seamlessly under the existing RFCOMM session.

### 9. Genuine Upstream KMSAN Bug Found Live (`ng_btsocket_hci_raw`)
Running live `AirPods Pro 2` validation on **GENERIC-KMSAN** triggered a kernel panic inside `sys_recvfrom()`:

```text
panic: MSan: Uninitialized UMA memory in copyout():arg1, offset 10/34,
addr 0xfffffe015b74110a, from ng_btsocket_hci_raw_no...
kmsan_report_hook -> kmsan_copyout -> kern_recvit -> sys_recvfrom
```

- **Root Cause**: In `ng_btsocket_hci_raw_node_rcvdata()` ([`sys/netgraph/bluetooth/socket/ng_btsocket_hci_raw.c`](../sys/netgraph/bluetooth/socket/ng_btsocket_hci_raw.c)), `MGET(nam, M_NOWAIT, MT_SONAME)` allocates an uninitialized 34-byte `struct sockaddr_hci` mbuf. Writing `hci_len` (1 byte), `hci_family` (1 byte), and `strlcpy(sa->hci_node, "ubt0hci", 32)` (8 bytes including NUL) only initializes bytes `0..9`, leaking bytes `10..33` of UMA kernel heap memory to userspace on every `recvfrom()`.
- **Fix + Socket Audit**: Added `bzero(sa, sizeof(*sa));` before populating `sa` in `ng_btsocket_hci_raw_node_rcvdata()`, and audited/zeroed `sockaddr_l2cap` struct padding (`bzero` before compound literals and compat `bcopy`) in [`ng_btsocket_l2cap.c`](../sys/netgraph/bluetooth/socket/ng_btsocket_l2cap.c), [`ng_btsocket_l2cap_raw.c`](../sys/netgraph/bluetooth/socket/ng_btsocket_l2cap_raw.c), and [`ng_btsocket_rfcomm.c`](../sys/netgraph/bluetooth/socket/ng_btsocket_rfcomm.c).

---

## Building & Installing

### 1. Build Out-of-Tree Modules & Daemon on FreeBSD 15.1
```sh
cd ~/freebsd-bt-hfp
make SYSDIR=/usr/src/sys
```

To build for instrumented kernels (`GENERIC-KASAN` / `GENERIC-KMSAN`), pass the corresponding `KERNBUILDDIR`:
```sh
make -C sys/modules/ng_hci SYSDIR=/usr/src/sys KERNBUILDDIR=/usr/obj/usr/src/amd64.amd64/sys/GENERIC-KMSAN
make -C sys/modules/ng_btsocket SYSDIR=/usr/src/sys KERNBUILDDIR=/usr/obj/usr/src/amd64.amd64/sys/GENERIC-KMSAN
make -C sys/modules/ng_ubt_hfp SYSDIR=/usr/src/sys KERNBUILDDIR=/usr/obj/usr/src/amd64.amd64/sys/GENERIC-KMSAN
```
Then install into per-kernel directories (`/boot/modules/bt-hfp`, `/boot/modules/bt-hfp-kasan`, `/boot/modules/bt-hfp-kmsan`) and run `sudo kldxref` on each directory.

Or build the FreeBSD port directly:
```sh
cd ports/audio/freebsd-bt-hfp-kmod
DEVELOPER=yes portlint -AC
make NO_CHECKSUM=yes DEVELOPER=yes stage check-plist stage-qa package
```

### 2. Kernel Selection & Bluetooth Setup in `/etc/rc.conf`
Block stock `ng_ubt` so `devmatch` does not load the unpatched USB Bluetooth module, and select the matching module directory by `kern.ident`:

```sh
case "$(/sbin/sysctl -n kern.ident 2>/dev/null)" in
*KMSAN*)
	kld_list="/boot/modules/bt-hfp-kmsan/ng_hci.ko /boot/modules/bt-hfp-kmsan/ng_btsocket.ko /boot/modules/bt-hfp-kmsan/ng_ubt_hfp.ko cuse"
	devmatch_blocklist="ng_ubt"
	;;
*KASAN*)
	kld_list="/boot/modules/bt-hfp-kasan/ng_hci.ko /boot/modules/bt-hfp-kasan/ng_btsocket.ko /boot/modules/bt-hfp-kasan/ng_ubt_hfp.ko cuse"
	devmatch_blocklist="ng_ubt"
	;;
*)
	kld_list="/boot/modules/bt-hfp/ng_hci.ko /boot/modules/bt-hfp/ng_btsocket.ko /boot/modules/bt-hfp/ng_ubt_hfp.ko cuse"
	devmatch_blocklist="ng_ubt"
	;;
esac

hcsecd_enable="YES"
sdpd_enable="YES"
```

### 3. Pairing AirPods Pro 2 (`btssp-pair` + `hcsecd`)
Put the AirPods Pro 2 into pairing mode, pair using SSP, save the 16-byte link key to `/etc/bluetooth/hcsecd.conf`, and add an alias to `/etc/bluetooth/hosts`:

```sh
sudo btssp-pair -d 6c:12:70:1e:f8:90
```

`/etc/bluetooth/hcsecd.conf`:
```text
device {
	bdaddr	6c:12:70:1e:f8:90;
	name	"AirPods Pro 2";
	key	0x<16-byte-link-key>;
	pin	nopin;
}
```

`/etc/bluetooth/hosts`:
```text
6c:12:70:1e:f8:90	airpods
```

Restart `hcsecd`:
```sh
sudo service hcsecd restart
```

---

## Running `bthfpd` and Runtime Codec Switching

Launch `bthfpd` in foreground debug mode (16 kHz mSBC wideband auto-negotiated, keeping eSCO open):
```sh
sudo bthfpd -d 6c:12:70:1e:f8:90 -f -v -p hfp -c auto -k
```

This creates the full-duplex OSS device `/dev/dsp.bthfp`. Any OSS-compatible application (or raw `/dev/dsp.bthfp` at 16 kHz / 8 kHz signed 16-bit mono) can now play speaker audio and capture mic input simultaneously.

To switch codecs **live without dropping the Bluetooth connection**:
```sh
# Switch live to 8 kHz CVSD narrowband:
sudo pkill -USR2 -x bthfpd

# Switch live back to 16 kHz mSBC wideband:
sudo pkill -USR1 -x bthfpd
```

Use `-N` to disable the 100 Hz HPF + downward expander DSP if you want raw unprocessed microphone PCM. See `bthfpd(8)` or `service bthfpd` via [`ports/audio/freebsd-bt-hfp-kmod/files/bthfpd.in`](../ports/audio/freebsd-bt-hfp-kmod/files/bthfpd.in) for daemonized boot operation.

---

## Verification Matrix

| Check / Target | Scope | Observed Result |
| --- | --- | --- |
| `clangd --check` (LLVM 19) | Patched kernel & userspace C sources | `0 errors` on all checked files |
| `sh tests/check.sh` (ASan + UBSan) | `test_msbc`, `test_dsp`, `test_at`, `test_sco_reassembly` | All `PASS` (`mSBC SNR: 62.44 dB`, `DSP noise ratio=0.101`) |
| `libFuzzer` (`fuzz_at_msbc.c`) | AT parser + mSBC decoder fuzzing | `271,868` runs in `4s`, `0` findings |
| `portlint -AC` & `stage-qa` | `ports/audio/freebsd-bt-hfp-kmod` | `looks fine.`, `No pkg-plist issues found`, built `freebsd-bt-hfp-kmod-0.1.0.1501000.pkg` (`101K`) |
| Live HW (`GENERIC`) | AirPods Pro 2 mSBC 16 kHz + `SIGUSR2` CVSD 8 kHz + mic record/playback | `TX=80000`/`RX=80000` (16 kHz), `TX=40000`/`RX=40000` (8 kHz), `RFCOMM_CONNECT_COUNT=1`, `timed_out=0`, `0` overflows, user verified clear mic & speaker audio |
| Live HW (`GENERIC-KASAN`) | KASAN + WITNESS instrumented `.ko` + mSBC + `SIGUSR2` CVSD | `TX=80000`/`RX=80000`, `TX=40000`/`RX=40000`, `RFCOMM_CONNECT_COUNT=1`, `timed_out=0`, clean `dmesg` |
| Live HW (`GENERIC-KMSAN`) | KMSAN + WITNESS instrumented `.ko` + mSBC -> `SIGUSR2` CVSD -> `SIGUSR1` mSBC | `TX=80000`/`RX=80000` -> `40000`/`40000` -> `80000`/`80000`, `RFCOMM_CONNECT_COUNT=1`, `timed_out=0`, clean `dmesg` |
