# freebsd-bt-hfp

Out-of-tree FreeBSD 15.x Netgraph Bluetooth kernel modules (`ng_hci.ko`, `ng_btsocket.ko`, `ng_ubt_hfp.ko`) and userspace daemon (`bthfpd`) bringing **Hands-Free Profile (HFP 1.7 with 16 kHz mSBC wideband + 8 kHz CVSD)** and **Headset Profile (HSP 1.2)** bi-directional audio to modern Bluetooth headsets such as **Apple AirPods Pro 2**.

## What Was Broken in Stock FreeBSD 15.1

1. **`ng_hci` lacked eSCO (`0x0028` / `0x2C`)**: Only legacy SCO (`Add_SCO_Connection`) was implemented; AirPods Pro 2 require eSCO synchronous links.
2. **`ng_hci` SCO TX flow-control deadlock**: When `Read_Buffer_Size` reports `sco_flow_control == 0` (standard on USB BT controllers), `ng_hci_send_data()` still decremented `sco_free` to `0` without `Number_Of_Completed_Packets`, halting SCO TX after 6 packets.
3. **`ng_btsocket_sco` TX duplicate-packet bug**: `ng_btsocket_sco_send2()` looped calling `m_dup(sb_mb)` without advancing/dropping records, transmitting 6 identical copies of packet 0.
4. **`ng_btsocket_sco` RX use-after-free hazard**: `ng_btsocket_sco_data_input()` stripped the HCI SCO header with `m_adj(m, sizeof(*hdr))` and then dereferenced `hdr->length` and `hdr->con_handle`.
5. **`ng_ubt` runtime USB isochronous altsetting switching**: Stock `ng_ubt` hardcoded Interface 1 altsetting 5 (49-byte mPackets) unless rebuilt, and tore down Interface 0 if reconfigured. `ng_ubt_hfp` splits Interface 0 and Interface 1 transfers and adds runtime `dev.ubt.N.isoc_alt` + `NGM_UBT_NODE_SET_ISOC_ALT`.
6. **`/etc/rc.d/bluetooth` never plumbed `sco`**: The `btsock_sco` hook on `${dev}hci:sco` was never connected at startup.
7. **Userspace HFP/HSP audio + mSBC**: Stock FreeBSD had no HFP 1.7 AT SLC / mSBC codec / OSS `cuse(3)` bridge daemon (`bthfpd`).

## Repository Layout

- `sys/netgraph/bluetooth/` — Patched Netgraph Bluetooth kernel sources (`include/`, `hci/`, `socket/`, `drivers/ubt/`)
- `sys/modules/` — Out-of-tree KLD builds (`ng_hci`, `ng_btsocket`, `ng_ubt_hfp`)
- `usr.sbin/bthfpd/` — `bthfpd` (HFP/HSP + mSBC + `cuse(3)` `/dev/dsp.bthfp`), `btssp-pair`, `bthfpd.8`
- `patches/` — Upstream diffs against stock FreeBSD 15.1 (`0001-netgraph-bluetooth-esco.patch`, `0002-rc.d-bluetooth-sco-hook.patch`)
- `ports/audio/freebsd-bt-hfp-kmod/` — FreeBSD port with `rc.d/bthfpd`
- `tests/` — Host ASan/UBSan unit tests (`check.sh`) and libFuzzer AT/mSBC harness
- `docs/TUTORIAL.md` — In-depth debugging & architecture walkthrough

## Building & Testing

```sh
# Host ASan/UBSan unit tests (Linux or FreeBSD)
sh tests/check.sh

# Build kernel modules + userspace tools on FreeBSD 15.x
make SYSDIR=/usr/src/sys

# Build KASAN / KMSAN instrumented modules
make -C sys/modules/ng_hci SYSDIR=/usr/src/sys KERNBUILDDIR=/usr/obj/usr/src/amd64.amd64/sys/GENERIC-KASAN
```

See `docs/TUTORIAL.md` for pairing, configuration, and live kernel testing instructions.
