// A movie recorded from live input in one emulator replays to the same memory in another.
#include "../src/emulator.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QDir>
#include <QThread>
#include <cstdio>
#include <cstring>
#include <set>

// Original synthetic MBC1+RAM cartridge. Every frame it reads the joypad and folds the buttons
// and the DIV timer into a checksum at $C000 (a frame counter follows at $C001), so a replay
// that differs by one button or one cycle ends with different memory. The clock variant is an
// MBC3 with a real-time clock that also keeps the clock's seconds at $C003 every frame.
static QByteArray inputRom(bool clock = false)
{
    QByteArray rom(0x8000, '\0');
    auto *bytes = reinterpret_cast<uint8_t *>(rom.data());
    bytes[0x100] = 0xc3; bytes[0x101] = 0x50; bytes[0x102] = 0x01;
    bytes[0x147] = clock ? 0x10 : 3; bytes[0x149] = 2;
    const uint8_t clockCode[] = {
        0x3e, 0x91, 0xe0, 0x40, 0x3e, 0x0a, 0xea, 0x00, 0x00,       // LCD on, RAM and clock enabled
        0x3e, 0x0c, 0xea, 0x00, 0x40, 0xaf, 0xea, 0x00, 0xa0,       // clock running (DH = 0)
        0x3e, 0x08, 0xea, 0x00, 0x40,                               // seconds register
        0xf0, 0x44, 0xfe, 0x90, 0x20, 0xfa,
        0x3e, 0x20, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xcb, 0x37, 0x47,
        0x3e, 0x10, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xb0, 0x2f, 0x47,
        0x21, 0x00, 0xc0, 0x7e, 0x07, 0xa8, 0x4f, 0xf0, 0x04, 0x81, 0x22,
        0x7e, 0x3c, 0x22, 0x20, 0x01, 0x34,
        0xaf, 0xea, 0x00, 0x60, 0x3e, 0x01, 0xea, 0x00, 0x60, 0xfa, 0x00, 0xa0, 0xea, 0x03, 0xc0, // latch, seconds
        0xf0, 0x44, 0xfe, 0x90, 0x28, 0xfa,
        0x18, 0xb6};
    const uint8_t code[] = {
        0x3e, 0x91, 0xe0, 0x40,                                     // LCD on
        0xf0, 0x44, 0xfe, 0x90, 0x20, 0xfa,                         // wait for LY 144
        0x3e, 0x20, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xcb, 0x37, 0x47,         // d-pad
        0x3e, 0x10, 0xe0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xf0, 0x00, 0xe6, 0x0f, 0xb0, 0x2f, 0x47, // buttons
        0x21, 0x00, 0xc0, 0x7e, 0x07, 0xa8, 0x4f, 0xf0, 0x04, 0x81, 0x22, // [$C000] = rlc ^ keys + DIV
        0x7e, 0x3c, 0x22, 0x20, 0x01, 0x34,                         // frame counter
        0xf0, 0x44, 0xfe, 0x90, 0x28, 0xfa,                         // leave LY 144
        0x18, 0xc5};
    if (clock) std::memcpy(bytes + 0x150, clockCode, sizeof(clockCode));
    else std::memcpy(bytes + 0x150, code, sizeof(code));
    uint8_t checksum = 0;
    for (unsigned i = 0x134; i <= 0x14c; i++) checksum = checksum - bytes[i] - 1;
    bytes[0x14d] = checksum;
    return rom;
}

static QByteArray workRam(Emulator &emulator)
{
    QByteArray ram;
    emulator.execute([&ram](GB_gameboy_t *gb) {
        for (unsigned address = 0xc000; address < 0xe000; ++address) ram.append(char(GB_safe_read_memory(gb, uint16_t(address))));
        return QString();
    });
    return ram;
}

static bool waitFor(const std::function<bool()> &condition, int milliseconds)
{
    QElapsedTimer timer; timer.start();
    while (!condition()) {
        if (timer.elapsed() > milliseconds) return false;
        QThread::msleep(5);
    }
    return true;
}

