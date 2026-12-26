// Local, read-only MCP (Model Context Protocol) JSON-RPC 2.0 server over stdio (`Tide --mcp`).
//
// Off by default: refuses every tool call unless `mcp.enabled` is true in settings. Never mutates
// the database, never accesses network, never returns secrets.
#pragma once

#include <QFuture>
#include <QJsonObject>
#include <QString>

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class SettingsStore;

class McpServer {
public:
    McpServer(storage::StorageEngine& engine, const SettingsStore& settings);

    // Processes one JSON-RPC 2.0 request object and returns the JSON-RPC response object.
    // Returns an empty QJsonObject for notifications (requests with no "id").
    QFuture<QJsonObject> handleRequest(const QJsonObject& request);

    // Blocking stdio loop for `Tide --mcp` (reads newline-delimited JSON from stdin, writes to
    // stdout). Returns 0 on EOF, 1 if `mcp.enabled` is false.
    int runStdio();

private:
    QFuture<QJsonObject> callTool(const QJsonValue& id, const QString& name,
                                  const QJsonObject& arguments);

    storage::StorageEngine& engine_;
    const SettingsStore& settings_;
};

}  // namespace tide::services
