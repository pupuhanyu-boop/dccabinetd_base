#include "CloudManager.h"
#include "Logger.h"
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QRandomGenerator>
#include <QCryptographicHash>
#include <QRegularExpression>

CloudManager* CloudManager::instance() {
    static CloudManager _instance;
    return &_instance;
}

CloudManager::CloudManager(QObject *parent) : QObject(parent) {
    // =========================================================
    // ⭐ 初始化云平台地址（已硬编码固定）
    // =========================================================
    m_host = "192.168.0.3";

    // =========================================================
    // ⭐ 本地数据读取与格式校验机制
    // =========================================================
    QSettings settings("HUAPU", "CloudAuth");
    m_username = settings.value("username", "").toString();
    m_model = settings.value("model", "").toString();

    bool dataValid = true;

    if (m_username.isEmpty() || m_model.isEmpty()) {
        dataValid = false; // 数据缺失
    } else {
        // 校验 username：必须刚好7位，前5位大写字母，最后2位数字
        QRegularExpression userRegex("^[A-Z]{5}[0-9]{2}$");
        if (!userRegex.match(m_username).hasMatch()) {
            dataValid = false;
        }

        // 校验 model：必须刚好3位，以小写m开头，后面跟2位数字
        QRegularExpression modelRegex("^m[0-9]{2}$");
        if (!modelRegex.match(m_model).hasMatch()) {
            dataValid = false;
        }
    }

    // 如果数据缺失或格式冲突（检测到旧的错误数据），重新生成并覆盖保存
    if (!dataValid) {
        Logger::log("[CloudManager] 本地身份数据为空或格式异常，正在重新生成...", Logger::Warning);

        // 1. 生成 username: 5个大写字母 + 2个随机数字
        m_username = "";
        for (int i = 0; i < 5; ++i) {
            m_username += QChar('A' + QRandomGenerator::global()->bounded(26));
        }
        // 保证2位数字，不足补0，例如 05, 99
        m_username += QString("%1").arg(QRandomGenerator::global()->bounded(100), 2, 10, QChar('0'));

        // 2. 生成 model: 'm' + 2位数字 (如 m01, m99)
        m_model = QString("m%1").arg(QRandomGenerator::global()->bounded(100), 2, 10, QChar('0'));

        // 保存至本地
        settings.setValue("username", m_username);
        settings.setValue("model", m_model);
        settings.sync();

        Logger::log(QString("[CloudManager] 新身份生成完毕 -> User: %1, Model: %2").arg(m_username, m_model), Logger::Info);
    } else {
        Logger::log(QString("[CloudManager] 加载本地缓存身份 -> User: %1, Model: %2").arg(m_username, m_model), Logger::Info);
    }

    // =========================================================
    // ⭐ 生成 m_clientId 和 m_password
    // =========================================================
    m_clientId = QString("%1_%2_%3").arg(m_gatewayPk, m_username, m_model);

    QString productSecret = "4df1e821bacc4b098cb3026c26668649";
    QString rawPassword = productSecret + m_clientId;
    m_password = QString(QCryptographicHash::hash(rawPassword.toUtf8(), QCryptographicHash::Md5).toHex());


    // =========================================================
    // ⭐ MQTT 客户端配置
    // =========================================================
    m_mqttClient = new QMqttClient(this);
    m_mqttClient->setHostname(m_host);
    m_mqttClient->setPort(m_port);
    m_mqttClient->setClientId(m_clientId);
    m_mqttClient->setUsername(m_username);
    m_mqttClient->setPassword(m_password);

    // 断线重连定时器 (5秒重试一次)
    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setInterval(5000);
    connect(m_reconnectTimer, &QTimer::timeout, this, &CloudManager::onReconnectTimeout);

    // 网关心跳定时器 (60秒上报一次在线状态)
    m_heartbeatTimer = new QTimer(this);
    m_heartbeatTimer->setInterval(60000);
    connect(m_heartbeatTimer, &QTimer::timeout, this, &CloudManager::onHeartbeatTimeout);

    // 子设备分批注册定时器 (每 50 毫秒执行一次注册)
    m_registerTimer = new QTimer(this);
    m_registerTimer->setInterval(50);
    connect(m_registerTimer, &QTimer::timeout, this, &CloudManager::processRegistrationQueue);

    // 绑定 MQTT 信号
    connect(m_mqttClient, &QMqttClient::connected, this, &CloudManager::onConnected);
    connect(m_mqttClient, &QMqttClient::disconnected, this, &CloudManager::onDisconnected);
    connect(m_mqttClient, &QMqttClient::errorChanged, this, &CloudManager::onErrorChanged);
}

CloudManager::~CloudManager() {
    if (m_mqttClient->state() == QMqttClient::Connected) {
        m_mqttClient->disconnectFromHost();
    }
}

