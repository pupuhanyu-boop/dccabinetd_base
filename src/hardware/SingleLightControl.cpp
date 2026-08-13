/**
 * @file SingleLightControl.cpp
 */

#include "SingleLightControl.h"
#include "CloudManager.h"
#include "Logger.h"
#include <QThread>
#include <QCoreApplication>
#include <QSerialPortInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QMutex>
#include <QWaitCondition>

// ================= 云端上报专用子线程 =================
struct CloudReportTask {
    QString mac;
    QJsonObject props;
    bool needRegister;
};

class CloudReportWorker : public QThread {
public:
    static CloudReportWorker& instance() {
        static CloudReportWorker worker;
        return worker;
    }

    void addReportTask(const QString& mac, const QJsonObject& props, bool needRegister) {
        QMutexLocker locker(&m_mutex);
        m_queue.enqueue({mac, props, needRegister});
        m_cond.wakeOne();
    }

    ~CloudReportWorker() {
        m_stop = true;
        m_cond.wakeAll();
        wait();
    }

protected:
    void run() override {
        while (!m_stop) {
            CloudReportTask task;
            {
                QMutexLocker locker(&m_mutex);
                if (m_queue.isEmpty()) {
                    m_cond.wait(&m_mutex);
                    if (m_stop) break;
                }
                if (!m_queue.isEmpty()) {
                    task = m_queue.dequeue();
                }
            }

            if (!task.mac.isEmpty()) {
                QMetaObject::invokeMethod(qApp, [task]() {
                    if (task.needRegister) {
                        SubDeviceManager::instance()->registerSubDevice(task.mac, "light");
                    }
                    SubDeviceManager::instance()->postPropertyEvent(task.mac, "light", task.props);
                });
                msleep(15);
            }
        }
    }

private:
    CloudReportWorker() : m_stop(false) { start(); }
    QMutex m_mutex;
    QWaitCondition m_cond;
    QQueue<CloudReportTask> m_queue;
    bool m_stop;
};
// ==============================================================

SingleLightControl::SingleLightControl(ModuleId moduleId, QObject *parent)
    : QObject(parent), m_moduleId(moduleId) {

    Logger::log(QString("==================== 单灯控制模块 %1 启动 ====================").arg(m_moduleId), Logger::Info);
    Logger::log(QString("[单灯控制 %1] 正在初始化单灯控制服务...").arg(m_moduleId), Logger::Info);

    m_settings = new QSettings("SmartCabinet", QString("SingleLightControl_%1").arg(m_moduleId), this);
    m_serial = new QSerialPort(this);
    Logger::log(QString("[单灯控制 %1] 配置管理器和串口对象已创建").arg(m_moduleId), Logger::Info);

    connect(m_serial, &QSerialPort::readyRead, this, &SingleLightControl::onReadyRead);

    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &SingleLightControl::pollDevices);

    m_reconnectTimer = new QTimer(this);
    connect(m_reconnectTimer, &QTimer::timeout, this, &SingleLightControl::maintainSerialConnection);

    QTimer *saveTimer = new QTimer(this);
    connect(saveTimer, &QTimer::timeout, this, &SingleLightControl::doSaveSettings);
    saveTimer->start(5000);
    Logger::log(QString("[单灯控制 %1] 自动保存定时器已启动 (间隔: 5000ms)").arg(m_moduleId), Logger::Info);

    QTimer *fullReportTimer = new QTimer(this);
    connect(fullReportTimer, &QTimer::timeout, this, [this]() {
        Logger::log(QString("[单灯控制 %1] ⏱️ 10分钟定时全量数据上报").arg(m_moduleId), Logger::Info);
        for (int j = 0; j < m_deviceList.size(); ++j) reportDeviceToCloud(m_deviceList[j]);
    });
    fullReportTimer->start(10 * 60 * 1000);
    Logger::log(QString("[单灯控制 %1] 全量上报定时器已启动 (间隔: 10分钟)").arg(m_moduleId), Logger::Info);

    m_queueTimer = new QTimer(this);
    connect(m_queueTimer, &QTimer::timeout, this, &SingleLightControl::processQueue);
    m_queueTimer->start(50);
    Logger::log(QString("[单灯控制 %1] 任务队列处理定时器已启动 (间隔: 50ms)").arg(m_moduleId), Logger::Info);

    connect(SubDeviceManager::instance(), &SubDeviceManager::propertySetRequested,
            this, &SingleLightControl::onPropertySetRequested);
    connect(CloudManager::instance(), &CloudManager::cloudReconnected,
            this, &SingleLightControl::onCloudReconnected);

    Logger::log(QString("[单灯控制 %1] 正在从本地加载设备配置...").arg(m_moduleId), Logger::Info);
    loadSettings();
    Logger::log(QString("[单灯控制 %1] 设备配置加载完成，当前设备数量: %2").arg(m_moduleId).arg(m_deviceList.size()), Logger::Info);
    
    maintainSerialConnection();
    m_reconnectTimer->start(3000);
    m_pollTimer->start(3000);
    Logger::log(QString("[单灯控制 %1] 串口重连和轮询定时器已启动").arg(m_moduleId), Logger::Info);

    QTimer::singleShot(5000, this, [this]() {
        Logger::log(QString("[单灯控制 %1] 启动后5秒延迟检查，正在验证所有设备状态...").arg(m_moduleId), Logger::Info);
        for (int i = 0; i < m_deviceList.size(); ++i) {
            checkStatusWithRetry(m_deviceList[i].id);
        }
    });
    
    Logger::log(QString("[单灯控制 %1] 单灯控制服务初始化完成！").arg(m_moduleId), Logger::Info);
    Logger::log("==========================================================", Logger::Info);
}