// Records live input on recorder (from now or from power-on), replays it on a fresh core after
// delay milliseconds, and compares work RAM. Returns false with a message on stderr.
static bool recordAndReplay(Emulator &recorder, const QByteArray &rom, const QByteArray &boot, const QString &savePath,
                            bool powerOn, int delay, const char *label)
{
    recorder.setKeys(0x11); QThread::msleep(60); // keys held when recording starts
    if (const auto error = recorder.startMovieRecording(powerOn); !error.isEmpty()) {
        std::fprintf(stderr, "Start recording: %s\n", qPrintable(error)); return false;
    }
    // Live input that changes every few frames, as a player's would.
    const uint8_t pattern[] = {0x00, 0x01, 0x10, 0x81, 0x00, 0x44, 0x20, 0x0a, 0x00, 0xf0};
    for (const auto keys : pattern) { recorder.setKeys(keys); QThread::msleep(70); }
    recorder.setKeys(0);
    recorder.setPaused(true);
    const auto movie = recorder.takeMovieRecording();
    const auto expected = workRam(recorder);
    if (!movie || movie->keys.size() < 30 || !movie->stopReason.isEmpty() || recorder.movieRecording()) {
        std::fputs("The recording is missing, too short or ended early\n", stderr); return false;
    }
    if (std::set<uint8_t>(movie->keys.begin(), movie->keys.end()).size() < 4) {
        std::fputs("The recording did not capture the changing input\n", stderr); return false;
    }
    QThread::msleep(delay);
    Emulator player(rom, boot, savePath, 0);
    player.start();
    player.startMovie(movie->state, movie->keys, boot, true);
    const auto length = qint64(movie->keys.size());
    if (!waitFor([&] { return !player.moviePlaying() && player.movieFrame() == length && player.paused(); }, 20000)) {
        std::fputs("The replay did not finish\n", stderr); return false;
    }
    const auto replayed = workRam(player);
    std::printf("%s: %lld frames, checksum %02x/%02x, clock second %d/%d\n", label, (long long)length,
                uint8_t(expected[0]), uint8_t(replayed[0]), uint8_t(expected[3]), uint8_t(replayed[3]));
    player.requestInterruption(); player.wait();
    recorder.setPaused(false);
    if (replayed != expected) { std::fputs("The replay ended with different work RAM\n", stderr); return false; }
    return true;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir directory(QDir::currentPath() + "/movie-smoke-XXXXXX");
    QFile bootFile(QString(BOOT_ROM_DIR) + "/dmg_boot.bin");
    if (!directory.isValid() || !bootFile.open(QIODevice::ReadOnly)) return 1;
    const auto boot = bootFile.readAll(), rom = inputRom();

    Emulator recorder(rom, boot, directory.filePath("a.sav"), 0);
    recorder.start();
    // Power-on RAM is random: the cartridge runs once its frame counter moves frame by frame.
    auto frameCounter = [](Emulator &e) { const auto ram = workRam(e); return uint8_t(ram[1]) | uint8_t(ram[2]) << 8; };
    auto cartridgeRuns = [&](Emulator &e) {
        const int before = frameCounter(e); QThread::msleep(100); const int moved = (frameCounter(e) - before) & 0xffff;
        return moved >= 3 && moved <= 12;
    };
    if (!waitFor([&] { return cartridgeRuns(recorder); }, 15000)) { std::fputs("The test ROM never ran\n", stderr); return 1; }
    for (bool powerOn : {false, true, false})
        if (!recordAndReplay(recorder, rom, boot, directory.filePath("b.sav"), powerOn, 0, powerOn ? "from power-on" : "from now"))
            return 1;
    {
        // A cartridge clock synced to the host would move on before a later replay.
        const auto clockRom = inputRom(true);
        Emulator clockRecorder(clockRom, boot, directory.filePath("c.sav"), 0);
        clockRecorder.start();
        if (!waitFor([&] { return cartridgeRuns(clockRecorder); }, 15000)) { std::fputs("The clock ROM never ran\n", stderr); return 1; }
        if (!recordAndReplay(clockRecorder, clockRom, boot, directory.filePath("d.sav"), false, 1500, "clock cartridge"))
            return 1;
        clockRecorder.requestInterruption(); clockRecorder.wait();
    }

    // Rewind cannot be replayed: it ends the recording, which keeps the frames before it.
    if (!recorder.startMovieRecording(false).isEmpty()) return 1;
    QThread::msleep(100);
    recorder.setActions(8);
    if (!waitFor([&] { return recorder.movieRecordingStopped(); }, 5000)) { std::fputs("Rewind did not end the recording\n", stderr); return 1; }
    recorder.setActions(0);
    const auto rewound = recorder.takeMovieRecording();
    if (!rewound || rewound->stopReason.isEmpty() || rewound->keys.empty()) { std::fputs("Rewind lost the recording\n", stderr); return 1; }
    recorder.requestInterruption(); recorder.wait();
    return 0;
}
