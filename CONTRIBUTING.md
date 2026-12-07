# Contributing to GarnetAPU

Contributions are welcome, including hardware probe captures (`-gapuprobe`), bug fixes, kernel cache audit updates for new macOS builds, and documentation improvements.

## License and source hygiene

- All contributed source code must be compatible with the [MIT License](LICENSE). Do not copy GPL-2.0 or PolyForm-NC code into this repository.
- Never commit proprietary AMD firmware binaries, Apple kernel caches, `dyld_shared_cache` extracts, private LAN IP addresses, local filesystem paths, or machine UUIDs. `tools/check-hygiene.sh` blocks these automatically.
- Keep code comments factual and concise. When documenting hardware registers or wire formats, cite the exact upstream header or spec directly (for example, `Linux vcn_v3_0.c` or `Mesa ac_vcn_dec.h`).

## Development workflow

1. Read [docs/architecture.md](docs/architecture.md) and [docs/tahoe-abi-notes.md](docs/tahoe-abi-notes.md) before modifying kernel hooks, wire formats, or lifecycle locks.
2. Put hardware-independent parsers, wire encoders, and state machines in `src/common/` (C11) so they run under ASan/UBSan and the fuzzer on Linux and macOS.
3. Add or update unit tests in `tests/test_common.c`, hardware bring-up simulations in `tests/test_sim_bringup.c`, or fuzz coverage in `tests/fuzz_parsers.c` for any non-trivial logic change.
4. Keep commits focused on one logical change.

## Required checks before opening a pull request

Run the local offline checks before opening a pull request:

```bash
make CC=gcc test
make CC=clang test
make CC=clang fuzz
python3 tools/kc-audit.py --check-lock
bash tools/check-hygiene.sh
! grep -rn "routeMultiple(" src/plugin/
```

If your change touches `src/plugin/` or `src/common/` and you have `MacKernelSDK`, `Lilu`, and a macOS kernel cache available, also verify:

```bash
make -C src/plugin EMBED_FW=1
make audit-kext KC_DIR=/path/to/kc/dir
```

## Reporting bare-metal hardware results

If you test on real hardware, start with Stage 0 (`-gapuprobe`) from [docs/testing.md](docs/testing.md) and include:

- CPU / APU model, motherboard, BIOS version, and BIOS UMA frame buffer size
- Exact macOS build number (`sw_vers`) and OpenCore / Lilu version
- Companion GPUs and SIP configuration (`tools/install.sh --verify-full-sip`)
- Output from `sysctl debug.gapu_status` and sanitized logs from `tools/probe-collect.sh`
