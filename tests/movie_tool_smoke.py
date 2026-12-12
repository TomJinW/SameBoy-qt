"""tools/movie/sbmovie.py against synthetic ROMs: movies stay replayable around watches and
checkpoints; watches, calls, trace, registers, batteries, states, the link cable and the
printer work. Run by CTest with SAMEBOY_MOVIE_LIB set to the built library."""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'movie'))
import sbmovie  # noqa: E402

LOOP = 0x15a      # runs once a frame: the joypad ROM right after its wait for LY 144
ROUTINE = 0x200   # ld a,$77 ; ld [$c020],a ; ret


def rom_with(code, table=b'', extra=None):
    """An original MBC1+RAM+battery cartridge running code at $150 (table at $1000)."""
    rom = bytearray(0x8000)
    rom[0x100:0x103] = b'\xc3\x50\x01'
    rom[0x147], rom[0x149] = 3, 2
    rom[0x150:0x150 + len(code)] = code
    rom[0x1000:0x1000 + len(table)] = table
    for address, data in (extra or {}).items():
        rom[address:address + len(data)] = data
    rom[0x14d] = (-sum(rom[0x134:0x14d]) - 25) & 0xff
    return bytes(rom)


# Reads the joypad every frame and folds it, with DIV, into a checksum at $C000.
JOYPAD = bytes([0x3e, 0x91, 0xe0, 0x40,
                0xf0, 0x44, 0xfe, 0x90, 0x20, 0xfa,
                0x3e, 0x20, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xcb, 0x37, 0x47,
                0x3e, 0x10, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xb0, 0x2f, 0x47,
                0x21, 0x00, 0xc0, 0x7e, 0x07, 0xa8, 0x4f, 0xf0, 0x04, 0x81, 0x22,
                0x7e, 0x3c, 0x22, 0x20, 0x01, 0x34,
                0xf0, 0x44, 0xfe, 0x90, 0x28, 0xfa,
                0x18, 0xc5])


def serial_rom(send, control):
    """Sends one byte over the link ($81 internal clock, $80 external) and keeps the reply at $C010."""
    return rom_with(bytes([0x3e, 0x91, 0xe0, 0x40, 0x3e, send, 0xe0, 0x01, 0x3e, control, 0xe0, 0x02,
                           0xf0, 0x02, 0xcb, 0x7f, 0x20, 0xfa, 0xf0, 0x01, 0xea, 0x10, 0xc0, 0x18, 0xfe]))


