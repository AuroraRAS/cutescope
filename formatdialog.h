#ifndef FORMATDIALOG_H
#define FORMATDIALOG_H

#include "camerainfo.h"

#include <QDialog>
#include <QList>
#include <cstdint>

QT_BEGIN_NAMESPACE
namespace Ui {
class FormatDialog;
}
QT_END_NAMESPACE

class QTreeWidgetItem;

class FormatDialog : public QDialog
{
    Q_OBJECT

public:
    explicit FormatDialog(QWidget *parent = nullptr);
    ~FormatDialog() override;

    void setCameras(const QList<CameraDeviceInfo> &cameras,
                    const QString &activeDevicePath,
                    uint32_t activeFourcc,
                    uint32_t activeWidth,
                    uint32_t activeHeight);

signals:
    void formatSelected(const QString &devicePath,
                        uint32_t fourcc,
                        uint32_t width,
                        uint32_t height,
                        double fps);

private slots:
    void onSelectionChanged();
    void onApplyClicked();
    void onItemDoubleClicked(QTreeWidgetItem *item, int column);

private:
    Ui::FormatDialog *ui = nullptr;
};

#endif // FORMATDIALOG_H