SingleLightControl::~SingleLightControl() {
    Logger::log(QString("==================== 单灯控制模块 %1 关闭 ====================").arg(m_moduleId), Logger::Info);
    Logger::log(QString("[单灯控制 %1] 正在保存设备数据到本地...").arg(m_moduleId), Logger::Info);
    doSaveSettings();
    Logger::log(QString("[单灯控制 %1] 设备数据保存完成").arg(m_moduleId), Logger::Info);
    
    if (m_serial && m_serial->isOpen()) {
        Logger::log(QString("[单灯控制 %1] 关闭串口: %2").arg(m_moduleId).arg(m_serial->portName()), Logger::Info);
        m_serial->close();
    }
    
    Logger::log(QString("[单灯控制 %1] 单灯控制服务已安全关闭").arg(m_moduleId), Logger::Info);
    Logger::log("==========================================================", Logger::Info);
}

QSerialPort* SingleLightControl::getSharedSerialPort() const {
    if (m_serial && m_serial->isOpen()) return m_serial;
    return nullptr;
}

qint64 SingleLightControl::sendSerialData(const QByteArray &data) {
    if (m_serial && m_serial->isOpen()) {
        return m_serial->write(data);
    }
    return -1;
}

void SingleLightControl::sendExternalCommand(const QString &mac, int validLen, const QString &innerCmd) {
    sendCommand(mac, validLen, innerCmd);
}

// ================= 指令控制 API (供指令解析系统调用) =================

void SingleLightControl::cmdShowDeviceList() {
    if (m_deviceList.isEmpty()) {
        emit operationMessage("当前没有已保存的灯具设备。", false);
        return;
    }
    QStringList info;
    info << QString("========================================");
    info << QString("当前模块共保存了 %1 个设备：").arg(m_deviceList.size());
    for (int i = 0; i < m_deviceList.size(); ++i) {
        const auto& dev = m_deviceList[i];
        info << QString(" %1. MAC: %2 \t [%3] \t (开关:%4 亮度:%5%)")
                    .arg(i+1, 2, 10, QChar('0')).arg(dev.id).arg(dev.online ? "🟢 在线" : "🔴 离线")
                    .arg(dev.sw == 1 ? "开" : "关").arg(dev.dim);
    }
    info << QString("========================================");
    emit operationMessage(info.join("\n"), false);
}

void SingleLightControl::cmdShowDeviceInfo(const QString &mac) {
    QString safeMac = mac.toUpper().trimmed();
    for (int i = 0; i < m_deviceList.size(); ++i) {
        if (m_deviceList[i].id == safeMac) {
            const auto& dev = m_deviceList[i];
            QStringList info;
            info << QString("========== 设备 %1 详细参数 ==========").arg(dev.id)
                 << QString("网络状态: \t%1").arg(dev.online ? "🟢 在线" : "🔴 离线")
                 << QString("开关状态: \t%1").arg(dev.sw == 1 ? "开" : "关")
                 << QString("当前亮度: \t%1%").arg(dev.dim)
                 << QString("电参数: \t电压 %1 V, 电流 %2 A, 功率 %3 W").arg(dev.voltage).arg(dev.current).arg(dev.power)
                 << QString("设备温度: \t%1 ℃").arg(dev.temperature)
                 << QString("人感/雷达: \t%1").arg(dev.human_sw ? "开启" : "关闭")
                 << QString("一段配置: \t亮度 %1%, 持续时间 %2s").arg(dev.first_bright).arg(dev.first_time)
                 << QString("二段配置: \t亮度 %1%, 持续时间 %2s").arg(dev.second_bright).arg(dev.second_time)
                 << QString("==============================================");
            emit operationMessage(info.join("\n"), false);
            return;
        }
    }
    emit operationMessage(QString("未找到设备 %1，请检查 MAC 地址是否输入正确。").arg(safeMac), true);
}

void SingleLightControl::cmdControlLight(const QString &mac, int sw, int dim) {
    QString safeMac = mac.toUpper();
    int targetDim = (sw == 1 && dim == 0) ? 80 : dim; // 默认亮度补偿
    QString inner = QString("#W1C%1%2@").arg(sw).arg(targetDim, 2, 10, QChar('0'));
    executeCommandWithRepeat(safeMac, 8, inner, Priority_UI);
}

void SingleLightControl::cmdConfigSensor(const QString &mac, bool human_sw, int b1, int t1, int b2, int t2) {
    QString safeMac = mac.toUpper();
    QString inner = QString("#W1B%1%2%3%4%5@").arg(human_sw ? "1":"0")
                        .arg(b1, 2, 10, QChar('0'))
                        .arg(t1, 3, 10, QChar('0'))
                        .arg(b2, 2, 10, QChar('0'))
                        .arg(t2, 3, 10, QChar('0'));
    executeCommandWithRepeat(safeMac, 16, inner, Priority_UI);
}

