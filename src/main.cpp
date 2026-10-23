#include <QApplication>
#include <QIcon>

#include "ui/mainwindow.h"
#include "ui/theme.h"

int main(int argc, char *argv[])
{
    // 整个程序只有一个 QApplication，负责事件循环(鼠标、键盘、定时器、串口数据都从这里分发)
    QApplication app(argc, argv);
    // 组织名和程序名决定设置和布局文件存在哪里
    QApplication::setOrganizationName(QStringLiteral("Velix"));
    QApplication::setApplicationName(QStringLiteral("VelixHost"));
    Theme::apply(app);
    app.setWindowIcon(QIcon(QStringLiteral(":/icon/app-icon.png")));

    MainWindow window;
    window.show();

    // 进入事件循环，直到最后一个窗口关闭才返回
    return QApplication::exec();
}
