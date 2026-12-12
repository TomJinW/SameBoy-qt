"""Drive the SameBoy core without a window: write SameBoy Qt input movies (.sbmovie)
and debug games from scripts.

    from sbmovie import Core
    core = Core("game.gb")            # powers on the model SameBoy Qt picks by default
    core.press("start")               # every frame is recorded
    core.write("game.sbmovie")        # play it with File > Play Movie... in SameBoy Qt

    core = Core("game.gb", state="game.s1")      # start from a SameBoy Qt state
    core.watch("exec", 0x4567, bank=3, stop=True) # breakpoint
    core.run(600)                                 # stops early at the breakpoint
    print(core.hits(), core.regs())

The core is libsameboy-movie (tools/movie/sbmovie.c), built with the app from the
same SameBoy sources. Set SAMEBOY_MOVIE_LIB to use a library at another path.
Movies and the debugging API: docs/movies.md.
"""
import base64
import collections
import ctypes
import hashlib
import os
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KEYS = {'right': 1, 'left': 2, 'up': 4, 'down': 8, 'a': 16, 'b': 32, 'select': 64, 'start': 128}
# GB_model_t values (SameBoy/Core/model.h); names are what movies record.
MODELS = {'dmg': 0x002, 'mgb': 0x100, 'sgb': 0x004, 'sgb-pal': 0x044, 'sgb2': 0x101,
          'cgb0': 0x200, 'cgb': 0x205, 'agb': 0x207, 'gbp': 0x227}
WATCH_KINDS = {'exec': 1, 'read': 2, 'write': 4}
REGISTERS = ('af', 'bc', 'de', 'hl', 'sp', 'pc')


class Hit(ctypes.Structure):
    """One watch hit (sbm_hit in sbmovie.c)."""
    _fields_ = [('frame', ctypes.c_uint64)] + [(name, ctypes.c_uint16) for name in (
        'watch', 'kind', 'bank', 'address', 'value', 'pc', 'pc_bank', 'af', 'bc', 'de', 'hl', 'sp')] \
        + [('stack', ctypes.c_uint16 * 6)]

    def as_dict(self):
        out = {name: getattr(self, name) for name, _ in self._fields_ if name != 'stack'}
        out['kind'] = {1: 'exec', 2: 'read', 4: 'write'}[self.kind]
        out['stack'] = list(self.stack)
        return out


def _library():
    candidates = [os.environ.get('SAMEBOY_MOVIE_LIB'),
                  ROOT / 'build-macos-arm64' / 'libsameboy-movie.dylib',
                  ROOT / 'build-linux' / 'libsameboy-movie.so']
    for path in candidates:
        if path and Path(path).exists():
            lib = ctypes.CDLL(str(path))
            break
    else:
        raise FileNotFoundError('Build libsameboy-movie first (./build-macos-arm64.sh), '
                                'or set SAMEBOY_MOVIE_LIB')
    P, u8, u16, u64, size, cp = (ctypes.c_void_p, ctypes.c_uint8, ctypes.c_uint16, ctypes.c_uint64,
                                 ctypes.c_size_t, ctypes.c_char_p)
    signatures = {
        'sbm_open': (P, [cp, size, cp, size, ctypes.c_int, u64, cp, size]),
        'sbm_close': (None, [P]),
        'sbm_state_size': (size, [P]), 'sbm_save_state': (None, [P, cp]),
        'sbm_load_state': (ctypes.c_int, [P, cp, size]), 'sbm_state_model': (ctypes.c_int, [cp, size]),
        'sbm_battery_size': (ctypes.c_int, [P]), 'sbm_save_battery': (ctypes.c_int, [P, cp, size]),
        'sbm_frame': (ctypes.c_int, [P, u8]), 'sbm_frame_count': (u64, [P]), 'sbm_altered': (ctypes.c_int, [P]),
        'sbm_peek': (u8, [P, u16]), 'sbm_peekn': (None, [P, u16, cp, ctypes.c_uint]),
        'sbm_poke': (None, [P, u16, cp, ctypes.c_uint]),
        'sbm_registers': (None, [P, ctypes.POINTER(u16)]), 'sbm_set_registers': (None, [P, ctypes.POINTER(u16)]),
        'sbm_call': (None, [P, u16]), 'sbm_call_active': (ctypes.c_int, [P]),
        'sbm_watch_add': (ctypes.c_int, [P, ctypes.c_uint, u16, u16, ctypes.c_int, ctypes.c_int]),
        'sbm_watch_remove': (None, [P, ctypes.c_int]), 'sbm_watch_count': (u64, [P, ctypes.c_int]),
        'sbm_hit_count': (ctypes.c_uint, [P]), 'sbm_hits_dropped': (u64, [P]),
        'sbm_take_hits': (ctypes.c_uint, [P, ctypes.POINTER(Hit), ctypes.c_uint]), 'sbm_hit_size': (size, []),
        'sbm_trace_enable': (ctypes.c_int, [P, size]), 'sbm_trace_position': (u64, [P]),
        'sbm_trace_read': (size, [P, ctypes.POINTER(ctypes.c_uint32), size]),
        'sbm_printer_connect': (None, [P]), 'sbm_paper_rows': (ctypes.c_uint, [P]),
        'sbm_paper': (ctypes.POINTER(ctypes.c_uint32), [P]), 'sbm_paper_clear': (None, [P]),
        'sbm_link': (None, [P, P]), 'sbm_unlink': (None, [P]), 'sbm_link_skew': (None, [P, ctypes.c_long]),
        'sbm_set_keys': (None, [P, u8]),
        'sbm_app_version': (cp, []), 'sbm_core_commit': (cp, []),
        'sbm_width': (ctypes.c_uint, [P]), 'sbm_height': (ctypes.c_uint, [P]),
        'sbm_pixels': (ctypes.POINTER(ctypes.c_uint32), [P]),
    }
    for name, (restype, argtypes) in signatures.items():
        function = getattr(lib, name)
        function.restype, function.argtypes = restype, argtypes
    if lib.sbm_hit_size() != ctypes.sizeof(Hit):
        raise RuntimeError('libsameboy-movie does not match sbmovie.py; rebuild it')
    return lib


