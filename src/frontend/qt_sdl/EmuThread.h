/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef EMUTHREAD_H
#define EMUTHREAD_H

#include <QThread>
#include <QFile>
#include <QMutex>
#include <QWaitCondition>
#include <QQueue>
#include <QVariant>

#include <atomic>
#include <variant>
#include <optional>
#include <list>
#include <memory>

#include "types.h"
#include "NDSCart.h"
#include "GBACart.h"
#include "EmuThreadCommand.h"

namespace melonDS
{
class NDS;
}

class EmuInstance;
class MainWindow;
class ScreenPanelGL;

class EmuThread : public QThread
{
    Q_OBJECT
    void run() override;

public:
    explicit EmuThread(EmuInstance* inst, QObject* parent = nullptr);

    void attachWindow(MainWindow* window);
    void detachWindow(MainWindow* window);

    enum MessageType
    {
        msg_Exit,

        msg_EmuRun,
        msg_EmuPause,
        msg_EmuUnpause,
        msg_EmuStop,
        msg_EmuFrameStep,
        msg_EmuReset,

        msg_InitGL,
        msg_DeInitGL,
        msg_BorrowGL,
        msg_BorrowGLAfterFrame,

        msg_BootROM,
        msg_BootFirmware,
        msg_InsertCart,
        msg_EjectCart,
        msg_InsertGBACart,
        msg_InsertGBAAddon,
        msg_EjectGBACart,

        msg_LoadState,
        msg_SaveState,
        msg_UndoStateLoad,

        msg_ImportSavefile,

        msg_EnableCheats,
    };

    struct Message
    {
        MessageType type;
        QVariant param;
        std::shared_ptr<EmuThreadCommandReply> reply;
    };

    std::shared_ptr<EmuThreadCommandReply> sendMessage(Message msg);
    static EmuThreadCommandResult waitMessage(const std::shared_ptr<EmuThreadCommandReply>& reply);

    std::shared_ptr<EmuThreadCommandReply> sendMessage(MessageType type)
    {
        return sendMessage({.type = type});
    }

    void changeWindowTitle(char* title);

    // to be called from the UI thread
    void emuRun();
    void emuPause(bool broadcast = true);
    void emuUnpause(bool broadcast = true);
    void emuTogglePause(bool broadcast = true);
    void emuStop(bool external);
    void emuExit();
    void emuFrameStep();
    void emuReset();

    int bootROM(const QStringList& filename, QString& errorstr);
    int bootFirmware(QString& errorstr);
    int insertCart(const QStringList& filename, bool gba, QString& errorstr);
    void ejectCart(bool gba);
    int insertGBAAddon(int type, QString& errorstr);

    int saveState(const QString& filename);
    int loadState(const QString& filename, QString& error);
    int undoStateLoad();

    int importSavefile(const QString& filename);

    void enableCheats(bool enable);

    bool emuIsRunning();
    bool emuIsActive();
    bool isPreparingGraphics() const { return preparingGraphics.load(); }
    int getAutoScreenSizing() const { return autoScreenSizing.load(); }

    void initContext(int win);
    void deinitContext(int win);
    void borrowGL();
    void returnGL();
    // UI thread, with GL already borrowed and no UI context current. Queue the
    // next borrow BEFORE releasing this one. Its acknowledgement follows a real
    // completed frame (not a shader-compilation iteration); no frame can overwrite
    // the captured products before returnGL(). A paused emulator stays paused.
    void borrowNextFrameGL();
    void updateVideoSettings() { videoSettingsDirty = true; }
    void updateVideoRenderer() { videoSettingsDirty = true; lastVideoRenderer = -1; }
    bool startWholeSceneTimingLog(const QString& filename, QString& errorstr);
    QString stopWholeSceneTimingLog();
    bool wholeSceneTimingLogActive() const { return wholeSceneTimingLogEnabled.load(); }
    bool flushWholeSceneTimingLog(QString& filename, melonDS::u64& nextFrame, QString& errorstr);

    QWaitCondition glBorrowCond;
    QMutex glBorrowMutex;

signals:
    void windowUpdate();
    void windowTitleChange(QString title);
    void graphicsPreparationChanged();

    void windowEmuStart();
    void windowEmuStop();
    void windowEmuPause(bool pause);
    void windowEmuReset();

    void windowLimitFPSChange();

    void autoScreenSizingChange(int sizing);
    void widescreenPresentationChange();

    void windowFullscreenToggle();

    void swapScreensToggle();
    void screenEmphasisToggle();

    void syncVolumeLevel();

private:
    std::atomic_bool preparingGraphics{false};
    void handleMessages(bool frameReady);

    void updateRenderer();
    void compileShaders();
    void appendWholeSceneTimingLog(melonDS::u32 nlines,
                                   melonDS::u32 keyMask,
                                   melonDS::u64 runFrameUS,
                                   melonDS::u64 drawScreenUS,
                                   melonDS::u64 presentPreSwapUS,
                                   melonDS::u64 presentSwapUS,
                                   melonDS::u32 presentSwapCount,
                                   bool touchActive,
                                   bool touchPress,
                                   bool touchRelease,
                                   int touchX,
                                   int touchY,
                                   melonDS::u64 totalUS,
                                   melonDS::u64 presentEndCounter);

    enum EmuStatusKind
    {
        emuStatus_Exit,
        emuStatus_Running,
        emuStatus_Paused,
        emuStatus_FrameStep,
    };

    EmuStatusKind prevEmuStatus;
    EmuStatusKind emuStatus;
    bool emuActive;

    constexpr static int emuPauseStackRunning = 0;
    constexpr static int emuPauseStackPauseThreshold = 1;
    int emuPauseStack;

    bool glBorrowed = false; // protected by glBorrowMutex

    QMutex msgMutex;
    QQueue<Message> msgQueue;

    EmuInstance* emuInstance;

    std::atomic<int> autoScreenSizing {0};
    float lastPatchAspect = 0.f;

    int lastVideoRenderer = -1;

    double perfCountsSec;

    bool useOpenGL;
    bool videoSettingsDirty;

    std::atomic_bool wholeSceneTimingLogEnabled;
    mutable QMutex wholeSceneTimingLogMutex;
    QFile wholeSceneTimingLogFile;
    QString wholeSceneTimingLogBuffer;
    QFile wholeSceneRendererLogFile;
    QString wholeSceneRendererLogBuffer;
    melonDS::u64 wholeSceneTimingLogFrame;
    melonDS::u64 wholeSceneTimingLastPresentCounter = 0;
    bool wholeSceneTimingLogHeaderWritten;
    bool wholeSceneRendererLogHeaderWritten;
    bool wholeSceneTimingLastTouching;
};

#endif // EMUTHREAD_H
