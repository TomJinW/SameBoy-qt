"""Write SameBoy Qt input movies (.sbmovie) from a script, without a window.

    from sbmovie import Core
    core = Core("game.gb")            # powers on the model SameBoy Qt picks by default
    core.press("start")               # every frame is recorded
    core.write("game.sbmovie")        # play it with File > Play Movie... in SameBoy Qt

The core is libsameboy-movie (tools/movie/sbmovie.c), built with the app from the
same SameBoy sources. Set SAMEBOY_MOVIE_LIB to use a library at another path.
Movie format: docs/movies.md.
"""
import base64
import ctypes
import hashlib
import os
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KEYS = {'right': 1, 'left': 2, 'up': 4, 'down': 8, 'a': 16, 'b': 32, 'select': 64, 'start': 128}
# GB_model_t values (SameBoy/Core/gb.h) and the boot ROM SameBoy Qt loads for each
# (AppSettings::bootName); the defaults match Preferences > Hardware "Automatic".
MODELS = {
    'dmg': (0x002, 'dmg_boot.bin'), 'mgb': (0x100, 'mgb_boot.bin'),
    'sgb': (0x004, 'sgb_boot.bin'), 'sgb2': (0x101, 'sgb2_boot.bin'),
    'cgb': (0x205, 'cgb_boot.bin'), 'agb': (0x207, 'agb_boot.bin'),
}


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
    lib.sbm_open.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t,
                             ctypes.c_int, ctypes.c_uint64]
    lib.sbm_state_size.restype = ctypes.c_size_t
    lib.sbm_save_state.argtypes = [ctypes.c_char_p]
    lib.sbm_load_state.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    lib.sbm_frame.argtypes = [ctypes.c_uint8]
    lib.sbm_frame_count.restype = ctypes.c_uint64
    lib.sbm_peek.argtypes = [ctypes.c_uint16]
    lib.sbm_peek.restype = ctypes.c_uint8
    lib.sbm_pc.restype = ctypes.c_uint16
    lib.sbm_pixels.restype = ctypes.POINTER(ctypes.c_uint32)
    lib.sbm_app_version.restype = lib.sbm_core_commit.restype = ctypes.c_char_p
    return lib


def default_model(rom):
    """romModelFamily in src/settings.h: SameBoy Qt's automatic model."""
    if len(rom) < 0x150 or rom[0x143] & 0x80:
        return 'cgb'
    if rom[0x146] == 3:
        return 'sgb2'
    if rom[0x14b] == 1 or (rom[0x14b] == 0x33 and rom[0x144:0x146] == b'01'):
        return 'cgb'
    return 'dmg'


class Core:
    """One windowless core. Every frame run through it is appended to self.inputs."""

    def __init__(self, rom_path, model=None, seed=0, boot_dir=None):
        self.lib = _library()
        self.rom = Path(rom_path).read_bytes()
        self.model = model or default_model(self.rom)
        model_id, boot_name = MODELS[self.model]
        boot = (Path(boot_dir) if boot_dir else ROOT / 'resources' / 'bootroms') / boot_name
        boot_bytes = boot.read_bytes()
        if self.lib.sbm_open(boot_bytes, len(boot_bytes), self.rom, len(self.rom), model_id, seed):
            raise RuntimeError('The core did not finish the boot ROM')
        # Start from a loaded state, exactly as SameBoy Qt starts a replay.
        self.start_state = self.save()
        self.load(self.start_state)
        self.inputs = bytearray()
        self.keys = 0

    # ---- state ----
    def save(self):
        buffer = ctypes.create_string_buffer(self.lib.sbm_state_size())
        self.lib.sbm_save_state(buffer)
        return buffer.raw

    def load(self, state):
        if self.lib.sbm_load_state(state, len(state)):
            raise RuntimeError('Could not load the state')

    def checkpoint(self):
        """A point to rewind to with restore(); keeps the input recorded so far."""
        return self.save(), len(self.inputs)

    def restore(self, checkpoint):
        state, length = checkpoint
        self.load(state)
        del self.inputs[length:]

    # ---- input ----
    @staticmethod
    def mask(*names):
        value = 0
        for name in names:
            for part in name.split('+'):
                value |= KEYS[part]
        return value

    def frame(self, keys=0):
        self.lib.sbm_frame(keys)
        self.inputs.append(keys)

    def run(self, frames, *buttons):
        keys = self.mask(*buttons)
        for _ in range(frames):
            self.frame(keys)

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

    # ---- inspection ----
    def __getitem__(self, address):
        if isinstance(address, slice):
            return bytes(self.lib.sbm_peek(a) for a in range(address.start, address.stop))
        return self.lib.sbm_peek(address)

    def word(self, address):
        return self[address] | self[address + 1] << 8

    @property
    def pc(self):
        return self.lib.sbm_pc()

    def screenshot(self, path):
        width, height = self.lib.sbm_width(), self.lib.sbm_height()
        data = ctypes.string_at(self.lib.sbm_pixels(), width * height * 4)
        rows = b''.join(b'\0' + b''.join(data[(y * width + x) * 4:(y * width + x) * 4 + 3][::-1]
                                         for x in range(width)) for y in range(height))

        def chunk(kind, body):
            return (struct.pack('>I', len(body)) + kind + body
                    + struct.pack('>I', zlib.crc32(kind + body) & 0xffffffff))
        Path(path).write_bytes(b'\x89PNG\r\n\x1a\n'
                               + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                               + chunk(b'IDAT', zlib.compress(rows, 6)) + chunk(b'IEND', b''))

    # ---- movie ----
    def write(self, path, author='', description=''):
        write_movie(path, self.rom, self.model, self.start_state, self.inputs, author, description,
                    app=self.lib.sbm_app_version().decode(), core=self.lib.sbm_core_commit().decode())


def write_movie(path, rom, model, state, inputs, author='', description='', app='', core=''):
    """app: the SameBoy Qt version; core: the SameBoy core commit the movie was made with."""
    lines = ['SameBoyQtMovie 1']
    if app:
        lines.append(f'sameboy-qt {app}')
    if core:
        lines.append(f'core {core}')
    lines += [f'rom-sha256 {hashlib.sha256(rom).hexdigest()}',
              f'model {model}',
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
