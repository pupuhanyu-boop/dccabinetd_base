#ifndef CLOUDMANAGER_H
#define CLOUDMANAGER_H

#include <QObject>
#include <QTimer>
#include <QQueue>
#include <QtMqtt/QMqttClient>
#include <QJsonObject>

#include "SubDeviceManager.h"

// 用于存储待注册的设备信息
struct PendingDevice {
    QString id;
    QString type;
};

class CloudManager : public QObject {
    Q_OBJECT
public:
    static CloudManager* instance();

    // 启动云端连接服务
    void startConnection();

    // ========= MeterDashboard 电表模块对接接口 =========
    void registerMeterDevice(const QString &id);
    void deregisterMeterDevice(const QString &id);
    void uploadMeterProperties(const QString &id, const QJsonObject &properties);

    // 更新云平台地址并触发重连和重新注册（已作固定处理）
    void updateCloudHost(const QString &newHost);

signals:
    // ⭐ 新增：断线重连成功后发出的全局信号，通知各界面重新上报参数以恢复在线状态
    void cloudReconnected();

private slots:
    void onConnected();
    void onDisconnected();
    void onErrorChanged(QMqttClient::ClientError error);
    void onReconnectTimeout();

    // 网关心跳槽函数
    void onHeartbeatTimeout();

    // 处理分批注册的队列槽函数
    void processRegistrationQueue();

private:
    explicit CloudManager(QObject *parent = nullptr);
    ~CloudManager();

    QMqttClient *m_mqttClient;
    QTimer *m_reconnectTimer;
    QTimer *m_heartbeatTimer; // 网关心跳定时器

    // 分批注册相关变量
    QTimer *m_registerTimer;             // 分批注册定时器
    QQueue<PendingDevice> m_registerQueue; // 待注册设备队列

    // 网关的三元组信息
    QString m_host = "192.168.0.3"; // 【修改】：云平台地址固定为 mpqq.szhpzy.com
    quint16 m_port = 1883;

    QString m_clientId;
    QString m_username;
    QString m_password;
    QString m_model;

    QString m_gatewayPk = "aEnCsSm7XX367dpd"; // 网关 ProductKey

    // ⭐ 新增：用于判断当前是否是程序启动后的首次连接
    bool m_isFirstConnection = true;
};

#endif // CLOUDMANAGER_H
