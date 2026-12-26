## Summary

What does this change do, and why?

## Scope check

- [ ] Targets the Adafruit Fruit Jam (RP2350B, Cortex-M33) without adding unrelated board abstraction.
- [ ] Follows the single-licence rule (`GPL-2.0-only`; DT bindings/DTS exceptions per `docs/provenance.md`; `firmware/c6-nic` is `Apache-2.0`).
- [ ] Every commit carries `Signed-off-by:` (and `Assisted-by:` if an AI assistant contributed).
- [ ] No credentials, SSIDs, LAN IP addresses, chip IDs, or local machine paths are included.

## Validation

- [ ] `python3 tools/ip-check.py` passes
- [ ] `python3 tools/test-all.py` passes (list any skipped suites)
- [ ] Hardware changes: tested on the Fruit Jam (include exact artifact hashes and before/after measurements)
- [ ] Documentation updated in the same change
