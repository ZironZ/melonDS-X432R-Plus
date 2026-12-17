// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFrame>
#include <QPointer>
#include <QTimer>

class EmuThread;

class GraphicsPreparationNotice final : public QFrame
{
    Q_OBJECT

public:
    GraphicsPreparationNotice(QWidget* owner, EmuThread* thread);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void sync();
    void centerOnOwner();
    QPointer<EmuThread> thread;
    QTimer delay;
    QTimer animation;
    int phase = 0;
};
