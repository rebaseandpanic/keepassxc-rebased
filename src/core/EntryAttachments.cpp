/*
 *  Copyright (C) 2025 Felix Geyer <debfx@fobos.de>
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

#include "EntryAttachments.h"

#include "config-keepassx.h"
#include "core/Global.h"
#include "core/Tools.h"
#include "crypto/Random.h"

#include <QDesktopServices>
#include <QDir>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrl>

EntryAttachments::EntryAttachments(QObject* parent)
    : ModifiableObject(parent)
{
}

EntryAttachments::~EntryAttachments()
{
    clear();
}

QStringList EntryAttachments::keys() const
{
    return m_attachments.keys();
}

bool EntryAttachments::hasKey(const QString& key) const
{
    return m_attachments.contains(key);
}

QSet<QByteArray> EntryAttachments::values() const
{
    return Tools::asSet(m_attachments.values());
}

QByteArray EntryAttachments::value(const QString& key) const
{
    return m_attachments.value(key);
}

void EntryAttachments::set(const QString& key, const QByteArray& value)
{
    bool shouldEmitModified = false;
    bool addAttachment = !m_attachments.contains(key);

    if (addAttachment) {
        emit aboutToBeAdded(key);
    }

    if (addAttachment || m_attachments.value(key) != value) {
        m_attachments.insert(key, value);
        shouldEmitModified = true;
    }

    if (addAttachment) {
        emit added(key);
    } else {
        emit keyModified(key);
    }

    if (shouldEmitModified) {
        emitModified();
    }
}

void EntryAttachments::remove(const QString& key)
{
    if (!m_attachments.contains(key)) {
        Q_ASSERT_X(false, "EntryAttachments::remove", qPrintable(QString("Can't find attachment for key %1").arg(key)));
        return;
    }

    emit aboutToBeRemoved(key);

    m_attachments.remove(key);

    if (m_openedAttachments.contains(key)) {
        disconnectAndEraseExternalFile(m_openedAttachments.value(key));
    }

    emit removed(key);
    emitModified();
}

void EntryAttachments::remove(const QStringList& keys)
{
    if (keys.isEmpty()) {
        return;
    }

    bool emitStatus = modifiedSignalEnabled();
    setEmitModified(false);

    bool isModified = false;
    for (const QString& key : keys) {
        isModified |= m_attachments.contains(key);
        remove(key);
    }

    setEmitModified(emitStatus);

    if (isModified) {
        emitModified();
    }
}

void EntryAttachments::rename(const QString& key, const QString& newKey)
{
    const QByteArray val = value(key);
    remove(key);
    set(newKey, val);
}

bool EntryAttachments::isEmpty() const
{
    return m_attachments.isEmpty();
}

void EntryAttachments::clear()
{
    if (m_attachments.isEmpty()) {
        return;
    }

    emit aboutToBeReset();

    m_attachments.clear();

    const auto externalPath = m_openedAttachments.values();
    for (auto& path : externalPath) {
        disconnectAndEraseExternalFile(path);
    }

    emit reset();
    emitModified();
}

void EntryAttachments::disconnectAndEraseExternalFile(const QString& path)
{
    if (m_openedAttachmentsInverse.contains(path)) {
        m_attachmentFileWatchers.value(path)->stop();
        m_attachmentFileWatchers.remove(path);

        const auto key = m_openedAttachmentsInverse.take(path);
        m_openedAttachments.remove(key);
        m_openedAttachmentVersions.remove(key);
        m_externalEditVersions.remove(key);
    }

    QFile f(path);
    if (f.open(QFile::ReadWrite)) {
        qint64 blocks = f.size() / 128 + 1;
        for (qint64 i = 0; i < blocks; ++i) {
            f.write(randomGen()->randomArray(128));
        }
        f.close();
    }
    f.remove();
}

void EntryAttachments::copyDataFrom(const EntryAttachments* other)
{
    if (*this != *other) {
        emit aboutToBeReset();

        const bool fromEditor = other == m_externalEditTarget.data();
        const auto openKeys = m_openedAttachments.keys();
        for (const auto& key : openKeys) {
            if (fromEditor && other->hasKey(key)) {
                const auto data = other->value(key);
                if (data == m_openedAttachmentVersions.value(key)
                    || (m_externalEditVersions.contains(key) && data == m_externalEditVersions.value(key))) {
                    m_openedAttachmentVersions.insert(key, data);
                    continue;
                }
            }
            disconnectAndEraseExternalFile(m_openedAttachments.value(key));
        }

        m_attachments = other->m_attachments;

        emit reset();
        emitModified();
    }
}

bool EntryAttachments::operator==(const EntryAttachments& other) const
{
    return m_attachments == other.m_attachments;
}

bool EntryAttachments::operator!=(const EntryAttachments& other) const
{
    return m_attachments != other.m_attachments;
}

int EntryAttachments::attachmentsSize() const
{
    int size = 0;
    for (auto it = m_attachments.constBegin(); it != m_attachments.constEnd(); ++it) {
        size += it.key().toUtf8().size() + it.value().size();
    }
    return size;
}

bool EntryAttachments::openAttachment(const QString& key, QString* errorMessage)
{
    const auto attachmentData = value(key);
    if (!m_openedAttachments.contains(key)) {
        auto ext = key.contains(".") ? "." + key.split(".").last() : "";

#if defined(KEEPASSXC_DIST_SNAP)
        const QString tmpFileTemplate =
            QString("%1/XXXXXXXXXXXX%2").arg(QProcessEnvironment::systemEnvironment().value("SNAP_USER_DATA"), ext);
#elif defined(KEEPASSXC_DIST_FLATPAK)
        const QString tmpFileTemplate =
            QString("%1/app/%2/XXXXXX.%3")
                .arg(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation), "org.keepassxc.KeePassXC", ext);
#else
        const QString tmpFileTemplate = QDir::temp().absoluteFilePath(QString("XXXXXXXXXXXX").append(ext));
#endif

        QTemporaryFile tmpFile(tmpFileTemplate);

        const bool saveOk = tmpFile.open() && tmpFile.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
                            && tmpFile.write(attachmentData) == attachmentData.size() && tmpFile.flush();

        if (!saveOk) {
            if (errorMessage) {
                *errorMessage = QString("%1 - %2").arg(key, tmpFile.errorString());
            }
            return false;
        }

        tmpFile.close();
        tmpFile.setAutoRemove(false);
        m_openedAttachments.insert(key, tmpFile.fileName());
        m_openedAttachmentsInverse.insert(tmpFile.fileName(), key);
        m_openedAttachmentVersions.insert(key, attachmentData);

        auto watcher = QSharedPointer<FileWatcher>::create();
        watcher->start(tmpFile.fileName(), 5);
        connect(watcher.data(), &FileWatcher::fileChanged, this, &EntryAttachments::attachmentFileModified);
        m_attachmentFileWatchers.insert(tmpFile.fileName(), watcher);
    } else if (auto path = m_openedAttachments.value(key); m_attachmentFileWatchers.contains(path)) {
        // If we are already watching an open attachment file, overwrite it with the information from the entry
        auto watcher = m_attachmentFileWatchers.value(path);
        watcher->stop();

        QFile file(path);
        auto finally = qScopeGuard([&file, &watcher, &path] {
            file.close();
            watcher->start(path, 5);
        });

        const bool saveOk = file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
                            && file.write(attachmentData) == attachmentData.size() && file.flush();

        if (!saveOk) {
            if (errorMessage) {
                *errorMessage = QString("%1 - %2").arg(key, file.errorString());
            }
            return false;
        }
        m_openedAttachmentVersions.insert(key, attachmentData);
    }

    const bool openOk = QDesktopServices::openUrl(QUrl::fromLocalFile(m_openedAttachments.value(key)));
    if (!openOk && errorMessage) {
        *errorMessage = tr("Cannot open file \"%1\"").arg(key);
    }

    return openOk;
}

void EntryAttachments::attachmentFileModified(const QString& path)
{
    const auto openedPath = path;
    const auto it = m_openedAttachmentsInverse.constFind(openedPath);
    if (it != m_openedAttachmentsInverse.cend()) {
        const auto key = it.value();
        auto* target = m_externalEditTarget ? m_externalEditTarget.data() : this;
        emit target->valueModifiedExternally(this, key, openedPath);
    }
}

void EntryAttachments::setExternalEditTarget(EntryAttachments* target)
{
    if (m_externalEditTarget != target) {
        m_externalEditTarget = target;
        m_externalEditVersions.clear();
    }
}

void EntryAttachments::clearExternalEditTarget(const EntryAttachments* target)
{
    if (m_externalEditTarget.data() == target) {
        m_externalEditTarget = nullptr;
        m_externalEditVersions.clear();
    }
}

bool EntryAttachments::canApplyExternalChange(const EntryAttachments* target,
                                               const QString& key,
                                               const QString& path) const
{
    const auto* editTarget = m_externalEditTarget ? m_externalEditTarget.data() : this;
    if (!target || editTarget != target || path.isEmpty() || m_openedAttachments.value(key) != path || !hasKey(key)
        || !target->hasKey(key) || value(key) != m_openedAttachmentVersions.value(key)) {
        return false;
    }
    return target == this
           || (!target->m_openedAttachments.contains(key)
               && target->value(key) == m_externalEditVersions.value(key, value(key)));
}

void EntryAttachments::applyExternalChange(EntryAttachments* target,
                                            const QString& key,
                                            const QString& path,
                                            const QByteArray& data)
{
    if (!canApplyExternalChange(target, key, path)) {
        return;
    }
    if (target != this) {
        m_externalEditVersions.insert(key, data);
    } else {
        m_openedAttachmentVersions.insert(key, data);
    }
    target->set(key, data);
}
