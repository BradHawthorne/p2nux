# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2026 Brad Hawthorne
"""Execute the actual receiver against a card that moves only on a falling clock edge.

The receiver (fruitjam_sd_rx.pio) waits for idle, then for each block's start bit, and pushes the block's
1,041 nibbles as 131 words; X holds the count, built by four instructions the engine executes before the
state machine runs. Here the program is assembled and compared with the words the kernel loads
(fruitjam_sd_rx_instr.h), the four X words are executed to show they leave 1040, and the program is
run cycle by cycle: the card presents nibble k after the clock's k-th falling edge, the RX FIFO holds eight
words, and a DMA takes 131 words a block and is re-armed some cycles after each block - so a late re-arm
fills the FIFO, stalls the state machine with the clock held, and the card waits. Every block must come
out exact whatever the gap between blocks and however late the re-arm; within a block every SD clock is
four slots, two high and two low - 13 system cycles at the divider's 3.25.
"""
from pathlib import Path
import random
import re

HERE = Path(__file__).resolve().parent
DRIVER = HERE.parents[2] / 'kernel/files/drivers/block/fruitjam_sd'
BLOCK = 1041            # 1024 data nibbles, 16 CRC nibbles, the end bit
WORDS = 131
STATUS = 145            # CMD6's 64-byte status: 128 data nibbles, 16 CRC nibbles, the end bit
STATUS_WORDS = 19
COND = {"": 0, "!x": 1, "x--": 2, "!y": 3, "y--": 4, "x!=y": 5, "pin": 6, "!osre": 7}
SRC = {"pins": 0, "x": 1, "y": 2, "null": 3, "status": 5, "isr": 6, "osr": 7}


def assemble(path, name):
    """The receivers' subset of pioasm (side_set 1, delays, labels, .wrap): words, wrap target, wrap."""
    labels, lines, active, wrap_target, wrap = {}, [], False, None, None
    for raw in path.read_text().splitlines():
        line = raw.split(';')[0].strip()
        if line.startswith('.program '):
            active = line.split()[1] == name
            continue
        if not active or not line or line.startswith('.side_set'):
            continue
        if line == '.wrap_target':
            wrap_target = len(lines)
        elif line == '.wrap':
            wrap = len(lines) - 1
        elif line.endswith(':'):
            labels[line[:-1]] = len(lines)
        else:
            lines.append(line)
    words = []
    for line in lines:
        m = re.match(r'^(.*?)\s+side\s+([01])(?:\s*\[(\d+)\])?$', line)
        assert m, line
        body, side, delay = m.group(1).strip(), int(m.group(2)), int(m.group(3) or 0)
        op, _, rest = body.partition(' ')
        args = [a.strip() for a in rest.split(',')] if rest else []
        if op == 'nop':
            w = 0xa042                                      # mov y, y
        elif op == 'jmp':
            w = (COND[args[0]] << 5 if len(args) == 2 else 0) | labels[args[-1]]
        elif op == 'in':
            w = 0x4000 | SRC[args[0]] << 5 | int(args[1]) & 31
        elif op == 'push':                                  # push [iffull] [block|noblock]: block by default
            w = 0x8000 | (0x40 if 'iffull' in rest.split() else 0) | (0 if 'noblock' in rest.split() else 0x20)
        elif op == 'set':                                   # set dest, data (the transmitter's pin directions)
            w = 0xe000 | {'pins': 0, 'x': 1, 'y': 2, 'pindirs': 4}[args[0]] << 5 | int(args[1], 0) & 31
        elif op == 'out':                                   # out dest, bits (32 encodes as 0)
            w = 0x6000 | {'pins': 0, 'x': 1, 'y': 2, 'null': 3, 'pindirs': 4}[args[0]] << 5 | int(args[1]) & 31
        elif op == 'mov':
            w = 0xa000 | SRC[args[0]] << 5 | SRC[args[1]]
        else:
            raise ValueError(line)
        words.append(w | (side << 4 | delay) << 8)
    return words, wrap_target or 0, len(words) - 1 if wrap is None else wrap


def header_words(name):
    text = (DRIVER / 'fruitjam_sd_rx_instr.h').read_text()
    body = re.search(r'\b' + name + r'\[[^\]]*\]\s*=\s*\{([^}]*)\}', text).group(1)
    return [int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]+', body)], text


