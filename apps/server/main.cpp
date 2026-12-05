#include "minidb/minidb.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <iostream>

namespace {
constexpr qsizetype max_header = 8192;
constexpr qsizetype max_body = 256 * 1024;
constexpr int max_connections = 32;

struct Request {
    QByteArray method, path;
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
    qsizetype length{};
};

struct HttpError {
    int status;
    const char* message;
};

Request parse_header(const QByteArray& header) {
    auto lines = header.split('\n');
    auto first = lines.takeFirst();
    if (!lines.isEmpty() && !first.endsWith('\r')) throw HttpError{400, "Invalid request line"};
    if (first.endsWith('\r')) first.chop(1);
    const auto words = first.split(' ');
    if (words.size() != 3 || words[2] != "HTTP/1.1") throw HttpError{400, "Expected HTTP/1.1"};
    Request request;
    request.method = words[0];
    request.path = words[1];
    for (auto& line : lines) {
        if (&line != &lines.last()) {
            if (!line.endsWith('\r')) throw HttpError{400, "Invalid header line"};
            line.chop(1);
        }
        const auto colon = line.indexOf(':');
        if (colon <= 0) throw HttpError{400, "Invalid header"};
        const auto name = line.left(colon).toLower();
        for (const char c : name) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
                throw HttpError{400, "Invalid header name"};
        }
        if (request.headers.contains(name)) throw HttpError{400, "Duplicate header"};
        request.headers.insert(name, line.mid(colon + 1).trimmed());
    }
    if (request.headers.contains("transfer-encoding") || request.headers.contains("expect"))
        throw HttpError{400, "Transfer-Encoding and Expect are unsupported"};
    if (request.headers.contains("content-length")) {
        const auto content_length = request.headers.value("content-length");
        if (content_length.isEmpty()) throw HttpError{400, "Invalid Content-Length"};
        for (const char c : content_length) {
            if (c < '0' || c > '9') throw HttpError{400, "Invalid Content-Length"};
            request.length = request.length * 10 + c - '0';
            if (request.length > max_body) throw HttpError{413, "Request is too large"};
        }
    }
    return request;
}

QJsonValue json_value(const minidb::Value& value) {
    if (value.is_null) return QJsonValue::Null;
    switch (value.type) {
        case minidb::DataType::Int: return QString::number(value.integer);
        case minidb::DataType::Double: return value.floating;
        case minidb::DataType::Boolean: return value.boolean;
        case minidb::DataType::VarChar: return QString::fromUtf8(value.text);
    }
    return QJsonValue::Null;
}

QJsonObject json_result(const minidb::QueryResult& result) {
    QJsonArray columns, rows;
    for (const auto& name : result.columns) columns.append(QString::fromUtf8(name));
    for (const auto& row : result.rows) {
        QJsonArray values;
        for (const auto& value : row) values.append(json_value(value));
        rows.append(values);
    }
    return {{"columns", columns}, {"rows", rows}, {"affectedRows", qint64(result.affected_rows)},
            {"message", QString::fromUtf8(result.message)}, {"elapsedMs", result.elapsed_ms}};
}

class Server final : public QTcpServer {
public:
    Server(const QString& data, QByteArray token, QByteArray origin)
        : engine_(std::filesystem::u8path(data.toUtf8().toStdString())),
          token_(std::move(token)), origin_(std::move(origin)) {
        setMaxPendingConnections(max_connections);
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (auto* socket = nextPendingConnection()) attach(socket);
        });
    }

