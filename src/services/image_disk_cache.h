// A directory of image files with a size limit. The least recently used files go first.
// Not thread-safe except for totalBytes().
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>

#include <atomic>
#include <optional>

namespace tide::services {

class ImageDiskCache {
public:
    explicit ImageDiskCache(QString directory);

    // Rebuilds the index from the directory. Files the cache did not write are left alone.
    void scan();
    // Evicts at once when the new limit is lower. 0 stores nothing.
    void setLimit(qint64 maxBytes);

    // Counts as a use. A damaged file is deleted and reported as missing.
    std::optional<QByteArray> read(const QByteArray& key);
    void write(const QByteArray& key, const QByteArray& bytes);
    void remove(const QByteArray& key);
    void clear();

    qint64 totalBytes() const { return total_.load(); }

private:
    struct Entry {
        qint64 bytes = 0;
        qint64 lastUsedMs = 0;
    };

    QString pathOf(const QByteArray& key) const;
    void touch(const QByteArray& key, Entry& entry);
    void evict();

    QString directory_;
    QHash<QByteArray, Entry> entries_;  // Key: the hex name of the file.
    std::atomic<qint64> total_{0};
    qint64 limit_ = 0;
    qint64 lastStampMs_ = 0;
};

}  // namespace tide::services
