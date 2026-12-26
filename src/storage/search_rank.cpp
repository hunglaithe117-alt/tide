// Follows bm25() in SQLite's fts5_aux.c, apart from the single-phrase case.
#include "storage/search_rank.h"

#include <cmath>
#include <cstddef>
#include <new>

#include <sqlite3.h>

namespace tide::storage {
namespace {

constexpr double kK1 = 1.2;
constexpr double kB = 0.75;
constexpr double kFloorIdf = 1e-6;  // A phrase in most rows would otherwise count against them.

// One allocation per query: this, then a rarity weight and a frequency for each phrase.
struct RankData {
    int phrases;
    double averageLength;
    double* idf;
    double* frequency;
};

int countRow(const Fts5ExtensionApi*, Fts5Context*, void* count) {
    ++*static_cast<sqlite3_int64*>(count);
    return SQLITE_OK;
}

int rankData(const Fts5ExtensionApi* api, Fts5Context* fts, RankData** out) {
    *out = static_cast<RankData*>(api->xGetAuxdata(fts, 0));
    if (*out != nullptr) return SQLITE_OK;

    const int phrases = api->xPhraseCount(fts);
    const auto count = static_cast<std::size_t>(phrases);
    void* block = sqlite3_malloc64(sizeof(RankData) + 2 * count * sizeof(double));
    if (block == nullptr) return SQLITE_NOMEM;
    auto* values = reinterpret_cast<double*>(static_cast<RankData*>(block) + 1);
    auto* data = new (block) RankData{phrases, 1.0, values, values + phrases};

    sqlite3_int64 rows = 0;
    sqlite3_int64 tokens = 0;
    int rc = api->xRowCount(fts, &rows);
    if (rc == SQLITE_OK) rc = api->xColumnTotalSize(fts, -1, &tokens);
    if (rc == SQLITE_OK && rows > 0 && tokens > 0) {
        data->averageLength = static_cast<double>(tokens) / static_cast<double>(rows);
    }
    for (int i = 0; rc == SQLITE_OK && i < phrases; ++i) {
        if (phrases == 1) {
            data->idf[i] = 1.0;
            break;
        }
        sqlite3_int64 hits = 0;
        rc = api->xQueryPhrase(fts, i, &hits, countRow);
        if (rc != SQLITE_OK) break;
        const double idf = std::log((static_cast<double>(rows - hits) + 0.5)
                                    / (static_cast<double>(hits) + 0.5));
        data->idf[i] = idf > 0.0 ? idf : kFloorIdf;
    }
    if (rc != SQLITE_OK) {
        sqlite3_free(block);
        return rc;
    }
    // The destructor runs even when storing fails.
    rc = api->xSetAuxdata(fts, data, sqlite3_free);
    if (rc == SQLITE_OK) *out = data;
    return rc;
}

void rankRow(const Fts5ExtensionApi* api, Fts5Context* fts, sqlite3_context* context, int argc,
             sqlite3_value** argv) {
    RankData* data = nullptr;
    int rc = rankData(api, fts, &data);
    int instances = 0;
    if (rc == SQLITE_OK) {
        for (int i = 0; i < data->phrases; ++i) data->frequency[i] = 0.0;
        rc = api->xInstCount(fts, &instances);
    }
    for (int i = 0; rc == SQLITE_OK && i < instances; ++i) {
        int phrase = 0;
        int column = 0;
        int offset = 0;
        rc = api->xInst(fts, i, &phrase, &column, &offset);
        if (rc == SQLITE_OK) {
            data->frequency[phrase] += column < argc ? sqlite3_value_double(argv[column]) : 1.0;
        }
    }
    int length = 0;
    if (rc == SQLITE_OK) rc = api->xColumnSize(fts, -1, &length);
    if (rc != SQLITE_OK) {
        sqlite3_result_error_code(context, rc);
        return;
    }
    double score = 0.0;
    for (int i = 0; i < data->phrases; ++i) {
        const double frequency = data->frequency[i];
        score += data->idf[i]
                 * ((frequency * (kK1 + 1.0))
                    / (frequency + kK1 * (1 - kB + kB * length / data->averageLength)));
    }
    sqlite3_result_double(context, -1.0 * score);
}

fts5_api* fts5Of(sqlite3* db) {
    fts5_api* api = nullptr;
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT fts5(?1)", -1, &statement, nullptr) == SQLITE_OK) {
        sqlite3_bind_pointer(statement, 1, static_cast<void*>(&api), "fts5_api_ptr", nullptr);
        sqlite3_step(statement);
    }
    sqlite3_finalize(statement);
    return api;
}

}  // namespace

bool registerSearchRank(sqlite3* db) {
    fts5_api* api = fts5Of(db);
    return api != nullptr
           && api->xCreateFunction(api, "tide_rank", nullptr, rankRow, nullptr) == SQLITE_OK;
}

}  // namespace tide::storage
