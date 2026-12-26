# Contributing

p2nux is Linux for one board, the Adafruit Fruit Jam. Contributions are engineering: code, measurements and the
evidence behind them. The working rules are in [AGENTS.md](AGENTS.md); read them first. The project is built
with agentic AI and wants human review: see [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## Scope

- Technical content only (AGENTS.md rule 8).
- One target, the Fruit Jam (RP2350B, Cortex-M33). Support for other hardware in the distribution is out of scope
  by design.

## Licence and origin

- What you contribute is licensed **GPL-2.0-only**. Start each new file with
  `SPDX-License-Identifier: GPL-2.0-only` and your copyright line.
- Sign off each commit (`git commit -s`), certifying the
  [Developer Certificate of Origin](https://developercertificate.org/). If an AI tool assisted, add
  `Assisted-by: AGENT:MODEL`. The sign-off is yours: an AI tool adds it only on your explicit OK for that commit. A patch sent to Linux follows the kernel's own rules
  instead (AGENTS.md rule 7).
- Do not copy other people's code into the tree. Work from elsewhere is an input fetched by URL and checked by
  sha256 (AGENTS.md rule 3).
- The commit-msg hook checks the trailers. Enable it once per clone:
  `git config core.hooksPath tools/git-hooks`.

## What a change needs

1. A host test where the logic allows one.
2. A gate on the board, with its tool's own result, when it touches the hardware.
3. Its documentation in the same commit.
4. Its hardware claims measured on the board, or marked as hypotheses that name the measurement that will settle
   them (AGENTS.md, "Measured, not specified").
5. No stray files, duplicate owners or scaffolding left behind.

## Review

Review is wanted most of all. Most of the code so far was written with an AI assistant and tested on the board,
but not reviewed by an expert in the subsystem (README, "How this project is made"). An issue or a comment that
says "this is wrong" or "this can be smaller", with the reason, is a contribution in its own right.

Kernel changes need a human reviewer besides the author once the project has reviewers. Until then, each one
carries its board test, before and after.

Questions or technical feedback can also be sent to Brad Hawthorne at [brad@aii.gs](mailto:brad@aii.gs).
