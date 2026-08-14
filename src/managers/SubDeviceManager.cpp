#include "SubDeviceManager.h"
#include "Logger.h"
#include <QDateTime>
#include <QRandomGenerator>
#include <QMqttSubscription> // ⭐ 新增头文件，用于监听订阅状态
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

// =====================================================================
// ⭐ 核心解法：静态订阅执行引擎 (避免修改 .h 头文件)
// 提供双保险机制，兼容云平台“吞掉老设备注册回复”的特性
// =====================================================================
static void executeSubscription(QMqttClient* client, const QString& pk, const QString& dn, bool isBlindTry = false) {
    if (!client || client->state() != QMqttClient::Connected) return;

    QString onlineTopic = QString("/sys/%1/%2/c/#").arg(pk, dn);
    QMqttSubscription *sub = client->subscribe(QMqttTopicFilter(onlineTopic));

    if (!sub) {
        Logger::log(QString("[SubDevice] ❌ 严重错误：向底层发起主题 %1 订阅请求时失败！").arg(onlineTopic), Logger::Error);
        return;
    }

    // 防御机制：如果底层判断已经处于成功状态，说明该设备通道已打通，直接返回，避免疯狂刷屏
    if (sub->state() == QMqttSubscription::Subscribed) {
        if (!isBlindTry) {

        }
        return;
    }

    // 如果还在 Pending 状态，说明是真实的底层网络请求，绑定信号监听最终结果
    QObject::connect(sub, &QMqttSubscription::stateChanged, client, [onlineTopic, dn, isBlindTry](QMqttSubscription::SubscriptionState state) {
        if (state == QMqttSubscription::Subscribed) {

        } else if (state == QMqttSubscription::Error) {
            if (isBlindTry) {
                Logger::log(QString("[SubDevice] 设备 %1 的初始盲订阅被拒（这是新设备尚未注册成功的正常现象，等待云端回复后程序将自动重试）。").arg(dn), Logger::Info);
            } else {
                Logger::log(QString("\n================= 【❌ MQTT 订阅惨遭拒绝 ❌】 =================\n"
                                    "-> 失败主题 : %1\n"
                                    "-> 原因分析 : 云平台 Broker 拒绝了订阅请求，请检查网关权限或设备状态！\n"
                                    "================================================================")
                                .arg(onlineTopic), Logger::Error);
            }
        }
    });
}

SubDeviceManager* SubDeviceManager::instance() {
    static SubDeviceManager _instance;
    return &_instance;
}

SubDeviceManager::SubDeviceManager(QObject *parent) : QObject(parent), m_mqttClient(nullptr) {
    // 初始化设备类型与 ProductKey 的映射关系
    m_deviceConfigMap["gateway"]     = {"aEnCsSm7XX367dpd", "gateway"};
    m_deviceConfigMap["power"]       = {"wYQRZzMEFaDPiT3X", "power"};
    m_deviceConfigMap["homeEnergy"]  = {"PYtemsfMCc4crmTZ", "homeEnergy"};
    m_deviceConfigMap["light"]       = {"KE4Kmc3SAez6Wi2a", "light"};
    m_deviceConfigMap["light2"]      = {"RbJKfm4xnctmJJ7F", "light2"};
    m_deviceConfigMap["luxcs"]       = {"JDhcTK2nMk5rykDZ", "luxcs"};
    m_deviceConfigMap["luxcsChange"] = {"Pahzenc6wkraSAHt", "luxcsChange"};
    m_deviceConfigMap["carDetector"] = {"eS6wwcMTdpwYsayM", "carDetector"};
}

SubDeviceManager::~SubDeviceManager() {
}

void SubDeviceManager::init(QMqttClient *client, const QString &gwPk, const QString &gwDn) {
    m_mqttClient = client;
    m_gatewayPk = gwPk;
    m_gatewayDn = gwDn;

    if (m_mqttClient) {
        // 绑定收到 MQTT 消息的槽函数
        connect(m_mqttClient, &QMqttClient::messageReceived, this, &SubDeviceManager::handleMqttMessage);
        Logger::log("[SubDevice] 云平台管理器初始化成功", Logger::Info);
    }
}

QString SubDeviceManager::generateMsgId() {
    // 生成随机的消息 ID (时间戳-随机数)
    qint64 ts = QDateTime::currentMSecsSinceEpoch();
    int r = QRandomGenerator::global()->bounded(1000, 9999);
    return QString("%1-%2").arg(ts).arg(r);
}

