# Code of conduct

## This project is built with agentic AI

p2nux is developed primarily by AI coding assistants under the direction of its owner. This approach was chosen
early and is an established part of the project.

Our goal is a working Linux system for the Adafruit Fruit Jam. We disclose how the project is developed so
contributors know what to expect and can focus their efforts on improving it. General debate over whether AI should
be used is outside this repository's scope.

## What we need from contributors

The project's largest gap is expert human review. We welcome people who understand the relevant subsystems and can
examine the code, question its assumptions, and identify what the tests have missed.

Changes must be validated before acceptance: on the host where the logic can be tested independently, on the Fruit
Jam whenever hardware behavior is affected, and under QEMU where it models the relevant hardware.

### How changes are validated

1. **Prediction first.** Before running a test, record the expected outcome and the result that would disprove the
   claim being tested. These criteria remain part of the record.
2. **A meaningful baseline.** For a bug fix, first run the reproducer without the fix and demonstrate the failure.
   Repeat that negative control whenever the test harness changes. For new features and optimizations, establish a
   baseline and explicit acceptance criteria. Tests that pass both before and after remain useful as regression
   checks.
3. **Before and after.** Run the same test against the kernel without the change and with it. Board and QEMU
   comparisons use one test per boot, with QEMU results limited to the hardware it actually models.
4. **The exact version that ships.** Test the patch or source revision intended for merge, release, or upstream
   submission on its intended base. Record the revision, configuration, and tested artifact. Released binaries must
   match the tested artifacts byte for byte. Changes after validation require the affected checks to be repeated.
5. **Adversarial review.** Kernel changes and submissions to mainline Linux receive a separate review, kept apart
   from the implementation work, that attempts to break the code and challenge its supporting claims. Findings are
   addressed, and affected tests are repeated. This review may itself use AI; the record must identify how it was
   performed.
6. **Measured hardware claims.** Support hardware claims with measurements from the board. Otherwise, label them as
   hypotheses and identify the measurement needed to resolve them.
7. **A safe way back.** Before each board test, document how to restore a known image. End the test by restoring
   that image and verifying its checksum.
8. **Preserved evidence.** Keep predictions, logs, and results unchanged. Add corrections as dated notes rather than
   rewriting the original record.

Tests establish behavior under the conditions exercised. Expert review can uncover missing cases, faulty
assumptions, unnecessary complexity, and better designs.

Useful contributions include:

- identifying incorrect, unclear, or unnecessarily complicated code and explaining the problem;
- submitting fixes, tests, or documentation corrections;
- identifying claims whose supporting evidence is insufficient.

A clear defect report is valuable on its own. You do not need to provide replacement code to raise a technical
concern.

Human review and contributions are welcome throughout the project. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Critics are welcome

Even the strongest critics of AI-written code are welcome here, provided they follow this code of conduct and work
toward the same goal: a viable Linux for the Adafruit Fruit Jam.

Specific criticism helps us improve. Better implementations are welcome regardless of who or what wrote the existing
code. Improvements may include lower memory use, faster execution, smaller code, corrected behavior, broader test
coverage, or clearer design.

Contributions are evaluated under the same validation standards. Support performance claims with measurements,
correctness claims with evidence, and maintainability claims with a clear technical explanation. A human
contribution that measurably improves on AI-written code replaces it: that is how critics can reduce the project's
reliance on AI.

## Not a soapbox

This repository is not a soapbox for opinion or politics. The only considerations of merit are substance: building,
testing, documenting, and improving a viable Linux for the Adafruit Fruit Jam. General arguments about AI, political
debates, and personal disputes are outside its scope.

Comments whose sole purpose is to object to the use of AI will be closed or moderated. Specific technical criticism
of AI-written code is encouraged.

## How we work together

- Ground technical discussion in code, measurements, evidence, and clear reasoning.
- Make criticism specific. Identify the file, line, test, behavior, or claim at issue and explain the concern.
  Suggest a remedy where you can.
- Explain defects rather than applying labels such as "AI slop." A label alone gives contributors nothing they can
  investigate or fix.
- Be patient with questions and differing levels of experience.
- Do not harass, insult, or personally attack others.

Maintainers decide what is on topic and how these rules are applied. They may close discussions or pull requests,
remove comments, or restrict participation when necessary. These are project moderation decisions and do not require
continued debate.

Repeating a closed argument elsewhere without new technical evidence may be treated as a continuation of the same
discussion. New evidence about a technical issue remains welcome.

## Contact

Raise conduct concerns with the project owner, Brad Hawthorne, at [brad@aii.gs](mailto:brad@aii.gs).
