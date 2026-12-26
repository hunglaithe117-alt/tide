// The tags, as places to drop a post. The post list and the tag names are otherwise never on screen
// together, so the shelf shows only while a post is being dragged.
#pragma once

#include <QListWidget>
#include <QVector>

#include "core/types.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

class ThemeManager;

class TagDropShelf : public QListWidget {
    Q_OBJECT

public:
    TagDropShelf(storage::StorageEngine& engine, const ThemeManager* theme, QWidget* parent);

    // Reads the tags again. The ones read last stay up meanwhile.
    void reload();
    // The height that shows its tags in `width`, no more than `most`.
    int heightFor(int width, int most) const;

signals:
    void loaded();
    void articlesDropped(const QVector<qint64>& articleIds, qint64 tagId, const QString& name);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void onLoaded(const QVector<Tag>& tags);
    void applyTheme();

    storage::StorageEngine& engine_;
    const ThemeManager* theme_;
};

}  // namespace tide::ui