def printer_rom():
    """Sends Game Boy Printer packets (initialize, 640 bytes of tiles, print) from a table."""
    def packet(command, data=b''):
        body = bytes([command, 0, len(data) & 0xff, len(data) >> 8]) + data
        total = sum(body) & 0xffff
        return b'\x88\x33' + body + bytes([total & 0xff, total >> 8, 0, 0])
    table = packet(1) + packet(4, bytes([0xaa, 0xcc] * 320)) + packet(2, bytes([1, 0x13, 0xe4, 0x40])) + packet(0x0f) * 8
    n = len(table)
    code = bytes([0x21, 0x00, 0x10, 0x01, n & 0xff, n >> 8,
                  0x2a, 0xe0, 0x01, 0x3e, 0x81, 0xe0, 0x02, 0xf0, 0x02, 0xcb, 0x7f, 0x20, 0xfa,
                  0x0b, 0x78, 0xb1, 0x20, 0xee, 0x18, 0xfe])
    return rom_with(code, table)


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    folder = Path(tempfile.mkdtemp(prefix='movie-tool-'))
    rom_path = folder / 'joypad.gb'
    rom_path.write_bytes(rom_with(JOYPAD, extra={ROUTINE: bytes([0x3e, 0x77, 0xea, 0x20, 0xc0, 0xc9])}))

    # A movie made around breakpoints and checkpoints replays to the same memory.
    core = sbmovie.Core(rom_path)
    check(core.model == 'dmg', 'automatic model')
    core.run(30)
    mark = core.checkpoint()
    core.run(25, 'a')
    core.restore(mark)                                   # throw the 25 frames away
    for index, keys in enumerate(['right', 'a', 'b+up', 'start', 'left+select']):
        core.run(7, keys)
        if index == 2:
            stop = core.watch('exec', LOOP, stop=True)
            check(core.frame(0x10) is False and core.stopped, 'a stop watch ends the frame early')
            check(core.frame(0x10) is True, 'the same keys finish the frame')
            core.unwatch(stop)
            core.hits()
    core.run(20)
    check(not core.altered, 'watches and checkpoints do not alter the run')
    expected = core[0xc000:0xe000]
    movie = folder / 'joypad.sbmovie'
    core.write(movie)
    check(sbmovie.replay(movie, rom_path)[0xc000:0xe000] == expected, 'the movie replays to the same memory')
    check(len(sbmovie.read_movie(movie)[1]) == len(core.inputs) == 30 + 5 * 7 + 1 + 20, 'frames recorded')

    # Watches: executes, writes and reads, with bank, value, PC and registers.
    executed = core.watch('exec', LOOP)
    written = core.watch('write', 0xc000)
    joypad = core.watch('read', 0xff00)
    core.run(5, 'b')
    hits = core.hits()
    check(core.watch_count(executed) == 5 and all(h['pc'] == LOOP for h in hits if h['watch'] == executed),
          'one loop per frame, at the instruction')
    writes = [h for h in hits if h['watch'] == written]
    check(len(writes) == 5 and writes[-1]['value'] == core[0xc000] and writes[-1]['kind'] == 'write',
          'write hits carry the value written')
    check(all(0x150 <= h['pc'] < 0x200 for h in writes), 'write hits carry the PC')
    check(core.watch_count(joypad) == 5 * 5, 'five joypad reads per frame')
    for watch in (executed, written, joypad):
        core.unwatch(watch)
    check(core.until_pc(LOOP) == 0 and core.stopped and core.pc == LOOP + 2, 'until_pc stops after the instruction')
    core.frame(0)

    # Trace and profile.
    core.trace_enable(1024)
    core.run(1)
    trace = core.trace(16)
    check(len(trace) == 16 and all(0x150 <= address < 0x200 for _, address in trace), 'trace of the loop')
    busiest = core.profile(3, top=1)
    check(busiest and busiest[0][1] in range(0x150, 0x200), 'profile finds the loop')

    # Registers, calls and writes alter the run; such a run cannot become a movie.
    before = core.regs()
    check(core.call(ROUTINE) is not None and core[0xc020] == 0x77, 'call runs the routine')
    counter = core.word(0xc001)
    core.run(3)
    check(core.regs()['sp'] == before['sp'] and core.word(0xc001) == (counter + 3) & 0xffff,
          'the game carries on after the routine returns')
    core.set_regs(b=0x12, c=0x34)
    check(core.regs()['bc'] == 0x1234, 'set_regs')
    core.poke(0xc030, b'\x01\x02')
    check(core[0xc030:0xc032] == b'\x01\x02' and core.altered, 'poke alters the run')
    try:
        core.write(folder / 'altered.sbmovie')
    except RuntimeError:
        pass
    else:
        raise AssertionError('an altered run was written as a movie')

    # Batteries and states.
    battery = bytes(range(256)) * 32
    with_battery = sbmovie.Core(rom_path, battery=battery)
    check(with_battery.battery() == battery, 'battery loaded at power-on')
    state = core.save()
    from_state = sbmovie.Core(rom_path, state=state)
    check(from_state.model == 'dmg' and from_state[0xc030:0xc032] == b'\x01\x02', 'start from a state')

    # Link cable: each console receives the other's byte.
    first_path, second_path = folder / 'first.gb', folder / 'second.gb'
    first_path.write_bytes(serial_rom(0x5a, 0x81))
    second_path.write_bytes(serial_rom(0xa5, 0x80))
    first, second = sbmovie.Core(first_path), sbmovie.Core(second_path)
    link = sbmovie.Link(first, second)
    link.run(10)
    check(first[0xc010] == 0xa5 and second[0xc010] == 0x5a, 'bytes cross the link cable')
    check(first.altered, 'a linked run cannot become a movie')
    link.unlink()

    # Printer.
    printer_path = folder / 'printer.gb'
    printer_path.write_bytes(printer_rom())
    printing = sbmovie.Core(printer_path)
    printing.connect_printer()
    printing.run(180)
    width, rows, pixels = printing.printout(folder / 'paper.png')
    check(width == 160 and rows >= 16 and len(pixels) == 160 * rows * 4, f'printed {rows} rows')

    print(f'movie tool: replay, watches, trace, calls, battery, state, link and printer passed ({folder})')


if __name__ == '__main__':
    main()
