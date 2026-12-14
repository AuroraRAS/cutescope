#include "formatdialog.h"
#include "./ui_formatdialog.h"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QPushButton>
#include <QTreeWidget>

namespace {
constexpr int kRoleDevicePath = Qt::UserRole;
constexpr int kRoleFourcc = Qt::UserRole + 1;
constexpr int kRoleWidth = Qt::UserRole + 2;
constexpr int kRoleHeight = Qt::UserRole + 3;
constexpr int kRoleFps = Qt::UserRole + 4;
constexpr int kRoleSelectable = Qt::UserRole + 5;
} // namespace

FormatDialog::FormatDialog(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::FormatDialog)
{
    ui->setupUi(this);

    ui->formatsTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    ui->formatsTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    ui->formatsTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    ui->formatsTree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(ui->applyButton, &QPushButton::clicked, this, &FormatDialog::onApplyClicked);
    connect(ui->formatsTree, &QTreeWidget::itemSelectionChanged, this, &FormatDialog::onSelectionChanged);
    connect(ui->formatsTree, &QTreeWidget::itemDoubleClicked, this, &FormatDialog::onItemDoubleClicked);
}

FormatDialog::~FormatDialog()
{
    delete ui;
}

void FormatDialog::setCameras(const QList<CameraDeviceInfo> &cameras,
                              const QString &activeDevicePath,
                              uint32_t activeFourcc,
                              uint32_t activeWidth,
                              uint32_t activeHeight)
{
    ui->formatsTree->clear();
    ui->applyButton->setEnabled(false);

    for (const auto &cam : cameras) {
        auto *camItem = new QTreeWidgetItem(ui->formatsTree);
        camItem->setText(0, cam.displayName);
        camItem->setText(1, cam.driverName);
        camItem->setText(2, cam.busInfo);
        camItem->setData(0, kRoleSelectable, false);

        QFont boldFont = camItem->font(0);
        boldFont.setBold(true);
        camItem->setFont(0, boldFont);

        for (const auto &fmt : cam.formats) {
            auto *fmtItem = new QTreeWidgetItem(camItem);
            fmtItem->setText(0, fmt.description + (fmt.compressed ? QStringLiteral(" (Compressed)") : QStringLiteral(" (Uncompressed)")));
            fmtItem->setText(1, fmt.fourccString);
            fmtItem->setText(2, QStringLiteral("%1 resolutions").arg(fmt.resolutions.size()));
            fmtItem->setData(0, kRoleSelectable, false);

            for (const auto &res : fmt.resolutions) {
                auto *resItem = new QTreeWidgetItem(fmtItem);
                const bool isActive = (cam.devicePath == activeDevicePath &&
                                       fmt.fourcc == activeFourcc &&
                                       res.width == activeWidth &&
                                       res.height == activeHeight);
                resItem->setText(0, isActive ? QStringLiteral("Active Output") : QStringLiteral("Output Mode"));
                resItem->setText(1, fmt.fourccString);
                resItem->setText(2, QStringLiteral("%1 × %2").arg(res.width).arg(res.height));

                QStringList fpsStrings;
                for (double fps : res.fpsList) {
                    fpsStrings.append(QString::number(fps, 'f', 1));
                }
                resItem->setText(3, fpsStrings.isEmpty() ? QStringLiteral("Driver default") : fpsStrings.join(QStringLiteral(", ")));

                resItem->setData(0, kRoleDevicePath, cam.devicePath);
                resItem->setData(0, kRoleFourcc, QVariant::fromValue(fmt.fourcc));
                resItem->setData(0, kRoleWidth, QVariant::fromValue(res.width));
                resItem->setData(0, kRoleHeight, QVariant::fromValue(res.height));
                resItem->setData(0, kRoleFps, res.fpsList.isEmpty() ? 0.0 : res.fpsList.first());
                resItem->setData(0, kRoleSelectable, true);

                if (isActive) {
                    resItem->setSelected(true);
                    ui->formatsTree->scrollToItem(resItem);
                }
            }
            fmtItem->setExpanded(true);
        }
        camItem->setExpanded(true);
    }

    onSelectionChanged();
}

void FormatDialog::onSelectionChanged()
{
    const auto items = ui->formatsTree->selectedItems();
    const bool valid = !items.isEmpty() && items.first()->data(0, kRoleSelectable).toBool();
    ui->applyButton->setEnabled(valid);
}

void FormatDialog::onApplyClicked()
{
    const auto items = ui->formatsTree->selectedItems();
    if (items.isEmpty() || !items.first()->data(0, kRoleSelectable).toBool()) {
        return;
    }
    onItemDoubleClicked(items.first(), 0);
}

void FormatDialog::onItemDoubleClicked(QTreeWidgetItem *item, int column)
{
    Q_UNUSED(column);
    if (!item || !item->data(0, kRoleSelectable).toBool()) {
        return;
    }

    emit formatSelected(
        item->data(0, kRoleDevicePath).toString(),
        item->data(0, kRoleFourcc).toUInt(),
        item->data(0, kRoleWidth).toUInt(),
        item->data(0, kRoleHeight).toUInt(),
        item->data(0, kRoleFps).toDouble());
    accept();
}
