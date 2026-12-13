// Anchor for the Qt resource bundle compiled into tide_storage (T1.3 correction 1).
//
// resources.qrc is compiled into this static library, and an archive member is only linked into
// the final binary when something references it. Without this anchor the resource initialiser
// sits in libtide_storage.a unused, and :/migrations/001_init.sql turns into "file not found" in
// the shipped .app. Database::open() calls initStorageResources(), so every binary that opens a
// database — the app and tide_tests — carries the bundle.
#include "storage/database.h"

// Q_INIT_RESOURCE() declares the generated initialiser with a block-scope extern declaration,
// which lands in the innermost enclosing namespace. It therefore has to stay at global namespace
// scope: inside tide::storage the reference would be looked up as
// tide::storage::qInitResources_resources and fail to link.
static bool registerResourceBundle() {
    Q_INIT_RESOURCE(resources);
    return true;
}

namespace tide::storage {

void initStorageResources() {
    // qRegisterResourceData() is not reference counted, so registration happens exactly once per
    // process no matter how many Database handles are opened.
    static const bool registered = registerResourceBundle();
    static_cast<void>(registered);
}

}  // namespace tide::storage