_LIB = None


def library():
    global _LIB
    if _LIB is None:
        _LIB = _library()
    return _LIB


def default_model(rom):
    """romModelFamily in src/settings.h: SameBoy Qt's automatic model."""
    if len(rom) < 0x150 or rom[0x143] & 0x80:
        return 'cgb'
    if rom[0x146] == 3:
        return 'sgb2'
    if rom[0x14b] == 1 or (rom[0x14b] == 0x33 and rom[0x144:0x146] == b'01'):
        return 'cgb'
    return 'dmg'


def model_id(model):
    """A model name ('sgb2'), a GB_model_t number, or such a number as text ('0x205')."""
    if isinstance(model, int):
        return model
    return MODELS[model] if model in MODELS else int(model, 0)


def model_name(model):
    number = model_id(model)
    return next((name for name, value in MODELS.items() if value == number), f'0x{number:03x}')


def boot_name(model):
    """AppSettings::bootNameForModel: the boot ROM SameBoy Qt loads for a model."""
    number = model_id(model)
    if number == 0x100:
        return 'mgb_boot.bin'
    if number == 0x200:
        return 'cgb0_boot.bin'
    if number in (0x207, 0x227):
        return 'agb_boot.bin'
    if number in (0x004, 0x044):
        return 'sgb_boot.bin'
    if number == 0x101:
        return 'sgb2_boot.bin'
    if number == 0x002:
        return 'dmg_boot.bin'
    return 'cgb_boot.bin'


def _bytes(value):
    return None if value is None else value if isinstance(value, (bytes, bytearray)) else Path(value).read_bytes()


def write_png(path, width, height, pixels):
    """pixels: the core's 0xAARRGGBB words as little-endian bytes."""
    rgb = bytearray(width * height * 3)
    rgb[0::3], rgb[1::3], rgb[2::3] = pixels[2::4], pixels[1::4], pixels[0::4]
    rows = b''.join(b'\0' + bytes(rgb[y * width * 3:(y + 1) * width * 3]) for y in range(height))

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xffffffff)
    Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))


