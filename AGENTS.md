# Agent instructions

For installing the published iOS 27.0.1 build on a prepared NX729J, read and follow [INSTALL.md](INSTALL.md). It uses `scripts/install-nx729j-ios27-root.py` and flashes only `boot_b`; never repartition or erase protected partitions.

This repository owns RedMagic 8 Pro (NX729J, SM8550) board configuration,
peripherals, firmware selection, partition layout, power policy, packaging and
the porting record. Shared SM8550 resources and operations belong to
`UniXNU-sm8550-common`. The documentation site, component catalog, and common
build tools belong to `UniXNU`.

Read the following before editing:

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [repository format](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components) |
| Hardware | [Device trees](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), selected SoC README and DTSI |
| Components | Selected component README, catalog metadata, build interface, relevant source |
| Kernel | Selected OS profile, XNU source, [patch reference](https://unixnu.com/xnu/source-and-patches), ordered patch series |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI firmware](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up) |
| Migration | [Migration guide](https://unixnu.com/porting/migration) |

Search UniXNU's `components.toml` and read existing implementations before
adding a capability. Select components by interface, hardware scope, OS
ABI, and board dependencies. Use canonical component names in sources,
paths, build commands, and dependencies. Preserve source filenames,
runtime classes, bundle IDs, plugin filenames, symbols, and protocol IDs.

Use `dts/nx729j.dts` for board hardware and include the selected SoC DTSI.
Keep GPU votes and signed ZAP firmware inputs with the board. Inspect
`local.toml` and CLI overrides before changing source pins.

Run from a UniXNU checkout:

```sh
./unixnu defconfig nx729j_ios27_defconfig --device ../NX729J
./unixnu status --device ../NX729J --json
./unixnu tree --device ../NX729J
./unixnu build kernel --device ../NX729J
```

Use the README for firmware and payload inputs. Run existing checks
relevant to the change. Report commands, outputs, missing inputs, and
hardware observations separately. Record device boot, storage, display,
input, and GPU checkpoints.

Update the device's `porting.toml` and the
[record guide](https://unixnu.com/porting/records) requirements before
implementation. For storage, also read the [UFS guide](https://unixnu.com/porting/ufs).
Update each affected area's findings or evidence with its code change.
The documentation site renders this same record. Follow its schema and
completion levels for both maintainer and agent work.
