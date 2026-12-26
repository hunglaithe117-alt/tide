// Cross-platform process memory & CPU info helpers for tests and benchmarks.
#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QtGlobal>

#if defined(Q_OS_MACOS)
#include <mach/mach.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#elif defined(Q_OS_LINUX)
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace tide::test {

inline qint64 processResidentBytes() {
#if defined(Q_OS_MACOS)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS) {
        return -1;
    }
    return static_cast<qint64>(info.resident_size);
#elif defined(Q_OS_LINUX)
    QFile file(QStringLiteral("/proc/self/statm"));
    if (!file.open(QIODevice::ReadOnly)) return -1;
    const QList<QByteArray> parts = file.readLine().trimmed().split(' ');
    if (parts.size() < 2) return -1;
    bool ok = false;
    const qint64 pages = parts.at(1).toLongLong(&ok);
    const long pageSize = ::sysconf(_SC_PAGESIZE);
    return (ok && pageSize > 0) ? pages * static_cast<qint64>(pageSize) : -1;
#else
    return -1;
#endif
}

inline qint64 processPeakResidentBytes() {
#if defined(Q_OS_MACOS)
    rusage usage{};
    return getrusage(RUSAGE_SELF, &usage) == 0 ? static_cast<qint64>(usage.ru_maxrss) : -1;
#elif defined(Q_OS_LINUX)
    rusage usage{};
    return getrusage(RUSAGE_SELF, &usage) == 0 ? static_cast<qint64>(usage.ru_maxrss) * 1024 : -1;
#else
    return -1;
#endif
}

inline QString processCpuBrand() {
#if defined(Q_OS_MACOS)
    char name[128] = {};
    std::size_t size = sizeof(name) - 1;
    sysctlbyname("machdep.cpu.brand_string", name, &size, nullptr, 0);
    return QString::fromLocal8Bit(name);
#elif defined(Q_OS_LINUX)
    QFile file(QStringLiteral("/proc/cpuinfo"));
    if (!file.open(QIODevice::ReadOnly)) return QStringLiteral("Linux");
    while (!file.atEnd()) {
        const QByteArray line = file.readLine();
        if (line.startsWith("model name") || line.startsWith("Model")) {
            const qsizetype colon = line.indexOf(':');
            if (colon >= 0) return QString::fromUtf8(line.mid(colon + 1)).trimmed();
        }
    }
    return QStringLiteral("Linux");
#else
    return QStringLiteral("Unknown");
#endif
}

}  // namespace tide::test
