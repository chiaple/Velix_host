#include "mainwindow.h"

#include <QLabel>
#include <QStatusBar>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("Velix 上位机"));
    resize(1000, 640);

    // 控件创建时指定父对象(this)，父对象销毁时会自动 delete 它，不用手动释放
    auto *placeholder = new QLabel(tr("Velix 上位机"), this);
    placeholder->setAlignment(Qt::AlignCenter);
    setCentralWidget(placeholder);

    statusBar()->showMessage(tr("未连接"));
}
