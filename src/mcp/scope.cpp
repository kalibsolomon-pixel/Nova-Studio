// SPDX-License-Identifier: GPL-3.0-or-later
#include "scope.h"
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <map>
#include <fcntl.h>
#include <io.h>
#include <qt_windows.h>

namespace nova::mcp {
namespace {
bool ordinaryComponent(const QString &part) {
    static const QRegularExpression invalid(R"([<>:"\\|?*\x00-\x1f])");
    // Win32 device names, with or without an extension ("con.png"), and their
    // superscript-digit forms. Behind the \\?\ prefix Windows would create them as
    // ordinary files that Explorer, Java (Minecraft) and most tools cannot open.
    static const QRegularExpression device(R"(^(con|prn|aux|nul|conin\$|conout\$|(com|lpt)[0-9\x{00B9}\x{00B2}\x{00B3}])$)",
                                           QRegularExpression::CaseInsensitiveOption);
    const auto stem = part.section('.', 0, 0).trimmed();
    return !part.isEmpty() && !part.endsWith('.') && !part.endsWith(' ') &&
           !part.contains(invalid) && part.size() <= 255 && !device.match(stem).hasMatch();
}
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle &) = delete;
};
Vacancy openFailure(DWORD error) {
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return Vacancy::Missing;
    return error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION ? Vacancy::Denied : Vacancy::Unsafe;
}
// Opens an ordinary file or folder; on failure, *failure (when given) says why.
std::unique_ptr<Handle> checked(const QString &path, bool directory, Vacancy *failure = nullptr) {
    const auto native = QDir::toNativeSeparators(path);
    const auto extended = QStringLiteral("\\\\?\\") + native;
    const auto raw = CreateFileW(
        reinterpret_cast<LPCWSTR>(extended.utf16()), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
        directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
    const auto error = GetLastError();
    auto handle = std::make_unique<Handle>(raw);
    if (failure)
        *failure = raw == INVALID_HANDLE_VALUE ? openFailure(error) : Vacancy::Unsafe;
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle->value == INVALID_HANDLE_VALUE || GetFileType(handle->value) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(handle->value, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
        (!directory && info.nNumberOfLinks != 1))
        return {};
    wchar_t finalPath[4096];
    const auto length = GetFinalPathNameByHandleW(handle->value, finalPath, DWORD(std::size(finalPath)),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length || length >= std::size(finalPath) ||
        QString::fromWCharArray(finalPath, length).compare(extended, Qt::CaseInsensitive) != 0)
        return {};
    return handle;
}
}

bool logicalAsset(const QString &path) {
    if (path == "pack.mcmeta" || path == "pack.png")
        return true;
    if (path.size() > 1024 || !path.startsWith("assets/"))
        return false;
    const auto parts = path.split('/');
    if (parts.size() < 4 || parts.size() > 33)
        return false;
    for (const auto &part : parts)
        if (!ordinaryComponent(part) || part.compare(".nova", Qt::CaseInsensitive) == 0)
            return false;
    return true;
}
QString creationAssetPath(const QString &nameSpace, const QString &logical, bool model) {
    static const QRegularExpression ns("^[a-z0-9_.-]{1,64}$");
    static const QRegularExpression path("^[a-z0-9_./-]{1,200}$");
    if (!ns.match(nameSpace).hasMatch() || !path.match(logical).hasMatch() || logical.endsWith(".png") ||
        logical.endsWith(".mcmeta") || (model && logical.endsWith(".json")))
        return {};
    for (const auto &part : logical.split('/'))
        if (part == ".nova" || part.endsWith('.'))
            return {};
    const auto asset = "assets/" + nameSpace + (model ? "/models/" : "/textures/") +
                       logical + (model ? ".json" : ".png");
    return logicalAsset(asset) ? asset : QString{};
}
struct Scope::Handles {
    QString root;
    QByteArray id;
    std::map<QString, std::unique_ptr<Handle>> directories;
    Handle *directory(const QString &path, Vacancy *failure = nullptr) {
        if (auto it = directories.find(path); it != directories.end())
            return it->second.get();
        if (failure)
            *failure = Vacancy::Unsafe;
        if (directories.size() >= 8192)
            return nullptr;
        auto opened = checked(path, true, failure);
        if (!opened)
            return nullptr;
        return directories.emplace(path, std::move(opened)).first->second.get();
    }
};
Scope::Scope(const QString &root, const QByteArray &expected) : handles(std::make_unique<Handles>()) {
    if (root.size() < 4 || root.size() > 2048 || !root[0].isLetter() || root.mid(1, 2) != ":/" ||
        QDir::cleanPath(root) != root)
        return;
    QString path = root.left(3);
    const auto drive = QDir::toNativeSeparators(path);
    if (GetDriveTypeW(reinterpret_cast<LPCWSTR>(drive.utf16())) != DRIVE_FIXED)
        return;
    // Open from the drive down, keeping directory handles without delete sharing.
    // The drive root uses a trailing slash in Win32 and has no replaceable parent.
    Handle *last = nullptr;
    for (const auto &part : root.mid(3).split('/')) {
        if (!ordinaryComponent(part))
            return;
        if (!path.endsWith('/'))
            path += '/';
        path += part;
        last = handles->directory(path);
        if (!last)
            return;
    }
    FILE_ID_INFO id{};
    if (!last || !GetFileInformationByHandleEx(last->value, FileIdInfo, &id, sizeof(id)))
        return;
    QByteArray actual(reinterpret_cast<const char *>(&id), sizeof(id));
    if (!expected.isEmpty() && expected != actual)
        return;
    handles->root = root;
    handles->id = actual;
}
Scope::~Scope() = default;
QByteArray Scope::identity() const { return handles->id; }