class Core:
    """One windowless core. Every completed frame is appended to self.inputs.

    rom_path: the ROM. model: a name from MODELS or a GB_model_t (default: what SameBoy Qt
    picks). state: a SameBoy state (path or bytes, e.g. a SameBoy Qt .s1) to start from; its
    model wins. battery: a .sav (path or bytes) loaded at power-on. seed fixes the power-on RAM.
    """

    def __init__(self, rom_path, model=None, seed=0, boot_dir=None, state=None, battery=None):
        self.lib = library()
        self.rom = Path(rom_path).read_bytes()
        state = _bytes(state)
        if state is not None:
            number = self.lib.sbm_state_model(state, len(state))
            if number < 0:
                raise RuntimeError('Not a SameBoy save state')
            model = number
        self.model = model_name(model if model is not None else default_model(self.rom))
        boot = ((Path(boot_dir) if boot_dir else ROOT / 'resources' / 'bootroms') / boot_name(self.model)).read_bytes()
        battery = _bytes(battery) or b''
        self.handle = self.lib.sbm_open(boot, len(boot), self.rom, len(self.rom), model_id(self.model), seed,
                                        battery, len(battery))
        if not self.handle:
            raise RuntimeError('The core did not finish the boot ROM')
        # Start from a loaded state, exactly as SameBoy Qt starts a replay.
        self.start_state = state if state is not None else self.save()
        self.load(self.start_state)
        self.inputs = bytearray()
        self.stopped = False           # the last run ended early at a stop watch
        self._pcs = collections.deque(maxlen=120)
        self._external_load = False
        self._trace_size = 0
        self.partner = None

    def close(self):
        if self.handle:
            self.lib.sbm_close(self.handle)
            self.handle = None

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    # ---- state ----
    def save(self):
        buffer = ctypes.create_string_buffer(self.lib.sbm_state_size(self.handle))
        self.lib.sbm_save_state(self.handle, buffer)
        return buffer.raw

    def load(self, state):
        """Loads a state (bytes or path). Before any input it becomes the movie's start; after
        input, a state from elsewhere means the inputs alone can no longer replay the run."""
        state = _bytes(state)
        if self.lib.sbm_load_state(self.handle, state, len(state)):
            raise RuntimeError('Could not load the state (another model?)')
        if getattr(self, 'inputs', None) is not None:
            if not self.inputs:
                self.start_state = state
            else:
                self._external_load = True

    def checkpoint(self):
        """A point to rewind to with restore(); keeps the input recorded so far."""
        return self.save(), len(self.inputs)

    def restore(self, checkpoint):
        state, length = checkpoint
        if self.lib.sbm_load_state(self.handle, state, len(state)):
            raise RuntimeError('Could not restore the checkpoint')
        del self.inputs[length:]

    def battery(self):
        """The cartridge's battery save (what SameBoy Qt writes as .sav)."""
        size = self.lib.sbm_battery_size(self.handle)
        buffer = ctypes.create_string_buffer(max(size, 1))
        if size and self.lib.sbm_save_battery(self.handle, buffer, size):
            raise RuntimeError('Could not read the battery')
        return buffer.raw[:size]

    def save_battery(self, path):
        Path(path).write_bytes(self.battery())

    @property
    def altered(self):
        """True once writes, register changes, calls, a link or a mid-frame key change made
        the run something the recorded inputs alone cannot replay."""
        return bool(self.lib.sbm_altered(self.handle)) or self._external_load

    # ---- input ----
    @staticmethod
    def mask(*names):
        value = 0
        for name in names:
            for part in name.split('+'):
                value |= KEYS[part]
        return value

    def frame(self, keys=0):
        """Runs one frame; False when a stop watch fired first (call again to finish it)."""
        done = bool(self.lib.sbm_frame(self.handle, keys))
        self.stopped = not done
        if done:
            self.inputs.append(keys)
            self._pcs.append(self.pc)
        return done

    def run(self, frames, *buttons):
        """Holds buttons for frames; returns the frames completed (fewer if a stop watch fired)."""
        keys = self.mask(*buttons)
        for count in range(frames):
            if not self.frame(keys):
                return count
        return frames

    def press(self, *buttons, hold=2, release=2):
        self.run(hold, *buttons)
        self.run(release)

    def run_until(self, condition, limit, *buttons):
        """Holds buttons until condition() is true; returns the frames it took."""
        keys = self.mask(*buttons)
        for count in range(limit):
            if condition():
                return count
            self.frame(keys)
        if condition():
            return limit
        raise TimeoutError(f'Condition not met in {limit} frames (frame {len(self.inputs)})')

    def until_pc(self, address, bank=None, limit=600, *buttons):
        """Runs until the CPU executes address (in bank, for banked ROM) and stops right after
        that instruction, mid-frame; returns the frames completed before it, or None if it never
        ran within limit frames (sbh's until:). frame() with the same keys finishes the frame."""
        watch = self.watch('exec', address, bank=bank, stop=True)
        try:
            keys = self.mask(*buttons)
            for count in range(limit):
                if not self.frame(keys):
                    return count
            return None
        finally:
            self.unwatch(watch)
            self.hits()

    def stuck(self):
        """True when the PC at the end of the last 120 frames stayed within 32 bytes (sbh)."""
        return len(self._pcs) == self._pcs.maxlen and max(self._pcs) - min(self._pcs) < 0x20

    # ---- memory and registers ----
    def __getitem__(self, address):
        if isinstance(address, slice):
            count = address.stop - address.start
            buffer = ctypes.create_string_buffer(count)
            self.lib.sbm_peekn(self.handle, address.start, buffer, count)
            return buffer.raw
        return self.lib.sbm_peek(self.handle, address)

    def __setitem__(self, address, value):
        self.poke(address, value)

    def poke(self, address, data):
        """Writes bytes (or one int) through the CPU bus; marks the core altered."""
        data = bytes([data & 0xff]) if isinstance(data, int) else bytes(data)
        self.lib.sbm_poke(self.handle, address, data, len(data))

    def word(self, address):
        return self[address] | self[address + 1] << 8

    def regs(self):
        """af bc de hl sp pc, the 8-bit halves, and the current rom/wram/sram banks."""
        values = (ctypes.c_uint16 * 9)()
        self.lib.sbm_registers(self.handle, values)
        out = dict(zip(REGISTERS + ('rom_bank', 'wram_bank', 'sram_bank'), values))
        for pair in ('af', 'bc', 'de', 'hl'):
            out[pair[0]], out[pair[1]] = out[pair] >> 8, out[pair] & 0xff
        return out

    def set_regs(self, **changes):
        """set_regs(hl=0xc000, a=3, pc=0x150): any of af..pc and a..l; marks the core altered."""
        values = self.regs()
        for name, value in changes.items():
            if name in REGISTERS:
                values[name] = value & 0xffff
            else:
                pair = next(p for p in ('af', 'bc', 'de', 'hl') if name in p)
                high = name == pair[0]
                values[pair] = (values[pair] & (0x00ff if high else 0xff00)) | ((value & 0xff) << (8 if high else 0))
        array = (ctypes.c_uint16 * 6)(*[values[name] for name in REGISTERS])
        self.lib.sbm_set_registers(self.handle, array)

    @property
    def pc(self):
        return self.regs()['pc']

    def call(self, address, wait=True, limit=600, keys=0, **registers):
        """Calls a routine from the current point with the given registers; every register comes
        back when it returns (sbh's callr / callnb). A far call through the game's own FarCall
        is call(0x0008, a=bank, hl=address) in many Game Boy games. With wait, runs until it
        returns and gives the frames it took (None if it did not return); marks the core altered."""
        if registers:
            self.set_regs(**registers)
        self.lib.sbm_call(self.handle, address)
        if not wait:
            return 0
        for count in range(limit):
            if not self.lib.sbm_call_active(self.handle):
                return count
            self.frame(keys)
        return None if self.lib.sbm_call_active(self.handle) else limit

    # ---- watches, breakpoints, trace ----
    def watch(self, kind, low, high=None, bank=None, stop=False):
        """Watches executes ('exec'), reads ('read') or writes ('write') of low..high; kinds
        combine with '+' ('read+write'). bank picks one ROM/SRAM/WRAM/VRAM bank. stop makes
        frame()/run() end early at a hit (a breakpoint). Returns an id for unwatch()."""
        kinds = 0
        for part in kind.split('+'):
            kinds |= WATCH_KINDS[part]
        index = self.lib.sbm_watch_add(self.handle, kinds, low, low if high is None else high,
                                       -1 if bank is None else bank, int(stop))
        if index < 0:
            raise RuntimeError('No free watch')
        return index

    def unwatch(self, index):
        self.lib.sbm_watch_remove(self.handle, index)

    def watch_count(self, index):
        """How many times the watch fired, including hits no longer queued."""
        return self.lib.sbm_watch_count(self.handle, index)

    def hits(self):
        """The queued watch hits as dicts (frame, watch, kind, bank, address, value, pc, pc_bank,
        af..sp, stack), oldest first; the queue empties. At most 65536 are kept between calls.
        pc is the instruction for an execute hit and the CPU's PC during a read or write (past
        the opcode); value is the byte read or written, or the opcode executed."""
        count = self.lib.sbm_hit_count(self.handle)
        if not count:
            return []
        buffer = (Hit * count)()
        count = self.lib.sbm_take_hits(self.handle, buffer, count)
        return [buffer[i].as_dict() for i in range(count)]

    def trace_enable(self, size=1 << 20):
        """Keeps the last size executed instructions for trace(); 0 turns it off."""
        if self.lib.sbm_trace_enable(self.handle, size):
            raise MemoryError('trace buffer')
        self._trace_size = size

    def trace(self, count=64):
        """The last count executed instructions as (bank, address), oldest first (sbh's trace)."""
        buffer = (ctypes.c_uint32 * count)()
        got = self.lib.sbm_trace_read(self.handle, buffer, count)
        return [(value >> 16, value & 0xffff) for value in buffer[:got]]

    def profile(self, frames, *buttons, top=40):
        """Runs frames and counts executed instructions per 16-byte block of ROM: the busiest
        (bank, address, count), as sbh's prof:."""
        if not self._trace_size:
            self.trace_enable()
        counts = collections.Counter()
        keys = self.mask(*buttons)
        for _ in range(frames):
            start = self.lib.sbm_trace_position(self.handle)
            self.frame(keys)
            executed = min(self.lib.sbm_trace_position(self.handle) - start, self._trace_size)
            for bank, address in self.trace(executed):
                if address < 0x8000:
                    counts[(0 if address < 0x4000 else bank, address & 0xfff0)] += 1
        return [(bank, address, count) for (bank, address), count in counts.most_common(top)]

    # ---- printer ----
    def connect_printer(self):
        """Connects a Game Boy Printer to the serial port."""
        self.lib.sbm_printer_connect(self.handle)

    def printout(self, path=None, clear=False):
        """Everything printed so far as (width 160, height, pixel bytes); with path, a PNG."""
        rows = self.lib.sbm_paper_rows(self.handle)
        pixels = ctypes.string_at(self.lib.sbm_paper(self.handle), rows * 160 * 4) if rows else b''
        if path and rows:
            write_png(path, 160, rows, pixels)
        if clear:
            self.lib.sbm_paper_clear(self.handle)
        return 160, rows, pixels

    # ---- screen ----
    def pixels(self):
        width, height = self.lib.sbm_width(self.handle), self.lib.sbm_height(self.handle)
        return width, height, ctypes.string_at(self.lib.sbm_pixels(self.handle), width * height * 4)

    def screenshot(self, path):
        write_png(path, *self.pixels())

    # ---- movie ----
    def write(self, path, author='', description=''):
        if self.altered:
            raise RuntimeError('This run used writes, register changes, calls, a link, a state from '
                               'elsewhere or mid-frame key changes; its inputs alone cannot replay it')
        write_movie(path, self.rom, self.model, self.start_state, self.inputs, author, description,
                    app=self.lib.sbm_app_version().decode(), core=self.lib.sbm_core_commit().decode())


