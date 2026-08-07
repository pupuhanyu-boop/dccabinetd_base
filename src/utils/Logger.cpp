/**
 * @file Logger.cpp
 * @brief Logger 类的核心实现
 * @details 负责工业级日志的异步写入逻辑、磁盘空间自动维护及多线程同步
 * * 修订记录:
 * - 2026/03/10: 修复 QMutexLocker 匿名对象导致的线程安全警告
 * - 2026/03/10: 增强对 Qt 5.15.2 版本的编码兼容性处理
 * - [最新]: 重新开启日志，加入 200MB 截断与高低水位线优化
 */

#include "Logger.h"
#include <QDir>
#include <QDate>
#include <QFileInfoList>
#include <QTextStream>
#include <QDateTime>
#include <QFile>
#include <QMutexLocker>

// --- 静态成员初始化 ---
/** @brief 全局互斥锁，确保多线程环境下文件 I/O 的原子性 */
QMutex Logger::mutex;

/** @brief 记录最后一次执行磁盘清理的日期，用于单日限次优化策略 */
QDate Logger::lastCleanDate;

/**
 * @brief 获取当前业务逻辑对应的日志文件绝对路径
 * @details 内部集成了 O(1) 级别的日期变更检测，仅在跨天时触发磁盘清理函数
 * @return QString 日志完整存储路径
 */
QString Logger::getLogPath() {
    // 根据操作系统动态分配日志存储路径
#ifdef Q_OS_WIN
    const QString dirPath = "D:/AppLogs";
#else
    const QString dirPath = "/log";
#endif

    QDir dir(dirPath);
    if (!dir.exists()) {
        dir.mkpath("."); // 递归创建多级目录，确保路径可用性
    }

    QDate today = QDate::currentDate();

    // --- 性能优化：单日限次清理策略 ---
    // 仅在日期变更后的第一次日志请求时扫描磁盘，降低高频写入时的 I/O 负荷
    if (lastCleanDate != today) {
        cleanOldLogs(dirPath);
        lastCleanDate = today;
    }

    // 文件命名规范：Log_2026-03-04.log
    QString dateStr = today.toString("yyyy-MM-dd");
    QString fileName = QString("Log_%1.log").arg(dateStr);

    return dirPath + "/" + fileName;
}

/**
 * @brief 扫描并清理过期日志文件
 * @param dirPath 日志根目录
 * @details 采用基于文件名的逻辑校验，避免依赖不可靠的文件系统访问时间(mtime)
 */
void Logger::cleanOldLogs(const QString &dirPath) {
    QDir dir(dirPath);
    QStringList filter;
    filter << "Log_*.log"; // 严格匹配业务定义的日志前缀

    // 仅检索文件，排除目录及系统链接
    QFileInfoList fileList = dir.entryInfoList(filter, QDir::Files | QDir::NoDotAndDotDot);

    // 预设清理阈值：当前日期前推14天（企业级标准保留周期）
    QDate limitDate = QDate::currentDate().addDays(-14);

    for (const QFileInfo &fileInfo : fileList) {
        // 解析规范化文件名 (Log_YYYY-MM-DD)
        QString fileName = fileInfo.baseName();
        if (fileName.length() < 14) continue;

        QString datePart = fileName.mid(4);
        QDate fileDate = QDate::fromString(datePart, "yyyy-MM-dd");

        // 仅当日期有效且超出生命周期时执行物理删除
        if (fileDate.isValid() && fileDate < limitDate) {
            QFile::remove(fileInfo.absoluteFilePath());
        }
    }
}

/**
 * @brief 写入结构化日志记录，包含 200MB 文件截断保护
 * @param message 日志主体内容
 * @param level 严重程度等级
 */
void Logger::log(const QString &message, LogLevel level) {
    // 1. 线程锁，确保并发写入和截断时的安全
    QMutexLocker locker(&mutex);

    QString filePath = getLogPath();
    QFile file(filePath);

    // 2. 文件大小阈值控制：最大200MB。
    // 采用高低水位线设计：达到200MB时，截断保留最新的150MB，避免频繁产生高昂的 I/O 开销
    constexpr qint64 MAX_FILE_SIZE = 200LL * 1024 * 1024;   // 高水位线：200 MB
    constexpr qint64 KEEP_FILE_SIZE = 150LL * 1024 * 1024;  // 低水位线：150 MB

    if (file.exists() && file.size() >= MAX_FILE_SIZE) {
        if (file.open(QIODevice::ReadWrite)) {
            // 将指针移动到需要保留的起始位置
            file.seek(file.size() - KEEP_FILE_SIZE);

            // 抛弃被暴力切断的不完整的一行，保证日志结构完整
            file.readLine();

            // 读取剩下最新的所有数据
            QByteArray latestData = file.readAll();

            // 清空文件，重新写入最新的数据
            file.resize(0);
            file.write(latestData);
            file.close();
        }
    }

    // 3. 常规追加写入日志
    if (file.open(QIODevice::Append | QIODevice::Text)) {
        QTextStream out(&file);

        // 兼容 Qt 5.15.2 及以上版本的 UTF-8 编码设置
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        out.setEncoding(QStringConverter::Utf8);
#else
        out.setCodec("UTF-8");
#endif

        QString timestamp = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz");
        out << QString("[%1] [%2] %3\n").arg(timestamp).arg(levelToString(level)).arg(message);
        file.close();
    }
}

/**
 * @brief 变量值变更溯源追踪
 * @param varName 变量标识符
 * @param oldVal 变更前状态
 * @param newVal 变更后状态
 */
void Logger::traceVar(const QString &varName, const QVariant &oldVal, const QVariant &newVal) {
    QString msg = QString("Trace [%1]: %2 -> %3")
    .arg(varName)
        .arg(oldVal.toString())
        .arg(newVal.toString());

    // 复用 log 接口进行统一输出及截断管理
    log(msg, Info);
}

/**
 * @brief 等级枚举转对齐字符串
 * @param level 日志等级
 * @return QString 固定长度(7-8字符)的字符串，便于日志对齐排版
 */
QString Logger::levelToString(LogLevel level) {
    switch (level) {
    case Info:    return "INFO   ";
    case Warning: return "WARNING";
    case Error:   return "ERROR  ";
    case Tx:      return "SEND ->";
    case Rx:      return "RECV <-";
    default:      return "DEBUG  ";
    }
}