void SingleLightControl::cmdGroupSensorOff() {
    QString inner = "#W1B09003020030@";
    executeCommandWithRepeat("FFFFFFFFFFFF", 16, inner, Priority_UI);
    for (int i = 0; i < m_deviceList.size(); ++i) {
        if (m_deviceList[i].online) {
            m_deviceList[i].human_sw = false;
            m_deviceList[i].first_bright = 90;
            m_deviceList[i].first_time = 30;
            m_deviceList[i].second_bright = 20;
            m_deviceList[i].second_time = 30;
            emit deviceStatusUpdated(m_deviceList[i].id);
            reportDeviceToCloud(m_deviceList[i]);
        }
    }
    saveSettings();
    emit operationMessage("群关人感指令已下发", false);
}

void SingleLightControl::cmdBroadcastControl(int sw, int dim) {
    int actualSw = (sw == 1 && dim == 0) ? 0 : sw;
    int actualDim = (actualSw == 0) ? 0 : dim;
    QString inner = QString("#B1C%1%2@").arg(actualSw).arg(actualDim, 2, 10, QChar('0'));
    executeCommandWithRepeat("FFFFFFFFFFFF", 8, inner, Priority_UI);
    for (int i = 0; i < m_deviceList.size(); ++i) {
        m_deviceList[i].sw = actualSw;
        m_deviceList[i].dim = actualDim;
        emit deviceStatusUpdated(m_deviceList[i].id);
        reportDeviceToCloud(m_deviceList[i]);
    }
    saveSettings();
    emit operationMessage("广播控制指令已下发", false);
}

void SingleLightControl::cmdAddDevice(const QString &mac) {
    QString safeMac = mac.toUpper().trimmed();
    if(safeMac.isEmpty()) return;

    for(const auto &dev : m_deviceList) {
        if(dev.id == safeMac) {
            emit operationMessage("设备已存在，请勿重复添加", true);
            return;
        }
    }

    DeviceData d;
    d.id = safeMac;
    d.online = false;
    d.lastResponseTime = QDateTime::fromMSecsSinceEpoch(0);
    m_deviceList.prepend(d);
    saveSettings();

    SubDeviceManager::instance()->registerSubDevice(d.id, "light");
    reportDeviceToCloud(m_deviceList.first());
    checkStatusWithRetry(safeMac);
    emit operationMessage(QString("设备 %1 添加成功并下发首次查询").arg(safeMac), false);
}

void SingleLightControl::cmdDeleteDevice(const QString &mac) {
    QString safeMac = mac.toUpper().trimmed();
    int idx = -1;
    for (int i = 0; i < m_deviceList.size(); ++i) {
        if (m_deviceList[i].id == safeMac) {
            idx = i;
            break;
        }
    }

    if (idx != -1) {
        SubDeviceManager::instance()->deregisterSubDevice(safeMac);
        m_deviceList.removeAt(idx);
        saveSettings();
        emit operationMessage(QString("设备 %1 删除成功").arg(safeMac), false);
    } else {
        emit operationMessage(QString("未找到设备 %1").arg(safeMac), true);
    }
}

void SingleLightControl::cmdStartNetworking(bool isAuto) {
    if(m_serial && m_serial->isOpen()) {
        QString cmd = "AT+TOPOINFO=1,500\r\n";
        Logger::log(QString("[单灯控制 %1] 📤 TX | 组网指令 | %2").arg(m_moduleId).arg(cmd.trimmed()), Logger::Tx);
        m_serial->write(cmd.toUtf8());
        this->setProperty("allow_auto_add", true);

        qint64 topoStartTime = QDateTime::currentMSecsSinceEpoch();

        // ⭐ 新增：处理 3 分钟超时并反馈结果
        QTimer::singleShot(180000, this, [this, topoStartTime, isAuto](){
            this->setProperty("allow_auto_add", false);
            bool changed = false;

            int responseCount = 0;
            QStringList respondedMacs;

            for (int i = 0; i < m_deviceList.size(); ++i) {
                // 判断在这个三分钟周期内，有没有更新过通讯时间
                if (m_deviceList[i].lastResponseTime.toMSecsSinceEpoch() >= topoStartTime) {
                    responseCount++;
                    if (respondedMacs.size() < 500) { // 限制最多存储500个输出
                        respondedMacs.append(m_deviceList[i].id);
                    }
                }

                // 强制将扫描前在线、但本次扫描没回复的设备踢下线
                if (m_deviceList[i].lastResponseTime.toMSecsSinceEpoch() < topoStartTime && m_deviceList[i].online) {
                    m_deviceList[i].online = false;
                    m_deviceList[i].failCount = 3;
                    emit deviceStatusUpdated(m_deviceList[i].id);
                    changed = true;
                    Logger::log(QString("🚨🚨 [诊断] 组网扫描超时: 设备 [%1] 强制离线").arg(m_deviceList[i].id), Logger::Warning);
                }
            }
            if (changed) saveSettings();

            // 主动向终端发送通知
            if (!isAuto) {
                if (responseCount > 0) {
                    QString msg = QString("\n✅ 组网检索(3分钟)结束！\n本次共收到 %1 个设备回复，设备列表如下：\n%2%3")
                                      .arg(responseCount)
                                      .arg(respondedMacs.join(", "))
                                      .arg(responseCount >= 500 ? " ... (受限仅显示前500个)" : "");
                    emit operationMessage(msg, false);
                } else {
                    emit operationMessage("\n❌ 组网检索(3分钟)结束！\n未收到任何设备的回复，请检查 PLC 模块供电或通信线路！", true);
                }
            }
        });

        for (int i = 0; i < m_deviceList.size(); ++i) {
            m_deviceList[i].online = true;
            m_deviceList[i].failCount = 0;
            emit deviceStatusUpdated(m_deviceList[i].id);
        }
        saveSettings();

        if (!isAuto) emit operationMessage("组网检索指令已下发，请耐心等待 3 分钟...", false);
    } else {
        if (!isAuto) emit operationMessage("串口未打开，无法下发组网指令！", true);
    }
}