class Link:
    """Two cores on a link cable (sbl): run frames on the first; the second runs alongside
    in lockstep with its own keys (set_keys). Both become altered: no movie."""

    def __init__(self, first, second):
        self.first, self.second = first, second
        first.lib.sbm_link(first.handle, second.handle)
        first.partner, second.partner = second, first

    def set_keys(self, *buttons):
        """Holds buttons on the second console from now on."""
        self.second.lib.sbm_set_keys(self.second.handle, Core.mask(*buttons))

    def skew(self, cycles):
        """Lets the first console run this many more cycles before the second catches up."""
        self.first.lib.sbm_link_skew(self.first.handle, cycles)

    def run(self, frames, *buttons):
        return self.first.run(frames, *buttons)

    def unlink(self):
        self.first.lib.sbm_unlink(self.first.handle)
        self.first.partner = self.second.partner = None


def write_movie(path, rom, model, state, inputs, author='', description='', app='', core=''):
    """app: the SameBoy Qt version; core: the SameBoy core commit the movie was made with."""
    lines = ['SameBoyQtMovie 1']
    if app:
        lines.append(f'sameboy-qt {app}')
    if core:
        lines.append(f'core {core}')
    lines += [f'rom-sha256 {hashlib.sha256(rom).hexdigest()}',
              f'model {model_name(model)}',
              f'frames {len(inputs)}']
    if author:
        lines.append('author ' + author.replace('\n', ' '))
    if description:
        lines.append('description ' + description.replace('\n', ' '))
    lines.append('state ' + base64.b64encode(state).decode())
    lines.append('input')
    index = 0
    while index < len(inputs):
        end = index
        while end < len(inputs) and inputs[end] == inputs[index]:
            end += 1
        lines.append(f'{end - index} {inputs[index]:02x}')
        index = end
    Path(path).write_text('\n'.join(lines) + '\n', encoding='utf-8')


def read_movie(path):
    header, inputs, reading_input = {}, bytearray(), False
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        if reading_input:
            if line.strip():
                count, keys = line.split()
                inputs += bytes([int(keys, 16)]) * int(count)
        elif line == 'input':
            reading_input = True
        elif ' ' in line:
            key, value = line.split(' ', 1)
            header[key] = value
    header['state'] = base64.b64decode(header['state'])
    return header, inputs


def replay(movie_path, rom_path):
    """Replays a movie in a fresh core; returns the core after its last frame."""
    header, inputs = read_movie(movie_path)
    core = Core(rom_path, state=header['state'])
    for keys in inputs:
        core.frame(keys)
    return core
