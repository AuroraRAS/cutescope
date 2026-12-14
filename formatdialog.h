#ifndef FORMATDIALOG_H
#define FORMATDIALOG_H

#include "camerainfo.h"

#include <QDialog>
#include <QList>
#include <cstdint>

class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

class FormatDialog : public QDialog
{
    Q_OBJECT

public:
    explicit FormatDialog(QWidget *parent = nullptr);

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
    QTreeWidget *m_tree = nullptr;
    QPushButton *m_applyBtn = nullptr;
};

#endif // FORMATDIALOG_H