void CloudManager::startConnection() {
    if (m_host.isEmpty()) {
        Logger::log("[CloudManager] 云平台地址为空，已跳过云平台连接。", Logger::Info);
        return;
    }

    Logger::log(QString("[CloudManager] 正在连接云平台 -> IP: %1, Port: %2, ClientID: %3, Username: %4, Password: %5")
                    .arg(m_mqttClient->hostname())
                    .arg(m_mqttClient->port())
                    .arg(m_clientId)
                    .arg(m_username)
                    .arg(m_password), Logger::Info);

    m_mqttClient->connectToHost();
}

// 【修改】：屏蔽地址动态更新功能，强制使用固定 IP
void CloudManager::updateCloudHost(const QString &newHost) {
    Q_UNUSED(newHost);
    Logger::log("[CloudManager] 云平台地址已硬编码为 192.168.1.105，忽略外部的地址更新请求。", Logger::Info);
    // 保持现有的连接不受影响即可
}

void CloudManager::onConnected() {
    Logger::log("[CloudManager] ✅ 成功连接到云平台！", Logger::Info);
    m_reconnectTimer->stop();

    // ========================================================
    // ⭐ 订阅云平台的下行通道
    // ========================================================
    QString subTopicC = QString("/sys/%1/%2/c/#").arg(m_gatewayPk, m_username);
    m_mqttClient->subscribe(QMqttTopicFilter(subTopicC));

    QString subTopicS = QString("/sys/%1/%2/s/#").arg(m_gatewayPk, m_username);
    m_mqttClient->subscribe(QMqttTopicFilter(subTopicS));

    // 初始化并激活子设备管理器
    SubDeviceManager::instance()->init(m_mqttClient, m_gatewayPk, m_username);

    // 启动网关心跳上报
    m_heartbeatTimer->start();
    onHeartbeatTimeout();

    // ========================================================
    // ⭐ 新增：判断是否是断线重连。如果是，则跳过注册直接发重连通知
    // ========================================================
    if (!m_isFirstConnection) {
        Logger::log("[CloudManager] 检测到断线重连，跳过全量注册，通知各模块上报最新状态以恢复在线...", Logger::Info);
        emit cloudReconnected(); // 发射全局信号，提醒各界面上传状态
        return;
    }

    // 设置标志位，接下来的连接就属于断线重连了
    m_isFirstConnection = false;

    // 清空上次可能残留的注册队列
    m_registerQueue.clear();

    // ========================================================
    // 1. 读取本地存储的【电表设备】并加入队列
    // ========================================================
    QSettings meterSettings("HUAPU", "MeterApp");
    QByteArray meterJsonData = meterSettings.value("DeviceList").toByteArray();

    if (!meterJsonData.isEmpty()) {
        QJsonArray arr = QJsonDocument::fromJson(meterJsonData).array();
        for (int i = 0; i < arr.size(); ++i) {
            QJsonObject obj = arr[i].toObject();
            QString devId = obj["id"].toString();
            int addr = obj["addr"].toInt();

            if (devId.isEmpty()) {
                if (addr == 0 || addr == 1) devId = "3B5D9FC341A";
                else devId = QString("HE_%1").arg(addr);
            }
            m_registerQueue.enqueue({devId, "homeEnergy"});
        }
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个电表设备，已加入注册队列").arg(arr.size()), Logger::Info);
    }

    // ========================================================
    // 2. 读取本地存储的【电源设备】并加入队列
    // ========================================================
    QSettings powerSettings("PowerMonitor", "ControlConfig");
    int powerCount = powerSettings.beginReadArray("DeviceList");
    int validPowerCount = 0;
    for (int i = 0; i < powerCount; ++i) {
        powerSettings.setArrayIndex(i);
        int addr = powerSettings.value("address", -1).toInt();
        QString devId = powerSettings.value("id", "").toString();
        if (addr != -1 && !devId.isEmpty()) {
            m_registerQueue.enqueue({devId, "power"});
            validPowerCount++;
        }
    }
    powerSettings.endArray();
    if (validPowerCount > 0) {
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个电源设备，已加入注册队列").arg(validPowerCount), Logger::Info);
    }

    // ========================================================
    // 3. 读取本地存储的【车检器设备】并加入队列
    // ========================================================
    QSettings carSettings("PowerMonitor", "CarDetectorConfig");
    int carCount = carSettings.beginReadArray("Devices");
    int validCarCount = 0;
    for (int i = 0; i < carCount; ++i) {
        carSettings.setArrayIndex(i);
        QString devId = carSettings.value("id", "").toString();
        if (!devId.isEmpty()) {
            m_registerQueue.enqueue({devId, "carDetector"});
            validCarCount++;
        }
    }
    carSettings.endArray();
    if (validCarCount > 0) {
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个车检器设备，已加入注册队列").arg(validCarCount), Logger::Info);
    }

    // ========================================================
    // 4. 读取本地存储的【单灯控制模块】并加入队列
    // ========================================================
    int totalLightsFound = 0;
    for (int moduleId = 1; moduleId <= 2; ++moduleId) {
        QSettings lightSettings("SmartCabinet", QString("SingleLightControl_%1").arg(moduleId));
        int deviceSize = lightSettings.beginReadArray("devices");
        for (int i = 0; i < deviceSize; ++i) {
            lightSettings.setArrayIndex(i);
            QString mac = lightSettings.value("id").toString().toUpper().trimmed();
            if (!mac.isEmpty()) {
                m_registerQueue.enqueue({mac, "light"});
                totalLightsFound++;
            }
        }
        lightSettings.endArray();
    }

    if (totalLightsFound > 0) {
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个单灯物理设备，已全部加入云端注册队列").arg(totalLightsFound), Logger::Info);
    }

    // ========================================================
    // 5. 读取本地存储的【光照变送器设备】并加入队列
    // ========================================================
    QSettings transmitterSettings("SmartCabinet", "LightTransmitterConfig");
    int transCount = transmitterSettings.beginReadArray("Devices");
    int validTransCount = 0;
    for (int i = 0; i < transCount; ++i) {
        transmitterSettings.setArrayIndex(i);
        QString devId = transmitterSettings.value("id", "").toString();
        if (!devId.isEmpty()) {
            m_registerQueue.enqueue({devId, "luxcsChange"});
            validTransCount++;
        }
    }
    transmitterSettings.endArray();
    if (validTransCount > 0) {
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个光照变送器设备，已加入注册队列").arg(validTransCount), Logger::Info);
    } else {
        Logger::log("[CloudManager] 当前无已注册的光照变送器(luxcsChange)子设备", Logger::Info);
    }

    // ========================================================
    // 6. 读取本地存储的【光传感器设备】并加入队列
    // ========================================================
    QSettings sensorSettings("HUAPU", "LightSensorConfig");
    int sensorCount = sensorSettings.beginReadArray("SensorDevices");
    int validSensorCount = 0;
    for (int i = 0; i < sensorCount; ++i) {
        sensorSettings.setArrayIndex(i);
        QString devId = sensorSettings.value("id", "").toString();
        if (!devId.isEmpty()) {
            m_registerQueue.enqueue({devId, "luxcs"});
            validSensorCount++;
        }
    }
    sensorSettings.endArray();
    if (validSensorCount > 0) {
        Logger::log(QString("[CloudManager] 发现本地存有 %1 个光传感器设备，已加入注册队列").arg(validSensorCount), Logger::Info);
    } else {
        Logger::log("[CloudManager] 当前无已注册的光传感器(luxcs)子设备", Logger::Info);
    }

    // ========================================================
    // 🚀 启动分批注册过程
    // ========================================================
    if (!m_registerQueue.isEmpty()) {
        Logger::log(QString("[CloudManager] 开始分批注册，共计等待注册设备数: %1").arg(m_registerQueue.size()), Logger::Info);
        m_registerTimer->start();
    }
}

