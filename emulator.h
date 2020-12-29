#ifndef EMULATOR_H
#define EMULATOR_H

#include <QWidget>
#include <QPixmap>

class Emulator : public QWidget
{
    Q_OBJECT
public:
    explicit Emulator(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QPixmap m_backbuffer;
signals:

};

#endif // EMULATOR_H
