#include "boundedfile.h"
#include "mainwindow.h"
#include "core_version.h"
#include "emulator.h"
#ifdef SAMEBOY_MOBILE_ADAPTER
#include "mobile/mobileadapter.h"
#endif
#include "videorecorder.h"
#include "debuggerbridge.h"
#include <QFormLayout>
#include <QNetworkInterface>
#include <QLineEdit>
#include <QSet>
#include <QDialog>
#include <QLabel>
#include <QComboBox>
#include <QCheckBox>
#include "screenwidget.h"
#include "cheatsdialog.h"
#include "audiobuffer.h"
#include "storagepaths.h"
#include "cartridgeinstance.h"
#include "stateio.h"
#include "debugviews.h"
#include "debugconsole.h"
#include "aidebugserver.h"
#include "windowplacement.h"
#include <QStackedWidget>
#include <QActionGroup>
#include <QApplication>
#include "audiooutput.h"
#include <QClipboard>
#include <QDataStream>
#include <QUuid>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QMenuBar>
#include <QMessageBox>
#include <QCoreApplication>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUrl>
#include <QTimer>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QVBoxLayout>

namespace {
QSettings history() { return QSettings(QSettings::IniFormat, QSettings::UserScope, "SameBoyQt", "SameBoyQt"); }
QString writeFile(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return QObject::tr("Could not write %1: %2").arg(path, file.errorString());
    return {};
}
}

