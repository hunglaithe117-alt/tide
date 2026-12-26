// The names and icons of feeds, folders and tags, kept in memory so that painting and parsing a
// search never wait for the database.
#pragma once

#include <QHash>
#include <QObject>
#include <QPixmap>
#include <QTimer>
#include <QVector>

#include "core/search_query.h"
#include "core/types.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

class ListCatalog : public QObject, public core::ISearchNameResolver {
    Q_OBJECT

public:
    explicit ListCatalog(storage::StorageEngine& engine, QObject* parent = nullptr);

    // Null when the feed has no icon.
    QPixmap feedIcon(qint64 feedId) const { return icons_.value(feedId); }
    const QVector<Tag>& tags() const { return tags_; }
    bool hasFeeds() const { return !names_.value(core::SearchNameKind::Feed).isEmpty(); }
    QString nameOf(core::SearchNameKind kind, qint64 id) const;

    // An exact name wins (ignoring case); otherwise every name containing the text counts.
    QVector<qint64> feedIds(const QString& name) const override;
    QVector<qint64> folderIds(const QString& name) const override;
    QVector<qint64> tagIds(const QString& name) const override;

    // The answer the user gave when a name was ambiguous. Kept until the program ends.
    void prefer(core::SearchNameKind kind, const QString& name, qint64 id);

    bool isLoaded() const { return loaded_; }

signals:
    void changed();

private:
    struct Named {
        qint64 id = 0;
        QString name;
    };

    void load();
    QVector<qint64> find(core::SearchNameKind kind, const QString& name) const;

    storage::StorageEngine& engine_;
    QHash<core::SearchNameKind, QVector<Named>> names_;
    QHash<QPair<core::SearchNameKind, QString>, qint64> preferred_;
    QHash<qint64, QPixmap> icons_;
    QVector<Tag> tags_;
    QTimer reload_;
    bool loaded_ = false;
};

}  // namespace tide::ui
