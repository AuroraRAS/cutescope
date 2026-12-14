#include "formatdialog.h"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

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
{
    setWindowTitle(QStringLiteral("Camera Output Formats & Resolutions"));
    resize(680, 480);

    auto *layout = new QVBoxLayout(this);

    auto *infoLabel = new QLabel(
        QStringLiteral("Available V4L2 video capture formats, resolutions, and frame rates per camera. "
                       "Double-click any resolution row to switch."),
        this);
    infoLabel->setWordWrap(true);
    layout->addWidget(infoLabel);

    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(4);
    m_tree->setHeaderLabels({
        QStringLiteral("Camera / Format"),
        QStringLiteral("FourCC"),
        QStringLiteral("Resolution"),
        QStringLiteral("Frame Rates (FPS)")
    });
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_tree->setAlternatingRowColors(true);
    layout->addWidget(m_tree);

    auto *buttonBox = new QDialogButtonBox(QDialogButtonBox::Close, this);
    m_applyBtn = buttonBox->addButton(QStringLiteral("Switch to Selected Format"), QDialogButtonBox::AcceptRole);
    m_applyBtn->setEnabled(false);

    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_applyBtn, &QPushButton::clicked, this, &FormatDialog::onApplyClicked);
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, &FormatDialog::onSelectionChanged);
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, &FormatDialog::onItemDoubleClicked);

    layout->addWidget(buttonBox);
}

void FormatDialog::setCameras(const QList<CameraDeviceInfo> &cameras,
                              const QString &activeDevicePath,
                              uint32_t activeFourcc,
                              uint32_t activeWidth,
                              uint32_t activeHeight)
{
    m_tree->clear();
    m_applyBtn->setEnabled(false);

    for (const auto &cam : cameras) {
        auto *camItem = new QTreeWidgetItem(m_tree);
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
                    m_tree->scrollToItem(resItem);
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
    const auto items = m_tree->selectedItems();
    const bool valid = !items.isEmpty() && items.first()->data(0, kRoleSelectable).toBool();
    m_applyBtn->setEnabled(valid);
}

void FormatDialog::onApplyClicked()
{
    const auto items = m_tree->selectedItems();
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
