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

## Releasing & Publishing FreeBSD Ports

- **Port origin(s) in `VaultBSD/ports`:** `audio/freebsd-bt-hfp-kmod`
- **Published target coverage (`poudriere/pkglist`):** `all` (`releng-15.1`, `releng-15.2`, `stable-15`, `current-16`)

This repository contains only source code and release tags (`vX.Y.Z`). Port definitions (`Makefile`, `distinfo`, `pkg-plist`) live in [`VaultBSD/ports`](https://github.com/VaultBSD/ports), and [`VaultBSD/ports-publisher`](https://github.com/VaultBSD/ports-publisher) builds the overlay packages with `poudriere` on the FreeBSD builder (`[self-hosted, freebsd, poudriere]`), signs the `pkg` catalogue with **ML-DSA-87**, and publishes atomically to Cloudflare R2 (`https://ports.vaultbsd.org/`).

### One-Time Builder Prerequisites

1. `VaultBSD/ports-publisher` (`main` branch) must have secrets `PKG_SIGNING_KEY`, `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY`, `PORTS_REPO_TOKEN` (`Contents: Read-only` on `VaultBSD/ports`) and repository variables `CLOUDFLARE_ACCOUNT_ID` and `R2_BUCKET`.
2. Bootstrap the `poudriere` jails and base ports trees once on the FreeBSD builder (idempotent; first run builds world from `src.git` per target):

   ```sh
   gh workflow run setup-builder.yml -R VaultBSD/ports-publisher --ref main -f ports_ref=main
   ```

### End-to-End Release Flow (Source Update -> Published Package)

1. **Merge source changes and push a release tag in this repository**

   ```sh
   git tag v0.1.1
   git push origin v0.1.1
   ```

2. **Bump the port and regenerate `distinfo` in `VaultBSD/ports`**

   Trigger the manual `bump.yml` workflow (runs on the FreeBSD builder because `make makesum` needs `/usr/ports`, then opens a PR in `VaultBSD/ports`):

   ```sh
   gh workflow run bump.yml -R VaultBSD/ports \
     -f origin=audio/freebsd-bt-hfp-kmod \
     -f tag=v0.1.1
   ```

   Or run locally on a FreeBSD host inside a checkout of `VaultBSD/ports`:

   ```sh
   sh scripts/bump-port.sh audio/freebsd-bt-hfp-kmod v0.1.1
   ```

3. **Review and merge the PR in `VaultBSD/ports`**

   Confirm `Check ports tree` (`check.yml`) passes on the PR, review the `Makefile`/`distinfo`/`pkg-plist` diff, and merge into `main`.

4. **Build, sign, and publish with `VaultBSD/ports-publisher` (`publish.yml`)**

   Always run `publish.yml` against `VaultBSD/ports-publisher` `main` (all builds run on `[self-hosted, freebsd, poudriere]`):

   - **Dry run (build and ML-DSA-87 sign without uploading to R2):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=releng-15.1 \
       -f ports_ref=main \
       -f publish=false
     ```

   - **Real publish to `https://ports.vaultbsd.org/` (all enabled targets, or replace `all` with `releng-15.1`):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=all \
       -f ports_ref=main \
       -f publish=true \
       -f refresh_jails=false \
       -f allow_partial=false
     ```

   - **Monitor the workflow run from the CLI:**

     ```sh
     gh run list -R VaultBSD/ports-publisher -w publish.yml -L 5
     gh run watch -R VaultBSD/ports-publisher
     ```

   **`publish.yml` inputs:**

   | Input | Default | Purpose |
   | --- | --- | --- |
   | `target` | `all` | Target to build (`all`, `releng-15.1`, `releng-15.2`, `stable-15`, `current-16`) |
   | `ports_ref` | `main` | Branch, tag, or commit SHA in `VaultBSD/ports` to check out |
   | `publish` | `true` | Upload to R2 (`false` performs a build-and-sign dry run only) |
   | `refresh_jails` | `false` | Update base ports trees and rebuild poudriere jails from `src.git` before building (slow) |
   | `allow_partial` | `false` | Continue publishing even if some listed origins fail or are missing (prunes them from R2) |

   Per target, `scripts/build-target.sh` mounts `VaultBSD/ports` as `-O vaultbsd-overlay`, runs `poudriere bulk`, keeps only VaultBSD `.pkg` files, and signs with `pkg repo ... mldsa:<PKG_SIGNING_KEY>`. When `publish=true`, `scripts/publish-r2.sh` validates the `$PKGSIGN:mldsa$` signature headers, syncs `All/*.pkg` first, uploads the signed catalogue with `meta.conf` last, and prunes stale `.pkg` files.

5. **Verify on a FreeBSD host**

   ```sh
   pkg update && pkg upgrade
   ```

### Adding & Publishing a New Port

1. Tag the new source repository release (e.g. `v0.1.0`).
2. Add `<category>/<port>/` (`Makefile` using `USE_GITHUB=yes`, `GH_ACCOUNT=VaultBSD`, `GH_TAGNAME=v${DISTVERSION}`, `pkg-descr`, `pkg-plist`, and `distinfo` generated on FreeBSD with `sh scripts/bump-port.sh --resum <category>/<port>`).
3. Register `<category>/<port>` (optionally `@flavor` and `!target,...` exclusions) in `poudriere/pkglist` inside `VaultBSD/ports`.
4. Run `sh scripts/check-tree.sh` and push your branch as a PR in `VaultBSD/ports`.
5. Run a **dry-run build** pointing at your PR branch (`ports_ref=<pr-branch>`) before merging:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=releng-15.1 \
     -f ports_ref=<pr-branch> \
     -f publish=false
   ```

6. Once the dry run passes, merge the PR into `VaultBSD/ports` `main` and publish to R2:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=all \
     -f ports_ref=main \
     -f publish=true
   ```
