#ifndef VIDEOLOG_H
#define VIDEOLOG_H

#include <QString>
#include <QFile>
#include <QDir>
#include <QTextStream>
#include <QDateTime>
#include <QStandardPaths>

// Shared video processing log. Writes to video_processing.log in app data dir.
// Thread-safe for append (QFile::open with Append is atomic on Windows/Linux).
inline void videoLog(const QString &message)
{
    static QString logPath;
    static bool initialized = false;

    if (!initialized) {
        QString dataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dataPath);
        logPath = dataPath + "/video_processing.log";

        // Clear log on startup
        QFile file(logPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream stream(&file);
            stream << "=== Video Processing Log Started: " << QDateTime::currentDateTime().toString() << " ===\n";
            stream << "Log file: " << logPath << "\n\n";
        }
        initialized = true;
    }

    QFile file(logPath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        QTextStream stream(&file);
        stream << "[" << QDateTime::currentDateTime().toString("hh:mm:ss.zzz") << "] " << message << "\n";
    }
}

#endif // VIDEOLOG_H
