#include "services/image_disk_cache.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <utility>

#include "core/log.h"

namespace tide::services {
namespace {

const QLatin1String kSuffix{".cache"};
constexpr qsizetype kChecksumBytes = 32;

QByteArray checksum(const QByteArray& bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

}  // namespace

ImageDiskCache::ImageDiskCache(QString directory) : directory_(std::move(directory)) {}

void ImageDiskCache::scan() {
    entries_.clear();
    total_ = 0;
    if (!QDir().mkpath(directory_)) {
        core::Logger::get("app")->warn("cannot create the image cache directory");
        return;
    }
    static const QRegularExpression ours(QStringLiteral("^([0-9a-f]{64})\\.cache(\\..+)?$"));
    QDirIterator files(directory_, QDir::Files | QDir::Hidden | QDir::NoSymLinks);
    while (files.hasNext()) {
        const QFileInfo file = files.nextFileInfo();
        const QRegularExpressionMatch match = ours.match(file.fileName());
        if (!match.hasMatch()) continue;
        if (match.hasCaptured(2)) {
            QFile::remove(file.filePath());  // A write that a crash interrupted.
            continue;
        }
        const qint64 used = file.lastModified().toMSecsSinceEpoch();
        entries_.insert(match.captured(1).toLatin1(), Entry{file.size(), used});
        total_ += file.size();
        lastStampMs_ = std::max(lastStampMs_, used);
    }
    evict();
}

void ImageDiskCache::setLimit(qint64 maxBytes) {
    limit_ = maxBytes;
    evict();
}

std::optional<QByteArray> ImageDiskCache::read(const QByteArray& key) {
    const auto entry = entries_.find(key);
    if (entry == entries_.end()) return std::nullopt;
    QFile file(pathOf(key));
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray stored = file.read(kChecksumBytes);
        QByteArray bytes = file.readAll();
        file.close();
        if (!bytes.isEmpty() && stored == checksum(bytes)) {
            touch(key, *entry);
            return bytes;
        }
    }
    remove(key);
    return std::nullopt;
}

void ImageDiskCache::write(const QByteArray& key, const QByteArray& bytes) {
    const qint64 size = kChecksumBytes + bytes.size();
    remove(key);
    if (bytes.isEmpty() || size > limit_) return;
    QSaveFile file(pathOf(key));
    if (!file.open(QIODevice::WriteOnly) || file.write(checksum(bytes)) != kChecksumBytes
        || file.write(bytes) != bytes.size() || !file.commit()) {
        core::Logger::get("app")->warn("cannot store an image: {}",
                                       file.errorString().toStdString());
        return;
    }
    Entry entry{size, 0};
    touch(key, entry);
    entries_.insert(key, entry);
    total_ += size;
    evict();
}

void ImageDiskCache::remove(const QByteArray& key) {
    const auto entry = entries_.constFind(key);
    if (entry == entries_.constEnd()) return;
    total_ -= entry->bytes;
    entries_.erase(entry);
    QFile::remove(pathOf(key));
}

void ImageDiskCache::clear() {
    const QList<QByteArray> keys = entries_.keys();
    for (const QByteArray& key : keys) remove(key);
}

QString ImageDiskCache::pathOf(const QByteArray& key) const {
    return directory_ + u'/' + QString::fromLatin1(key) + kSuffix;
}

// The use order lives in the file times, so it survives a restart. Stamps always increase, even
// when several files are used within one millisecond.
void ImageDiskCache::touch(const QByteArray& key, Entry& entry) {
    lastStampMs_ = std::max(lastStampMs_ + 1, QDateTime::currentMSecsSinceEpoch());
    entry.lastUsedMs = lastStampMs_;
    QFile file(pathOf(key));
    if (file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
        file.setFileTime(QDateTime::fromMSecsSinceEpoch(lastStampMs_),
                         QFileDevice::FileModificationTime);
    }
}

void ImageDiskCache::evict() {
    if (total_ <= limit_) return;
    QList<std::pair<qint64, QByteArray>> byAge;
    byAge.reserve(entries_.size());
    for (auto entry = entries_.cbegin(); entry != entries_.cend(); ++entry) {
        byAge.append({entry->lastUsedMs, entry.key()});
    }
    std::sort(byAge.begin(), byAge.end());
    for (const auto& oldest : std::as_const(byAge)) {
        if (total_ <= limit_) break;
        remove(oldest.second);
    }
}

}  // namespace tide::services