QJsonObject SubDeviceManager::buildSubDevice(const QString &id, const QString &type) {
    DeviceTypeConfig config = m_deviceConfigMap.value(type, m_deviceConfigMap["power"]);
    QJsonObject sub;
    sub["productKey"] = config.productKey;
    sub["deviceName"] = id;
    sub["model"] = config.model;
    return sub;
}

void SubDeviceManager::registerSubDevice(const QString &id, const QString &type) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) return;

    QString topicStr = QString("/sys/%1/%2/s/register").arg(m_gatewayPk, m_gatewayDn);
    QJsonObject payload;
    payload["id"] = generateMsgId();
    payload["method"] = "thing.lifetime.register";

    QJsonObject subInfo = buildSubDevice(id, type);
    payload["params"] = subInfo;

    QString pk = subInfo["productKey"].toString();

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);

    // =====================================================================
    // ⭐⭐ 双保险机制一：盲狙老设备
    // 云端对已存在的老设备不发 register_reply，因此我们发完注册后直接盲猜订阅。
    // 如果是老设备，这里就成功了；如果是新设备，会被拒，等回复回来再重试。
    // =====================================================================
    executeSubscription(m_mqttClient, pk, id, true);
}

void SubDeviceManager::deregisterSubDevice(const QString &id) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) {
        return;
    }

    // 推导设备所属的 productKey
    QString targetPk = "";
    if (id.startsWith("DB")) {
        targetPk = m_deviceConfigMap["homeEnergy"].productKey;
    } else if (id.startsWith("DY")) {
        targetPk = m_deviceConfigMap["power"].productKey;
    } else if (id.startsWith("CJ")) {
        targetPk = m_deviceConfigMap["carDetector"].productKey;
    } else if (id.startsWith("LightCtrl_")) {
        targetPk = m_deviceConfigMap["light"].productKey;
    } else if (id.startsWith("LS")) {
        targetPk = m_deviceConfigMap["luxcs"].productKey;
    } else if (id.startsWith("LT")) {
        targetPk = m_deviceConfigMap["luxcsChange"].productKey;
    } else {
        // 如果不知道类型，兜底用电源的
        targetPk = m_deviceConfigMap["power"].productKey;
    }

    QString topicStr = QString("/sys/%1/%2/c/deregister").arg(m_gatewayPk, m_gatewayDn);

    QJsonObject payload;
    payload["id"] = generateMsgId();
    payload["method"] = "thing.lifetime.deregister";

    QJsonObject params;
    params["deviceName"] = id;
    params["productKey"] = targetPk;
    payload["params"] = params;

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);
}

void SubDeviceManager::replyDeregister(const QString &msgId, int code) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) {
        return;
    }

    QString topicStr = QString("/sys/%1/%2/s/deregister_reply").arg(m_gatewayPk, m_gatewayDn);
    QJsonObject payload;
    payload["id"] = msgId;
    payload["method"] = "thing.lifetime.deregister_reply";
    payload["code"] = code;
    payload["data"] = QJsonObject();

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);
}

void SubDeviceManager::replyPropertySet(const QString &productKey, const QString &deviceName, const QString &msgId, int code) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) {
        return;
    }

    QString topicStr = QString("/sys/%1/%2/s/service/property/set_reply").arg(productKey, deviceName);
    QJsonObject payload;
    payload["id"] = msgId;
    payload["method"] = "thing.service.property.set_reply";
    payload["code"] = code;
    payload["data"] = QJsonObject();

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);
}

// ⭐ 新增：回复平台区域控制(广播)指令
void SubDeviceManager::replyAreaControl(const QString &msgId, int code) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) {
        return;
    }

    // 注意：这里的回复 Topic 是发给网关自己的
    QString topicStr = QString("/sys/%1/%2/s/service/areaControl_reply").arg(m_gatewayPk, m_gatewayDn);
    QJsonObject payload;
    payload["id"] = msgId;
    payload["method"] = "thing.service.areaControl_reply";
    payload["code"] = code;
    payload["data"] = QJsonObject();

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);
}