void SingleLightControl::cmdAddWhitelist(const QStringList &macs) {
    if (macs.isEmpty()) return;
    QString macStr = macs.join(",");
    QString cmd = QString("AT+WHADD=%1,%2\r\n").arg(macs.size()).arg(macStr);
    Logger::log(QString("[单灯控制] 📤 TX 白名单添加 | %1").arg(cmd.trimmed()), Logger::Tx);
    m_serial->write(cmd.toUtf8());
    m_whitelistOpState = Op_Adding;
}

void SingleLightControl::cmdDeleteWhitelist(const QStringList &macs) {
    if (macs.isEmpty()) return;
    QString macStr = macs.join(",");
    QString cmd = QString("AT+WHDEL=%1,%2\r\n").arg(macs.size()).arg(macStr);
    Logger::log(QString("[单灯控制] 📤 TX 白名单删除 | %1").arg(cmd.trimmed()), Logger::Tx);
    m_serial->write(cmd.toUtf8());
    m_whitelistOpState = Op_Deleting;
}

void SingleLightControl::cmdQueryWhitelist() {
    m_whitelistMacs.clear();
    m_queryingWhitelist = true;
    QString cmd = "AT+WHINFO=0,170\r\n";
    Logger::log(QString("[单灯控制] 📤 TX 白名单查询 | %1").arg(cmd.trimmed()), Logger::Tx);
    m_serial->write(cmd.toUtf8());
}

// ================= 系统生命周期与队列控制 =================

void SingleLightControl::onCloudReconnected() {
    for (int i = 0; i < m_deviceList.size(); ++i) {
        auto &dev = m_deviceList[i];
        SubDeviceManager::instance()->registerSubDevice(dev.id, "light");
        if (dev.online) reportDeviceToCloud(dev);
        else {
            dev.failCount = 0;
            checkStatusWithRetry(dev.id);
        }
    }
}

void SingleLightControl::enqueueTask(const QueueTask& task) {
    if (task.priority == Priority_UI) {
        removeDuplicateTasks(m_uiQueue, task);
        m_uiQueue.enqueue(task);
    } else if (task.priority == Priority_Platform) {
        removeDuplicateTasks(m_platformQueue, task);
        m_platformQueue.enqueue(task);
    } else if (task.priority == Priority_Poll) {
        removeDuplicateTasks(m_pollQueue, task);
        m_pollQueue.enqueue(task);
    }
}

void SingleLightControl::removeDuplicateTasks(QQueue<QueueTask>& q, const QueueTask& t) {
    for (int i = 0; i < q.size(); ++i) {
        if (q[i].mac == t.mac && q[i].type == t.type) {
            q.removeAt(i);
            i--;
        }
    }
}

void SingleLightControl::processQueue() {
    if (!m_serial || !m_serial->isOpen()) return;

    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<QString> timeoutMacs;
    for (auto it = m_pendingTasks.begin(); it != m_pendingTasks.end(); ++it) {
        if (now - it.value().sendTime >= 500) timeoutMacs.append(it.key());
    }

    for (const QString& mac : timeoutMacs) {
        PendingTask pt = m_pendingTasks.take(mac);

        if (pt.task.type == Task_Query && pt.task.priority == Priority_Poll) {
            for (int i = 0; i < m_deviceList.size(); ++i) {
                if (m_deviceList[i].id == mac) {
                    m_deviceList[i].failCount++;
                    if (m_deviceList[i].failCount >= 3 && m_deviceList[i].online) {
                        m_deviceList[i].online = false;
                        emit deviceStatusUpdated(mac);
                        Logger::log(QString("❌ [假离线] 设备MAC [%1] 轮询超时断联").arg(mac), Logger::Warning);
                    }
                    break;
                }
            }
        }

        pt.task.retries++;
        if (pt.task.retries < pt.task.maxRetries) {
            enqueueTask(pt.task);
        } else {
            if (pt.task.type == Task_Query && pt.task.priority == Priority_UI) {
                for (int i = 0; i < m_deviceList.size(); ++i) {
                    if (m_deviceList[i].id == mac) {
                        m_deviceList[i].failCount++;
                        if (m_deviceList[i].failCount >= 3 && m_deviceList[i].online) {
                            m_deviceList[i].online = false;
                            emit deviceStatusUpdated(mac);
                            Logger::log(QString("❌ [彻底断联] 设备MAC [%1] 连续3次手动操作无响应").arg(mac), Logger::Warning);
                        }
                        break;
                    }
                }
            }
        }
    }

    if (m_pendingTasks.size() >= 1) return;

    QueueTask nextTask;
    bool hasTask = false;

    if (!m_uiQueue.isEmpty()) { nextTask = m_uiQueue.dequeue(); hasTask = true; }
    else if (!m_platformQueue.isEmpty()) { nextTask = m_platformQueue.dequeue(); hasTask = true; }
    else if (!m_pollQueue.isEmpty()) { nextTask = m_pollQueue.dequeue(); hasTask = true; }

    if (hasTask) {
        PendingTask pt; pt.task = nextTask; pt.sendTime = now;
        m_pendingTasks[nextTask.mac] = pt;
        sendCommand(nextTask.mac, nextTask.cmdLen, nextTask.innerCmd);
    }
}