void MainWindow::buildMenus()
{
    auto add = [this](QMenu *menu, const QString &title, const QString &shortcut,
                      std::function<void()> callback, bool game = false) {
        auto *action = menu->addAction(title);
        if (!shortcut.isEmpty()) action->setShortcut(QKeySequence(shortcut));
        connect(action, &QAction::triggered, this, std::move(callback));
        if (game) gameActions_.append(action);
        return action;
    };
    auto unavailable = [](QMenu *menu, const QString &title, const QString &shortcut, const QString &reason) {
        auto *action = menu->addAction(title);
        if (!shortcut.isEmpty()) action->setShortcut(QKeySequence(shortcut));
        action->setEnabled(false); action->setToolTip(reason); action->setStatusTip(reason);
        menu->setToolTipsVisible(true); return action;
    };
    auto *file = menuBar()->addMenu(tr("&File"));
    add(file,tr("New Window"),"Ctrl+Shift+N",[this]{auto*window=new MainWindow;window->setAttribute(Qt::WA_DeleteOnClose);window->show();placeNewWindow(window,this);});
    openRomAction_=add(file, tr("Open…"), "Ctrl+O", [this] { chooseRom(); });
    add(file, tr("Hot Swap Cartridge…"), "Ctrl+Alt+O", [this] { hotSwap(); }, true);
    recent_ = file->addMenu(tr("Open Recent")); refreshRecent();
    file->addSeparator();
    add(file, tr("New Cartridge Instance…"), "Ctrl+N", [this] {
        const bool paused = pause_->isChecked(); pause_->setChecked(true);
        auto path = QFileDialog::getSaveFileName(this,tr("New Cartridge Instance"),QFileInfo(romSource_).completeBaseName()+".gbcart",tr("Cartridge instance (*.gbcart)"));
        if (!path.isEmpty()) {
            if (!path.endsWith(".gbcart",Qt::CaseInsensitive)) path += ".gbcart";
            if (QFileInfo::exists(path) || !QDir().mkpath(path)) QMessageBox::warning(this,tr("Cartridge Instance"),tr("Choose a new, unused cartridge instance path."));
            else {
                const auto error = writeFile(QDir(path).filePath("rom.gbl"),cartridgeInstanceDescriptor(path,romSource_));
                if (!error.isEmpty()) QMessageBox::warning(this,tr("Cartridge Instance"),error);
                else if (openRom(path)) return;
            }
        }
        pause_->setChecked(paused);
    }, true);
    file->addSeparator();
#ifdef Q_OS_MACOS
    add(file,tr("Close"),QKeySequence(QKeySequence::Close).toString(),[this]{close();});
    add(file,tr("Close ROM"),{},[this]{closeCartridge();},true);
#else
    add(file, tr("Close"), "Ctrl+W", [this] { closeCartridge(); }, true);
#endif
    saveRomAction_=add(file, tr("Save ROM Modifications"), "Ctrl+Alt+Shift+S", [this] { saveRom(false); }, true);
    saveRomAsAction_=add(file, tr("Save ROM Modifications As…"), "Ctrl+Alt+Shift+E", [this] { saveRom(true); }, true);
    auto *reload = add(file, tr("Reload ROM"), "Ctrl+Shift+R", [this] { if (!romPath_.isEmpty()) openRom(romPath_); }, true);
    file->addSeparator();
    add(file, tr("Play Movie…"), {}, [this] { playMovie(); }, true);
    stopMovieAction_ = add(file, tr("Stop Movie"), {}, [this] { stopMovie(); }, true);
    recordMovieAction_ = add(file, tr("Record Movie…"), {}, [this] { recordMovie(false); }, true);
    recordMoviePowerOnAction_ = add(file, tr("Record Movie from Power On…"), {}, [this] { recordMovie(true); }, true);
    finishRecordingAction_ = add(file, tr("Finish Movie Recording"), {}, [this] { finishMovieRecording(); }, true);
    file->addSeparator();
#ifdef Q_OS_MACOS
    preferencesAction_=add(file,tr("Settings…"),{},[this]{showPreferences();});
    preferencesAction_->setMenuRole(QAction::PreferencesRole);
    preferencesAction_->setShortcut(QKeySequence::Preferences);
#else
    preferencesAction_=add(file,tr("Preferences…"),"Ctrl+,",[this]{showPreferences();});
#endif
    preferencesAction_->setObjectName("preferencesAction");
    add(file,tr("Camera Settings…"),{},[this]{showPreferences(4);});
    file->addSeparator();
    add(file,tr("Exit"),"Ctrl+Q",[]{QApplication::closeAllWindows();});

    auto *emulation = menuBar()->addMenu(tr("&Emulation"));
    resetAction_=add(emulation, tr("Reset"), "Ctrl+R", [this] { resetGame(false); }, true);
    add(emulation, tr("Quick Reset"), "Ctrl+Alt+R", [this] { resetGame(true); }, true);
    emulation->addAction(reload);
    pause_ = add(emulation, tr("Pause"), "Ctrl+P", [] {}, true);
    pause_->setCheckable(true);
    connect(pause_, &QAction::toggled, this, [this](bool paused) {
        clearInput(); if (emulator_) emulator_->setPaused(paused);
        if(linkPartner_&&linkPartner_->pause_->isChecked()!=paused)linkPartner_->pause_->setChecked(paused);
        if(audioBuffer_)audioBuffer_->clear();
        if (audio_) { if (paused) audio_->suspend(); else audio_->resume(); }
    });
    auto *models = modelMenu_=emulation->addMenu(tr("Emulated Model"));
    auto *modelGroup = new QActionGroup(this);
    const QStringList names{tr("Pick Automatically"),"Game Boy","Game Boy Pocket/Light","Super Game Boy","Game Boy Color","Game Boy Advance"};
    const int hardware[] = {0,1,1,3,2,4};
    for (int i = 0; i < names.size(); ++i) {
        auto *action = add(models, names[i], {}, [this, i, value = hardware[i]] { changeModel(value, i == 2); });
        action->setCheckable(true); action->setData(i); modelGroup->addAction(action); modelActions_.append(action);
        if (i == 0) models->addSeparator();
    }
    emulation->addSeparator();
    auto *save = saveStateMenu_=emulation->addMenu(tr("Save State")); auto *load = loadStateMenu_=emulation->addMenu(tr("Load State"));
    gameActions_.append(save->menuAction());gameActions_.append(load->menuAction());
    for (int slot = 1; slot <= 10; ++slot) {
        const auto digit = QString::number(slot % 10);
        add(save, tr("Slot %1").arg(slot), "Ctrl+" + digit, [this, slot] { saveState(slot, false); }, true);
        add(load, tr("Slot %1").arg(slot), "Ctrl+Shift+" + digit, [this, slot] { saveState(slot, true); }, true);
    }
    emulation->addSeparator();
    screenshotAction_=add(emulation, tr("Save Screenshot"), "Ctrl+S", [this] { saveScreenshot(false); }, true);
    add(emulation, tr("Save Screenshot As…"), "Ctrl+Alt+S", [this] { saveScreenshot(true); }, true);
    add(emulation, tr("Copy Screenshot"), "Ctrl+Shift+S", [this] { QApplication::clipboard()->setImage(screen_->screenshot()); screen_->showMessage(tr("Screenshot copied")); }, true);
    emulation->addSeparator();
    record_ = add(emulation, tr("Start Audio Recording…"), "Ctrl+Shift+A", [this] { toggleRecording(); }, true);
    videoRecordAction_=add(emulation,tr("Start Video Recording…"),"Ctrl+Shift+V",[this]{toggleVideoRecording();},true);
    mute_ = add(emulation, tr("Mute Sound"), "Ctrl+M", [] {});
    mute_->setCheckable(true);
    connect(mute_, &QAction::toggled, this, [this](bool muted) { if (audio_) audio_->setVolume(muted ? 0 : settings_.volume / 100.0); });

    auto *cheats = cheatsMenu_=menuBar()->addMenu(tr("&Cheats"));
    cheatsEnabled_ = add(cheats, tr("Enable Cheats"), "Ctrl+Shift+C", [] {}, true);
    cheatsEnabled_->setCheckable(true); cheatsEnabled_->setChecked(true);
    connect(cheatsEnabled_, &QAction::toggled, this, [this](bool enabled) { if (emulator_) coreCommand([enabled](GB_gameboy_t *gb) { GB_set_cheats_enabled(gb, enabled); return QString(); }); });
    add(cheats, tr("Show Cheats"), {}, [this] { showCheats(); }, true);
    add(cheats, tr("Search Cheats"), {}, [this] { showCheatSearch(); }, true);
    auto *connectMenu = connectMenu_=menuBar()->addMenu(tr("&Connect"));
    auto *accessories=new QActionGroup(this);
    auto *none = add(connectMenu, tr("None"), {}, [this]{disconnectLink();if(emulator_)emulator_->setPrinterConnected(false);applyMobileAdapter();});noneAccessory_=none; none->setCheckable(true); none->setChecked(true);accessories->addAction(none);
    linkMenu_=connectMenu->addMenu(tr("Game Link Cable && Infrared"));
    connect(linkMenu_,&QMenu::aboutToShow,this,[this]{
        linkMenu_->clear();
        for(auto*widget:QApplication::topLevelWidgets())if(auto*other=dynamic_cast<MainWindow*>(widget)){
            if(other==this||!other->emulator_||other->gbsMode_)continue;
            auto*action=linkMenu_->addAction(other->windowTitle().replace("&","&&"));action->setCheckable(true);action->setChecked(linkPartner_==other);
            action->setEnabled(bool(emulator_)&&!gbsMode_);
            QPointer<MainWindow> peer=other;connect(action,&QAction::triggered,this,[this,peer]{if(peer)connectTo(peer);});
        }
        if(linkMenu_->isEmpty()){auto*empty=linkMenu_->addAction(tr("Open another ROM in a New Window to connect"));empty->setEnabled(false);}
    });
    printerAction_=add(connectMenu,tr("Game Boy Printer"),{},[this]{disconnectLink();printerAction_->setChecked(true);if(emulator_)emulator_->setPrinterConnected(true);applyMobileAdapter();});
    printerAction_->setCheckable(true);accessories->addAction(printerAction_);
#ifdef SAMEBOY_MOBILE_ADAPTER
    mobileAction_=add(connectMenu,tr("Mobile Adapter GB (experimental)"),{},[this]{disconnectLink();mobileAction_->setChecked(true);if(emulator_)emulator_->setPrinterConnected(false);applyMobileAdapter();});
    mobileAction_->setCheckable(true);accessories->addAction(mobileAction_);
    connectMenu->addSeparator();
    add(connectMenu,tr("Mobile Adapter Settings…"),{},[this]{showMobileAdapterSettings();});
#endif

    auto *window = menuBar()->addMenu(tr("&Window"));
    showStatusBar_=add(window,tr("Show Status Bar"),{},[]{});showStatusBar_->setCheckable(true);showStatusBar_->setChecked(true);
    connect(showStatusBar_,&QAction::toggled,this,[this](bool visible){setChromeVisible(statusBar(),visible);history().setValue("view/statusBar",visible);});
    showMenuBar_=new QAction(tr("Show Menu Bar"),this);showMenuBar_->setCheckable(true);showMenuBar_->setChecked(true);
    connect(showMenuBar_,&QAction::toggled,this,[this](bool visible){setChromeVisible(menuBar(),visible);history().setValue("view/menuBar",visible);});
    window->addSeparator();
    add(window,tr("Show Printer"),{},[this]{showPrinter();});
    add(window, tr("Minimize"), "Ctrl+Alt+M", [this] { showMinimized(); });
    auto resizeBy = [this](int step) {
        if (isFullScreen() || isMaximized()) showNormal();
        const auto image = screen_->screenshot();
        const QSize base = image.isNull() ? QSize(160,144) : (settings_.filterScreenshots ? image.size() / 4 : image.size());
        const int scale = qBound(1, qMin(screen_->width() / base.width(), screen_->height() / base.height()) + step, 12);
        resize(base.width() * scale, base.height() * scale + height() - screen_->height());
    };
    auto *increase = add(window, tr("Increase Window Size"), "Ctrl++", [resizeBy] { resizeBy(1); });
    increase->setShortcuts({QKeySequence("Ctrl++"),QKeySequence("Ctrl+=")});
    add(window, tr("Decrease Window Size"), "Ctrl+-", [resizeBy] { resizeBy(-1); });
    add(window, tr("Zoom"), {}, [this] { isMaximized() ? showNormal() : showMaximized(); });
    auto *full = fullScreenAction_=add(window, tr("Enter Full Screen"), "Ctrl+Alt+F", [this] { isFullScreen()?showNormal():showFullScreen();fullScreenAction_->setText(isFullScreen()?tr("Exit Full Screen"):tr("Enter Full Screen"));fullScreenAction_->setChecked(isFullScreen()); });full->setCheckable(true);
    connect(window, &QMenu::aboutToShow, full, [this,full] { full->setText(isFullScreen() ? tr("Exit Full Screen") : tr("Enter Full Screen")); });
    window->addSeparator();
    add(window, tr("Bring All to Front"), {}, [] {
        for (auto *widget : QApplication::topLevelWidgets()) if (auto *window = dynamic_cast<MainWindow *>(widget)) { if (window->isMinimized()) window->showNormal(); window->raise(); }
    });
    auto*debug=debugMenu_=menuBar()->addMenu(tr("&Debug"));
    developerModeAction_=debug->addAction(tr("Developer Mode"));developerModeAction_->setCheckable(true);developerModeAction_->setChecked(settings_.developerMode);connect(developerModeAction_,&QAction::toggled,this,[this](bool enabled){setDeveloperMode(enabled);});
    debug->addSeparator();cpuFrequencyMenu_=debug->addMenu(tr("Force CPU Frequency"));cpuFrequencyMenu_->setObjectName("cpuFrequencyMenu");
    currentCpuFrequency_=cpuFrequencyMenu_->addAction(tr("Current CPU frequency: —"));currentCpuFrequency_->setObjectName("currentCpuFrequency");currentCpuFrequency_->setEnabled(false);cpuFrequencyMenu_->addSeparator();
    {auto*group=new QActionGroup(this);group->setExclusive(true);const QStringList labels{tr("Automatic"),tr("4 MHz"),tr("8 MHz")};for(int i=0;i<labels.size();++i){auto*choice=cpuFrequencyMenu_->addAction(labels[i]);choice->setCheckable(true);choice->setData(i);choice->setChecked(settings_.cpuFrequency==i);group->addAction(choice);cpuFrequencyActions_[i]=choice;connect(choice,&QAction::triggered,this,[this,i]{auto next=settings_;next.cpuFrequency=i;applySettings(next);});}}
    add(debug,tr("Show Console"),{},[this]{showConsole();});clearConsoleAction_=add(debug,tr("Clear Console"),"Ctrl+K",[this]{clearConsole();});
#ifdef Q_OS_MACOS
    // Cocoa uses the Control key (Qt's Meta) so Cmd+C stays Copy.
    const char*breakShortcut="Meta+C";
#else
    const char*breakShortcut="Ctrl+C";
#endif
    breakDebuggerAction_=add(debug,tr("Break Debugger"),breakShortcut,[this]{showConsole();submitDebugCommand("interrupt");},true);debug->addSeparator();auto*channels=debug->addMenu(tr("Audio Channels"));channels->addAction(mute_);channels->addSeparator();
    const QStringList channelNames{tr("Channel 1 — Pulse 1"),tr("Channel 2 — Pulse 2"),tr("Channel 3 — Wave"),tr("Channel 4 — Noise")};
    // MainMenu.xib binds the channel toggles to Option+1..4; Qt maps Alt to Option on macOS.
    for(int i=0;i<4;++i){auto*action=add(channels,channelNames[i],QString("Alt+%1").arg(i+1),[this]{applyDebugOptions();if(audioBuffer_)audioBuffer_->clear();},true);action->setCheckable(true);action->setChecked(true);debugChannels_[i]=action;}
    debug->addSeparator();debugBackground_=add(debug,tr("Show Background and Window"),{},[this]{applyDebugOptions();},true);debugBackground_->setCheckable(true);debugBackground_->setChecked(true);
    debugObjects_=add(debug,tr("Show Objects"),{},[this]{applyDebugOptions();},true);debugObjects_->setCheckable(true);debugObjects_->setChecked(true);debug->addSeparator();
    add(debug,tr("Show Memory"),{},[this]{showMemory();},true);add(debug,tr("Show VRAM Viewer"),{},[this]{showVram();},true);
    auto *help = menuBar()->addMenu(tr("&Help"));
    add(help,tr("About SameBoy Qt"),{},[this]{
        const auto description=tr("SameBoy Qt 0.2.0\nQt Widgets frontend for SameBoy.\nSameBoy © 2015–2026 Lior Halphon (Expat license).").toHtmlEscaped().replace('\n',"<br>");const auto commit=QStringLiteral(SAMEBOY_CORE_COMMIT);
        const auto text=description+"<br><br>"+tr("SameBoy core commit:").toHtmlEscaped()+"<br><tt>"+commit+"</tt><br><a href=\"https://github.com/LIJI32/SameBoy\">"+tr("Upstream GitHub repository").toHtmlEscaped()+"</a><br><a href=\"https://github.com/LIJI32/SameBoy/commit/"+commit+"\">"+tr("View core commit on GitHub").toHtmlEscaped()+"</a>";
        // LGPLv3 4(c): a program that shows copyright notices also shows the library's and points to the licenses.
        QString notices=tr("Uses Qt (LGPLv3), FFmpeg (LGPL v2.1 or later) and SDL (zlib license).").toHtmlEscaped();
#ifdef SAMEBOY_MOBILE_ADAPTER
        notices+="<br>"+tr("Mobile Adapter GB support uses libmobile by the REON Team (LGPLv3 or later).").toHtmlEscaped()+" <a href=\"https://github.com/REONTeam/libmobile\">libmobile</a>";
#endif
        notices+="<br>"+tr("The license texts and third-party notices are in the licenses folder of this package.").toHtmlEscaped();
        const auto fullText=text+"<br><br>"+notices;
        QMessageBox about(QMessageBox::Information,tr("About SameBoy Qt"),fullText,QMessageBox::Ok,this);about.setTextFormat(Qt::RichText);about.setTextInteractionFlags(Qt::TextBrowserInteraction);about.exec();
    });
    add(help,tr("Sponsor Original SameBoy"),{},[]{QDesktopServices::openUrl(QUrl("https://github.com/sponsors/LIJI32"));});
    help->addSeparator();
    add(help, tr("Debugger Help"), {}, [] { QDesktopServices::openUrl(QUrl("https://sameboy.github.io/debugger/")); });
    add(help,tr("Audio and Performance…"),{},[this]{
        const auto stats=audioBuffer_?audioBuffer_->statistics():AudioBuffer::Statistics{};
        QMessageBox::information(this,tr("Audio and Performance"),tr("Output: %1 Hz, 16-bit stereo\nEmulation speed: %2×\nAudio underflows: %3\nDiscarded stereo frames: %4\n\nA lower sample rate and dropped audio are different issues. Underflows during startup or pause are normal; sustained underflows during play can indicate scheduling or CPU pressure.")
            .arg(audioSampleRate_).arg(emulator_?emulator_->emulationSpeed():0,0,'f',2).arg(stats.underruns).arg(stats.droppedFrames));
    },true);
    add(help, tr("Controls"), {}, [this] {
        const bool paused = pause_->isChecked(); pause_->setChecked(true);
        QString text;
        const QStringList labels{"Right","Left","Up","Down","A","B","Select","Start","Rapid A","Rapid B","Turbo","Rewind","Slow motion"};
        for (int i = 0; i < labels.size(); ++i) text += tr(labels[i].toUtf8().constData()) + ": " + (settings_.keys[i] ? QKeySequence(settings_.keys[i]).toString(QKeySequence::NativeText) : tr("Unassigned")) + '\n';
        QMessageBox::information(this, tr("Controls"), text + tr("Pause: %1\n%2: %3\nSave Screenshot: %4").arg(pause_->shortcut().toString(QKeySequence::NativeText),QString(preferencesAction_->text()).remove('&').remove(QChar(0x2026)),preferencesAction_->shortcut().toString(QKeySequence::NativeText),screenshotAction_->shortcut().toString(QKeySequence::NativeText)));
        pause_->setChecked(paused);
    });
    refreshMenus();
    for(auto*menu:findChildren<QMenu*>()){connect(menu,&QMenu::aboutToShow,this,[this]{clearInput();});connect(menu,&QMenu::aboutToHide,this,[this]{QTimer::singleShot(0,this,[this]{if(!QApplication::activePopupWidget()&&QApplication::activeWindow()==this)screen_->setFocus(Qt::MenuBarFocusReason);});});}
}

