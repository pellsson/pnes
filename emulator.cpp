#include "emulator.h"

#include <QPainter>

Emulator::Emulator(QWidget *parent)
    : QWidget(parent)
    , m_backbuffer(256, 240)
{
}

static int sko = 0;

void Emulator::paintEvent(QPaintEvent *)
{
    QPainter p;
    p.begin(&m_backbuffer);
    p.setPen(QColor(255, 0, 0));
    if(sko ^= 1)
    {
        p.drawRect(10, 10, 200, 200);
    }
    else
    {
        p.drawRect(10, 10, 20, 20);
    }
    p.end();

    p.begin(this);
    p.drawPixmap(QRect(0, 0, width(), height()), m_backbuffer);
    p.end();
}