void SingleLightControl::checkStatusWithRetry(const QString &mac) {
    QString safeMac = mac.toUpper();
    if (!m_serial || !m_serial->isOpen()) {
        for (int i = 0; i < m_deviceList.size(); ++i) {
            if (m_deviceList[i].id == safeMac) {
                m_deviceList[i].failCount++;
                if (m_deviceList[i].failCount >= 3 && m_deviceList[i].online) {
                    m_deviceList[i].online = false;
                    emit deviceStatusUpdated(safeMac);
                }
                break;
            }
        }
        return;
    }

    QueueTask t;
    t.mac = safeMac; t.cmdLen = 5; t.innerCmd = "#R1A@";
    t.type = Task_Query; t.priority = Priority_UI;
    t.maxRetries = 3; t.retries = 0;
    enqueueTask(t);
}

void SingleLightControl::executeCommandWithRepeat(const QString &mac, int validLen, const QString &innerCmd, TaskPriority priority) {
    QString safeMac = mac.toUpper();
    if (safeMac == "FFFFFFFFFFFF") {
        if (m_repeatTimers.contains("FFFFFFFFFFFF") && m_repeatTimers["FFFFFFFFFFFF"]) {
            m_repeatTimers["FFFFFFFFFFFF"]->stop();
            m_repeatTimers["FFFFFFFFFFFF"]->deleteLater();
            m_repeatTimers.remove("FFFFFFFFFFFF");
        }

        sendCommand(safeMac, validLen, innerCmd);
        QTimer *taskTimer = new QTimer(this);
        taskTimer->setProperty("mac", safeMac);
        taskTimer->setProperty("len", validLen);
        taskTimer->setProperty("cmd", innerCmd);
        taskTimer->setProperty("longRetry", 0);
        taskTimer->setInterval(2000);

        connect(taskTimer, &QTimer::timeout, this, [this, taskTimer]() {
            QString m = taskTimer->property("mac").toString();
            int l = taskTimer->property("len").toInt();
            QString c = taskTimer->property("cmd").toString();
            int lr = taskTimer->property("longRetry").toInt();

            if (lr >= 3) {
                taskTimer->stop();
                m_repeatTimers.remove(m);
                taskTimer->deleteLater();
                return;
            }
            sendCommand(m, l, c);
            taskTimer->setProperty("longRetry", lr + 1);
        });
        taskTimer->start();
        m_repeatTimers["FFFFFFFFFFFF"] = taskTimer;
        return;
    }

    QueueTask t;
    t.mac = safeMac; t.cmdLen = validLen; t.innerCmd = innerCmd;
    t.priority = priority; t.maxRetries = 3; t.retries = 0;
    if (innerCmd.startsWith("#W1C") && innerCmd.length() >= 7) {
        t.type = Task_Control;
        t.targetSw = innerCmd.mid(4, 1).toInt();
        t.targetDim = innerCmd.mid(5, 2).toInt();
    } else {
        t.type = Task_SensorConfig; t.targetSw = 0; t.targetDim = 0;
    }
    enqueueTask(t);
}

