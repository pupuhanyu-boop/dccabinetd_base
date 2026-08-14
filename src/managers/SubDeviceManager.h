#ifndef SUBDEVICEMANAGER_H
#define SUBDEVICEMANAGER_H

#include <QObject>
#include <QString>
#include <QMap>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtMqtt/QMqttClient> // 确保你的 .pro 文件中添加了 QT += mqtt 或者 CMake 中链接了 Qt::Mqtt

// 设备类型配置结构体
struct DeviceTypeConfig {
    QString productKey;
    QString model;
};

class SubDeviceManager : public QObject {
    Q_OBJECT
public:
    // 单例模式获取实例
    static SubDeviceManager* instance();

    // 初始化云平台客户端和网关信息
    void init(QMqttClient *client, const QString &gwPk, const QString &gwDn);

    // 注册子设备
    void registerSubDevice(const QString &id, const QString &type = "power");

    // 发送注销请求（向云平台主动注销）
    void deregisterSubDevice(const QString &id);

    // 发送注销响应（回复云平台的注销指令）
    void replyDeregister(const QString &msgId, int code = 0);

    // 发送属性设置响应（回复云平台的属性下发指令）
    void replyPropertySet(const QString &productKey, const QString &deviceName, const QString &msgId, int code = 0);

    // ⭐ 新增：发送区域控制响应（回复云平台的广播控制指令）
    void replyAreaControl(const QString &msgId, int code = 0);

    // 发送属性上报（向云端上报设备数据）
    void postPropertyEvent(const QString &deviceId, const QString &type, const QJsonObject &properties);

signals:
    // ===== 供业务层监听的信号 (替代原来 JS 中的回调函数) =====

    // 云端下发注销请求时触发
    void deregisterRequested(const QString &productKey, const QString &deviceName, const QString &msgId);

    // 云端下发属性设置指令时触发
    void propertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId);

    // ⭐ 新增：云端下发区域/广播控制指令时触发
    void areaControlRequested(const QJsonObject &params, const QString &msgId);

public slots:
    // 处理从云平台收到的 MQTT 消息
    void handleMqttMessage(const QByteArray &message, const QMqttTopicName &topic);

private:
    explicit SubDeviceManager(QObject *parent = nullptr);
    ~SubDeviceManager();

    QJsonObject buildSubDevice(const QString &id, const QString &type);
    QString generateMsgId();

    QMqttClient *m_mqttClient;
    QString m_gatewayPk;
    QString m_gatewayDn;

    QMap<QString, DeviceTypeConfig> m_deviceConfigMap;
};

#endif // SUBDEVICEMANAGER_H
