/**
 * @file SerialConfigManager.h
 * @brief 串口配置持久化与硬件端口监控管理类
 */

#ifndef SERIALCONFIGMANAGER_H
#define SERIALCONFIGMANAGER_H

#include <QObject>
#include <QStringList>
#include <QSettings>
#include <QTimer>
#include <QSerialPortInfo>
#include <QVariantMap>
#include <QMap>
#include <utility>
#include "Logger.h"

/**
 * @struct SerialConfig
 * @brief 单个串口模块的参数配置结构
 */
struct SerialConfig {
    QString port;      ///< 端口名称 (e.g., "COM1")
    QString baud;      ///< 波特率 (e.g., "9600")
    QString data;      ///< 数据位 (e.g., "8")
    QString stop;      ///< 停止位 (e.g., "1")
    int     parity;    ///< 校验位枚举值 (0:None, 1:Even, etc.)
};

/**
 * @class SerialConfigManager
 * @brief 串口与系统参数管理引擎
 */
class SerialConfigManager : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList availablePorts READ availablePorts NOTIFY availablePortsChanged)

public:
    explicit SerialConfigManager(QObject *parent = nullptr) : QObject(parent) {
        // 初始化存储对象
        m_settings = new QSettings("HUAPU", "DC_Cabinet", this);

        // 定义系统中所有需要独立配置的串口模块标识
        m_moduleKeys << "meter" << "power" << "light1" << "light2" << "sensor" << "transmitter";

        // 系统初始化：优先从磁盘加载配置至内存缓存
        loadAllConfigsToStructs();
        Logger::log("系统启动：已从本地成功加载所有模块结构体变量");

        // 启动硬件监控定时器
        m_timer = new QTimer(this);
        connect(m_timer, &QTimer::timeout, this, &SerialConfigManager::checkPorts);
        m_timer->start(2000); // 2秒检测一次
        checkPorts();
    }

    /**
     * @brief 获取当前系统识别到的串口列表
     */
    QStringList availablePorts() const { return m_ports; }

    // ==========================================================
    // ⭐ 新增：云平台地址的本地读写接口 (解决编译报错的核心)
    // ==========================================================

    /**
     * @brief 读取本地存储的云平台地址
     */
    Q_INVOKABLE QString loadCloudAddress() {
        m_settings->beginGroup("cloud");
        QString addr = m_settings->value("address", "").toString();
        m_settings->endGroup();
        return addr;
    }

    /**
     * @brief 保存云平台地址到本地
     */
    Q_INVOKABLE void saveCloudAddress(const QString &address) {
        m_settings->beginGroup("cloud");
        m_settings->setValue("address", address);
        m_settings->endGroup();
        m_settings->sync();
    }

    // ==========================================================

    /**
     * @brief 从配置文件读取特定设备的配置
     */
    Q_INVOKABLE QVariantMap loadConfig(const QString &deviceKey) {
        m_settings->beginGroup(deviceKey);
        QVariantMap map;
        map["port"] = m_settings->value("port", "").toString();
        map["baud"] = m_settings->value("baud", "").toString();
        map["data"] = m_settings->value("data", "").toString();
        map["stop"] = m_settings->value("stop", "").toString();
        map["parity"] = m_settings->value("parity", -1).toInt();
        m_settings->endGroup();
        return map;
    }

    /**
     * @brief 保存配置至本地磁盘并同步更新内存缓存
     */
    Q_INVOKABLE void saveConfig(const QString &deviceKey, const QVariantMap &config) {
        // 1. 持久化到物理文件
        m_settings->beginGroup(deviceKey);
        m_settings->setValue("port", config["port"]);
        m_settings->setValue("baud", config["baud"]);
        m_settings->setValue("data", config["data"]);
        m_settings->setValue("stop", config["stop"]);
        m_settings->setValue("parity", config["parity"]);
        m_settings->endGroup();
        m_settings->sync(); // 强制刷新缓冲区，确保断电不丢失

        // 2. 同步更新内存结构体
        SerialConfig sc;
        sc.port = config["port"].toString();
        sc.baud = config["baud"].toString();
        sc.data = config["data"].toString();
        sc.stop = config["stop"].toString();
        sc.parity = config["parity"].toInt();
        m_configs[deviceKey] = sc;

        // 3. 业务日志记录
        QString pStr = getParityString(sc.parity);
        QString logMsg = QString("用户修改配置 [%1]: 端口=%2, 波特率=%3, 数据位=%4, 停止位=%5, 校验位=%6")
                             .arg(deviceKey, sc.port.isEmpty() ? "未设置" : sc.port, sc.baud, sc.data, sc.stop, pStr);
        Logger::log(logMsg, Logger::Info);
    }

signals:
    /**
     * @brief 当系统串口热插拔（列表发生变化）时触发
     */
    void availablePortsChanged();

private:
    /**
     * @brief 校验位解析转换
     */
    QString getParityString(int parity) {
        switch (parity) {
        case 0: return "None";
        case 1: return "Even";
        case 2: return "Odd";
        case 3: return "Space";
        case 4: return "Mark";
        default: return "未设置";
        }
    }

    /**
     * @brief 批量初始化：将磁盘数据全量映射至内存 QMap
     */
    void loadAllConfigsToStructs() {
        for (const QString &key : std::as_const(m_moduleKeys)) {
            QVariantMap map = loadConfig(key);
            SerialConfig sc;
            sc.port = map["port"].toString();
            sc.baud = map["baud"].toString();
            sc.data = map["data"].toString();
            sc.stop = map["stop"].toString();
            sc.parity = map["parity"].toInt();
            m_configs.insert(key, sc);

            QString pStr = getParityString(sc.parity);
            QString logMsg = QString("加载模块 [%1] 配置: 端口=%2, 波特率=%3, 数据位=%4, 停止位=%5, 校验位=%6")
                                 .arg(key,
                                      sc.port.isEmpty() ? "未设置" : sc.port,
                                      sc.baud.isEmpty() ? "未设置" : sc.baud,
                                      sc.data.isEmpty() ? "未设置" : sc.data,
                                      sc.stop.isEmpty() ? "未设置" : sc.stop,
                                      pStr);

            Logger::log(logMsg, Logger::Info);
        }
    }

    /**
     * @brief 硬件心跳检测：检查 COM 端口是否有增删
     */
    void checkPorts() {
        QStringList currentPorts;
        const auto infos = QSerialPortInfo::availablePorts();
        for (const QSerialPortInfo &info : infos) {
            currentPorts << info.portName();
        }
        currentPorts.sort();

        // 仅在列表发生实际变化时发送信号
        if (currentPorts != m_ports) {
            m_ports = currentPorts;
            emit availablePortsChanged();
        }
    }

    QStringList m_ports;                    ///< 系统当前可用串口缓存
    QStringList m_moduleKeys;               ///< 系统预定义的功能模块清单
    QTimer *m_timer;                        ///< 端口监控定时器
    QSettings *m_settings;                  ///< 持久化存储引擎
    QMap<QString, SerialConfig> m_configs;  ///< 配置内存镜像
};

#endif // SERIALCONFIGMANAGER_H