void SingleLightControl::onPropertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId) {
    int targetIdx = -1;
    for (int i = 0; i < m_deviceList.size(); ++i) {
        if (m_deviceList[i].id.toLower() == deviceName.toLower()) { targetIdx = i; break; }
    }
    if (targetIdx == -1) return;

    DeviceData &dev = m_deviceList[targetIdx];
    bool hasControl = false; bool hasSensorControl = false;
    QString innerCmd;
    int expectedSw = dev.sw; int expectedDim = dev.dim;

    if (params.contains("swStatus")) {
        QJsonValue jv = params.value("swStatus");
        expectedSw = (jv.isString() ? (jv.toString() == "1" || jv.toString().toLower() == "true") : jv.toInt() != 0) ? 1 : 0;
        if (expectedSw == 1) {
            expectedDim = (dev.dim > 0) ? dev.dim : 80;
            innerCmd = QString("#W1C1%1@").arg(expectedDim, 2, 10, QChar('0'));
        } else innerCmd = "#W1C000@";
        hasControl = true;
    }

    if (params.contains("slValue")) {
        QJsonValue jv = params.value("slValue");
        int parsedDim = jv.isString() ? jv.toString().toInt() : jv.toInt();
        expectedDim = qBound(0, parsedDim, 99);
        if (expectedDim == 0) { expectedSw = 0; innerCmd = "#W1C000@"; }
        else { expectedSw = 1; innerCmd = QString("#W1C1%1@").arg(expectedDim, 2, 10, QChar('0')); }
        hasControl = true;
    }

    if (params.contains("switch_status")) {
        QJsonValue jv = params.value("switch_status");
        dev.human_sw = jv.isString() ? (jv.toString() == "1" || jv.toString().toLower() == "true") : (jv.toBool() || jv.toInt() != 0);
        hasSensorControl = true;
    }

    auto extractInt = [](const QJsonObject& obj, const QString& key, int defaultVal) -> int {
        if (!obj.contains(key)) return defaultVal;
        QJsonValue v = obj.value(key); return v.isString() ? v.toString().toInt() : v.toInt();
    };

    if (params.contains("first_stage_brightness")) { dev.first_bright = qBound(0, extractInt(params, "first_stage_brightness", dev.first_bright), 99); hasSensorControl = true; }
    if (params.contains("first_stage_time")) { dev.first_time = qBound(0, extractInt(params, "first_stage_time", dev.first_time), 999); hasSensorControl = true; }
    if (params.contains("second_stage_brightness")) { dev.second_bright = qBound(0, extractInt(params, "second_stage_brightness", dev.second_bright), 99); hasSensorControl = true; }
    if (params.contains("second_stage_time")) { dev.second_time = qBound(0, extractInt(params, "second_stage_time", dev.second_time), 999); hasSensorControl = true; }

    if (hasControl && !innerCmd.isEmpty()) executeCommandWithRepeat(dev.id, 8, innerCmd, Priority_Platform);
    if (hasSensorControl) {
        QString sensorCmd = QString("#W1B%1%2%3%4%5@").arg(dev.human_sw ? "1" : "0").arg(dev.first_bright, 2, 10, QChar('0')).arg(dev.first_time, 3, 10, QChar('0')).arg(dev.second_bright, 2, 10, QChar('0')).arg(dev.second_time, 3, 10, QChar('0'));
        executeCommandWithRepeat(dev.id, 16, sensorCmd, Priority_Platform);
    }
    SubDeviceManager::instance()->replyPropertySet(productKey, deviceName, msgId, 0);
}

void SingleLightControl::reportDeviceToCloud(DeviceData &dev) {
    if (dev.id.isEmpty() || dev.id.startsWith("MOCK") || !dev.online) return;
    QJsonObject props;
    props["swStatus"] = dev.sw; props["slValue"] = dev.dim;
    props["power"] = (dev.power == "--" || dev.power.isEmpty()) ? 0.0 : dev.power.toDouble();
    props["temperature"] = (dev.temperature == "--" || dev.temperature.isEmpty()) ? 0.0 : dev.temperature.toDouble();
    props["voltage"] = (dev.voltage == "--" || dev.voltage.isEmpty()) ? 0.0 : dev.voltage.toDouble();
    props["current"] = (dev.current == "--" || dev.current.isEmpty()) ? 0.0 : dev.current.toDouble();
    props["switch_status"] = dev.human_sw ? 1 : 0;
    props["first_stage_brightness"] = dev.first_bright; props["first_stage_time"] = dev.first_time;
    props["second_stage_brightness"] = dev.second_bright; props["second_stage_time"] = dev.second_time;

    bool needRegister = false;
    if (dev.lastCloudRegTime == 0) { needRegister = true; dev.lastCloudRegTime = QDateTime::currentMSecsSinceEpoch(); }
    CloudReportWorker::instance().addReportTask(dev.id, props, needRegister);
}

void SingleLightControl::maintainSerialConnection() {
    QSettings configSettings("HUAPU", "DC_Cabinet");
    QString portName = configSettings.value(QString("light%1/port").arg(m_moduleId)).toString();
    if (portName.isEmpty() || portName == "未设置") {
        if (m_serial->isOpen()) m_serial->close();
        return;
    }

    if (m_serial->isOpen() && m_serial->portName() != portName) m_serial->close();

    if (!m_serial->isOpen()) {
        m_serial->setPortName(portName);
        m_serial->setBaudRate(configSettings.value(QString("light%1/baud").arg(m_moduleId), 115200).toInt());
        if (m_serial->open(QIODevice::ReadWrite)) {
            m_serial->clearError();
            Logger::log(QString("[单灯控制] 串口连接成功: %1").arg(portName), Logger::Info);
        }
    }
}

void SingleLightControl::sendCommand(const QString &mac, int validLen, const QString &innerCmd) {
    if (!m_serial || !m_serial->isOpen()) return;
    QString fullCmd = QString("AT+SEND=%1,%2,%3\r\n").arg(mac).arg(validLen).arg(innerCmd);
    m_serial->write(fullCmd.toUtf8());
}

void SingleLightControl::onReadyRead() {
    if (!m_serial) return;
    m_rxBuffer.append(m_serial->readAll());
    while (m_rxBuffer.contains('\n') || m_rxBuffer.contains('@')) {
        int idxN = m_rxBuffer.indexOf('\n'); int idxA = m_rxBuffer.indexOf('@');
        int endIdx = (idxN != -1 && idxA != -1) ? qMin(idxN, idxA) : (idxN != -1 ? idxN : idxA);
        QString line = QString::fromUtf8(m_rxBuffer.left(endIdx + 1)).trimmed();
        m_rxBuffer.remove(0, endIdx + 1);
        if (!line.isEmpty()) handleResponse(line);
    }
}

