#include "mainwindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("CuteScope"));
    app.setOrganizationName(QStringLiteral("CuteScope"));

    MainWindow w;
    w.show();
    return QApplication::exec();
}