void MainWindow::refreshMenus()
{
    const bool running = bool(emulator_);
    for (auto *action : gameActions_) action->setEnabled(running);
    if(breakDebuggerAction_)breakDebuggerAction_->setEnabled(running&&settings_.developerMode&&!emulator_->debuggerStopped());
    if(videoRecordAction_)videoRecordAction_->setEnabled(bool(emulator_)&&!gbsMode_);
    for(auto*action:{saveRomAction_,saveRomAsAction_})if(action)action->setEnabled(running&&!gbsMode_&&romModified_);
    for(int i=0;i<int(cpuFrequencyActions_.size());++i)if(cpuFrequencyActions_[i])cpuFrequencyActions_[i]->setChecked(settings_.cpuFrequency==i);
    for (auto *action : modelActions_) {
        const int index = action->data().toInt();
        const int current = settings_.hardware == 0 ? 0 : settings_.hardware == 5 ? 2 : settings_.hardware == 1 ? 1 : settings_.hardware == 2 ? 4 : settings_.hardware == 3 ? 3 : 5;
        action->setChecked(index == current);
    }
}
void MainWindow::refreshRecent()
{
    if (!recent_) return;
    recent_->clear();
    const auto paths = history().value("recentROMs").toStringList();
    for (const auto &path : paths) {
        auto *action = recent_->addAction(QDir::toNativeSeparators(path));
        action->setEnabled(QFileInfo::exists(path));
        connect(action, &QAction::triggered, this, [this,path] { openRequestedRom(path,this); });
    }
    if (!paths.isEmpty()) recent_->addSeparator();
    auto *clear = recent_->addAction(tr("Clear Menu")); clear->setEnabled(!paths.isEmpty());
    connect(clear, &QAction::triggered, this, [this] { history().remove("recentROMs"); refreshRecent(); });
}
void MainWindow::coreCommand(const std::function<QString(GB_gameboy_t *)> &command)
{
    if (!emulator_) return;
    const auto error = emulator_->execute(command);
    if (!error.isEmpty()) QMessageBox::warning(this, tr("Emulation"), error);
}
void MainWindow::closeCartridge()
{
    if(!prepareToClose(true))return;
    stop(); romPath_.clear(); romSource_.clear(); storageBase_.clear();refreshToolWindows(); pause_->setChecked(false);
    gbsMode_=false;views_->setCurrentWidget(screen_);screen_->setFrame({}); setWindowTitle("SameBoy Qt[*]"); statusBar()->showMessage(tr("Ready")); refreshMenus();
}
namespace {
struct MovieFile { QByteArray state; std::vector<uint8_t> keys; QString sha256, core; };
// docs/movies.md: "SameBoyQtMovie 1", "key value" header lines, "input", then "<count> <hex keys>" runs.
QString parseMovie(const QByteArray &bytes, MovieFile &movie)
{
    const auto lines = bytes.split('\n');
    if (lines.isEmpty() || lines.first().trimmed() != "SameBoyQtMovie 1") return QObject::tr("This is not a SameBoy Qt movie (version 1).");
    qsizetype index = 1; qint64 declared = -1;
    for (; index < lines.size(); ++index) {
        const auto line = lines[index].trimmed();
        if (line == "input") break;
        const auto space = line.indexOf(' ');
        if (space < 0) continue;
        const auto key = line.left(space), value = line.mid(space + 1);
        if (key == "rom-sha256") movie.sha256 = QString::fromLatin1(value).toLower();
        else if (key == "core") movie.core = QString::fromLatin1(value);
        else if (key == "frames") declared = value.toLongLong();
        else if (key == "state") movie.state = QByteArray::fromBase64(value, QByteArray::AbortOnBase64DecodingErrors);
    }
    if (index >= lines.size()) return QObject::tr("The movie has no input section.");
    if (movie.state.isEmpty()) return QObject::tr("The movie has no start state.");
    constexpr qint64 maximumFrames = 60ll * 60 * 60 * 24; // one day of frames
    for (++index; index < lines.size(); ++index) {
        const auto line = lines[index].trimmed();
        if (line.isEmpty()) continue;
        const auto parts = line.split(' ');
        bool countOk = false, keysOk = false;
        const auto count = parts.size() == 2 ? parts[0].toLongLong(&countOk) : 0;
        const auto keys = parts.size() == 2 ? parts[1].toUInt(&keysOk, 16) : 0;
        if (!countOk || !keysOk || count < 1 || keys > 0xff || qint64(movie.keys.size()) + count > maximumFrames)
            return QObject::tr("Invalid movie input on line %1.").arg(index + 1);
        movie.keys.insert(movie.keys.end(), size_t(count), uint8_t(keys));
    }
    if (declared >= 0 && declared != qint64(movie.keys.size())) return QObject::tr("The movie's input is incomplete.");
    return {};
}
QString movieModelName(GB_model_t model)
{
    switch (model) {
    case GB_MODEL_DMG_B: return "dmg";
    case GB_MODEL_MGB: return "mgb";
    case GB_MODEL_SGB: return "sgb";
    case GB_MODEL_SGB2: return "sgb2";
    case GB_MODEL_CGB_E: return "cgb";
    case GB_MODEL_AGB_A: return "agb";
    default: return QString("0x%1").arg(unsigned(model), 3, 16, QChar('0'));
    }
}
// The same text format tools/movie/sbmovie.py writes (docs/movies.md).
QString writeMovieFile(const QString &path, const QByteArray &romHash, const Emulator::MovieRecording &movie)
{
    GB_model_t model{};
    if (GB_get_state_model_from_buffer(reinterpret_cast<const uint8_t *>(movie.state.constData()), movie.state.size(), &model))
        return QObject::tr("The recorded start state is invalid.");
    QByteArray text = "SameBoyQtMovie 1\nsameboy-qt " + QCoreApplication::applicationVersion().toUtf8()
        + "\ncore " SAMEBOY_CORE_COMMIT "\nrom-sha256 " + romHash.toHex() + "\nmodel " + movieModelName(model).toUtf8()
        + "\nframes " + QByteArray::number(qint64(movie.keys.size())) + "\nstate " + movie.state.toBase64() + "\ninput\n";
    for (size_t index = 0; index < movie.keys.size();) {
        auto end = index;
        while (end < movie.keys.size() && movie.keys[end] == movie.keys[index]) ++end;
        text += QByteArray::number(qint64(end - index)) + ' ' + QByteArray::number(movie.keys[index], 16).rightJustified(2, '0') + '\n';
        index = end;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) return QObject::tr("Cannot write %1").arg(path);
    return {};
}
}
void MainWindow::playMovie(const QString &chosen)
{
    if (!emulator_ || gbsMode_ || closing_) return;
    finishMovieRecording();
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    const auto path = !chosen.isEmpty() ? chosen : QFileDialog::getOpenFileName(this, tr("Play Movie"), QFileInfo(romSource_).absolutePath(), tr("SameBoy Qt movie (*.sbmovie)"));
    if (path.isEmpty()) { pause_->setChecked(paused); return; }
    QFile file(path); QByteArray bytes; MovieFile movie;
    QString error = readBoundedFile(file, bytes, 256 * 1024 * 1024) ? parseMovie(bytes, movie) : tr("Cannot read %1").arg(path);
    GB_model_t model{};
    if (error.isEmpty() && movie.sha256 != QString::fromLatin1(romHash_.toHex()))
        error = tr("This movie was recorded with a different ROM. Open the ROM it was made for, then play it again.");
    if (error.isEmpty() && GB_get_state_model_from_buffer(reinterpret_cast<const uint8_t *>(movie.state.constData()), movie.state.size(), &model))
        error = tr("The movie's start state is invalid.");
    if (error.isEmpty() && movie.core != QStringLiteral(SAMEBOY_CORE_COMMIT)
        && QMessageBox::question(this, tr("Play Movie"), tr("This movie was made with another SameBoy core (%1); this app uses %2. "
               "A replay follows the core exactly, so it may go out of sync. Play it anyway?")
               .arg(movie.core.isEmpty() ? tr("not recorded") : movie.core.left(12), QStringLiteral(SAMEBOY_CORE_COMMIT).left(12))) != QMessageBox::Yes) {
        pause_->setChecked(paused); return;
    }
    QByteArray boot;
    if (error.isEmpty()) {
        const auto name = AppSettings::bootNameForModel(model);
        QFile bootFile(settings_.bootFolder.isEmpty() ? ":/bootroms/" + name : QDir(settings_.bootFolder).filePath(name));
        if (!readBoundedFile(bootFile, boot, 2304, 256)) error = tr("Cannot read boot ROM:\n%1").arg(bootFile.fileName());
    }
    if (!error.isEmpty()) { QMessageBox::warning(this, tr("Play Movie"), error); pause_->setChecked(paused); return; }
    clearInput(); if (audioBuffer_) audioBuffer_->clear();
    const auto frames = qint64(movie.keys.size());
    emulator_->startMovie(std::move(movie.state), std::move(movie.keys), std::move(boot));
    movieShownFrame_ = -1; movieWasPlaying_ = true;
    statusBar()->showMessage(tr("Playing %1 (%2 frames). The battery save is not written until the ROM is opened again.").arg(QFileInfo(path).fileName()).arg(frames), 10000);
    pause_->setChecked(false); refreshMenus();
}
void MainWindow::recordMovie(bool powerOn)
{
    if (!emulator_ || gbsMode_ || closing_ || !movieRecordPath_.isEmpty()) return;
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    auto path = QFileDialog::getSaveFileName(this, powerOn ? tr("Record Movie from Power On") : tr("Record Movie"),
        QFileInfo(romSource_).absoluteDir().filePath(QFileInfo(romSource_).completeBaseName() + ".sbmovie"), tr("SameBoy Qt movie (*.sbmovie)"));
    if (path.isEmpty()) { pause_->setChecked(paused); return; }
    if (!path.endsWith(".sbmovie", Qt::CaseInsensitive)) path += ".sbmovie";
    clearInput(); if (audioBuffer_) audioBuffer_->clear();
    const auto error = emulator_->startMovieRecording(powerOn);
    if (!error.isEmpty()) { QMessageBox::warning(this, tr("Record Movie"), error); pause_->setChecked(paused); return; }
    if (powerOn) applyDebugOptions();
    movieRecordPath_ = path; recordShownFrame_ = -1;
    screen_->showMessage(tr("Recording movie"));
    statusBar()->showMessage(tr("Recording player 1 to %1. File > Finish Movie Recording saves it.").arg(QFileInfo(path).fileName()), 10000);
    pause_->setChecked(powerOn ? false : paused); refreshMenus();
}
void MainWindow::finishMovieRecording()
{
    if (movieRecordPath_.isEmpty() || !emulator_) return;
    const auto path = std::exchange(movieRecordPath_, {});
    const auto movie = emulator_->takeMovieRecording();
    const auto error = movie ? writeMovieFile(path, romHash_, *movie) : tr("The recording could not be taken from the emulator.");
    if (!error.isEmpty()) { QMessageBox::warning(this, tr("Record Movie"), error); return; }
    screen_->showMessage(tr("Movie saved"));
    const auto frames = qint64(movie->keys.size());
    statusBar()->showMessage(movie->stopReason.isEmpty() ? tr("Saved %1 (%2 frames).").arg(QFileInfo(path).fileName()).arg(frames)
        : tr("Movie recording ended because %1. Saved %2 (%3 frames).").arg(movie->stopReason, QFileInfo(path).fileName()).arg(frames), 15000);
}
void MainWindow::stopMovie()
{
    if (emulator_ && emulator_->moviePlaying()) { emulator_->stopMovie(); screen_->showMessage(tr("Movie stopped")); }
}
void MainWindow::pollMovie()
{
    if (stopMovieAction_) stopMovieAction_->setEnabled(emulator_ && emulator_->moviePlaying());
    const bool canRecord = emulator_ && !gbsMode_ && movieRecordPath_.isEmpty();
    if (recordMovieAction_) { recordMovieAction_->setEnabled(canRecord); recordMoviePowerOnAction_->setEnabled(canRecord); }
    if (finishRecordingAction_) finishRecordingAction_->setEnabled(emulator_ && !movieRecordPath_.isEmpty());
    if (emulator_ && !movieRecordPath_.isEmpty()) {
        if (emulator_->movieRecordingStopped()) finishMovieRecording();
        else if (const auto frames = emulator_->movieRecordedFrames(); frames / 60 != recordShownFrame_ / 60) {
            statusBar()->showMessage(tr("Recording movie: %1 frames").arg(frames), 2000); recordShownFrame_ = frames;
        }
    }
    if (!emulator_ || !movieWasPlaying_) return;
    const auto frame = emulator_->movieFrame(), length = emulator_->movieLength();
    if (!emulator_->moviePlaying() && frame >= 0 && frame != movieShownFrame_ && frame == length) {
        movieWasPlaying_ = false; screen_->showMessage(tr("Movie finished"));
        statusBar()->showMessage(tr("Movie finished after %1 frames. Live input is back.").arg(length), 15000);
    } else if (emulator_->moviePlaying() && frame / 60 != movieShownFrame_ / 60) {
        statusBar()->showMessage(tr("Movie: frame %1 of %2").arg(frame).arg(length), 2000);
    } else if (!emulator_->moviePlaying() && frame >= 0 && frame < length) movieWasPlaying_ = false;
    movieShownFrame_ = frame;
}
void MainWindow::resetGame(bool quick)
{
    stopMovie();finishMovieRecording();
    if(gbsMode_){if(emulator_)emulator_->selectGbsTrack(gbsTrack_);applyDebugOptions();return;}
    clearInput(); if(audioBuffer_)audioBuffer_->clear();
    coreCommand([quick](GB_gameboy_t *gb) { if (quick) GB_quick_reset(gb); else GB_reset(gb); Emulator::timeJumped(gb); return QString(); });
    applyDebugOptions();
}
void MainWindow::changeModel(int hardware, bool pocket)
{
    const auto old = settings_;
    settings_.hardware = pocket ? 5 : hardware;
    settings_.dmgModel = GB_MODEL_DMG_B;
    if (emulator_ && !openRom(romPath_)) settings_ = old;
    applySettings(settings_); refreshMenus();
}
void MainWindow::saveState(int slot, bool load)
{
    const auto path = stateSavePath(romPath_,slot);
    const auto legacyPath = storageBase_ + QString(".s%1").arg(slot);
    if(load){loadStateFile(QFile::exists(path)?path:legacyPath);return;}
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    bool saved=false;
    coreCommand([path,&saved](GB_gameboy_t *gb) {
        QByteArray bytes(GB_get_save_state_size(gb), '\0');
        GB_save_state_to_buffer(gb, reinterpret_cast<uint8_t *>(bytes.data()));
        const auto error=writeFile(path, bytes);saved=error.isEmpty();return error;
    });
    if(saved)screen_->showMessage(tr("State saved"));
    if(audioBuffer_)audioBuffer_->clear(); pause_->setChecked(paused);
}
void MainWindow::loadStateFile(const QString&source)
{
    stopMovie();finishMovieRecording();
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    bool loaded=false;
    coreCommand([source,&loaded](GB_gameboy_t *gb) {
        QFile file(source);QByteArray bytes;const auto readError=readStateFile(file,bytes);if(!readError.isEmpty())return readError;
        GB_model_t model;
        if (GB_get_state_model_from_buffer(reinterpret_cast<const uint8_t *>(bytes.constData()),bytes.size(),&model) || model != GB_get_model(gb))
            return QObject::tr("This state is invalid or uses a different hardware revision. Select the matching model before loading it.");
        if (loadStatePreservingOnFailure(gb,bytes)) return QObject::tr("Incompatible or invalid save state.");
        Emulator::timeJumped(gb);
        loaded=true;return QString();
    });
    if(loaded)screen_->showMessage(tr("State loaded"));
    applyDebugOptions();
    if(audioBuffer_)audioBuffer_->clear(); pause_->setChecked(paused);
}
void MainWindow::saveScreenshot(bool choosePath)
{
    const auto image = screen_->screenshot(); if (image.isNull()) return;
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    QString path;
    if (choosePath) path = QFileDialog::getSaveFileName(this, tr("Save Screenshot"), screenshotPath_.isEmpty() ? "screenshot.png" : screenshotPath_, tr("PNG image (*.png)"));
    else {
        const auto folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + "/SameBoy";
        QDir().mkpath(folder);
        path = folder + '/' + QFileInfo(romPath_).completeBaseName() + '-' + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".png";
    }
    if (!path.isEmpty()) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !image.save(&file,"PNG") || !file.commit()) QMessageBox::warning(this, tr("Screenshot"), tr("Could not save %1").arg(path));
        else { screenshotPath_ = path; statusBar()->showMessage(tr("Saved %1").arg(path), 6000); screen_->showMessage(tr("Screenshot saved")); }
    }
    pause_->setChecked(paused);
}
bool MainWindow::saveRom(bool choosePath)
{
    if(!emulator_||gbsMode_||closing_||!romModified_)return false;
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    const auto path = choosePath ? QFileDialog::getSaveFileName(this,tr("Save ROM Modifications As"),romSource_,tr("Game Boy ROM (*.gb *.gbc)")) : romSource_;
    if(path.isEmpty()){pause_->setChecked(paused);return false;}
    QByteArray bytes;auto error=emulator_->execute([&bytes](GB_gameboy_t*gb){size_t size=0;auto*data=static_cast<const char*>(GB_get_direct_access(gb,GB_DIRECT_ACCESS_ROM,&size,nullptr));if(!data||!size)return QObject::tr("The cartridge ROM is not available.");bytes=QByteArray(data,qsizetype(size));return QString();});
    if(error.isEmpty())error=writeFile(path,bytes);
    if(!error.isEmpty())QMessageBox::warning(this,tr("Save ROM Modifications"),error);
    else if(QFileInfo(path).absoluteFilePath()==QFileInfo(romSource_).absoluteFilePath())setRomModified(false);
    pause_->setChecked(paused);
    return error.isEmpty();
}
void MainWindow::hotSwap()
{
    if (!emulator_||closing_) return;
    stopMovie();finishMovieRecording();
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    const auto path = QFileDialog::getOpenFileName(this,tr("Hot Swap Cartridge"),{},tr("Game Boy ROM (*.gb *.gbc)"));
    if(!path.isEmpty()&&focusStorageOwner(path)){pause_->setChecked(paused);return;}
    if(gbsMode_){if(!path.isEmpty())openRom(path);pause_->setChecked(paused);return;}
    if (!path.isEmpty()) {
        QFile file(path);
        QByteArray bytes;if(!readBoundedFile(file,bytes,8*1024*1024,336)) QMessageBox::warning(this,tr("Hot Swap"),tr("Cannot read a valid cartridge ROM."));
        else {
            if(!prepareToClose()){pause_->setChecked(paused);return;}
            QScopedValueRollback closing(closing_,true);emulator_->setPaused(true);
            const auto error = emulator_->swapCartridge(bytes,batterySavePath(path),QFileInfo(path).absoluteFilePath()+".sav");
            if (!error.isEmpty()) {QMessageBox::warning(this,tr("Hot Swap"),error);closing_=false;pause_->setChecked(paused);emulator_->setPaused(paused);}
            else {
                stopVideoRecording();stopRecording();
                romPath_ = romSource_ = storageBase_ = QFileInfo(path).absoluteFilePath();
                ++generation_;
    {QFile registers(":/debug/registers.sym"),symbols(QFileInfo(romSource_).path()+"/"+QFileInfo(romSource_).completeBaseName()+".sym");const auto common=registers.open(QIODevice::ReadOnly)?registers.readAll():QByteArray();QByteArray local;readBoundedFile(symbols,local,4*1024*1024);emulator_->loadDebugSymbols(romSource_,common,local);}
                coreCommand([base=storageBase_,enabled=cheatsEnabled_->isChecked()](GB_gameboy_t *gb){const auto error=restoreCheats(gb,base);GB_set_cheats_enabled(gb,enabled);return error;});
                setWindowTitle(QFileInfo(path).fileName()+" — SameBoy Qt[*]");setRomModified(false);discardRomOnClose_=false;refreshToolWindows();
                auto paths = history().value("recentROMs").toStringList(); paths.removeAll(romPath_); paths.prepend(romPath_);
                while (paths.size() > 10) paths.removeLast(); history().setValue("recentROMs",paths); refreshRecent();
            }
        }
    }
    pause_->setChecked(paused);
}
void MainWindow::showCheats()
{
    if (!emulator_) return;
    const bool created=!cheatsDialog_;
    if (!cheatsDialog_) cheatsDialog_ = new CheatsDialog([this](auto command) {
        return emulator_ ? emulator_->execute(std::move(command)) : tr("No cartridge is running.");
    },storageBase_,this);
    else cheatsDialog_->reload();
    cheatsDialog_->show(); if(created)placeNewWindow(cheatsDialog_,this);cheatsDialog_->raise(); cheatsDialog_->activateWindow();
}
void MainWindow::showCheatSearch()
{
    if (!emulator_) return;
    const bool created=!cheatSearchDialog_;
    if (!cheatSearchDialog_) cheatSearchDialog_ = new CheatSearchDialog([this](auto command) {
        return emulator_ ? emulator_->execute(std::move(command)) : tr("No cartridge is running.");
    },storageBase_,[this] { showCheats(); },this);
    cheatSearchDialog_->show(); if(created)placeNewWindow(cheatSearchDialog_,this);cheatSearchDialog_->raise(); cheatSearchDialog_->activateWindow();
}
void MainWindow::toggleVideoRecording(){
 if(videoRecorder_){stopVideoRecording();return;}if(!emulator_||gbsMode_)return;
 const auto unavailable=VideoRecorder::availabilityError();if(!unavailable.isEmpty()){QMessageBox::warning(this,tr("Video Recording"),unavailable);return;}
 const bool wasPaused=pause_->isChecked();pause_->setChecked(true);
 const auto path=QFileDialog::getSaveFileName(this,tr("Start Video Recording"),QFileInfo(romPath_).completeBaseName()+".mp4",tr("MP4 video (*.mp4)"));
 if(path.isEmpty()){pause_->setChecked(wasPaused);return;}
 QDialog options(this);options.setObjectName("videoRecordingOptions");options.setWindowTitle(tr("Video Recording"));auto*form=new QFormLayout(&options);auto*scale=new QComboBox(&options);for(int factor:{1,2,4,6,8})scale->addItem(QString::number(factor)+QString::fromUtf8("×"),factor);scale->setCurrentIndex(2);form->addRow(tr("Output scale:"),scale);auto*filters=new QCheckBox(tr("Keep current filters and frame blending"),&options);filters->setChecked(true);form->addRow(filters);auto*note=new QLabel(tr("H.264 video with game audio, at the original emulated frame rate."),&options);note->setWordWrap(true);form->addRow(note);auto*buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&options);form->addRow(buttons);connect(buttons,&QDialogButtonBox::accepted,&options,&QDialog::accept);connect(buttons,&QDialogButtonBox::rejected,&options,&QDialog::reject);
 if(options.exec()==QDialog::Accepted){
  QSize size;double fps=60;coreCommand([&](GB_gameboy_t*g){size={int(GB_get_screen_width(g)),int(GB_get_screen_height(g))};fps=GB_get_usual_frame_rate(g)*GB_get_unmultiplied_clock_rate(g)/GB_get_clock_rate(g);return QString();});
  auto recorder=std::make_unique<VideoRecorder>();const auto error=recorder->start(QFileInfo(path).suffix().isEmpty()?path+".mp4":path,size,fps,audioSampleRate_,scale->currentData().toInt(),filters->isChecked());
  if(!error.isEmpty())QMessageBox::warning(this,tr("Video Recording"),error);else{videoRecorder_=std::move(recorder);emulator_->setVideoCapture(true);videoRecordAction_->setText(tr("Stop Video Recording"));}
 }
 pause_->setChecked(wasPaused);
}
void MainWindow::pollVideoRecording(){
 if(!videoRecorder_||videoFinishing_||!emulator_)return;auto error=emulator_->takeVideoError();if(error.isEmpty())error=videoRecorder_->error();
 if(!error.isEmpty()){stopVideoRecording();statusBar()->showMessage(error,15000);return;}
 for(int i=0;i<4&&videoRecorder_->canAccept();++i){auto packets=emulator_->takeVideoFrames(1);if(packets.isEmpty())break;if(!videoRecorder_->append(std::move(packets.front()))){stopVideoRecording();break;}}
}
void MainWindow::stopVideoRecording(){
 if(!videoRecorder_||videoFinishing_)return;videoFinishing_=true;QVector<VideoFramePacket>remaining;if(emulator_){emulator_->setVideoCapture(false);remaining=emulator_->takeVideoFrames();}
 const auto error=videoRecorder_->finish(std::move(remaining));videoRecorder_.reset();videoFinishing_=false;videoRecordAction_->setText(tr("Start Video Recording…"));if(!error.isEmpty())statusBar()->showMessage(tr("Video recording stopped: %1").arg(error),15000);
}

