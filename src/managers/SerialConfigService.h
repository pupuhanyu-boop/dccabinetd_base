#ifndef SERIALCONFIGSERVICE_H
#define SERIALCONFIGSERVICE_H

#include <QObject>
#include <QVariantMap>
#include <QStringList>
#include <QMap>
#include <QString>

// 前置声明
class SerialConfigManager;

/**
 * @class SerialConfigService
 * @brief 纯后端系统与通信配置服务（替代原有的 SettingsPage 界面）
 * 提供终端命令解析，接管 serial(串口) 和 network(网络与云平台) 的配置指令
 */
class SerialConfigService : public QObject {
    Q_OBJECT
public:
    explicit SerialConfigService(QObject *parent = nullptr);

    // 解析并执行终端传来的命令
    // 成功处理返回 true，非本模块命令返回 false
    bool processCommand(const QString &commandLine);

private slots:
    void onAvailablePortsChanged(); // 响应硬件热插拔

private:
    // 串口相关命令处理
    void showSerialHelp();
    void showAvailablePorts();
    void showAllSerialConfigs();
    void setSerialConfig(const QStringList &args);
    void saveAllSerialConfigs();

    // 网络相关命令处理
    void showNetworkHelp();
    void showNetworkConfigs();
    void setNetworkConfig(const QStringList &args);
    void saveNetworkConfigs();

private:
    SerialConfigManager *m_configMgr;

    struct DeviceInfo {
        QString name;
        QString key;
    };
    QList<DeviceInfo> m_devices;

    // --- 内存缓存区 (类似于界面上填好了但还没点保存的数据) ---

    // 串口配置缓存
    QMap<QString, QVariantMap> m_tempConfigs;

    // 云平台地址缓存
    QString m_tempCloudAddress;
};

#endif // SERIALCONFIGSERVICE_H