def run_x_words(words, isr=0, count=0):
    """The X words executed as the engine executes them, from whatever ISR a stopped stream left: ISR shifting
    right, autopush at 32 bits - which must not fire, or a stale word reaches the FIFO."""
    x = 0
    for w in words:
        op = w >> 13
        if w == 0xa0c3:                                     # mov isr, null: the ISR and its count emptied
            isr, count = 0, 0
        elif op == 7 and (w >> 5) & 7 == 1:                 # set x, n
            x = w & 31
        elif op == 2 and (w >> 5) & 7 == 1:                 # in x, n
            n = w & 31 or 32
            isr = (isr >> n | (x & ((1 << n) - 1)) << (32 - n)) & 0xffffffff
            count += n
            assert count < 32, 'an autopush would take the constant into the FIFO'
        elif op == 5 and w & 0xff == 0x36:                  # mov x, ::isr
            x = int(f'{isr:032b}'[::-1], 2)
        else:
            raise ValueError(hex(w))
    return x


def execute(words, wrap_target, wrap, wire, blocks, rearm, x=BLOCK - 1, depth=8, limit=4_000_000, per_block=WORDS):
    """Blocks as the DMA delivered them (lists of per_block words), the clock's high and low runs, the stalls."""
    pc, y, isr, count, delay = 0, 0, 0, 0, 0
    fifo, got, words_in = [], [], []
    armed, left, rearm_at = True, per_block, None
    falls, clock, run_len, highs, lows, stalls = 0, 0, 0, [], [], 0
    for cycle in range(limit):
        if not armed and cycle >= rearm_at:
            armed, left = True, per_block
        if armed and fifo:
            words_in.append(fifo.pop(0))
            left -= 1
            if not left:
                got.append(words_in)
                words_in, armed = [], False
                if len(got) == blocks:
                    break
                rearm_at = cycle + rearm(len(got) - 1)
        if delay:
            delay, level = delay - 1, clock
        else:
            w = words[pc]
            level, d, op = w >> 12 & 1, w >> 8 & 15, w >> 13
            nxt = wrap_target if pc == wrap else pc + 1
            data = wire[min(falls, len(wire) - 1)]
            stalled = False
            if w & 0xe0ff == 0xa042:                        # nop
                pass
            elif w & 0xe0ff == 0xa041:                      # mov y, x
                y = x
            elif op == 0:
                cond, target = w >> 5 & 7, w & 31
                if cond == 0 or (cond == 6 and data & 1):
                    nxt = target
                elif cond == 4:
                    if y:
                        nxt = target
                    y = (y - 1) & 0xffffffff
                elif cond not in (0, 6):
                    raise ValueError(hex(w))
            elif w & 0xe0ff == 0x4004:                      # in pins, 4 - autopush at 32 bits
                if count + 4 >= 32 and len(fifo) >= depth:
                    stalled = True                          # the clock is high: the card holds its nibble
                else:
                    isr, count = isr >> 4 | data << 28, count + 4
                    if count >= 32:
                        fifo.append(isr)
                        isr, count = 0, 0
            elif w & 0xe0ff == 0x8020:                      # push block
                if len(fifo) >= depth:
                    stalled = True
                else:
                    fifo.append(isr)
                    isr, count = 0, 0
            else:
                raise ValueError(hex(w))
            if stalled:
                stalls += 1
            else:
                pc, delay = nxt, d
        if clock and not level:
            falls += 1
        if level != clock:
            (highs if clock else lows).append(run_len)
            run_len = 0
        run_len += 1
        clock = level
    return got, highs, lows, stalls


def frame(seed):
    rnd = random.Random(seed)
    return [rnd.randrange(16) for _ in range(1040)] + [15]