void SingleLightControl::handleResponse(const QString &data) {
    emit serialDataReceived(data);
    bool wasPollQuery = false;

    auto clearPendingTaskAndCommit = [&](const QString &resolvedMac) {
        if (m_pendingTasks.contains(resolvedMac)) {
            PendingTask pt = m_pendingTasks.take(resolvedMac);
            if (pt.task.type == Task_Query && pt.task.priority == Priority_Poll) wasPollQuery = true;
            for (int i = 0; i < m_deviceList.size(); ++i) {
                if (m_deviceList[i].id == resolvedMac) {
                    if (pt.task.type == Task_Control) {
                        m_deviceList[i].sw = pt.task.targetSw;
                        m_deviceList[i].dim = pt.task.targetDim;
                        emit deviceStatusUpdated(resolvedMac);
                        reportDeviceToCloud(m_deviceList[i]);
                        saveSettings();
                    }
                    break;
                }
            }
        }
    };

    // 白名单解析逻辑
    if (m_queryingWhitelist) {
        QString upperTrimmed = data.trimmed().toUpper();
        if (upperTrimmed.startsWith("+WHINFO:")) {
            QString mac = data.trimmed().section(':', 1, 1).toUpper().remove("+OK").remove("OK").remove(",").trimmed();
            if (!mac.isEmpty() && QRegularExpression("^[0-9A-F]+$").match(mac).hasMatch() && !m_whitelistMacs.contains(mac)) m_whitelistMacs.append(mac);
        } else if (upperTrimmed.startsWith("+OK=")) {
            QString mac = data.trimmed().section('=', 1, 1).section(',', 0, 0).toUpper().remove("+OK").remove("OK").trimmed();
            if (!mac.isEmpty() && QRegularExpression("^[0-9A-F]+$").match(mac).hasMatch() && !m_whitelistMacs.contains(mac)) m_whitelistMacs.append(mac);
        } else if (upperTrimmed == "OK" || upperTrimmed == "+OK") {
            m_queryingWhitelist = false;
            emit whitelistQueried(m_whitelistMacs);
            return;
        } else if (upperTrimmed == "ERROR") {
            m_queryingWhitelist = false;
            emit operationMessage("查询白名单失败", true);
            return;
        }
        return;
    }

    if (m_whitelistOpState != Op_Idle) {
        QString trimmed = data.trimmed().toUpper();
        if (trimmed == "OK" || trimmed == "+OK") {
            emit operationMessage(m_whitelistOpState == Op_Adding ? "白名单添加成功" : "白名单删除成功", false);
            m_whitelistOpState = Op_Idle;
        } else if (trimmed == "ERROR" || trimmed.startsWith("+ERR=")) {
            emit operationMessage(m_whitelistOpState == Op_Adding ? "白名单添加失败" : "白名单删除失败", true);
            m_whitelistOpState = Op_Idle;
        }
        return;
    }

    QString ackMac;
    QString lowerData = data.toLower().trimmed();
    if (lowerData.startsWith("+ok=")) ackMac = data.section('=', 1, 1).section(',', 0, 0).toUpper().trimmed();
    else if (data.startsWith("#") && data.contains(",WR,")) ackMac = data.section('#', 1).section(',', 0, 0).toUpper().trimmed();
    else if (lowerData == "+ok" || lowerData == "ok") {
        if (!m_pendingTasks.isEmpty()) ackMac = m_pendingTasks.firstKey();
    }

    if (!ackMac.isEmpty()) {
        if (QRegularExpression("^[0-9A-F]+$").match(ackMac).hasMatch()) {
            bool exists = false;
            for (int i = 0; i < m_deviceList.size(); ++i) {
                if (m_deviceList[i].id == ackMac) {
                    exists = true;
                    m_deviceList[i].lastResponseTime = QDateTime::currentDateTime();
                    m_deviceList[i].failCount = 0;
                    if (!m_deviceList[i].online) {
                        m_deviceList[i].online = true;
                        emit deviceStatusUpdated(ackMac);
                        reportDeviceToCloud(m_deviceList[i]);
                        saveSettings();
                    }
                    break;
                }
            }
            clearPendingTaskAndCommit(ackMac);

            if (!exists && this->property("allow_auto_add").toBool()) {
                DeviceData d; d.id = ackMac; d.online = true; d.lastResponseTime = QDateTime::currentDateTime();
                m_deviceList.append(d);
                SubDeviceManager::instance()->registerSubDevice(d.id, "light");
                reportDeviceToCloud(m_deviceList.last());
                QTimer::singleShot(500 + (m_deviceList.size() * 100), this, [this, ackMac]() { checkStatusWithRetry(ackMac); });
                saveSettings();
            }
        }
    }

    if (data.contains(",RR,")) {
        QStringList f = data.section('#', 1).section('@', 0, 0).split(',');
        if (f.size() >= 15) {
            QString mac = f[0].toUpper();
            clearPendingTaskAndCommit(mac);
            for (int i = 0; i < m_deviceList.size(); ++i) {
                if (m_deviceList[i].id == mac) {
                    auto &dev = m_deviceList[i];
                    dev.online = true; dev.failCount = 0; dev.lastResponseTime = QDateTime::currentDateTime();
                    dev.sw = f[3].toInt(); dev.dim = f[4].toInt(); dev.temperature = f[5];
                    dev.voltage = f[7]; dev.current = f[8]; dev.power = f[9];
                    dev.human_sw = (f[10].toInt() == 1); dev.first_bright = f[11].toInt();
                    dev.first_time = f[12].toInt(); dev.second_bright = f[13].toInt(); dev.second_time = f[14].toInt();
                    emit deviceStatusUpdated(mac);

                    if (dev.sw == 1 && dev.dim > 10 && dev.power.toDouble() < 15.0) {
                        executeCommandWithRepeat(dev.id, 8, QString("#W1C1%1@").arg(dev.dim, 2, 10, QChar('0')), Priority_UI);
                    } else if (dev.sw == 0 && dev.power.toDouble() > 1.0) {
                        executeCommandWithRepeat(dev.id, 8, "#W1C000@", Priority_UI);
                    }
                    if (!wasPollQuery) reportDeviceToCloud(dev);
                    break;
                }
            }
        }
    }
}