Vacancy Scope::vacancy(const QString &relative, QString *failed) {
    if (!logicalAsset(relative)) {
        if (failed)
            *failed = relative;
        return Vacancy::Unsafe;
    }
    return checkedVacancy(relative, failed);
}
Vacancy Scope::checkedVacancy(const QString &relative, QString *failed) {
    if (failed)
        *failed = relative;
    if (handles->id.isEmpty())
        return Vacancy::Unsafe;
    auto parts = relative.split('/');
    const auto file = parts.takeLast();
    QString path = handles->root, folder;
    for (const auto &part : parts) {
        path += '/' + part;
        folder += (folder.isEmpty() ? "" : "/") + part;
        auto failure = Vacancy::Unsafe;
        if (!handles->directory(path, &failure)) {
            if (failed)
                *failed = folder;
            return failure;
        }
    }
    const auto native = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(path + '/' + file);
    if (GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16())) != INVALID_FILE_ATTRIBUTES)
        return Vacancy::Occupied;
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND ? Vacancy::Vacant : openFailure(error) == Vacancy::Denied ? Vacancy::Denied
                                                                                                      : Vacancy::Unsafe;
}

std::unique_ptr<QIODevice> Scope::open(const QString &relative) {
    return logicalAsset(relative) ? openChecked(relative) : nullptr;
}
bool Scope::ensureAssetDirectory(const QString &relative, QStringList &created) {
    if (handles->id.isEmpty() || !logicalAsset(relative + "/texture.png"))
        return false;
    QString path = handles->root;
    for (const auto &part : relative.split('/')) {
        path += '/' + part;
        auto failure = Vacancy::Unsafe;
        if (handles->directory(path, &failure))
            continue;
        if (failure != Vacancy::Missing)
            return false;
        const auto native = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(path);
        if (CreateDirectoryW(reinterpret_cast<LPCWSTR>(native.utf16()), nullptr))
            created.append(path.mid(handles->root.size() + 1));
        else if (GetLastError() != ERROR_ALREADY_EXISTS)
            return false;
        if (!handles->directory(path))
            return false;
    }
    return true;
}
std::unique_ptr<QIODevice> Scope::openEditableDocument(const QString &relative, Vacancy &status) {
    constexpr QLatin1StringView prefix(".nova/documents/");
    status = Vacancy::Unsafe;
    if (!relative.startsWith(prefix))
        return {};
    const auto name = QStringView(relative).mid(prefix.size());
    if (name.size() != 70 || !name.endsWith(QLatin1StringView(".nvdoc")))
        return {};
    for (const auto &c : name.first(64))
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f'))
            return {};
    status = checkedVacancy(relative);
    if (status != Vacancy::Occupied)
        return {};
    auto result = openChecked(relative);
    if (!result)
        status = Vacancy::Unsafe;
    return result;
}
std::unique_ptr<QIODevice> Scope::openChecked(const QString &relative) {
    if (handles->id.isEmpty())
        return {};
    auto parts = relative.split('/');
    const auto file = parts.takeLast();
    QString path = handles->root;
    for (const auto &part : parts) {
        path += '/' + part;
        if (!handles->directory(path))
            return {};
    }
    auto handle = checked(path + '/' + file, false);
    if (!handle)
        return {};
    const auto fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle->value), _O_RDONLY | _O_BINARY);
    if (fd == -1)
        return {};
    handle->value = INVALID_HANDLE_VALUE;
    auto device = std::make_unique<QFile>();
    if (!device->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        _close(fd);
        return {};
    }
    return device;
}
}