private:
    minidb::Engine engine_;
    QByteArray token_, origin_;
    int connections_{};

    void attach(QTcpSocket* socket) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        if (connections_ >= max_connections) {
            socket->abort();
            socket->deleteLater();
            return;
        }
        ++connections_;
        connect(socket, &QTcpSocket::disconnected, this, [this] { --connections_; });
        socket->setReadBufferSize(max_header + max_body + 4);
        QTimer::singleShot(10000, socket, [socket] { socket->abort(); });
        auto receive = [this, socket, buffer = QByteArray{}, request = Request{}, body_offset = qsizetype{0}]() mutable {
            if (socket->state() != QAbstractSocket::ConnectedState || socket->property("answered").toBool()) return;
            buffer += socket->readAll();
            try {
                if (body_offset == 0) {
                    const auto end = buffer.indexOf("\r\n\r\n");
                    if (end < 0 && buffer.size() < max_header) return;
                    if (end < 0 || end >= max_header) throw HttpError{413, "Header is too large"};
                    request = parse_header(buffer.left(end));
                    body_offset = end + 4;
                }
                const auto available = buffer.size() - body_offset;
                if (available < request.length) return;
                if (available > request.length) throw HttpError{400, "Unexpected bytes after request"};
                request.body = buffer.mid(body_offset);
                dispatch(socket, request);
            } catch (const HttpError& error) {
                respond(socket, request, error.status, {{"error", error.message}});
            } catch (const std::exception& error) {
                std::cerr << error.what() << '\n';
                respond(socket, request, 500, {{"error", "Database operation failed"}});
            }
        };
        connect(socket, &QTcpSocket::readyRead, socket, std::move(receive));
    }

    void respond(QTcpSocket* socket, const Request& req, int code, const QJsonObject& json = {}) {
        socket->setProperty("answered", true);
        const QByteArray body = code == 204 ? QByteArray{} : QJsonDocument(json).toJson(QJsonDocument::Compact);
        const QMap<int, QByteArray> reasons{{200, "OK"}, {204, "No Content"}, {400, "Bad Request"},
            {401, "Unauthorized"}, {403, "Forbidden"}, {404, "Not Found"}, {405, "Method Not Allowed"},
            {413, "Payload Too Large"}, {415, "Unsupported Media Type"}, {422, "Unprocessable Content"},
            {500, "Internal Server Error"}};
        QByteArray response = "HTTP/1.1 " + QByteArray::number(code) + ' ' + reasons.value(code) +
            "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: application/json; charset=utf-8\r\n";
        if (code != 204) response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        if (!origin_.isEmpty() && req.headers.value("origin") == origin_) {
            response += "Access-Control-Allow-Origin: " + origin_ + "\r\nVary: Origin\r\n";
            if (code == 204) response += "Access-Control-Allow-Methods: POST, GET, OPTIONS\r\nAccess-Control-Allow-Headers: Authorization, Content-Type\r\n";
        }
        socket->write(response + "\r\n" + body);
        socket->disconnectFromHost();
    }

    void dispatch(QTcpSocket* socket, const Request& req) {
        const auto host = req.headers.value("host").toLower();
        const auto port = QByteArray::number(serverPort());
        if (host != "127.0.0.1:" + port && host != "localhost:" + port)
            throw HttpError{403, "Only local Host values are allowed"};
        const auto origin = req.headers.value("origin");
        if (req.headers.contains("origin") && (origin_.isEmpty() || origin != origin_))
            throw HttpError{403, "Origin is not allowed"};
        if (req.path == "/health") {
            if (req.method != "GET") throw HttpError{405, "Use GET"};
            respond(socket, req, 200, {{"status", "ok"}});
            return;
        }
        if (req.path != "/v1/sql") throw HttpError{404, "Unknown endpoint"};
        if (req.method == "OPTIONS" && !origin.isEmpty()) {
            respond(socket, req, 204);
            return;
        }
        if (req.method != "POST") throw HttpError{405, "Use POST"};
        if (req.headers.value("authorization") != "Bearer " + token_)
            throw HttpError{401, "A valid Bearer token is required"};
        if (req.headers.value("content-type").split(';').first().trimmed().toLower() != "application/json")
            throw HttpError{415, "Expected application/json"};
        const auto doc = QJsonDocument::fromJson(req.body);
        const auto payload = doc.object();
        if (!doc.isObject() || !payload.value("sql").isString())
            throw HttpError{400, "Expected a JSON object with a sql string"};
        const auto database = payload.value("database");
        static const QRegularExpression identifier("\\A[A-Za-z_][A-Za-z0-9_]*\\z");
        if (!database.isUndefined() && (!database.isString() || !identifier.match(database.toString()).hasMatch()))
            throw HttpError{400, "Invalid database name"};
        const auto statements = minidb::split_sql_statements(payload.value("sql").toString().toUtf8().toStdString());
        if (statements.empty() || statements.size() > 64)
            throw HttpError{400, "Expected 1 to 64 SQL statements"};
        minidb::Session session(engine_);
        QJsonArray results;
        try {
            if (!database.isUndefined()) session.execute("USE " + database.toString().toStdString());
            for (const auto& sql : statements) results.append(json_result(session.execute(sql)));
            if (session.in_transaction()) throw minidb::DbError("Finish the transaction with COMMIT or ROLLBACK in this request");
            respond(socket, req, 200, {{"results", results}});
        } catch (const minidb::DbError& error) {
            respond(socket, req, 422, {{"error", QString::fromUtf8(error.what())},
                    {"position", qint64(error.position())}, {"completedStatements", results.size()},
                    {"transactionRolledBack", session.in_transaction()}});
        }
    }
};
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("minidb_server");
    QCommandLineParser parser;
    parser.setApplicationDescription("MiniDB local HTTP API");
    parser.addHelpOption();
    const QCommandLineOption data("data", "Data directory", "directory", "data");
    const QCommandLineOption port("port", "Loopback port (0 selects a free port)", "number", "8790");
    const QCommandLineOption origin("origin", "Allow one browser origin", "url");
    parser.addOptions({data, port, origin});
    parser.process(app);
    bool ok = false;
    const auto number = parser.value(port).toUShort(&ok);
    const auto allowed = parser.value(origin);
    static const QRegularExpression origin_pattern("\\Ahttps?://(?:localhost|127\\.0\\.0\\.1)(?::[0-9]{1,5})?\\z");
    if (!ok || (parser.isSet(origin) && !origin_pattern.match(allowed).hasMatch())) {
        std::cerr << "Specify a valid port and a loopback origin such as http://localhost:5173\n";
        return 1;
    }
    try {
        auto token = qgetenv("MINIDB_TOKEN");
        if (token.isEmpty()) token = QUuid::createUuid().toString(QUuid::Id128).toLatin1();
        for (const auto c : token) {
            if (c < 33 || c > 126) throw std::runtime_error("MINIDB_TOKEN must contain printable ASCII without spaces");
        }
        Server server(parser.value(data), token, allowed.toLatin1());
        if (!server.listen(QHostAddress::LocalHost, number)) {
            std::cerr << "Cannot listen on 127.0.0.1:" << number << ": " << server.errorString().toStdString() << '\n';
            return 1;
        }
        std::cout << "MiniDB HTTP http://127.0.0.1:" << server.serverPort() << '\n';
        if (qgetenv("MINIDB_TOKEN").isEmpty()) std::cout << "Bearer token: " << token.constData() << '\n';
        std::cout << std::flush;
        return app.exec();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
