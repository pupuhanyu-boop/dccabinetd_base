/**
 * @file Logger.h
 * @brief 企业级日志管理系统
 * @author YourName/Organization
 * @date 2026-03-04
 * * @details
 * 提供多线程安全的日志记录功能，支持：
 * 1. 按天滚动存储文件 (Log_yyyy-MM-dd.log)
 * 2. 自动清理过期日志（默认保留14天）
 * 3. 变量变更轨迹追踪
 * 4. 跨平台编码支持 (UTF-8)
 */

#ifndef LOGGER_H
#define LOGGER_H

#include <QString>
#include <QFile>
#include <QTextStream>
#include <QDateTime>
#include <QDir>
#include <QMutex>
#include <QVariant>

/**
 * @class Logger
 * @brief 静态日志类，负责全系统的日志输出与维护
 */
class Logger {
public:
    /**
     * @brief 日志严重程度等级
     */
    enum LogLevel {
        Info,       ///< 普通业务流水信息
        Warning,    ///< 异常但不影响核心流程
        Error,      ///< 严重错误，需要人工介入
        Tx,         ///< 协议发送数据 (Trace Send)
        Rx          ///< 协议接收数据 (Trace Receive)
    };

    /**
     * @brief 写入一条日志记录
     * @param message 日志正文内容
     * @param level   日志等级，默认为 Info
     * @note  该方法是线程安全的，内部使用互斥锁确保写入完整性
     */
    static void log(const QString &message, LogLevel level = Info);

    /**
     * @brief 自动跟踪变量值的变更并记录
     * @param varName 变量名称或描述
     * @param oldVal  变更前的值
     * @param newVal  变更后的值
     */
    static void traceVar(const QString &varName, const QVariant &oldVal, const QVariant &newVal);

private:
    /**
     * @brief 动态获取当前应写入的日志文件路径
     * @details 包含文件夹自动创建逻辑及跨天文件名切换逻辑
     * @return 绝对文件路径字符串
     */
    static QString getLogPath();

    /**
     * @brief 将枚举等级映射为固定长度的字符串，方便日志对齐阅读
     * @param level 严重程度枚举
     * @return 格式化后的字符串（如 "INFO   "）
     */
    static QString levelToString(LogLevel level);

    /**
     * @brief 执行物理清理操作，删除过期日志文件
     * @param dirPath 日志文件所在的根目录
     * @details 逻辑：遍历目录下所有 Log_*.log 文件，解析文件名中的日期并与当前日期对比
     */
    static void cleanOldLogs(const QString &dirPath);

    /**
     * @brief 静态互斥锁，保护文件 I/O 资源，防止多线程竞争导致日志乱序或崩溃
     */
    static QMutex mutex;

    /**
     * @brief 缓存上一次执行清理动作的日期
     * @details 用于优化性能：确保清理逻辑在程序运行期间每天仅触发一次磁盘扫描
     */
    static QDate lastCleanDate;
};

#endif // LOGGER_H