void MainWindow::toggleRecording()
{
    if (recording_||!vgmTarget_.isEmpty()) { stopRecording(); return; }
    const bool paused = pause_->isChecked(); pause_->setChecked(true);
    // Cocoa offers WAV, AIFF, raw PCM and VGM (Document.m toggleAudioRecording:/audioFormatChanged:).
    const QStringList filters{tr("WAV audio (*.wav)"),tr("AIFF audio (*.aiff *.aif)"),tr("Raw PCM, 16-bit stereo little-endian (*.raw *.pcm)"),tr("VGM register log (*.vgm)")};
    QString filter;auto path = QFileDialog::getSaveFileName(this,tr("Start Audio Recording"),"recording.wav",filters.join(";;"),&filter);
    if (!path.isEmpty()) {
        const auto suffix=QFileInfo(path).suffix().toLower();
        int format=suffix=="aiff"||suffix=="aif"?1:suffix=="raw"||suffix=="pcm"?2:suffix=="vgm"?3:suffix=="wav"?0:qMax<int>(0,filters.indexOf(filter));
        if(format==3){
            // The core writes VGM through fopen(); record to an ASCII temporary path and move it into place on stop.
            const auto temporary=QDir(QDir::tempPath()).filePath(QString("sameboy-qt-%1.vgm").arg(QUuid::createUuid().toString(QUuid::Id128)));
            const auto local=QFile::encodeName(QDir::toNativeSeparators(temporary));int error=-1;
            if(emulator_)coreCommand([&](GB_gameboy_t*g){error=GB_start_audio_recording(g,local.constData(),GB_AUDIO_FORMAT_VGM);return QString();});
            if(error){QMessageBox::warning(this,tr("Audio Recording"),tr("Cannot create recording."));QFile::remove(temporary);}
            else{vgmTarget_=path;vgmTemporary_=temporary;record_->setText(tr("Stop Audio Recording"));screen_->showMessage(tr("Audio recording started"));}
        }else{
            auto file = std::make_unique<QSaveFile>(path);const int header=format==0?44:format==1?54:0;
            if (!file->open(QIODevice::WriteOnly) || file->write(QByteArray(header,'\0')) != header) QMessageBox::warning(this,tr("Audio Recording"),tr("Cannot create recording."));
            else { recording_ = std::move(file); recordingFormat_=format; if(emulator_)emulator_->setCaptureAudio(true); recordedBytes_ = 0; record_->setText(tr("Stop Audio Recording")); screen_->showMessage(tr("Audio recording started")); }
        }
    }
    pause_->setChecked(paused);
}
void MainWindow::stopRecording()
{
    if(!vgmTarget_.isEmpty()){
        int error=-1;if(emulator_)coreCommand([&](GB_gameboy_t*g){error=GB_stop_audio_recording(g);return QString();});
        QFile recorded(vgmTemporary_);QByteArray bytes;QSaveFile target(vgmTarget_);
        const bool saved=!error&&readBoundedFile(recorded,bytes,1024*1024*1024)&&target.open(QIODevice::WriteOnly)&&target.write(bytes)==bytes.size()&&target.commit();
        recorded.close();QFile::remove(vgmTemporary_);vgmTarget_.clear();vgmTemporary_.clear();record_->setText(tr("Start Audio Recording…"));
        if(saved)screen_->showMessage(tr("Audio recording ended"));else statusBar()->showMessage(tr("Could not finalize audio recording."),10000);
        return;
    }
    if (!recording_) return;
    recording_->seek(0);
    if(recordingFormat_==0){
        QDataStream stream(recording_.get()); stream.setByteOrder(QDataStream::LittleEndian);
        stream.writeRawData("RIFF",4); stream << quint32(recordedBytes_+36); stream.writeRawData("WAVEfmt ",8);
        stream << quint32(16) << quint16(1) << quint16(2) << quint32(audioSampleRate_) << quint32(audioSampleRate_*4) << quint16(4) << quint16(16);
        stream.writeRawData("data",4); stream << recordedBytes_;
    }else if(recordingFormat_==1){
        // AIFF: FORM/COMM/SSND, 16-bit stereo, sample rate as an 80-bit IEEE extended float.
        QDataStream stream(recording_.get()); stream.setByteOrder(QDataStream::BigEndian);
        stream.writeRawData("FORM",4); stream << quint32(46+recordedBytes_); stream.writeRawData("AIFFCOMM",8);
        stream << quint32(18) << quint16(2) << quint32(recordedBytes_/4) << quint16(16);
        int exponent=0;for(quint32 rate=audioSampleRate_;rate>1;rate>>=1)++exponent;
        stream << quint16(16383+exponent) << (quint64(audioSampleRate_)<<(63-exponent));
        stream.writeRawData("SSND",4); stream << quint32(8+recordedBytes_) << quint32(0) << quint32(0);
    }
    if (!recording_->commit()) statusBar()->showMessage(tr("Could not finalize audio recording."),10000);
    else screen_->showMessage(tr("Audio recording ended"));
    recording_.reset(); if(emulator_)emulator_->setCaptureAudio(gbsMode_); recordedBytes_ = 0; record_->setText(tr("Start Audio Recording…"));
}

