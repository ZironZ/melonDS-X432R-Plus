// SPDX-License-Identifier: GPL-3.0-or-later
#include "GraphicsPreparationNotice.h"
#include "EmuThread.h"

#include <QEvent>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>

GraphicsPreparationNotice::GraphicsPreparationNotice(QWidget* owner, EmuThread* thread)
    : QFrame(owner, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                    Qt::WindowTransparentForInput), thread(thread)
{
    // A separate, nonactivating Qt surface remains drawable while the native
    // game surface is waiting for the graphics driver.
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setFrameStyle(QFrame::StyledPanel);
    setWindowTitle(tr("Preparing graphics…"));
    auto* title = new QLabel(windowTitle(), this);
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    auto* detail = new QLabel(tr("The first launch can take a little longer.\nFuture launches are usually faster."), this);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(44, 10, 12, 10);
    layout->setSpacing(3);
    layout->addWidget(title);
    layout->addWidget(detail);
    layout->setSizeConstraint(QLayout::SetFixedSize);

    delay.setSingleShot(true);
    delay.setInterval(1000);
    connect(&delay, &QTimer::timeout, this, [this] {
        if (!this->thread || !this->thread->isPreparingGraphics() || !parentWidget()->isVisible() || parentWidget()->isMinimized()) return;
        adjustSize();
        centerOnOwner();
        show();
        animation.start();
    });
    animation.setInterval(80);
    connect(&animation, &QTimer::timeout, this, [this] {
        phase = (phase + 1) % 12;
        update();
    });
    connect(thread, &EmuThread::graphicsPreparationChanged, this, &GraphicsPreparationNotice::sync, Qt::QueuedConnection);
    owner->installEventFilter(this);
    sync();
}

void GraphicsPreparationNotice::sync()
{
    if (thread && thread->isPreparingGraphics() && parentWidget()->isVisible() && !parentWidget()->isMinimized())
    {
        if (!isVisible() && !delay.isActive()) delay.start();
    }
    else
    {
        delay.stop();
        animation.stop();
        hide();
    }
}

void GraphicsPreparationNotice::centerOnOwner()
{
    move(parentWidget()->mapToGlobal(parentWidget()->rect().center()) - rect().center());
}

bool GraphicsPreparationNotice::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == parentWidget())
    {
        if (event->type() == QEvent::Show || event->type() == QEvent::Hide || event->type() == QEvent::WindowStateChange)
            sync();
        if (isVisible() && (event->type() == QEvent::Move || event->type() == QEvent::Resize))
            centerOnOwner();
    }
    return QFrame::eventFilter(watched, event);
}

void GraphicsPreparationNotice::paintEvent(QPaintEvent* event)
{
    QFrame::paintEvent(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(22, height() / 2);
    painter.rotate(phase * 30);
    painter.setPen(Qt::NoPen);
    for (int i = 0; i < 12; ++i)
    {
        auto color = palette().color(QPalette::WindowText);
        color.setAlpha(46 + 19 * i);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(0, -9), 1.6, 1.6);
        painter.rotate(30);
    }
}