void SubDeviceManager::postPropertyEvent(const QString &deviceId, const QString &type, const QJsonObject &properties) {
    if (!m_mqttClient || m_mqttClient->state() != QMqttClient::Connected) {
        return;
    }

    DeviceTypeConfig config = m_deviceConfigMap.value(type, m_deviceConfigMap["power"]);
    QString topicStr = QString("/sys/%1/%2/s/event/property/post").arg(config.productKey, deviceId);

    QJsonObject payload;
    payload["id"] = generateMsgId();
    payload["method"] = "thing.event.property.post";
    payload["params"] = properties;

    QByteArray data = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_mqttClient->publish(topicStr, data);
}

void SubDeviceManager::handleMqttMessage(const QByteArray &message, const QMqttTopicName &topic) {
    QString topicStr = topic.name();

    // ❌ 已删除：不要在这里无脑打印所有收发报文，避免被心跳包和上报包刷屏！

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(message, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }

    QJsonObject data = doc.object();
    QString method = data["method"].toString();
    QString msgId = data["id"].toString();

    // 1. 处理注册回复
    if (method == "thing.lifetime.register_reply") {
        if (data["code"].toInt() == 0) {
            QJsonObject resData = data["data"].toObject();
            QString dn = resData["deviceName"].toString();
            QString pk = resData["productKey"].toString();

            Logger::log(QString("[SubDevice] ✅ 子设备云端确认上线成功: %1").arg(dn), Logger::Info);

            // =====================================================================
            // ⭐⭐ 双保险机制二：新设备正式确认后订阅
            // 如果盲狙失败，这里收到成功的 reply 说明设备彻底建档完成，正式订阅必定成功！
            // =====================================================================
            executeSubscription(m_mqttClient, pk, dn, false);

        } else {
            Logger::log(QString("[SubDevice] ⚠️ 子设备注册回复异常(可能是已存在): %1").arg(QString::fromUtf8(message)), Logger::Warning);
        }
    }
    // 2. 处理云端主动下发的注销请求
    else if (method == "thing.lifetime.deregister") {
        QJsonObject params = data["params"].toObject();
        QString pk = params["productKey"].toString();
        QString dn = params["deviceName"].toString();
        emit deregisterRequested(pk, dn, msgId);
    }
    // 3. 处理我们自己请求注销的回复
    else if (method == "thing.lifetime.deregister_reply") {
        if (data["code"].toInt() == 0) {
            QJsonObject resData = data["data"].toObject();
            QString dn = resData.value("deviceName").toString();
            if (dn.isEmpty()) dn = "unknown";
        }
    }
    // 4. ⭐ 处理属性设置请求 (下发控制指令)
    else if (method == "thing.service.property.set") {
        QJsonObject params = data["params"].toObject();

        // Topic 格式: /sys/{productKey}/{deviceName}/c/service/property/set
        QStringList topicParts = topicStr.split('/');
        if (topicParts.size() >= 4) {
            QString pk = topicParts[2];
            QString dn = topicParts[3];

            // 🌟 核心修改：只在这里（收到真正的下发指令时）进行极度醒目的打印！
            Logger::log(QString("\n"
                                "┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓\n"
                                "┃ 📥📥📥 【收到平台下发控制指令】 📥📥📥 \n"
                                "┣━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┫\n"
                                "┃ 👉 Topic:   %1\n"
                                "┃ 👉 Payload: %2\n"
                                "┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛\n")
                            .arg(topicStr, QString::fromUtf8(message)), Logger::Info);

            // 发送信号给上层业务类进行处理
            emit propertySetRequested(pk, dn, params, msgId);
        } else {
            Logger::log(QString("[链路追踪-异常] 属性下发的 Topic 格式层级不够，无法解析: %1").arg(topicStr), Logger::Error);
        }
    }
    // =====================================================================
    // 5. ⭐ 新增：处理区域控制/广播指令 (areaControl)
    // =====================================================================
    else if (method == "thing.service.areaControl") {
        QJsonObject params = data["params"].toObject();

        // 🌟 打印醒目的日志方便调试
        Logger::log(QString("\n"
                            "┏━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┓\n"
                            "┃ 📢📢📢 【收到平台下发广播控制指令(areaControl)】 📢📢📢 \n"
                            "┣━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┫\n"
                            "┃ 👉 Topic:   %1\n"
                            "┃ 👉 Payload: %2\n"
                            "┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛\n")
                        .arg(topicStr, QString::fromUtf8(message)), Logger::Info);

        // 发送信号给上层单灯控制模块进行处理
        emit areaControlRequested(params, msgId);
    }
}