void MainWindow::showGameContextMenu(const QPoint&position){
    clearInput();QMenu menu(this);menu.setObjectName("gameContextMenu");menu.addAction(openRomAction_);
#ifndef Q_OS_MACOS
    menu.addAction(showMenuBar_);
#endif
    menu.addSeparator();
    menu.addAction(pause_);menu.addAction(resetAction_);menu.addMenu(modelMenu_);menu.addMenu(saveStateMenu_);menu.addMenu(loadStateMenu_);menu.addSeparator();
    auto*video=menu.addMenu(tr("Video"));video->setObjectName("gameVideo");
        auto choices=[&](QMenu*target,int current,std::initializer_list<std::pair<QString,int>> items,std::function<void(AppSettings&,int)> change){auto*group=new QActionGroup(target);for(const auto&entry:items){auto*action=target->addAction(entry.first);action->setCheckable(true);action->setChecked(entry.second==current);action->setData(entry.second);group->addAction(action);connect(action,&QAction::triggered,&menu,[this,change,id=entry.second]{auto settings=settings_;change(settings,id);applySettings(settings);});}};
        auto*filters=video->addMenu(tr("Scaling Filter"));filters->setObjectName("gameFilters");
        choices(filters,settings_.scaling,{{tr("Nearest neighbor"),0},{tr("Pixelated"),3},{tr("Bilinear (Blurry)"),1},{tr("Smooth bilinear (Less blurry)"),4},{tr("Monochrome LCD display"),5},{tr("LCD display"),2},{tr("CRT display"),6},{tr("Flat CRT display"),7},{"Scale2x",8},{"Scale4x",9},{tr("Anti-aliased Scale2x"),10},{tr("Anti-aliased Scale4x"),11},{"HQ2x",12},{tr("OmniScale (Any factor)"),13},{tr("OmniScale Legacy"),14},{tr("Anti-aliased OmniScale Legacy"),15}},[](AppSettings&s,int value){s.scaling=value;});
        auto*correction=video->addMenu(tr("Color Correction"));correction->setObjectName("gameColorCorrection");
        choices(correction,settings_.colorCorrection,{{tr("Disabled"),0},{tr("Correct curves"),1},{tr("Modern — Balanced"),2},{tr("Modern — Boost contrast"),3},{tr("Reduce contrast"),4},{tr("Low contrast"),5},{tr("Modern — Accurate"),6}},[](AppSettings&s,int value){s.colorCorrection=value;});
        auto*palettes=video->addMenu(tr("Monochrome Palette"));palettes->setObjectName("gamePalettes");
        choices(palettes,settings_.palette,{{tr("Greyscale"),0},{tr("Lime (Game Boy)"),1},{tr("Olive (Pocket)"),2},{tr("Teal (Light)"),3}},[](AppSettings&s,int value){s.palette=value;});
        auto*paletteGroup=palettes->findChild<QActionGroup*>();palettes->addSeparator();for(int i=0;i<settings_.palettes.size();++i){auto*action=palettes->addAction(QString(settings_.palettes[i].name).replace('&',"&&"));action->setCheckable(true);action->setChecked(settings_.palette==i+4);action->setData(i+4);paletteGroup->addAction(action);connect(action,&QAction::triggered,&menu,[this,i]{auto settings=settings_;settings.palette=i+4;applySettings(settings);});}

    auto*blending=video->addMenu(tr("Frame Blending"));blending->setObjectName("gameBlending");
    choices(blending,settings_.blending,{{tr("Disabled"),0},{tr("Simple"),1},{tr("Accurate"),2}},[](AppSettings&s,int value){s.blending=value;});
    auto*border=video->addMenu(tr("Display Border"));border->setObjectName("gameBorder");
    choices(border,settings_.border,{{tr("Only for Super Game Boy"),GB_BORDER_SGB},{tr("Never"),GB_BORDER_NEVER},{tr("Always"),GB_BORDER_ALWAYS}},[](AppSettings&s,int value){s.border=value;});
    auto toggle=[&](QMenu*target,const QString&name,const QString&id,bool checked,std::function<void(AppSettings&,bool)>change){auto*action=target->addAction(name);action->setObjectName(id);action->setCheckable(true);action->setChecked(checked);connect(action,&QAction::triggered,&menu,[this,change](bool on){auto settings=settings_;change(settings,on);applySettings(settings);});};
    video->addSeparator();toggle(video,tr("Keep aspect ratio"),"gameAspect",settings_.aspect,[](AppSettings&s,bool value){s.aspect=value;});toggle(video,tr("Force integer scale"),"gameIntegerScale",settings_.integerScale,[](AppSettings&s,bool value){s.integerScale=value;});
    auto*audio=menu.addMenu(tr("Audio"));audio->setObjectName("gameAudio");audio->addAction(mute_);auto*volume=audio->addMenu(tr("Volume"));volume->setObjectName("gameVolume");
    choices(volume,settings_.volume,{{"10%",10},{"25%",25},{"50%",50},{"75%",75},{"100%",100}},[](AppSettings&s,int value){s.volume=value;});
    auto*window=menu.addMenu(tr("Window"));window->setObjectName("gameWindow");fullScreenAction_->setText(isFullScreen()?tr("Exit Full Screen"):tr("Enter Full Screen"));fullScreenAction_->setChecked(isFullScreen());window->addAction(fullScreenAction_);
#ifndef Q_OS_MACOS
    window->addAction(showMenuBar_);
#endif
    window->addAction(showStatusBar_);
    menu.addMenu(cheatsMenu_);menu.addMenu(connectMenu_);menu.addMenu(debugMenu_);
    menu.addSeparator();menu.addAction(screenshotAction_);menu.addAction(videoRecordAction_);menu.addAction(preferencesAction_);
    menu.exec(position);menuBar()->setActiveAction(nullptr);screen_->setFocus(Qt::MouseFocusReason);
}

