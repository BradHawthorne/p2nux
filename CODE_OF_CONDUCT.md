# Code of conduct

## This project is built with agentic AI

p2nux is developed mostly by an AI coding assistant, directed by its owner. That was decided early, and it is not
up for debate here. The project's goal is a working Linux system on the Fruit Jam, and arguing about whether AI
should have built it does not move it any closer.

We say this up front so that nobody is surprised, and so that the conversation can be about the work.

## What we need from people

The gap is human review. Every code change is validated, systematically, before it enters the tree: on the host
where the logic allows, on the Adafruit Fruit Jam itself whenever it touches the hardware, and under QEMU where
QEMU models that hardware. What it has not had is review by a human who knows the subsystem. We are openly looking
for people with that knowledge.

### How a change is validated

1. **Prediction first.** Before a test runs, we write down what it should show, and what result would prove the
   change wrong. Both go in the test's record, so the result can't be reinterpreted afterwards.
2. **Negative control.** The test runs first without the change and must show the bug. A test that passes either
   way proves nothing, and whenever the test harness changes, the unpatched run is repeated.
3. **Before and after.** The same test runs on the kernel without the change and with it, one test per boot, on
   the board and, where it models the hardware, under QEMU.
4. **The exact form that ships.** What is tested is byte for byte what is released or sent upstream, on the base
   it applies to.
5. **Adversarial review.** Kernel changes, and anything sent to mainline Linux, get a separate review kept apart
   from the work it checks, which tries to break the change and each claim made for it. Its findings are fixed
   and the affected tests are run again.
6. **Measured, not specified.** A hardware claim is measured on the board, or marked as a hypothesis that names
   the measurement that will settle it.
7. **A safe way back.** Every board test names how the board returns to a known image before it starts, and ends
   by restoring that image and checking its checksum.
8. **The record is kept.** Predictions, logs and results are kept unchanged; a correction is added as a dated note,
   never by rewriting the result.

This catches a great deal, but it is not a substitute for an expert's eye: tests show what a change does, not
whether it is the change an expert would have written.

If you have concerns about AI-written code, the most useful thing you can do with them is review it:

- point out code that is wrong, unclear or larger than it needs to be, and say why;
- send a better fix, a test, or a correction to the documentation;
- tell us where the evidence for a claim is too thin.

Human review and human contributions are welcome in every part of the project. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Critics are welcome

Even the strongest critics of AI-written code are welcome here, as long as they follow this code of conduct and
work toward the same goal: a viable Linux for the Adafruit Fruit Jam.

A critic is often the person best placed to improve the project. The way to replace AI-written code is to send
better code: a contribution that passes the same validation and shows, in numbers, that it is better. Smaller,
faster, uses less memory, fixes a case the old code missed, or is simpler to review with the same test results.
Human contributions that prove themselves that way replace the AI-written code they improve on.

## Not a soapbox

This repository is not a place for opinion or politics. The only thing that counts here is substance: what makes
a viable Linux for the Adafruit Fruit Jam. Issues, comments and pull requests about anything else will be closed.

## How we work together

- Keep discussion technical: code, measurements, evidence.
- Make criticism specific: name the file, line, test or claim, say what is wrong with it, and, where you can,
  what would fix it. "This is AI slop", or any objection to AI-written code as a category, is not a criticism
  of the work, however it is worded.
- Be patient with questions; not everyone here is a programmer.
- No harassment, insults or personal attacks.

Comments whose only point is that AI should not have been used will be closed, so the discussion stays on the
project. Technical criticism of AI-written code is not that: it is exactly what we are asking for.

The maintainers decide what is on topic. Closing an issue, a comment or a pull request under these rules is a
decision about the project, not a judgement of the person, and it does not have to be argued. Repeating a closed
point, or reopening it in another place, counts as the same comment.

## Contact

Raise conduct concerns with the project owner, Brad Hawthorne, at brad@sim.vu.