void SingleLightControl::pollDevices() {
    if (m_deviceList.isEmpty()) { m_pollIndex = 0; return; }
    if (m_pollIndex >= m_deviceList.size()) m_pollIndex = 0;

    int i = m_pollIndex++;
    if (!m_serial || !m_serial->isOpen()) {
        m_deviceList[i].failCount++;
        if (m_deviceList[i].failCount >= 3 && m_deviceList[i].online) {
            m_deviceList[i].online = false;
            emit deviceStatusUpdated(m_deviceList[i].id);
        }
    } else {
        QueueTask t; t.mac = m_deviceList[i].id; t.cmdLen = 5; t.innerCmd = "#R1A@";
        t.type = Task_Query; t.priority = Priority_Poll; t.maxRetries = 1; t.retries = 0;
        enqueueTask(t);
    }
}

void SingleLightControl::executeAutoLinkage(int sw, int dim) {
    if (!m_serial || !m_serial->isOpen()) return;
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (this->property("last_linkage_sw").toInt() == sw && this->property("last_linkage_dim").toInt() == dim && (now - this->property("last_linkage_time").toLongLong() < 60000)) return;

    this->setProperty("last_linkage_sw", sw); this->setProperty("last_linkage_dim", dim); this->setProperty("last_linkage_time", now);
    int actualSw = (sw == 1 && dim == 0) ? 0 : sw; int actualDim = (actualSw == 0) ? 0 : dim;
    executeCommandWithRepeat("FFFFFFFFFFFF", 8, QString("#B1C%1%2@").arg(actualSw).arg(actualDim, 2, 10, QChar('0')), Priority_Platform);

    for (int i = 0; i < m_deviceList.size(); ++i) {
        m_deviceList[i].sw = actualSw; m_deviceList[i].dim = dim;
        emit deviceStatusUpdated(m_deviceList[i].id);
        reportDeviceToCloud(m_deviceList[i]);
    }
    saveSettings();
}

void SingleLightControl::externalControlAll(int sw, int dim) { executeAutoLinkage(sw, dim); }

void SingleLightControl::loadSettings() {
    int size = m_settings->beginReadArray("devices");
    m_deviceList.clear();
    for (int i = 0; i < size; ++i) {
        m_settings->setArrayIndex(i);
        DeviceData d;
        d.id = m_settings->value("id").toString().toUpper();
        d.human_sw = m_settings->value("h_sw").toBool();
        d.first_bright = m_settings->value("b1").toInt(); d.first_time = m_settings->value("t1").toInt();
        d.second_bright = m_settings->value("b2").toInt(); d.second_time = m_settings->value("t2").toInt();
        d.sw = m_settings->value("sw", 0).toInt(); d.dim = m_settings->value("dim", 0).toInt();
        d.online = m_settings->value("online", false).toBool(); d.selected = m_settings->value("selected", false).toBool();
        d.lastResponseTime = QDateTime::fromMSecsSinceEpoch(0);
        m_deviceList.append(d);
    }
    m_settings->endArray();
    for (auto &dev : m_deviceList) {
        SubDeviceManager::instance()->registerSubDevice(dev.id, "light");
        reportDeviceToCloud(dev);
    }
}

void SingleLightControl::saveSettings() { m_needSave = true; }

void SingleLightControl::doSaveSettings() {
    if (!m_needSave) return;
    m_needSave = false;
    m_settings->beginGroup("devices"); m_settings->remove(""); m_settings->endGroup();
    m_settings->beginWriteArray("devices", m_deviceList.size());
    for (int i = 0; i < m_deviceList.size(); ++i) {
        m_settings->setArrayIndex(i);
        m_settings->setValue("id", m_deviceList[i].id); m_settings->setValue("h_sw", m_deviceList[i].human_sw);
        m_settings->setValue("b1", m_deviceList[i].first_bright); m_settings->setValue("t1", m_deviceList[i].first_time);
        m_settings->setValue("b2", m_deviceList[i].second_bright); m_settings->setValue("t2", m_deviceList[i].second_time);
        m_settings->setValue("sw", m_deviceList[i].sw); m_settings->setValue("dim", m_deviceList[i].dim);
        m_settings->setValue("online", m_deviceList[i].online); m_settings->setValue("selected", m_deviceList[i].selected);
    }
    m_settings->endArray(); m_settings->sync();
}