void MainWindow::applyMobileAdapter()
{
#ifdef SAMEBOY_MOBILE_ADAPTER
    if(!emulator_||!mobileAction_)return;
    std::optional<MobileAdapterConfig> config;
    if(mobileAction_->isChecked()&&!gbsMode_&&!linkPartner_){
        auto settings=history();config.emplace();
        // Every window plugs in its own adapter: the lowest number no other window is using.
        if(!mobileSlot_){QSet<int> used;for(auto*widget:QApplication::topLevelWidgets())if(auto*other=dynamic_cast<MainWindow*>(widget))if(other!=this)used.insert(other->mobileSlot_);
            for(mobileSlot_=1;used.contains(mobileSlot_);++mobileSlot_){}}
        config->slot=unsigned(mobileSlot_);
        // Adapter images live beside the settings file (also in Windows portable mode).
        config->configPath=QFileInfo(settings.fileName()).dir().filePath(mobileSlot_==1?QString("mobile-adapter.bin"):QString("mobile-adapter-%1.bin").arg(mobileSlot_));QDir().mkpath(QFileInfo(config->configPath).path());
        config->dns1=settings.value("mobileAdapter/dns1").toString();config->dns2=settings.value("mobileAdapter/dns2").toString();
        config->relay=settings.value("mobileAdapter/relay").toString();config->p2pPort=settings.value("mobileAdapter/p2pPort",0).toUInt();
        config->loginId=settings.value("mobileAdapter/loginId").toString();config->email=settings.value("mobileAdapter/email").toString();
    }
    else mobileSlot_=0;
    const auto error=emulator_->setMobileAdapter(config);
    if(!error.isEmpty())statusBar()->showMessage(error,10000);
    else if(config)statusBar()->showMessage(tr("Mobile Adapter GB %1 connected — other windows can call it at 127000000%2").arg(mobileSlot_).arg(mobileSlot_,3,10,QChar('0')),10000);
#endif
}
void MainWindow::showMobileAdapterSettings()
{
#ifdef SAMEBOY_MOBILE_ADAPTER
    QDialog dialog(this);dialog.setWindowTitle(tr("Mobile Adapter Settings"));
    auto*form=new QFormLayout(&dialog);auto settings=history();
    const auto status=emulator_?emulator_->mobileStatus():Emulator::MobileStatus{};
    {
        // Which adapter this window is, so the player knows the number to give out.
        QString text;
        if(!status.plugged||!mobileSlot_)text=tr("No adapter is plugged into this window. Turn on Connect → Mobile Adapter GB (experimental) first.");
        else if(status.relay)text=status.ownNumber.isEmpty()?tr("This window is adapter %1. Calls go through the relay server, which assigns its phone number the first time the game connects.").arg(mobileSlot_)
            :tr("This window is adapter %1. Its phone number, assigned by the relay server, is %2.").arg(mobileSlot_).arg(status.ownNumber);
        else{
            text=tr("This window is adapter %1. Other windows on this computer call it at %2; other computers call this computer's IP address as 12 digits, with their P2P port set to %3.")
                .arg(mobileSlot_).arg(QString("127000000%1").arg(mobileSlot_,3,10,QChar('0'))).arg(status.listenPort);
            // Private IPv4 addresses of active interfaces, written as the number to dial.
            QStringList lan;
            for(const auto&interface:QNetworkInterface::allInterfaces()){
                const auto flags=interface.flags();
                if(!(flags&QNetworkInterface::IsUp)||!(flags&QNetworkInterface::IsRunning)||(flags&QNetworkInterface::IsLoopBack))continue;
                // Skip host-only bridges of virtual machines and containers: other devices cannot reach them.
                if(interface.type()!=QNetworkInterface::Ethernet&&interface.type()!=QNetworkInterface::Wifi)continue;
                const auto name=(interface.name()+' '+interface.humanReadableName()).toLower();
                if(name.startsWith("bridge")||name.startsWith("vmnet")||name.startsWith("vnic")||name.startsWith("docker")||name.startsWith("br-")||name.startsWith("veth")||name.startsWith("virbr")||name.contains("vethernet")||name.contains("virtualbox")||name.contains("vmware")||name.contains("hyper-v"))continue;
                for(const auto&entry:interface.addressEntries()){
                    const auto ip=entry.ip();bool ok=false;const quint32 v=ip.toIPv4Address(&ok);
                    if(!ok||ip.protocol()!=QAbstractSocket::IPv4Protocol)continue;
                    if(!((v>>24)==10||(v>>20)==(172u<<4|1)||(v>>16)==(192u<<8|168)))continue;
                    const auto dial=QString("%1%2%3%4").arg(v>>24,3,10,QChar('0')).arg((v>>16)&255,3,10,QChar('0')).arg((v>>8)&255,3,10,QChar('0')).arg(v&255,3,10,QChar('0'));
                    const auto line=tr("%1 (dial %2)").arg(ip.toString(),dial);if(!lan.contains(line))lan.append(line);
                }
            }
            text+="\n"+(lan.isEmpty()?tr("No LAN IPv4 address found on this computer."):tr("This computer on the LAN: %1").arg(lan.join(tr(", "))));
        }
        auto*info=new QLabel(text,&dialog);info->setWordWrap(true);info->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addRow(info);
    }
    auto field=[&](const QString&label,const QString&key,const QString&hint){auto*edit=new QLineEdit(settings.value(key).toString(),&dialog);edit->setPlaceholderText(hint);edit->setToolTip(hint);
        // Wide enough to show the whole hint, which can hold a 30-character mail address.
        const auto&metrics=edit->fontMetrics();edit->setMinimumWidth(std::max(240,metrics.horizontalAdvance(hint)+24));form->addRow(label,edit);return edit;};
    auto*dns1=field(tr("DNS server 1:"),"mobileAdapter/dns1","127.0.0.1:53");
    auto*dns2=field(tr("DNS server 2:"),"mobileAdapter/dns2",tr("optional, e.g. %1").arg("127.0.0.1:53"));
    auto*relay=field(tr("Relay server:"),"mobileAdapter/relay",tr("optional, e.g. %1").arg("127.0.0.1:31227"));
    auto*port=field(tr("P2P port:"),"mobileAdapter/p2pPort","1027");
    // The account Mobile Trainer would register: written into the adapter, so the game needs no registration first.
    auto*loginId=field(tr("DION login ID:"),"mobileAdapter/loginId",status.loginId.isEmpty()?tr("optional, e.g. %1").arg("g123456789"):tr("in the adapter: %1").arg(status.loginId));
    auto*email=field(tr("Mail address:"),"mobileAdapter/email",status.email.isEmpty()?tr("optional, e.g. %1").arg("name@xxxx.dion.ne.jp"):tr("in the adapter: %1").arg(status.email));
    auto*note=new QLabel(tr("IPv4 addresses only. Empty fields keep the value stored in the adapter. The login ID and mail address replace Mobile Trainer's registration; the login password is entered in each game."),&dialog);
    note->setWordWrap(true);form->addRow(note);
    auto*buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);form->addRow(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        const auto problem=MobileAdapter::checkAccount(loginId->text().trimmed(),email->text().trimmed());
        if(problem.isEmpty()){dialog.accept();return;}
        QMessageBox::warning(&dialog,tr("Mobile Adapter Settings"),tr(problem.toUtf8().constData()));
    });
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    if(dialog.exec()!=QDialog::Accepted)return;
    settings.setValue("mobileAdapter/loginId",loginId->text().trimmed());settings.setValue("mobileAdapter/email",email->text().trimmed());
    settings.setValue("mobileAdapter/dns1",dns1->text().trimmed());settings.setValue("mobileAdapter/dns2",dns2->text().trimmed());
    settings.setValue("mobileAdapter/relay",relay->text().trimmed());settings.setValue("mobileAdapter/p2pPort",port->text().trimmed().toUInt());
    // Replug so the new addresses take effect.
    if(mobileAction_->isChecked())applyMobileAdapter();
#endif
}
