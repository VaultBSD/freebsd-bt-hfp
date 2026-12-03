# freebsd-bt-hfp

Out-of-tree FreeBSD 15.x/16.x Netgraph Bluetooth kernel modules (`ng_hci.ko`, `ng_btsocket.ko`, `ng_ubt_hfp.ko`) and userspace daemon (`bthfpd`) bringing **Hands-Free Profile (HFP 1.7/1.8 with 16 kHz mSBC wideband + 8 kHz CVSD)** and **Headset Profile (HSP)** bi-directional audio to modern Bluetooth headsets such as **Apple AirPods Pro 2**.

## What Was Broken in Stock FreeBSD

1. **`ng_hci` lacked eSCO (`0x0028` / `0x2C`)**: Only legacy SCO (`Add_SCO_Connection`) was implemented; AirPods Pro 2 require eSCO synchronous links.
2. **`ng_hci` SCO TX flow-control deadlock**: When `Read_Buffer_Size` reports `sco_flow_control == 0` (standard on USB BT controllers), `ng_hci_send_data()` still decremented `sco_free` to `0` without `Number_Of_Completed_Packets`, halting SCO TX after one burst.
3. **`ng_btsocket_sco` TX duplicate-packet bug**: `ng_btsocket_sco_send2()` looped calling `m_dup(sb_mb)` without advancing or dropping records, transmitting multiple copies of packet 0.
4. **`ng_btsocket_sco` RX use-after-free hazard**: `ng_btsocket_sco_data_input()` stripped the HCI SCO header with `m_adj(m, sizeof(*hdr))` and then dereferenced `hdr->length` and `hdr->con_handle`.
5. **`ng_btsocket` KMSAN uninitialized UMA `sockaddr` leaks**: `ng_btsocket_hci_raw_node_rcvdata()` left bytes `10..33` of UMA `sockaddr_hci` mbufs uninitialized before `copyout()`, and `ng_btsocket_l2cap`, `ng_btsocket_l2cap_raw`, and `ng_btsocket_rfcomm` left `sockaddr_l2cap` padding uninitialized.
6. **`ng_ubt` runtime USB isochronous altsetting switching**: Stock `ng_ubt` hardcoded Interface 1 altsetting 5 (49-byte mPackets) and tore down Interface 0 if reconfigured. `ng_ubt_hfp` splits Interface 0 and Interface 1 transfers and adds runtime `dev.ubt.N.isoc_alt` + `NGM_UBT_NODE_SET_ISOC_ALT`.
7. **`/etc/rc.d/bluetooth` never plumbed `sco`**: The `btsock_sco` hook on `${dev}hci:sco` was never connected at startup.
8. **Userspace HFP/HSP audio, RX Voice DSP & live codec switching**: `bthfpd` provides AT SLC + mSBC/CVSD + `cuse(3)` `/dev/dsp.bthfp`, an RX 100 Hz HPF + soft downward expander gate (`dsp.c`, bypassable with `-N`), TX underrun fade-out, and zero-disconnect live `SIGUSR1` (mSBC 16 kHz) / `SIGUSR2` (CVSD 8 kHz) switching.

## Supported FreeBSD Targets (CI)

- `releng/15.1` (`FreeBSD:15:amd64`, including `GENERIC-KASAN` and `GENERIC-KMSAN` builds + live hardware validation)
- `releng/15.2` (`FreeBSD:15:amd64`)
- `stable/15` (`FreeBSD:15:amd64`)
- `current/16` (`FreeBSD:16:amd64`)

## Repository Layout

- `sys/netgraph/bluetooth/` — Patched Netgraph Bluetooth kernel sources (`include/`, `hci/`, `socket/`, `drivers/ubt/`)
- `sys/modules/` — Out-of-tree KLD builds (`ng_hci`, `ng_btsocket`, `ng_ubt_hfp`)
- `usr.sbin/bthfpd/` — `bthfpd` (HFP/HSP + mSBC + Voice DSP + `cuse(3)` `/dev/dsp.bthfp`), `btssp-pair`, `bthfpd.8`
- `patches/` — Upstream diffs against stock FreeBSD (`0001-netgraph-bluetooth-esco.patch`, `0002-rc.d-bluetooth-sco-hook.patch`)
- FreeBSD port: moved to the VaultBSD/ports tree (`audio/freebsd-bt-hfp-kmod`), built with poudriere and published to the VaultBSD pkg repository (https://ports.vaultbsd.org/README.md)
- `tests/` — Host ASan/UBSan unit tests (`check.sh`) and libFuzzer AT/mSBC harness
- `docs/TUTORIAL.md` — In-depth debugging & architecture walkthrough

## Building & Testing

```sh
# Host ASan/UBSan unit tests (Linux or FreeBSD)
sh tests/check.sh

# Build kernel modules + userspace tools on FreeBSD
make SYSDIR=/usr/src/sys

# Build KASAN / KMSAN instrumented modules
make -C sys/modules/ng_hci SYSDIR=/usr/src/sys KERNBUILDDIR=/usr/obj/usr/src/amd64.amd64/sys/GENERIC-KASAN
```

See `docs/TUTORIAL.md` for pairing, configuration, runtime codec switching, and live kernel testing instructions.