void CloudManager::onDisconnected() {
    Logger::log("[CloudManager] ❌ 与云平台的连接已断开，准备重连...", Logger::Warning);

    // 停止正在进行的各种定时操作，并清空注册队列防止断网时继续发包
    m_heartbeatTimer->stop();
    m_registerTimer->stop();
    m_registerQueue.clear();

    if (!m_host.isEmpty() && !m_reconnectTimer->isActive()) {
        m_reconnectTimer->start();
    }
}

void CloudManager::onErrorChanged(QMqttClient::ClientError error) {
    if (error != QMqttClient::NoError) {
        Logger::log(QString("[CloudManager] MQTT 发生错误，错误码: %1").arg(static_cast<int>(error)), Logger::Error);
    }
}

void CloudManager::onReconnectTimeout() {
    if (m_host.isEmpty()) {
        m_reconnectTimer->stop();
        return;
    }

    if (m_mqttClient->state() == QMqttClient::Disconnected) {
        Logger::log("[CloudManager] 尝试重新连接云平台...", Logger::Info);
        m_mqttClient->connectToHost();
    }
}

void CloudManager::onHeartbeatTimeout() {
    if (m_mqttClient->state() == QMqttClient::Connected) {
        QJsonObject props;
        props["online"] = true;
        // 统一使用 m_username 作为网关 DN 汇报心跳
        SubDeviceManager::instance()->postPropertyEvent(m_username, "gateway", props);
    }
}

void CloudManager::processRegistrationQueue() {
    // 如果由于某种原因断开了连接，立即停止队列处理
    if (m_mqttClient->state() != QMqttClient::Connected) {
        m_registerTimer->stop();
        return;
    }

    // 每次拿取 10 个设备进行注册 (可根据需要调大或调小)
    int batchSize = 10;
    for (int i = 0; i < batchSize && !m_registerQueue.isEmpty(); ++i) {
        PendingDevice device = m_registerQueue.dequeue();
        SubDeviceManager::instance()->registerSubDevice(device.id, device.type);
    }

    // 队列清空时，停止定时器
    if (m_registerQueue.isEmpty()) {
        m_registerTimer->stop();
        Logger::log("[CloudManager] ✅ 所有子设备已成功分批发往云端注册完毕！", Logger::Info);
    }
}
