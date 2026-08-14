#ifndef CLOUDMANAGER_H
#define CLOUDMANAGER_H

#include <QObject>
#include <QTimer>
#include <QQueue>
#include <QtMqtt/QMqttClient>
#include <QJsonObject>

#include "SubDeviceManager.h"

struct PendingDevice {
    QString id;
    QString type;
};

class CloudManager : public QObject {
    Q_OBJECT
public:
    static CloudManager* instance();

    void startConnection();

    bool isCloudConnected() const;

    void registerMeterDevice(const QString &id);
    void deregisterMeterDevice(const QString &id);
    void uploadMeterProperties(const QString &id, const QJsonObject &properties);

    // ⭐ 这个函数现在要真正发挥作用了
    void updateCloudHost(const QString &newHost);

signals:
    void cloudReconnected();

private slots:
    void onConnected();
    void onDisconnected();
    void onErrorChanged(QMqttClient::ClientError error);
    void onReconnectTimeout();

    void onHeartbeatTimeout();
    void processRegistrationQueue();

private:
    explicit CloudManager(QObject *parent = nullptr);
    ~CloudManager();

    QMqttClient *m_mqttClient;
    QTimer *m_reconnectTimer;
    QTimer *m_heartbeatTimer;

    QTimer *m_registerTimer;
    QQueue<PendingDevice> m_registerQueue;

    // ⭐ 修改：默认为空字符串，由本地配置文件动态加载传入
    QString m_host = "";
    quint16 m_port = 1883;

    QString m_clientId;
    QString m_username;
    QString m_password;
    QString m_model;

    QString m_gatewayPk = "aEnCsSm7XX367dpd";

    bool m_isFirstConnection = true;
};

#endif // CLOUDMANAGER_H
