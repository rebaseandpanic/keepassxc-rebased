/*
 *  Copyright (C) 2021 KeePassXC Team <team@keepassxc.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 2 or (at your option)
 *  version 3 of the License.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "EntryAttachmentsWidget.h"

#include "EditEntryAttachmentsDialog.h"
#include "EntryAttachmentsModel.h"
#include "PreviewEntryAttachmentsDialog.h"
#include "ui_EntryAttachmentsWidget.h"

#include <array>
#include <limits>
#include <optional>

#include <QBuffer>
#include <QClipboard>
#include <QDebug>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QShortcut>
#include <QStandardPaths>
#include <QTemporaryFile>

#include "core/EntryAttachments.h"
#include "core/Tools.h"
#include "gui/FileDialog.h"
#include "gui/MessageBox.h"

namespace
{
    constexpr qint64 Mebibyte = 1024 * 1024;
    constexpr qint64 LargeAttachmentSize = 5 * Mebibyte;
    constexpr qint64 MaximumAttachmentSize = std::numeric_limits<int>::max() - 1;

    QString generateUniqueName(const QString& name, const QString& suffix, const QStringList& existingNames)
    {
        uint64_t i = 0;
        QString newName = name + suffix;
        while (existingNames.contains(newName)) {
            newName = QStringLiteral("%1_%2%3").arg(name).arg(++i).arg(suffix);
        }
        return newName;
    }

    QStringList localClipboardFiles(const QList<QUrl>& urls)
    {
        QStringList paths;
        for (auto url : urls) {
            const auto host = url.host();
            if (!url.isLocalFile()
                || (!host.isEmpty() && host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) != 0)) {
                continue;
            }
            if (!host.isEmpty()) {
                url.setHost(QString());
            }
            const auto path = url.toLocalFile();
            if (QDir::isAbsolutePath(path) && !QDir::fromNativeSeparators(path).startsWith(QLatin1String("//"))) {
                paths.append(path);
            }
        }
        paths.removeDuplicates();
        return paths;
    }

    QImage clipboardImage(const QPointer<const QMimeData>& mimeData)
    {
        if (!mimeData) {
            return {};
        }
        if (const bool hasImage = mimeData->hasImage(); mimeData && hasImage) {
            const auto image = qvariant_cast<QImage>(mimeData->imageData());
            if (!image.isNull()) {
                return image;
            }
        }
        if (!mimeData) {
            return {};
        }

        const auto supportedTypes = QImageReader::supportedMimeTypes();
        const auto formats = mimeData->formats();
        for (const auto& format : formats) {
            if (!mimeData) {
                break;
            }
            if (supportedTypes.contains(format.toLatin1())) {
                auto data = mimeData->data(format);
                if (data.isEmpty() || data.size() > MaximumAttachmentSize) {
                    continue;
                }
                QBuffer buffer(&data);
                if (buffer.open(QIODevice::ReadOnly)) {
                    auto image = QImageReader(&buffer).read();
                    if (!image.isNull()) {
                        return image;
                    }
                }
            }
        }
        return {};
    }

    enum class AttachmentReadResult
    {
        Complete,
        LimitExceeded,
        Failed
    };

    AttachmentReadResult readAttachment(QFile& file, QByteArray& data, qint64 limit)
    {
        std::array<char, 16384> buffer;
        while (true) {
            const auto remaining = limit - data.size();
            const auto count = file.read(buffer.data(), qMin<qint64>(buffer.size(), remaining + 1));
            if (count <= 0) {
                return count == 0 ? AttachmentReadResult::Complete : AttachmentReadResult::Failed;
            }
            if (count > remaining) {
                return AttachmentReadResult::LimitExceeded;
            }
            data.append(buffer.data(), count);
        }
    }

} // namespace

EntryAttachmentsWidget::EntryAttachmentsWidget(QWidget* parent)
    : QWidget(parent)
    , m_ui(new Ui::EntryAttachmentsWidget)
    , m_entryAttachments(nullptr)
    , m_attachmentsModel(new EntryAttachmentsModel(this))
    , m_readOnly(false)
    , m_buttonsVisible(true)
{
    m_ui->setupUi(this);

    m_ui->attachmentsView->setAcceptDrops(false);
    m_ui->attachmentsView->viewport()->setAcceptDrops(true);
    m_ui->attachmentsView->viewport()->installEventFilter(this);

    m_ui->attachmentsView->setModel(m_attachmentsModel);
    m_ui->attachmentsView->horizontalHeader()->setMinimumSectionSize(70);
    m_ui->attachmentsView->horizontalHeader()->setSectionResizeMode(EntryAttachmentsModel::NameColumn,
                                                                    QHeaderView::Stretch);
    m_ui->attachmentsView->horizontalHeader()->setSectionResizeMode(EntryAttachmentsModel::SizeColumn,
                                                                    QHeaderView::ResizeToContents);
    m_ui->attachmentsView->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);

    connect(this, SIGNAL(buttonsVisibleChanged(bool)), this, SLOT(updateButtonsVisible()));
    connect(this, &EntryAttachmentsWidget::readOnlyChanged, this, &EntryAttachmentsWidget::updateButtonsVisible);
    connect(m_attachmentsModel, SIGNAL(modelReset()), SLOT(updateButtonsEnabled()));

    // clang-format off
    connect(m_ui->attachmentsView->selectionModel(),
            SIGNAL(selectionChanged(QItemSelection,QItemSelection)),
            SLOT(updateButtonsEnabled()));
    // clang-format on
    connect(this, SIGNAL(readOnlyChanged(bool)), m_attachmentsModel, SLOT(setReadOnly(bool)));

    connect(m_ui->attachmentsView, &QAbstractItemView::doubleClicked, [this](const QModelIndex&) {
        m_readOnly ? previewSelectedAttachment() : editSelectedAttachment();
    });

    connect(m_ui->attachmentsView->itemDelegate(), &QAbstractItemDelegate::commitData, [this](QWidget* editor) {
        if (auto lineEdit = qobject_cast<QLineEdit*>(editor)) {
            auto index = m_attachmentsModel->rowByKey(lineEdit->text());
            m_ui->attachmentsView->setCurrentIndex(m_attachmentsModel->index(index, 0));
        }
    });

    connect(m_ui->saveAttachmentButton, SIGNAL(clicked()), SLOT(saveSelectedAttachments()));
    connect(m_ui->openAttachmentButton, SIGNAL(clicked()), SLOT(openSelectedAttachments()));
    connect(m_ui->addAttachmentButton, SIGNAL(clicked()), SLOT(insertAttachments()));
    connect(m_ui->pasteAttachmentButton, &QPushButton::clicked, this, &EntryAttachmentsWidget::pasteAttachments);
    connect(m_ui->editAttachmentButton, SIGNAL(clicked()), SLOT(editSelectedAttachment()));
    connect(m_ui->previewAttachmentButton, SIGNAL(clicked()), SLOT(previewSelectedAttachment()));
    connect(m_ui->removeAttachmentButton, SIGNAL(clicked()), SLOT(removeSelectedAttachments()));

    auto addButtonMenu = new QMenu(this);
    addButtonMenu->addAction(tr("New Text Document"), this, &EntryAttachmentsWidget::newAttachments);
    addButtonMenu->addAction(tr("Load from Disk…"), this, QOverload<>::of(&EntryAttachmentsWidget::insertAttachments));

    m_ui->addAttachmentButton->setMenu(addButtonMenu);

    m_pasteShortcut = new QShortcut(
        QKeySequence::Paste, m_ui->attachmentsView, this, &EntryAttachmentsWidget::pasteAttachments, Qt::WidgetShortcut);
    m_pasteShortcut->setAutoRepeat(false);

    updateButtonsVisible();
}

EntryAttachmentsWidget::~EntryAttachmentsWidget()
{
    if (m_savedAttachments) {
        m_savedAttachments->clearExternalEditTarget(m_entryAttachments);
    }
}

const EntryAttachments* EntryAttachmentsWidget::attachments() const
{
    return m_entryAttachments;
}

bool EntryAttachmentsWidget::isReadOnly() const
{
    return m_readOnly;
}

bool EntryAttachmentsWidget::isButtonsVisible() const
{
    return m_buttonsVisible;
}

void EntryAttachmentsWidget::linkAttachments(EntryAttachments* attachments, EntryAttachments* savedAttachments)
{
    unlinkAttachments();

    m_entryAttachments = attachments;
    m_attachmentsModel->setEntryAttachments(m_entryAttachments);

    if (m_entryAttachments) {
        connect(m_entryAttachments,
                &EntryAttachments::valueModifiedExternally,
                this,
                &EntryAttachmentsWidget::attachmentModifiedExternally);
        connect(m_entryAttachments, SIGNAL(modified()), this, SIGNAL(widgetUpdated()));
        m_savedAttachments = savedAttachments;
        if (m_savedAttachments) {
            m_savedAttachments->setExternalEditTarget(m_entryAttachments);
        }
    }
}

void EntryAttachmentsWidget::unlinkAttachments()
{
    // Opening another entry can reuse the same attachment working copy.
    ++m_attachmentContext;
    if (m_savedAttachments) {
        m_savedAttachments->clearExternalEditTarget(m_entryAttachments);
        m_savedAttachments = nullptr;
    }
    if (m_entryAttachments) {
        m_entryAttachments->disconnect(this);
        m_entryAttachments = nullptr;
        m_attachmentsModel->setEntryAttachments(nullptr);
    }
}

void EntryAttachmentsWidget::setReadOnly(bool readOnly)
{
    if (m_readOnly == readOnly) {
        return;
    }

    m_readOnly = readOnly;
    ++m_attachmentContext;
    emit readOnlyChanged(m_readOnly);
}

void EntryAttachmentsWidget::setButtonsVisible(bool buttonsVisible)
{
    if (m_buttonsVisible == buttonsVisible) {
        return;
    }

    m_buttonsVisible = buttonsVisible;
    ++m_attachmentContext;
    emit buttonsVisibleChanged(m_buttonsVisible);
}

void EntryAttachmentsWidget::insertAttachments()
{
    const auto context = m_attachmentContext;
    if (!canEditAttachments(context)) {
        return;
    }

    const QPointer<EntryAttachmentsWidget> widget(this);
    const auto defaultDirPath = FileDialog::getLastDir("attachments");
    const auto filenames = fileDialog()->getOpenFileNames(this, tr("Select files"), defaultDirPath);
    if (filenames.isEmpty() || !widget || !canEditAttachments(context)) {
        return;
    }
    if (insertAttachmentFiles(filenames, true) && widget && canEditAttachments(context)) {
        FileDialog::saveLastDir("attachments", filenames.first());
    }
}

void EntryAttachmentsWidget::pasteAttachments()
{
    const auto context = m_attachmentContext;
    if (!m_buttonsVisible || !canEditAttachments(context)) {
        return;
    }

    const QPointer<EntryAttachmentsWidget> widget(this);
    const auto* clipboard = QGuiApplication::clipboard();
    const QPointer<const QMimeData> mimeData(clipboard ? clipboard->mimeData() : nullptr);
    const auto filenames = mimeData ? localClipboardFiles(mimeData->urls()) : QStringList{};
    if (!widget || !canEditAttachments(context)) {
        return;
    }
    if (!filenames.isEmpty()) {
        insertAttachmentFiles(filenames, true);
        return;
    }

    const auto image = clipboardImage(mimeData);
    if (!widget || !canEditAttachments(context)) {
        return;
    }
    if (image.isNull()) {
        emit errorOccurred(tr("The clipboard does not contain a readable file or image."));
        return;
    }
    if (image.sizeInBytes() > MaximumAttachmentSize) {
        emit errorOccurred(tr("The clipboard image is too large to attach."));
        return;
    }

    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG") || data.isEmpty()) {
        emit errorOccurred(tr("Unable to save the clipboard image as PNG."));
        return;
    }
    if (data.size() > MaximumAttachmentSize) {
        emit errorOccurred(tr("The clipboard image is too large to attach."));
        return;
    }

    const auto name = tr("Clipboard Image");
    const auto suffix = QStringLiteral(".png");
    auto filename = generateUniqueName(name, suffix, m_entryAttachments->keys());
    if (!confirmLargeAttachment(filename, data.size()) || !widget || !canEditAttachments(context)) {
        return;
    }
    if (m_entryAttachments->hasKey(filename)) {
        filename = generateUniqueName(name, suffix, m_entryAttachments->keys());
    }
    m_entryAttachments->set(filename, data);
    if (widget && canEditAttachments(context)) {
        m_ui->attachmentsView->setCurrentIndex(m_attachmentsModel->index(m_attachmentsModel->rowByKey(filename), 0));
    }
}

void EntryAttachmentsWidget::newAttachments()
{
    Q_ASSERT(m_entryAttachments);
    Q_ASSERT(!isReadOnly());
    if (isReadOnly()) {
        return;
    }

    // Create a temporary file to allow the user to edit the attachment
    auto newFileName = generateUniqueName(tr("New Attachment"), QStringLiteral(".txt"), m_entryAttachments->keys());
    m_entryAttachments->set(newFileName, QByteArray());

    auto currentIndex = m_attachmentsModel->index(m_attachmentsModel->rowByKey(newFileName), 0);
    m_ui->attachmentsView->setCurrentIndex(currentIndex);
    m_ui->attachmentsView->edit(currentIndex);
}

void EntryAttachmentsWidget::previewSelectedAttachment()
{
    Q_ASSERT(m_entryAttachments);

    const auto selectionModel = m_ui->attachmentsView->selectionModel();
    if (!selectionModel) {
        qWarning() << "Failed to preview an attachment: No selection model";
        return;
    }

    auto indexes = selectionModel->selectedIndexes();
    if (indexes.empty()) {
        qWarning() << "Failed to edit an attachment: No attachment selected";
        return;
    }

    const auto index = indexes.first();
    if (!index.isValid()) {
        qWarning() << "Failed to preview an attachment: Attachment not found";
        return;
    }

    // Set selection to the first
    m_ui->attachmentsView->setCurrentIndex(index);

    const auto name = m_attachmentsModel->keyByIndex(index);
    const auto context = m_attachmentContext;
    const QPointer<EntryAttachmentsWidget> widget(this);
    const QPointer<EntryAttachments> attachments(m_entryAttachments);

    PreviewEntryAttachmentsDialog previewDialog(this);
    previewDialog.setAttachment({name, attachments->value(name)});

    connect(&previewDialog,
            &PreviewEntryAttachmentsDialog::openAttachment,
            this,
            [this, context](const QString& key) {
                if (context == m_attachmentContext && m_entryAttachments && m_entryAttachments->hasKey(key)) {
                    QString error;
                    if (!openAttachment(key, error)) {
                        emit errorOccurred(tr("Unable to open attachment:\n%1").arg(error));
                    }
                }
            });
    connect(&previewDialog, SIGNAL(saveAttachment(QString)), SLOT(saveSelectedAttachments()));
    // Refresh the preview if the attachment changes
    connect(attachments,
            &EntryAttachments::keyModified,
            &previewDialog,
            [this, &previewDialog, &name, attachments, context](const QString& key) {
                if (key == name && context == m_attachmentContext && attachments && attachments->hasKey(key)) {
                    previewDialog.setAttachment({name, attachments->value(key)});
                }
            });

    previewDialog.exec();

    // Set focus back to the widget to allow keyboard navigation
    if (widget && context == m_attachmentContext) {
        setFocus();
    }
}

void EntryAttachmentsWidget::editSelectedAttachment()
{
    Q_ASSERT(m_entryAttachments);

    const auto selectionModel = m_ui->attachmentsView->selectionModel();
    if (!selectionModel) {
        qWarning() << "Failed to edit an attachment: No selection model";
        return;
    }

    const auto selectedIndexes = selectionModel->selectedIndexes();
    if (selectedIndexes.isEmpty()) {
        qWarning() << "Failed to edit an attachment: No attachment selected";
        return;
    }

    const auto index = selectedIndexes.first();

    if (!index.isValid()) {
        qWarning() << "Failed to edit an attachment: Attachment not found";
        return;
    }

    // Set selection to the first
    m_ui->attachmentsView->setCurrentIndex(index);

    auto name = m_attachmentsModel->keyByIndex(index);
    auto data = m_entryAttachments->value(name);

    EditEntryAttachmentsDialog editDialog(this);
    editDialog.setAttachment({name, data});

    if (editDialog.exec() == QDialog::Accepted) {
        auto attachment = editDialog.getAttachment();

        // Edit dialog cannot change the name of the attachment
        if (attachment.name == name) {
            m_entryAttachments->set(attachment.name, attachment.data);
        }
    }

    // Set focus back to the widget to allow keyboard navigation
    setFocus();
}

void EntryAttachmentsWidget::removeSelectedAttachments()
{
    Q_ASSERT(m_entryAttachments);
    Q_ASSERT(!isReadOnly());
    if (isReadOnly()) {
        return;
    }

    const QModelIndexList indexes = m_ui->attachmentsView->selectionModel()->selectedRows(0);
    if (indexes.isEmpty()) {
        return;
    }

    auto result = MessageBox::question(this,
                                       tr("Confirm remove"),
                                       tr("Are you sure you want to remove %n attachment(s)?", "", indexes.count()),
                                       MessageBox::Remove | MessageBox::Cancel,
                                       MessageBox::Cancel);

    if (result == MessageBox::Remove) {
        QStringList keys;
        for (const QModelIndex& index : indexes) {
            keys.append(m_attachmentsModel->keyByIndex(index));
        }
        m_entryAttachments->remove(keys);
        emit widgetUpdated();
    }
}

void EntryAttachmentsWidget::saveSelectedAttachments()
{
    Q_ASSERT(m_entryAttachments);

    const QModelIndexList indexes = m_ui->attachmentsView->selectionModel()->selectedRows(0);
    if (indexes.isEmpty()) {
        return;
    }

    QString defaultDirPath = FileDialog::getLastDir("attachments");
    const QString saveDirPath = fileDialog()->getExistingDirectory(this, tr("Save attachments"), defaultDirPath);
    if (saveDirPath.isEmpty()) {
        return;
    }

    QDir saveDir(saveDirPath);
    if (!saveDir.exists()) {
        if (!saveDir.mkpath(saveDir.absolutePath())) {
            errorOccurred(tr("Unable to create directory:\n%1").arg(saveDir.absolutePath()));
            return;
        }
    }
    FileDialog::saveLastDir("attachments", saveDirPath);

    QStringList errors;
    for (const QModelIndex& index : indexes) {
        QString attachmentKey = m_attachmentsModel->keyByIndex(index);
        const QString fileNameSanitized = attachmentKey.replace(QRegularExpression("[/\\\\]"), "");
        const QString attachmentPath = saveDir.absoluteFilePath(fileNameSanitized);

        if (QFileInfo::exists(attachmentPath)) {

            MessageBox::Buttons buttons = MessageBox::Overwrite | MessageBox::Cancel;
            if (indexes.length() > 1) {
                buttons |= MessageBox::Skip;
            }

            const QString questionText(
                tr("Are you sure you want to overwrite the existing file \"%1\" with the attachment?"));

            auto result = MessageBox::question(
                this, tr("Confirm overwrite"), questionText.arg(fileNameSanitized), buttons, MessageBox::Cancel);

            if (result == MessageBox::Skip) {
                continue;
            } else if (result == MessageBox::Cancel) {
                return;
            }
        }

        QFile file(attachmentPath);
        const QByteArray attachmentData = m_entryAttachments->value(attachmentKey);
        const bool saveOk = file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadUser | QFile::WriteUser)
                            && file.write(attachmentData) == attachmentData.size();
        if (!saveOk) {
            errors.append(QString("%1 - %2").arg(fileNameSanitized, file.errorString()));
        }
    }

    if (!errors.isEmpty()) {
        errorOccurred(tr("Unable to save attachments:\n%1").arg(errors.join('\n')));
    }
}

bool EntryAttachmentsWidget::openAttachment(const QString& key, QString& errorMessage)
{
    if (m_savedAttachments && m_savedAttachments->hasKey(key) && m_savedAttachments->value(key) == m_entryAttachments->value(key)) {
        return m_savedAttachments->openAttachment(key, &errorMessage);
    }
    return m_entryAttachments->openAttachment(key, &errorMessage);
}

void EntryAttachmentsWidget::openSelectedAttachments()
{
    const QModelIndexList indexes = m_ui->attachmentsView->selectionModel()->selectedRows(0);
    if (indexes.isEmpty() || !m_entryAttachments) {
        return;
    }

    const auto context = m_attachmentContext;
    const QPointer<EntryAttachmentsWidget> widget(this);
    QStringList names;
    for (const auto& index : indexes) {
        names.append(m_attachmentsModel->keyByIndex(index));
    }
    QStringList errors;
    for (const auto& name : names) {
        if (!widget || context != m_attachmentContext || !m_entryAttachments) {
            return;
        }
        if (!m_entryAttachments->hasKey(name)) {
            continue;
        }
        QString errorMessage;
        if (!openAttachment(name, errorMessage)) {
            errors.append(QString("%1 - %2").arg(name, errorMessage));
        }
    }

    if (widget && context == m_attachmentContext && !errors.isEmpty()) {
        errorOccurred(tr("Unable to open attachments:\n%1").arg(errors.join('\n')));
    }
}

void EntryAttachmentsWidget::updateButtonsEnabled()
{
    const auto selectionModel = m_ui->attachmentsView->selectionModel();
    const bool hasSelection = m_entryAttachments && selectionModel && selectionModel->hasSelection();

    m_ui->addAttachmentButton->setEnabled(m_entryAttachments && !m_readOnly);
    const bool canPaste = m_entryAttachments && !m_readOnly && m_buttonsVisible;
    m_ui->pasteAttachmentButton->setEnabled(canPaste);
    m_pasteShortcut->setEnabled(canPaste);
    m_ui->removeAttachmentButton->setEnabled(hasSelection && !m_readOnly);

    m_ui->editAttachmentButton->setEnabled(hasSelection && !m_readOnly);
    if (const auto indexes = hasSelection ? selectionModel->selectedIndexes() : QModelIndexList{}; !indexes.empty()) {
        auto mimeType = Tools::getMimeType(m_entryAttachments->value(m_attachmentsModel->keyByIndex(indexes.first())));
        m_ui->editAttachmentButton->setEnabled(hasSelection && !m_readOnly && Tools::isTextMimeType(mimeType));
    }

    m_ui->saveAttachmentButton->setEnabled(hasSelection);
    m_ui->previewAttachmentButton->setEnabled(hasSelection);
    m_ui->openAttachmentButton->setEnabled(hasSelection);

    updateLinesVisibility();
}

void EntryAttachmentsWidget::updateLinesVisibility()
{
    m_ui->editPreviewLine->setVisible(m_buttonsVisible && !m_readOnly);
    m_ui->previewRemoveLine->setVisible(m_buttonsVisible && !m_readOnly);
}

void EntryAttachmentsWidget::updateButtonsVisible()
{
    m_ui->addAttachmentButton->setVisible(m_buttonsVisible && !m_readOnly);
    m_ui->pasteAttachmentButton->setVisible(m_buttonsVisible && !m_readOnly);
    m_ui->editAttachmentButton->setVisible(m_buttonsVisible && !m_readOnly);
    m_ui->removeAttachmentButton->setVisible(m_buttonsVisible && !m_readOnly);

    updateButtonsEnabled();
}

bool EntryAttachmentsWidget::canEditAttachments(quint64 context) const
{
    return m_entryAttachments && !m_readOnly && isVisible() && context == m_attachmentContext;
}

bool EntryAttachmentsWidget::insertAttachmentFiles(const QStringList& filenames, bool confirm)
{
    const QPointer<EntryAttachmentsWidget> widget(this);
    const auto context = m_attachmentContext;
    QStringList errors;
    bool imported = false;
    for (const auto& path : filenames) {
        if (!widget || !canEditAttachments(context)) {
            return imported;
        }

        const auto name = QFileInfo(path).fileName();
        const auto currentValue = [this, &name]() -> std::optional<QByteArray> {
            if (m_entryAttachments->hasKey(name)) {
                return m_entryAttachments->value(name);
            }
            return std::nullopt;
        };
        const auto originalValue = currentValue();
        if (confirm && originalValue) {
            const auto result = MessageBox::question(this,
                                               tr("Confirm Overwrite Attachment"),
                                               tr("Attachment \"%1\" already exists. \n"
                                                  "Would you like to overwrite the existing attachment?")
                                                   .arg(name.toHtmlEscaped()),
                                               MessageBox::Overwrite | MessageBox::No,
                                               MessageBox::No);
            if (result != MessageBox::Overwrite) {
                continue;
            }
        }
        if (!widget || !canEditAttachments(context)) {
            return imported;
        }
        if (confirm && currentValue() != originalValue) {
            errors.append(tr("%1 - The existing attachment changed during import.").arg(name.toHtmlEscaped()));
            continue;
        }

        QFile file(path);
        QByteArray data;
        QString error;
        bool declined = false;
        if (!QFileInfo(path).isFile()) {
            error = tr("Not an available file.");
        } else if (!file.open(QIODevice::ReadOnly)) {
            error = file.errorString();
        } else {
            qint64 approvedSize = confirm ? LargeAttachmentSize : MaximumAttachmentSize;
            qint64 minimumSize = 0;
            while (true) {
                const auto size = qMax(file.size(), minimumSize);
                if (size > MaximumAttachmentSize) {
                    error = tr("The file is too large to attach.");
                    break;
                }
                if (size > approvedSize) {
                    declined = !confirmLargeAttachment(name, size);
                    if (!widget || !canEditAttachments(context)) {
                        return imported;
                    }
                    if (declined) {
                        break;
                    }
                    if (currentValue() != originalValue) {
                        error = tr("The existing attachment changed during import.");
                        break;
                    }
                    approvedSize = size;
                    // The file can grow while the confirmation dialog is open.
                    continue;
                }
                const auto readResult = readAttachment(file, data, approvedSize);
                if (readResult == AttachmentReadResult::Complete) {
                    break;
                }
                if (readResult == AttachmentReadResult::Failed) {
                    error = file.errorString();
                    break;
                }
                minimumSize = file.pos();
                if (!file.seek(data.size())) {
                    error = file.errorString();
                    break;
                }
            }
        }
        if (declined) {
            continue;
        }
        if (!error.isEmpty()) {
            errors.append(QStringLiteral("%1 - %2").arg(name.toHtmlEscaped(), error.toHtmlEscaped()));
            continue;
        }
        m_entryAttachments->set(name, data);
        imported = true;
    }
    if (widget && canEditAttachments(context) && !errors.isEmpty()) {
        auto error = tr("Unable to open file(s):\n%1", "", errors.size()).arg(errors.join('\n'));
        emit errorOccurred(QStringLiteral("<qt>%1</qt>").arg(error.replace('\n', QStringLiteral("<br>"))));
    }
    return imported;
}

bool EntryAttachmentsWidget::confirmLargeAttachment(const QString& name, qint64 size)
{
    if (size <= LargeAttachmentSize) {
        return true;
    }
    const auto result =
        MessageBox::question(this,
                             tr("Confirm Attachment"),
                             tr("%1 is a big file (%2 MB).\nYour database may get very large and reduce "
                                "performance.\n\nAre you sure to add this file?")
                                 .arg(name.toHtmlEscaped(), QString::number(static_cast<double>(size) / Mebibyte, 'f', 1)),
                             MessageBox::Yes | MessageBox::No,
                             MessageBox::No);
    return result == MessageBox::Yes;
}

bool EntryAttachmentsWidget::eventFilter(QObject* watched, QEvent* e)
{
    if (watched == m_ui->attachmentsView->viewport() && !isReadOnly()) {
        const QEvent::Type eventType = e->type();
        if (eventType == QEvent::DragEnter || eventType == QEvent::DragMove) {
            auto dropEv = static_cast<QDropEvent*>(e);
            const QMimeData* mimeData = dropEv->mimeData();
            if (mimeData->hasUrls()) {
                dropEv->acceptProposedAction();
                return true;
            }
        } else if (eventType == QEvent::Drop) {
            auto dropEv = static_cast<QDropEvent*>(e);
            const QMimeData* mimeData = dropEv->mimeData();
            if (mimeData->hasUrls()) {
                dropEv->acceptProposedAction();
                QStringList filenames;
                const QList<QUrl> urls = mimeData->urls();
                for (const QUrl& url : urls) {
                    const QFileInfo fInfo(url.toLocalFile());
                    if (fInfo.isFile()) {
                        filenames.append(fInfo.absoluteFilePath());
                    }
                }

                insertAttachmentFiles(filenames, false);

                return true;
            }
        }
    }

    return QWidget::eventFilter(watched, e);
}

void EntryAttachmentsWidget::attachmentModifiedExternally(EntryAttachments* source,
                                                          const QString& key,
                                                          const QString& filePath)
{
    const QPointer<EntryAttachments> sourceAttachments(source);
    const QPointer<EntryAttachments> target(m_entryAttachments);
    if (!sourceAttachments || m_pendingChanges.contains(filePath)
        || !sourceAttachments->canApplyExternalChange(target, key, filePath)) {
        return;
    }

    const QPointer<EntryAttachmentsWidget> widget(this);
    const auto context = m_attachmentContext;
    const auto originalData = target->value(key);
    m_pendingChanges.append(filePath);
    const auto pending = qScopeGuard([widget, filePath] {
        if (widget) {
            widget->m_pendingChanges.removeAll(filePath);
        }
    });

    const auto result = MessageBox::question(
        this,
        tr("Attachment modified"),
        tr("The attachment '%1' was modified.\nDo you want to save the changes to your database?").arg(key.toHtmlEscaped()),
        MessageBox::Save | MessageBox::Discard,
        MessageBox::Save);

    if (result != MessageBox::Save || !widget || context != m_attachmentContext || !sourceAttachments
        || !sourceAttachments->canApplyExternalChange(target, key, filePath) || target->value(key) != originalData) {
        return;
    }

    QFile file(filePath);
    QByteArray data;
    const auto readResult = file.open(QIODevice::ReadOnly) ? readAttachment(file, data, MaximumAttachmentSize)
                                                          : AttachmentReadResult::Failed;
    if (readResult == AttachmentReadResult::Complete) {
        sourceAttachments->applyExternalChange(target, key, filePath, data);
    } else {
        const auto error = readResult == AttachmentReadResult::LimitExceeded ? tr("The file is too large to attach.")
                                                                            : file.errorString();
        MessageBox::critical(this,
                             tr("Saving attachment failed"),
                             tr("Saving updated attachment failed.\nError: %1").arg(error.toHtmlEscaped()));
    }
}