def packed(nibbles):
    out = [0] * WORDS
    for n, v in enumerate(nibbles[:1040]):
        out[n // 8] |= v << 4 * (n % 8)
    out[130] = nibbles[1040] << 28
    return out


def stream(words, wrap_target, wrap, lead, gaps, rearm, stale=3):
    blocks = [frame(1000 * lead + 17 * len(gaps) + k) for k in range(len(gaps) + 1)]
    wire = [0] * stale + [15] * lead
    for k, b in enumerate(blocks):
        wire += [0] + b + [15] * (gaps[k] if k < len(gaps) else 64)
    got, highs, lows, stalls = execute(words, wrap_target, wrap, wire, len(blocks), rearm)
    assert [packed(b) for b in blocks] == got
    assert min(highs) >= 2 and min(lows[1:]) >= 2       # lows[0] is the level before the first cycle
    if not stalls:
        # inside a block every clock is two slots high and two low; only the gaps between blocks run longer
        assert highs.count(2) == len(highs) and lows[1:].count(2) >= len(blocks) * BLOCK
    return stalls


def status_case(words, wrap_target, wrap, lead):
    """CMD6's status block through the same receiver, X = 144: 18 full words and the end bit alone in the 19th."""
    rnd = random.Random(lead)
    block = [rnd.randrange(16) for _ in range(STATUS - 1)] + [15]
    wire = [0] * 3 + [15] * lead + [0] + block + [15] * 64
    got, _, _, _ = execute(words, wrap_target, wrap, wire, 1, lambda k: 1, x=STATUS - 1, per_block=STATUS_WORDS)
    want = [0] * STATUS_WORDS
    for n, v in enumerate(block[:STATUS - 1]):
        want[n // 8] |= v << 4 * (n % 8)
    want[STATUS_WORDS - 1] = block[STATUS - 1] << 28
    assert got == [want], 'the status block did not land as 19 exact words'


# ---- the receiver for high speed, generated, at divider 1 ----

def hs_source(period, high, sample, push_after=False):
    """fruitjam_sd_rx's three loops at divider 1, every SD clock `period` system cycles with `high` of them high, and
    each loop's test - DAT0 for idle and start, the four lines for data - `sample` cycles after the rise. A test in the
    low phase costs each loop one more instruction: 15 words where the fixed program has 12. With `push_after` the
    data loop pushes after its sample (push iffull block, autopush off), one word more: a full FIFO then stalls the
    push with the sample already taken - the datasheet leaves open when a stalled autopushing IN samples."""
    lows_data = ['push iffull block', 'jmp y--, sample'] if push_after else ['jmp y--, sample']
    assert hs_valid(period, high, sample, push_after), (period, high, sample, push_after)
    def clock(label, test, lows):
        """one SD clock: the rise, the test at `sample`, then the low phase's instructions"""
        if sample < high:
            return ([f'{label}:', f'    nop side 1 [{sample - 1}]', f'    {test} side 1 [{high - sample - 1}]',
                     f'    {lows[0]} side 0 [{period - high - len(lows)}]'] + [f'    {l} side 0' for l in lows[1:]])
        out = [f'{label}:', f'    nop side 1 [{high - 1}]']
        if sample > high:
            out.append(f'    nop side 0 [{sample - high - 1}]')
        return out + [f'    {test} side 0 [{period - sample - 1 - len(lows)}]'] + [f'    {l} side 0' for l in lows]
    low_rest = period - high - 1 if sample < high else 0      # what a taken test leaves of the clock's low phase
    lines = ['.program fruitjam_sd_rx_hs', '.side_set 1']
    lines += clock('wait_idle', 'jmp pin, idle_seen', ['jmp wait_idle'])
    lines += ['idle_seen:', '.wrap_target', f'    mov y, x side 0 [{low_rest}]']
    lines += clock('wait_start', 'jmp pin, still_idle', ['jmp sample'])
    lines += ['still_idle:', f'    jmp wait_start side 0 [{low_rest}]']
    lines += clock('sample', 'in pins, 4', lows_data)
    lines += ['    push side 0', '.wrap']
    return '\n'.join(lines) + '\n'


def hs_valid(period, high, sample, push_after=False):
    """The timings a build keeps: delays within 4 bits, both phases at least two cycles, and room after the test for
    the low phase's instructions (one more with push_after when the test is in the low phase)."""
    room = period - 2 - (1 if push_after and sample >= high else 0)
    return period <= 18 and 2 <= high <= period - 2 and 1 <= sample <= room


def hs_program(period, high, sample, push_after=False):
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / 'hs.pio'
        path.write_text(hs_source(period, high, sample, push_after))
        return assemble(path, 'fruitjam_sd_rx_hs')


def execute_hs(words, wrap_target, wrap, wire, x, delay, hold, sync, seed=7, late=0, depth=8, autopush=True):
    """One block through the receiver at divider 1 against a high-speed card: the card drives nibble k of `wire` from
    `delay` cycles after the clock's k-th rising edge, holds nibble k - 1 until `hold` cycles after it, and between the
    two the lines are garbage; the PIO sees the pads `sync` cycles late. The DMA drains the `depth`-word FIFO from
    cycle `late`: a full FIFO stalls the IN that would autopush, its side-set held, and here the IN samples when it
    completes (one reading of the datasheet); without autopush the IN never stalls and push iffull block does.
    Returns the words (None when no block ended in time) and the clock's rising edges."""
    pc, y, isr, count, delay_left, level = 0, 0, 0, 0, 0, 0
    pushed, fifo, rises, settled = [], [], [], 0
    noise = random.Random(seed)
    for cycle in range(2 * len(wire) * 16 + late):
        if cycle >= late and fifo:
            pushed.append(fifo.pop(0))
        t = cycle - sync                                   # the pads' value the synchroniser hands over now
        while settled < len(rises) and t >= rises[settled] + delay:
            settled += 1
        changing = bool(rises) and settled < len(rises) and t >= rises[settled] + hold
        data = noise.randrange(16) if changing else wire[min(settled, len(wire) - 1)]
        if delay_left:
            delay_left -= 1
            clock = level
        else:
            w = words[pc]
            clock, d, op = w >> 12 & 1, w >> 8 & 15, w >> 13
            nxt = wrap_target if pc == wrap else pc + 1
            stalled = False
            if w & 0xe0ff == 0xa042:                        # nop
                pass
            elif w & 0xe0ff == 0xa041:                      # mov y, x
                y = x
            elif op == 0:
                cond, target = w >> 5 & 7, w & 31
                if cond == 0 or (cond == 6 and data & 1):
                    nxt = target
                elif cond == 4:
                    if y:
                        nxt = target
                    y = (y - 1) & 0xffffffff
                elif cond != 6:
                    raise ValueError(hex(w))
            elif w & 0xe0ff == 0x4004 and not autopush:     # in pins, 4: the shift count saturates
                isr, count = isr >> 4 | data << 28, min(count + 4, 32)
            elif w & 0xe0ff == 0x4004:                      # in pins, 4 - autopush at 32 bits
                if count + 4 >= 32 and len(fifo) >= depth:
                    stalled = True
                else:
                    isr, count = isr >> 4 | data << 28, count + 4
                    if count >= 32:
                        fifo.append(isr)
                        isr, count = 0, 0
            elif w & 0xe0ff == 0x8060:                      # push iffull block
                if count >= 32 and len(fifo) >= depth:
                    stalled = True
                elif count >= 32:
                    fifo.append(isr)
                    isr, count = 0, 0
            elif w & 0xe0ff == 0x8020:                      # push block: the block's end
                if len(fifo) >= depth:
                    stalled = True
                else:
                    return pushed + fifo + [isr], rises
            else:
                raise ValueError(hex(w))
            if not stalled:
                pc, delay_left = nxt, d
        if clock and not level:
            rises.append(cycle)
        level = clock
    return None, rises


def hs_eye(period, high, delay, hold, sync, push_after=False, stalls=False):
    """The sample points (cycles after the rise) a card's timing leaves readable: all but its changing window, seen
    `sync` cycles late - cyclic, since a point before the window reads the previous nibble and its start bit alike.
    An autopush build under back-pressure, if a stalled IN samples when it completes, keeps only the points after the
    window: completing after it, the IN reads the new nibble. A push_after build keeps the whole eye."""
    points = [sm for sm in range(1, period - 1) if hs_valid(period, high, sm, push_after)]
    if stalls and not push_after:
        return [sm for sm in points if sm - sync >= delay]
    return [sm for sm in points if not hold <= (sm - sync) % period < delay]


def hs_case(period, high, sample, delay, hold, sync, seed=1, late=0, push_after=False):
    """True when one 145-nibble block lands exact; the clock's periods are checked whatever the data (a stall
    stretches one, so then only that the others keep theirs)."""
    words, wt, wr = hs_program(period, high, sample, push_after)
    rnd = random.Random(seed)
    block = [rnd.randrange(16) for _ in range(STATUS - 1)] + [15]
    wire = [15] * 6 + [0] + block + [15] * 64
    got, rises = execute_hs(words, wt, wr, wire, STATUS - 1, delay, hold, sync, late=late, autopush=not push_after)
    spans = [b - a for a, b in zip(rises[2:], rises[3:])]
    stretched = [sp for sp in spans if sp != period]
    assert len(stretched) <= (1 if late else 0) and all(sp > period for sp in stretched), (period, high, sample, spans)
    assert not late or stretched, 'the late drain must stall the receiver'
    # a stall stretches a clock only after the FIFO filled: 72 nibbles in, before the block's end
    want = [0] * STATUS_WORDS
    for n, v in enumerate(block[:STATUS - 1]):
        want[n // 8] |= v << 4 * (n % 8)
    want[STATUS_WORDS - 1] = block[STATUS - 1] << 28
    return got == want


# High-speed timing at 324 MHz, a system cycle 3.09 ns: the card drives within 14 ns of the rise (5 cycles) and holds
# at least 2.5 ns (0 whole cycles assured); the pads add the input synchroniser's 2 cycles, or none when bypassed.
HS_CARDS = ((1, 1, 2), (3, 1, 2), (5, 0, 2), (4, 0, 0), (2, 1, 0))
HS_PERIODS = ((13, 6), (10, 5), (8, 4), (7, 3))           # 24.9, 32.4, 40.5 and 46.3 MHz at divider 1


def hs_run():
    """Every generated program keeps its period, and the sample points that land a block exact are exactly the eye
    the card's timing leaves - what the board's training will sweep for. Under back-pressure a push_after build
    keeps the whole eye; an autopush build, if its stalled IN samples late, only the half after the changing window -
    at 8 cycles a bit, a card at its full 14 ns and the synchronisers, none."""
    checked = 0
    for period, high in HS_PERIODS:
        for delay, hold, sync in HS_CARDS:
            for push_after in (False, True):
                points = [sm for sm in range(1, period - 1) if hs_valid(period, high, sm, push_after)]
                passing = [sm for sm in points if hs_case(period, high, sm, delay, hold, sync, push_after=push_after)]
                eye = hs_eye(period, high, delay, hold, sync, push_after)
                assert passing == eye and eye, (period, high, (delay, hold, sync), push_after, passing, eye)
                # a drain 1,500 cycles late fills the FIFO 72 nibbles in and holds the clock
                held = [sm for sm in points
                        if hs_case(period, high, sm, delay, hold, sync, late=1500, push_after=push_after)]
                assert held == hs_eye(period, high, delay, hold, sync, push_after, stalls=True), \
                    (period, high, (delay, hold, sync), push_after, held)
                checked += 2 * len(points)
    assert not hs_eye(8, 4, 5, 0, 2, stalls=True) and hs_eye(8, 4, 5, 0, 2, push_after=True, stalls=True)
    print(f'PASS {checked} high-speed receiver cases: built at divider 1 for 13, 10, 8 and 7 cycles a bit, each period '
          'exact, the points landing a block exact exactly the eye a card\'s delay, hold and the input synchronisers '
          'leave; with the FIFO full and the clock held, a build pushing after its sample keeps the whole eye')


def tx_words(low, high):
    """The transmitter's words as the builder makes them (linux/fruitjam_sd_tx_instr.h), assembled here."""
    import tempfile
    src = ('.program fruitjam_sd_tx_k7\n.side_set 1\n    set pindirs, 0b1111 side 0\n    out x, 32 side 0\nloop:\n'
           f'    out pins, 4 side 0 [{low - 2}]\n    nop side 0\n    jmp x--, loop side 1 [{high - 1}]\n'
           '    set pindirs, 0b0000 side 0 [1]\npark:\n    jmp park side 0\n')
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / 'tx.pio'
        path.write_text(src)
        return assemble(path, 'fruitjam_sd_tx_k7')


def execute_tx(words, nibbles):
    """The transmitter fed the count and the frame's nibbles (eight to a word, low first, autopull); returns the
    rising edges as (the nibble on the pins, cycles since it was driven, cycles until the pins next change)."""
    fifo = [len(nibbles) - 1]
    for k in range(0, len(nibbles), 8):
        fifo.append(sum(v << 4 * i for i, v in enumerate(nibbles[k:k + 8])))
    pc, x, osr, osr_left, delay_left, level, pins = 0, 0, 0, 0, 0, 0, 0
    drives, rises = [], []
    for cycle in range(40 * len(nibbles) + 200):
        if delay_left:
            delay_left -= 1
            clock = level
        else:
            w = words[pc]
            clock, d, op = w >> 12 & 1, w >> 8 & 15, w >> 13
            nxt = pc + 1
            if w & 0xe0e0 == 0xe080:                             # set pindirs
                pass
            elif w & 0xe0ff == 0x6020:                           # out x, 32: the count
                x = fifo.pop(0)
            elif w & 0xe0ff == 0x6004:                           # out pins, 4 (autopull at 32)
                if not osr_left:
                    osr, osr_left = fifo.pop(0), 32
                pins, osr, osr_left = osr & 15, osr >> 4, osr_left - 4
                drives.append(cycle)
            elif w & 0xe0ff == 0xa042:                           # nop
                pass
            elif op == 0 and (w >> 5 & 7) == 2:                  # jmp x--, loop
                if x:
                    nxt = w & 31
                x = (x - 1) & 0xffffffff
            elif op == 0 and (w >> 5 & 7) == 0:                  # jmp park: the frame is out
                break
            else:
                raise ValueError(hex(w))
            pc, delay_left = nxt, d
        if clock and not level:
            rises.append((cycle, pins))
        level = clock
    else:
        raise AssertionError('the frame never ended')
    edges = []
    for at, nib in rises:
        before = max((c for c in drives if c <= at), default=0)
        after = min((c for c in drives if c > at), default=None)
        edges.append((nib, at - before, None if after is None else after - at))
    return edges


def tx_run():
    """The builder's words are the assembler's, the shipped program is the build of 2 and 2, and every build sends the
    frame's nibbles at its rising edges with `low` cycles of setup and `high` of hold."""
    text = (DRIVER / 'fruitjam_sd_tx_instr.h').read_text()
    body = re.search(r'fruitjam_sd_tx_instr\[[^\]]*\]\s*=\s*\{([^}]*)\}', text).group(1)
    shipped = [int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]+', re.sub(r'/\*.*?\*/', '', body))]
    words, _, _ = tx_words(2, 2)
    assert words == shipped, ([hex(w) for w in words], [hex(w) for w in shipped])
    rnd = random.Random(5)
    frame = [rnd.randrange(16) for _ in range(1042)]
    checked = 0
    for low, high in ((2, 2), (4, 3), (4, 4), (3, 3), (5, 5)):
        edges = execute_tx(tx_words(low, high)[0], frame)
        assert [e[0] for e in edges] == frame, (low, high)
        assert all(e[1] >= low for e in edges), (low, high, min(e[1] for e in edges))
        assert all(e[2] is None or e[2] >= high for e in edges), (low, high)
        checked += 1
    print(f'PASS {checked} transmitter builds: the shipped program is the build of 2 and 2, every build sends the '
          'frame\'s 1,042 nibbles at its rising edges with `low` cycles of setup and `high` of hold')


# ---- the card's commands on PIO (fruitjam_sd_cmd_instr.h) ----

def cmd_words(tx_low, tx_high, sample, high, low, offset=0):
    """The command machine as the builder makes it, assembled here and its jumps moved to `offset`."""
    import tempfile
    src = ('.program fruitjam_sd_cmd\n.side_set 1\n.wrap_target\ntx:\n'
           f'    out pins, 1 side 0 [{tx_low - 1}]\n    jmp x--, tx side 1 [{tx_high - 1}]\nwait_rise:\n'
           f'    set pindirs, 0 side 1 [{sample - 1}]\n    jmp pin, wait_rise side 0 [{low - 1}]\nrise:\n'
           f'    nop side 1 [{sample - 1}]\n    in pins, 1 side 1 [{high - sample - 1}]\n'
           f'    jmp y--, rise side 0 [{low - 1}]\n    push side 0\n.wrap\n')
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / 'cmd.pio'
        path.write_text(src)
        words, wt, wr = assemble(path, 'fruitjam_sd_cmd')
    return [w + offset if w >> 13 == 0 else w for w in words], wt, wr


def crc7_bits(bits):
    c = 0
    for b in bits:
        top = c >> 6 & 1
        c = c << 1 & 0x7f
        if top ^ b:
            c ^= 0x09
    return bits + [c >> (6 - i) & 1 for i in range(7)] + [1]


def cmd_frame(first_bits, index, arg):
    return crc7_bits(first_bits + [index >> (5 - i) & 1 for i in range(6)] + [arg >> (31 - i) & 1 for i in range(32)])


def execute_cmd(words, wrap_target, wrap, command, response, mode, lead, delay, hold, sync, seed=1):
    """One 48-bit command and its 48-bit response, the machine at offset 0 with X, Y, the OSR and the line taken as the
    CPU leaves them. The card takes CMD at each rise; after the command's end bit it counts its driving edges - falls at
    default speed, rises in high-speed mode - and drives response bit k from `delay` cycles after edge lead + k,
    holding the previous level until `hold` cycles after it, garbage between, high before and after; the PIO sees the
    pad `sync` cycles late. Returns the bits the card took, each one's (setup, hold) in cycles, the words pushed and
    the rises after the end bit was driven."""
    first = 47 << 24 | 46 << 16 | int(''.join(map(str, command[:16])), 2)
    fifo = [int(''.join(map(str, command[16:])), 2)]
    osr, osr_count, x, y = first << 16 & 0xffffffff, 16, 47, 46        # pull, out x 8, out y 8
    pindir, level_out = 1, 1                                            # set pins 1, set pindirs 1
    isr, isr_count, pushed = 0, 0, []
    pc, delay_left, clock = wrap_target, 0, 0
    noise = random.Random(seed)
    changes, rises, took, pads = [], [], [], []
    edges, end, after = None, None, 0
    for cycle in range(40000):
        if pindir:
            pad = level_out
        elif edges is None:
            pad = 1
        elif any(e + hold <= cycle < e + delay for e in edges[lead:lead + 49]):
            pad = noise.randrange(2)
        else:
            k = sum(1 for e in edges if e + delay <= cycle) - 1 - lead
            pad = response[k] if 0 <= k < 48 else 1
        pads.append(pad)
        seen = pads[cycle - sync] if cycle >= sync else 1
        if delay_left:
            delay_left -= 1
            level = clock
        else:
            w = words[pc]
            level, d, op = w >> 12 & 1, w >> 8 & 15, w >> 13
            nxt = wrap_target if pc == wrap else pc + 1
            if op == 3 and w >> 5 & 7 == 0:                 # out pins, 1 (autopull at 32)
                if osr_count >= 32:
                    if not fifo:
                        break                                # stalled at the top: the command is over
                    osr, osr_count = fifo.pop(0), 0
                bit = osr >> 31 & 1
                osr, osr_count = osr << 1 & 0xffffffff, osr_count + 1
                if bit != level_out:
                    changes.append(cycle)
                level_out = bit
            elif op == 0:
                cond, target = w >> 5 & 7, w & 31
                if cond == 2:
                    nxt = target if x else nxt
                    x = (x - 1) & 0xffffffff
                elif cond == 4:
                    nxt = target if y else nxt
                    y = (y - 1) & 0xffffffff
                elif cond == 6:
                    nxt = target if seen else nxt
                else:
                    raise ValueError(hex(w))
            elif op == 7 and w >> 5 & 7 == 4:               # set pindirs
                if pindir and not w & 1:
                    changes.append(cycle)
                pindir = w & 1
            elif w & 0xe0ff == 0xa042:                       # nop
                pass
            elif op == 2 and w >> 5 & 7 == 0:               # in pins, 1 (autopush at 32)
                isr, isr_count = (isr << 1 | seen) & 0xffffffff, isr_count + 1
                if isr_count == 32:
                    pushed.append(isr)
                    isr, isr_count = 0, 0
            elif op == 4:                                    # push
                pushed.append(isr)
                isr, isr_count = 0, 0
            else:
                raise ValueError(hex(w))
            pc, delay_left = nxt, d
        if level and not clock:
            if end is not None:
                after += 1
            if len(took) < 48:
                took.append(level_out if pindir else 1)
                rises.append(cycle)
                if len(took) == 48:
                    edges = []
            elif mode == 'hs':
                edges.append(cycle)
        if clock and not level and edges is not None and mode == 'default':
            edges.append(cycle)
        clock = level
        if end is None and edges is not None and len(edges) > lead + 47:
            end = edges[lead + 47]
    else:
        raise AssertionError('the command never ended')
    timing = [(r - max([c for c in changes if c <= r], default=-100), min([c for c in changes if c > r], default=10**6) - r)
              for r in rises]
    return took, timing, pushed, after


def cmd_response(pushed):
    """The 48 bits as the engine assembles them: the start bit the wait consumed, then 32 and 15 from the two words."""
    if len(pushed) != 2:
        return None
    return [0] + [pushed[0] >> (31 - i) & 1 for i in range(32)] + [pushed[1] >> (14 - i) & 1 for i in range(15)]


def cmd_sweep(timing, leads=(2, 3, 64), delays=range(6), sync=2, seeds=(1, 2)):
    """The cases a timing gets wrong: the command not taken whole with two cycles of setup and one of hold, the
    response not captured exact, or a rise after the end bit the bit-bang would not make."""
    words, wt, wr = cmd_words(*timing)
    command, response = cmd_frame([0, 1], 17, 0x1234), cmd_frame([0, 0], 17, 0x900)
    bad = []
    for mode in ('default', 'hs'):
        for lead in leads:
            for delay in delays:
                for hold in range(min(delay, 1) + 1):
                    for seed in seeds:
                        took, timing_, pushed, after = execute_cmd(words, wt, wr, command, response, mode, lead,
                                                                    delay, hold, sync, seed)
                        if (took != command or any(s < 2 or h < 1 for s, h in timing_) or
                                cmd_response(pushed) != response or after > (mode == 'default')):
                            bad.append((mode, lead, delay, hold, seed))
    return bad


def cmd_run():
    """The shipped command machine is the builder's build of 7, 7, 11, 12 and 4 at offset 4; against a card driving on
    either edge, 0-9 cycles late with 0-1 of hold, answering 2-64 clocks after the command, it delivers the command
    whole, captures the response exact and makes no rise after the end bit the bit-bang would not. The first trial's
    build, sampling 8 cycles after the rise, fails a high-speed card 6 cycles late - one capture in ~6,000 on the board."""
    text = (DRIVER / 'fruitjam_sd_cmd_instr.h').read_text()
    shipped = tuple(int(re.search(rf'#define FRUITJAM_SD_CMD_{k}\s+(\d+)u', text).group(1))
                    for k in ('TX_LOW', 'TX_HIGH', 'SAMPLE', 'HIGH', 'LOW'))
    assert shipped == (7, 7, 11, 12, 4), shipped
    assert '#define FRUITJAM_SD_CMD_WRAP\t\t7u' in text and '#define FRUITJAM_SD_CMD_OFFSET\t\t4u' in text
    bad = cmd_sweep(shipped, delays=range(10))
    assert not bad, bad[:4]
    trial = cmd_sweep((7, 7, 8, 9, 5), leads=(3,), delays=(6, 9), seeds=(1,))
    assert trial and {b[0] for b in trial} == {'hs'}, "the first trial's sample fails a high-speed card 6 cycles late"
    print('PASS the command machine: the build of 7, 7, 11, 12 and 4 delivers every command whole and captures every '
          'response exact against a card on either edge, 0-9 cycles late, answering 2-64 clocks on, with no rise '
          "after the end bit the bit-bang would not make; the first trial's sample 8 cycles after the rise fails a "
          'high-speed card 6 cycles late')


def builds_run(text):
    """The kernel's builder (linux/fruitjam_sd_rx_instr.h, printed by test_rx_build.c) against the assembler: every
    timing it builds is the program the model assembles and executes."""
    seen = 0
    tx = 0
    cmd = 0
    for line in text.splitlines():
        f = line.split()
        if f[0] == 'txbuild':                       # the transmitter's builder: low, high, words
            low, high = int(f[1]), int(f[2])
            assert [int(v, 16) for v in f[3:]] == tx_words(low, high)[0], (low, high)
            tx += 1
            continue
        if f[0] == 'cmdbuild':                      # the command machine's builder: offset, timing, words
            offset, timing = int(f[1]), tuple(map(int, f[2:7]))
            assert [int(v, 16) for v in f[7:]] == cmd_words(*timing, offset=offset)[0], (offset, timing)
            cmd += 1
            continue
        assert f[0] == 'build', line
        period, high, sample, push_after, wt, wr = map(int, f[1:7])
        words, mwt, mwr = hs_program(period, high, sample, bool(push_after))
        assert [int(v, 16) for v in f[7:]] == words and (wt, wr) == (mwt, mwr), (period, high, sample, push_after)
        seen += 1
    wanted = {(p, h) for p, h in HS_PERIODS}
    assert seen and all(f' {p} {h} ' in text for p, h in wanted) and tx and cmd
    print(f'PASS {seen} receiver, {tx} transmitter and {cmd} command builds held to the assembler: the kernel builds '
          'what the model executes')


def run(builds=None):
    owned = HERE / 'fruitjam_sd_rx.pio'
    words, wt, wr = assemble(owned, 'fruitjam_sd_rx')
    loaded, text = header_words('fruitjam_sd_rx_instr')
    assert words == loaded, 'the kernel loads words the .pio does not assemble to'
    assert f'#define FRUITJAM_SD_RX_WRAP_TARGET {wt}\n' in text and f'#define FRUITJAM_SD_RX_WRAP {wr}\n' in text
    xwords, _ = header_words('fruitjam_sd_rx_x_instr')
    assert xwords == [0xa0c3, 0xe021, 0x4026, 0x4025, 0xa036]
    # from an empty ISR and from every count a stream can stop at (the board's first try failed on these)
    for stale in range(0, 32, 4):
        assert run_x_words(xwords, isr=0x5a5a5a5a, count=stale) == BLOCK - 1
    swords, _ = header_words('fruitjam_sd_rx_x_status_instr')
    assert f'#define FRUITJAM_SD_RX_STATUS_NIBBLES {STATUS}\n' in text and f'#define FRUITJAM_SD_RX_STATUS_WORDS {STATUS_WORDS}\n' in text
    for stale in range(0, 32, 4):
        assert run_x_words(swords, isr=0x5a5a5a5a, count=stale) == STATUS - 1
    for lead in (1, 7, 257):
        status_case(words, wt, wr, lead)
    # Divider 3.25 repeats over four slots: each SD bit gets 13 system cycles.
    ticks = [(n + 1) * 13 // 4 - n * 13 // 4 for n in range(64)]
    assert all(sum(ticks[n:n + 4]) == 13 for n in range(0, 61, 4))
    cases = 0
    for lead in (1, 7, 257):                      # low before idle is an older transfer, not a start token
        for gaps in ([], [0], [0, 1, 2, 3], [40, 0, 200]):
            for late in (lambda k: 1, lambda k: 5000, lambda k: (k * 7919) % 3000):
                stalls = stream(words, wt, wr, lead, gaps, late)
                if gaps and late(0) == 5000:
                    assert stalls, 'a late re-arm must hold the clock'
                cases += 1
    print(f'PASS {cases} receiver PIO cases: the loaded words, X = 1040, every block of a stream exact across '
          f'gaps of 0-200 clocks and re-arms up to 5,000 cycles late, 13-cycle SD period')
    hs_run()
    tx_run()
    cmd_run()
    if builds is not None:
        builds_run(builds)


if __name__ == '__main__':
    run()
