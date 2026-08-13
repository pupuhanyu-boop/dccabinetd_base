/**
 * @file PowerService.cpp
 * @brief 电源模块后台控制服务实现
 */

#include "PowerService.h"
#include "CloudManager.h"
#include "Logger.h"
#include <QDebug>
#include <QtEndian>
#include <cmath>
#include <QJsonDocument>

PowerService* PowerService::instance = nullptr;
static QSet<int> s_manualShutdownAddresses;

// NXR 协议相关寄存器定义
static const uint16_t REG_POWER_CTRL         = 0x0030;
static const uint16_t REG_MODULE_TEMP        = 0x0004;
static const uint16_t REG_VOLT_PHASE_A       = 0x000C;
static const uint16_t REG_VOLT_PHASE_B       = 0x000D;
static const uint16_t REG_VOLT_PHASE_C       = 0x000E;
static const uint16_t REG_RATED_POWER        = 0x0011;
static const uint16_t REG_OUT_CURRENT        = 0x0012;
static const uint16_t REG_OUT_VOLTAGE        = 0x0013;
static const uint16_t REG_SET_CURRENT        = 0x001B;
static const uint16_t REG_GROUP_SET          = 0x001E;
static const uint16_t REG_SET_VOLTAGE        = 0x0021;
static const uint16_t REG_STATUS_WORD        = 0x0040;
static const uint16_t REG_INPUT_POWER        = 0x0048;
static const uint16_t REG_MODULE_OVP_RESET   = 0x0031;
static const uint16_t REG_MODULE_SHORT_RESET = 0x0044;

// ======================== 工作者线程实现 ========================
PowerSerialWorker::PowerSerialWorker(QObject *parent) : QObject(parent) {
    m_serial = new QSerialPort(this);
    connect(m_serial, &QSerialPort::readyRead, this, &PowerSerialWorker::handleSerialRead);

    m_rxTimeoutTimer = new QTimer(this);
    m_rxTimeoutTimer->setSingleShot(true);
    connect(m_rxTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (m_serial && m_serial->isOpen()) m_rxBuffer.clear();
        m_txBusy = false;
        processTxQueue();
    });

    m_txTimer = new QTimer(this);
    connect(m_txTimer, &QTimer::timeout, this, &PowerSerialWorker::processTxQueue);

    m_fastPollTimer = new QTimer(this);
    connect(m_fastPollTimer, &QTimer::timeout, this, &PowerSerialWorker::doFastPoll);
    m_fastPollTimer->start(250);

    m_pollAddrs = {-1, -1, -1, -1};
}

PowerSerialWorker::~PowerSerialWorker() {
    if (m_serial && m_serial->isOpen()) m_serial->close();
}

void PowerSerialWorker::initPort(const QString &portName, int baud, int dataBits, int stopBits, int parity) {
    QSerialPort::DataBits qData = (dataBits == 7) ? QSerialPort::Data7 : QSerialPort::Data8;
    QSerialPort::StopBits qStop = (stopBits == 2) ? QSerialPort::TwoStop : QSerialPort::OneStop;
    QSerialPort::Parity qParity = QSerialPort::NoParity;
    if (parity == 1) qParity = QSerialPort::EvenParity;
    else if (parity == 2) qParity = QSerialPort::OddParity;

    if (m_serial->isOpen() && (m_serial->portName() != portName || m_serial->baudRate() != baud ||
                               m_serial->dataBits() != qData || m_serial->stopBits() != qStop || m_serial->parity() != qParity)) {
        m_serial->close();
    }

    if (!m_serial->isOpen()) {
        m_serial->setPortName(portName);
        m_serial->setBaudRate(baud);
        m_serial->setDataBits(qData);
        m_serial->setStopBits(qStop);
        m_serial->setParity(qParity);
        bool ok = m_serial->open(QIODevice::ReadWrite);
        emit portOpened(ok, ok ? "" : m_serial->errorString());
    }
}

void PowerSerialWorker::closePort() {
    if (m_serial->isOpen()) m_serial->close();
}

void PowerSerialWorker::enqueueTx(int addr, const QByteArray &frame, const QString &desc, bool highPriority) {
    if (highPriority) {
        m_txQueue.prepend({addr, frame, desc});
    } else {
        m_txQueue.enqueue({addr, frame, desc});
    }
    if (!m_txBusy) processTxQueue();
}

void PowerSerialWorker::processTxQueue() {
    if (m_txQueue.isEmpty() || m_txBusy || !m_serial->isOpen()) return;
    TxTask task = m_txQueue.dequeue();
    m_txBusy = true;

    Logger::log(QString("[电源模块][发向 Addr:%1] [串口发-原始] 指令: %2 | 描述: %3")
                    .arg(task.addr)
                    .arg(QString(task.frame.toHex().toUpper()))
                    .arg(task.desc), Logger::Info);

    m_serial->write(task.frame);
    m_rxTimeoutTimer->start(200);
}

void PowerSerialWorker::syncState(const QList<int> &addrs, bool isBooting, int autoSlotIdx) {
    m_pollAddrs = addrs;
    m_isBooting = isBooting;
    m_autoSlotIdx = autoSlotIdx;
}

void PowerSerialWorker::doFastPoll() {
    if (!m_serial->isOpen()) return;

    for (int i = m_pollAddrs.size() - 1; i >= 0; --i) {
        if (m_pollAddrs[i] != -1) {
            if (m_isBooting && i >= m_autoSlotIdx) continue;

            int addr = m_pollAddrs[i];
            float v = 50.0f; // 默认下限
            float curr = 6.0f; // 默认下限
            if (PowerService::instance) {
                for (int j = 0; j < 4; ++j) {
                    if (PowerService::instance->m_devices[j].address == addr) {
                        if (!PowerService::instance->m_devices[j].setV.isEmpty()) {
                            v = PowerService::instance->m_devices[j].setV.toFloat();
                        }
                        if (!PowerService::instance->m_devices[j].setI.isEmpty()) {
                            curr = PowerService::instance->m_devices[j].setI.toFloat();
                        }
                        break;
                    }
                }
            }
            bool isManualOff = s_manualShutdownAddresses.contains(addr);

            QByteArray frameStatus = buildFrame(addr, 0x10, REG_STATUS_WORD, QByteArray(4, 0));
            enqueueTx(addr, frameStatus, "FastPoll查状态", true);

            if (!isManualOff) {
                QByteArray pOn = QByteArray::fromHex("00000000");
                enqueueTx(addr, buildFrame(addr, 0x03, REG_POWER_CTRL, pOn), "查状态前-防丢开机", true);
            }

            QByteArray pI(4, 0);
            uint32_t iVal = static_cast<uint32_t>(std::round(curr * 1024.0f));
            qToBigEndian(iVal, pI.data());
            enqueueTx(addr, buildFrame(addr, 0x03, REG_SET_CURRENT, pI), "查状态前-防丢设电流", true);

            QByteArray pV(4, 0);
            qToBigEndian(v, pV.data());
            enqueueTx(addr, buildFrame(addr, 0x03, REG_SET_VOLTAGE, pV), "查状态前-防丢设电压", true);
        }
    }
}

void PowerSerialWorker::handleSerialRead() {
    m_rxBuffer.append(m_serial->readAll());

    while (m_rxBuffer.size() >= 13) {
        int idx = m_rxBuffer.indexOf(static_cast<char>(0x88));
        if (idx == -1) { m_rxBuffer.clear(); break; }
        if (idx > 0) { m_rxBuffer.remove(0, idx); if (m_rxBuffer.size() < 13) break; }

        QByteArray frame = m_rxBuffer.left(13);
        if (static_cast<uint8_t>(frame[6]) != 0xF0) { m_rxBuffer.remove(0, 1); continue; }
        m_rxBuffer.remove(0, 13);

        uint16_t reg = qFromBigEndian<uint16_t>(reinterpret_cast<const uchar*>(frame.data() + 7));
        uint32_t id32 = qFromBigEndian<uint32_t>(reinterpret_cast<const uchar*>(frame.data() + 1));
        int addr = ((id32 & 0x1FFFFFFF) >> 3) & 0xFF;
        uint8_t type = frame[5];

        Logger::log(QString("[电源模块][来自 Addr:%1] [串口收-原始] 数据: %2")
                        .arg(addr)
                        .arg(QString(frame.toHex().toUpper())), Logger::Info);

        float fVal = 0; uint32_t uVal = 0;
        if (type == 0x41) fVal = qFromBigEndian<float>(reinterpret_cast<const uchar*>(frame.data() + 9));
        else uVal = qFromBigEndian<uint32_t>(reinterpret_cast<const uchar*>(frame.data() + 9));

        emit rxDataParsed(addr, static_cast<int>(reg), fVal, static_cast<quint32>(uVal), (type == 0x41), frame, static_cast<int>(type));

        m_rxTimeoutTimer->stop();
        m_txBusy = false;
        QTimer::singleShot(10, this, &PowerSerialWorker::processTxQueue);
        break;
    }
}

uint32_t PowerSerialWorker::pack29bitId(uint8_t dstAddr, uint8_t group) {
    uint32_t protno = 0x060 & 0x1FF;
    uint32_t ptp = 1 & 0x1;
    uint32_t srcaddr = 0xF0 & 0xFF;
    uint32_t dst = dstAddr & 0xFF;
    uint32_t grp = group & 0x7;
    return ((protno << 20) | (ptp << 19) | (dst << 11) | (srcaddr << 3) | grp) & 0x1FFFFFFF;
}

QByteArray PowerSerialWorker::buildFrame(uint8_t dstAddr, uint8_t func, uint16_t reg, const QByteArray &payload4) {
    QByteArray frame;
    frame.append(static_cast<char>(0x88));
    uint32_t idBE = qToBigEndian(pack29bitId(dstAddr, 0));
    frame.append(reinterpret_cast<const char*>(&idBE), 4);
    frame.append(func);
    frame.append(static_cast<char>(0x00));
    uint16_t regBE = qToBigEndian(reg);
    frame.append(reinterpret_cast<const char*>(&regBE), 2);
    frame.append(payload4.left(4));
    return frame;
}

// ======================== 电源模块主控服务实现 ========================
PowerService::PowerService(QObject *parent) : QObject(parent) {
    Logger::log("==================== 电源控制模块启动 ====================", Logger::Info);
    Logger::log("[电源模块] 正在初始化电源控制服务...", Logger::Info);
    
    instance = this;
    m_isBooting = true;
    m_startupDelayFinished = false;
    m_bootSequencePending = true;

    Logger::log("[电源模块] 正在初始化4个电源槽位...", Logger::Info);
    for(int i=0; i<4; ++i) m_devices.append(PowerDeviceData());

    Logger::log("[电源模块] 正在创建串口工作线程...", Logger::Info);
    m_workerThread = new QThread(this);
    m_worker = new PowerSerialWorker();
    m_worker->moveToThread(m_workerThread);

    connect(this, &PowerService::sigInitPort, m_worker, &PowerSerialWorker::initPort);
    connect(this, &PowerService::sigClosePort, m_worker, &PowerSerialWorker::closePort);
    connect(this, &PowerService::sigEnqueueTx, m_worker, &PowerSerialWorker::enqueueTx);
    connect(this, &PowerService::sigSyncWorkerState, m_worker, &PowerSerialWorker::syncState);

    connect(m_worker, &PowerSerialWorker::rxDataParsed, this, &PowerService::onWorkerDataParsed);
    connect(m_worker, &PowerSerialWorker::portOpened, this, &PowerService::onWorkerPortOpened);

    m_workerThread->start();
    Logger::log("[电源模块] ✅ 串口工作线程已启动", Logger::Info);

    m_reconnectTimer = new QTimer(this);
    connect(m_reconnectTimer, &QTimer::timeout, this, &PowerService::maintainSerialConnection);
    m_reconnectTimer->start(3000);
    Logger::log("[电源模块] 串口重连检测定时器已启动 (间隔: 3000ms)", Logger::Info);

    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &PowerService::pollData);

    m_maintenanceTimer = new QTimer(this);
    connect(m_maintenanceTimer, &QTimer::timeout, this, &PowerService::onMaintenanceTick);
    m_maintenanceTimer->start(60000);
    Logger::log("[电源模块] 维护检测定时器已启动 (间隔: 60000ms)", Logger::Info);

    m_autoOnTimer = new QTimer(this);
    connect(m_autoOnTimer, &QTimer::timeout, this, &PowerService::onAutoPowerOnTick);

    Logger::log("[电源模块] 正在从本地加载设备配置...", Logger::Info);
    loadFromLocal();
    Logger::log(QString("[电源模块] 设备配置加载完成，已加载 %1 个设备").arg(m_devices.size()), Logger::Info);
    
    syncWorkerState();

    Logger::log("[电源模块] 开始系统级 5 秒启动延时...", Logger::Info);
    m_bootDelayTimer = new QTimer(this);
    m_bootDelayTimer->setSingleShot(true);
    connect(m_bootDelayTimer, &QTimer::timeout, this, [this]() {
        Logger::log("[电源模块] ✅ 5秒启动延时已到达，开始自动开机序列", Logger::Info);
        m_startupDelayFinished = true;
        m_autoSlotIdx = 0;
        syncWorkerState();
        checkAndStartBootSequence();
    });
    m_bootDelayTimer->start(5000);
    
    Logger::log("[电源模块] 电源控制服务初始化完成！", Logger::Info);
    Logger::log("==========================================================", Logger::Info);

    maintainSerialConnection();

    connect(SubDeviceManager::instance(), &SubDeviceManager::propertySetRequested, this, &PowerService::onPropertySetRequested);
    connect(CloudManager::instance(), &CloudManager::cloudReconnected, this, &PowerService::onCloudReconnected);
}

PowerService::~PowerService() {
    Logger::log("==================== 电源控制模块关闭 ====================", Logger::Info);
    Logger::log("[电源模块] 正在保存设备数据到本地...", Logger::Info);
    saveToLocal();
    Logger::log("[电源模块] 设备数据保存完成", Logger::Info);
    
    if (instance == this) instance = nullptr;
    
    if (m_workerThread) {
        Logger::log("[电源模块] 正在停止串口工作线程...", Logger::Info);
        m_workerThread->quit();
        m_workerThread->wait();
        Logger::log("[电源模块] ✅ 串口工作线程已安全停止", Logger::Info);
    }
    
    Logger::log("[电源模块] 电源控制服务已安全关闭", Logger::Info);
    Logger::log("==========================================================", Logger::Info);
}

QSerialPort* PowerService::getSharedSerialPort() const {
    return m_worker ? m_worker->getSerialPort() : nullptr;
}

// ==========================================
// 命令行解析入口
// ==========================================
bool PowerService::processCommand(const QString &commandLine)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QStringList args = commandLine.split(" ", Qt::SkipEmptyParts);
#else
    QStringList args = commandLine.split(" ", QString::SkipEmptyParts);
#endif

    if (args.isEmpty()) return false;

    QString module = args.first().toLower();
    QString fullCmd = commandLine.trimmed().toLower();

    if (fullCmd == "help power") {
        showHelp();
        return true;
    }

    if (module == "power") {
        if (args.size() < 2) {
            qDebug().noquote() << "错误: 指令不完整。请输入 'help power' 查看支持的指令。";
            return true;
        }

        QString action = args.at(1).toLower();

        if (action == "show" || action == "list") {
            showDeviceList();
        } else if (action == "add") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电源物理地址。示例: power add 1";
            } else {
                addDevice(args.at(2).toInt());
            }
        } else if (action == "remove" || action == "del") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电源地址。示例: power remove 1";
            } else {
                removeDevice(args.at(2).toInt());
            }
        } else if (action == "on") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电源地址或输入 all。示例: power on 1";
            } else {
                powerOnSlot(args.at(2).toLower() == "all" ? -1 : args.at(2).toInt());
            }
        } else if (action == "off") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电源地址或输入 all。示例: power off 1";
            } else {
                powerOffSlot(args.at(2).toLower() == "all" ? -1 : args.at(2).toInt());
            }
        } else if (action == "set") {
            if (args.size() < 5) {
                qDebug().noquote() << "错误: 参数不足。正确格式: power set <地址> <电压> <电流>";
                qDebug().noquote() << "示例: power set 1 300.5 20.0";
            } else {
                setPowerParams(args.at(2).toInt(), args.at(3).toFloat(), args.at(4).toFloat());
            }
        } else if (action == "boot") {
            qDebug().noquote() << "已强制触发系统自动开机流水线。";
            m_bootSequencePending = true;
            checkAndStartBootSequence();
        } else {
            qDebug().noquote() << "错误: 未知的电源指令 '" << action << "'";
            qDebug().noquote() << "请输入 'help power' 查看支持的指令。";
        }
        return true;
    }

    return false;
}

// ==========================================
// 命令行功能实现
// ==========================================
void PowerService::showHelp()
{
    qDebug().noquote() << "\n================ 【电源控制模块】操作指南 ================";
    qDebug().noquote() << "输入 power show                   : 查看当前已添加的电源及其最新状态与参数";
    qDebug().noquote() << "输入 power add <地址>             : 添加一个电源设备 (例如: power add 1)";
    qDebug().noquote() << "输入 power remove <地址>          : 移除一个电源设备 (例如: power remove 1)";
    qDebug().noquote() << "输入 power on <地址/all>          : 开机指定电源，或者使用 all 开机全部 (解除人为关机)";
    qDebug().noquote() << "输入 power off <地址/all>         : 关机指定电源，或者使用 all 关机全部 (标记为人为关机)";
    qDebug().noquote() << "输入 power set <地址> <电压> <电流>: 设置电源的恒压与恒流目标值并下发 (例如: power set 1 300 20)";
    qDebug().noquote() << "输入 power boot                   : 手动重新触发电源开机状态机流水线";
    qDebug().noquote() << "==========================================================\n";
}

void PowerService::showDeviceList()
{
    bool hasDevice = false;
    for (const auto& d : std::as_const(m_devices)) { if (d.address != -1) hasDevice = true; }

    if (!hasDevice) {
        qDebug().noquote() << "\n当前系统未添加任何电源设备。请使用 'power add <地址>' 添加。\n";
        return;
    }

    qDebug().noquote() << "\n=== 当前电源设备实时状态 ===";
    auto formatFloat = [](float v, int prec) { return (v < -0.5f) ? "--" : QString::number(v, 'f', prec); };
    auto formatInt = [](int v) { return (v < 0) ? "--" : QString::number(v); };

    for (const auto &dev : std::as_const(m_devices)) {
        if (dev.address == -1) continue;

        QString statusColor = dev.alarmText != "正常" ? "故障/告警" : (dev.isOff ? "已关机" : "正常运行 (开机)");

        qDebug().noquote() << QString("[%1] 地址: %2").arg(dev.id).arg(dev.address);
        qDebug().noquote() << QString("  -> 状态: %1 [%2] (上报时间: %3)").arg(statusColor).arg(dev.alarmText).arg(dev.lastReportTime);
        qDebug().noquote() << QString("  -> 额定功率: %1 W, 模块温度: %2 ℃, 输入功率: %3 W")
                                  .arg(formatFloat(dev.ratedPower, 2))
                                  .arg(formatFloat(dev.moduleTemp, 1))
                                  .arg(formatInt(dev.inputPower));
        qDebug().noquote() << QString("  -> A相: %1 V | B相: %2 V | C相: %3 V")
                                  .arg(formatFloat(dev.phaseAVoltage, 1))
                                  .arg(formatFloat(dev.phaseBVoltage, 1))
                                  .arg(formatFloat(dev.phaseCVoltage, 1));
        qDebug().noquote() << QString("  -> 输出实测: %1 V, %2 A")
                                  .arg(formatFloat(dev.vOutReal, 1))
                                  .arg(formatFloat(dev.iOutReal, 1));
        qDebug().noquote() << QString("  -> 目标设定: %1 V, %2 A")
                                  .arg(dev.setV.isEmpty() ? "未设" : dev.setV)
                                  .arg(dev.setI.isEmpty() ? "未设" : dev.setI);
        qDebug().noquote() << "---------------------------------";
    }
    qDebug().noquote() << "";
}

void PowerService::addDevice(int address)
{
    if (address < 0 || address > 7) {
        qDebug().noquote() << "❌ 错误: 电源地址范围必须在 0-7 之间。";
        return;
    }

    int slotIndex = -1;
    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == address) {
            qDebug().noquote() << "❌ 错误: 地址为" << address << "的电源已存在。";
            return;
        }
        if (slotIndex == -1 && m_devices[i].address == -1) {
            slotIndex = i; // 找到第一个空槽位
        }
    }

    if (slotIndex == -1) {
        qDebug().noquote() << "❌ 错误: 最多只允许添加 4 个电源设备。";
        return;
    }

    m_devices[slotIndex] = PowerDeviceData();
    m_devices[slotIndex].address = address;
    qint64 nowTs = QDateTime::currentMSecsSinceEpoch();
    m_devices[slotIndex].id = QString("DY%1_%2").arg(nowTs).arg(address);

    Logger::log(QString("[电源模块] 用户新增设备: Addr %1, ID %2").arg(address).arg(m_devices[slotIndex].id), Logger::Info);

    saveToLocal();

    SubDeviceManager::instance()->registerSubDevice(m_devices[slotIndex].id, "power");
    reportDeviceProperties(m_devices[slotIndex]);

    // 重置流水线去开机
    m_isBooting = true;
    m_bootSequencePending = true;
    m_pollTimer->stop();
    m_autoSlotIdx = slotIndex;
    m_autoStep = 0;

    syncWorkerState();
    checkAndStartBootSequence();

    qDebug().noquote() << "✅ 成功: 已添加电源设备 (物理地址:" << address << ")，系统已将其加入自动开机队列。";
}

void PowerService::removeDevice(int address)
{
    int targetSlot = -1;
    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == address) {
            targetSlot = i;
            break;
        }
    }

    if (targetSlot == -1) {
        qDebug().noquote() << "❌ 错误: 未找到地址为" << address << "的电源设备。";
        return;
    }

    if (!m_devices[targetSlot].id.isEmpty()) {
        SubDeviceManager::instance()->deregisterSubDevice(m_devices[targetSlot].id);
    }

    m_devices[targetSlot] = PowerDeviceData(); // 清空该槽位
    saveToLocal();
    syncWorkerState();

    qDebug().noquote() << "✅ 成功: 已移除电源设备 (物理地址:" << address << ")";
}

void PowerService::powerOnSlot(int address)
{
    Logger::log(QString("[电源模块] 收到开机指令，地址: %1").arg(address == -1 ? "全部" : QString::number(address)), Logger::Info);
    
    if (address == -1) {
        Logger::log("[电源模块] 正在向所有电源模块下发开机指令...", Logger::Info);
        for (int i = 0; i < 4; ++i) {
            if (m_devices[i].address != -1) {
                powerOn(i);
                Logger::log(QString("[电源模块] 已发送开机指令至槽位 %1 (地址: %2)").arg(i).arg(m_devices[i].address), Logger::Info);
            }
        }
        Logger::log("[电源模块] ✅ 所有电源模块开机指令发送完成", Logger::Info);
        return;
    }

    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == address) {
            powerOn(i);
            Logger::log(QString("[电源模块] ✅ 开机指令发送成功！地址: %1, 槽位: %2").arg(address).arg(i), Logger::Info);
            qDebug().noquote() << "✅ 成功: 已下发开机指令至电源 (地址:" << address << ")，并解除了人为关机限制。";
            return;
        }
    }
    
    Logger::log(QString("[电源模块] ❌ 开机失败：未找到地址为 %1 的电源设备").arg(address), Logger::Error);
    qDebug().noquote() << "❌ 错误: 未找到地址为" << address << "的电源设备。";
}

void PowerService::powerOffSlot(int address)
{
    Logger::log(QString("[电源模块] 收到关机指令，地址: %1").arg(address == -1 ? "全部" : QString::number(address)), Logger::Info);
    
    if (address == -1) {
        Logger::log("[电源模块] 正在向所有电源模块下发关机指令...", Logger::Info);
        for (int i = 0; i < 4; ++i) {
            if (m_devices[i].address != -1) {
                powerOff(i);
                Logger::log(QString("[电源模块] 已发送关机指令至槽位 %1 (地址: %2)").arg(i).arg(m_devices[i].address), Logger::Info);
            }
        }
        Logger::log("[电源模块] ✅ 所有电源模块关机指令发送完成（已标记为人为关机，不再自启）", Logger::Info);
        return;
    }

    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == address) {
            powerOff(i);
            Logger::log(QString("[电源模块] ✅ 关机指令发送成功！地址: %1, 槽位: %2（已标记为人为关机）").arg(address).arg(i), Logger::Info);
            qDebug().noquote() << "✅ 成功: 已下发关机指令至电源 (地址:" << address << ")，已标记为人为关机。";
            return;
        }
    }
    
    Logger::log(QString("[电源模块] ❌ 关机失败：未找到地址为 %1 的电源设备").arg(address), Logger::Error);
    qDebug().noquote() << "❌ 错误: 未找到地址为" << address << "的电源设备。";
}

void PowerService::setPowerParams(int address, float v, float i)
{
    Logger::log(QString("[电源模块] 收到参数设置指令，地址: %1, 电压: %2V, 电流: %3A").arg(address).arg(v).arg(i), Logger::Info);
    
    if (v < 50 || v > 750) {
        Logger::log(QString("[电源模块] ❌ 参数设置失败：电压 %1V 超出有效范围 (50-750V)").arg(v), Logger::Error);
        qDebug().noquote() << "❌ 错误: 设定电压必须在 50 - 750 V 之间。";
        return;
    }
    if (i < 6 || i > 50) {
        Logger::log(QString("[电源模块] ❌ 参数设置失败：电流 %1A 超出有效范围 (6-50A)").arg(i), Logger::Error);
        qDebug().noquote() << "❌ 错误: 设定电流必须在 6 - 50 A 之间。";
        return;
    }

    for (int idx = 0; idx < 4; ++idx) {
        if (m_devices[idx].address == address) {
            PowerDeviceData &dev = m_devices[idx];
            dev.setV = QString::number(v, 'f', 1);
            dev.setI = QString::number(i, 'f', 1);
            dev.lastSettingsTime = QDateTime::currentDateTime();

            Logger::log(QString("[电源模块] 正在保存参数设置到本地... 地址: %1").arg(address), Logger::Info);
            saveToLocal();
            Logger::log(QString("[电源模块] 正在向硬件下发参数设置... 地址: %1, 电压: %2V, 电流: %3A").arg(address).arg(v).arg(i), Logger::Info);
            sendSettingsToHardware(dev.address, v, i);
            
            Logger::log(QString("[电源模块] 正在向云平台上报参数变更... 地址: %1").arg(address), Logger::Info);
            reportDeviceProperties(dev);

            Logger::log(QString("[电源模块] ✅ 参数设置成功！地址: %1, 电压: %2V, 电流: %3A").arg(address).arg(v).arg(i), Logger::Info);
            qDebug().noquote() << "✅ 成功: 已保存并向电源 (地址:" << address << ") 下发最新设置: 电压" << dev.setV << "V, 电流" << dev.setI << "A。";
            return;
        }
    }

    Logger::log(QString("[电源模块] ❌ 参数设置失败：未找到地址为 %1 的电源设备").arg(address), Logger::Error);
    qDebug().noquote() << "❌ 错误: 未找到地址为" << address << "的电源设备。";
}

// ==========================================
// 核心业务实现
// ==========================================
void PowerService::syncWorkerState() {
    QList<int> addrs;
    for(int i = 0; i < 4; ++i) addrs << m_devices[i].address;
    emit sigSyncWorkerState(addrs, m_isBooting, m_autoSlotIdx);
}

void PowerService::saveToLocal() {
    QSettings settings("PowerMonitor", "ControlConfig");
    settings.beginWriteArray("DeviceList");
    for (int i = 0; i < 4; ++i) {
        settings.setArrayIndex(i);
        settings.setValue("address", m_devices[i].address);
        settings.setValue("id", m_devices[i].id);
        settings.setValue("setV", m_devices[i].setV);
        settings.setValue("setI", m_devices[i].setI);
    }
    settings.endArray();
}

void PowerService::loadFromLocal() {
    QSettings settings("PowerMonitor", "ControlConfig");
    int size = settings.beginReadArray("DeviceList");
    for (int i = 0; i < size && i < 4; ++i) {
        settings.setArrayIndex(i);
        m_devices[i].address = settings.value("address", -1).toInt();
        m_devices[i].setV = settings.value("setV", "").toString();
        m_devices[i].setI = settings.value("setI", "").toString();
        m_devices[i].id = settings.value("id", "").toString();

        if (m_devices[i].address != -1) {
            if (m_devices[i].id.isEmpty()) {
                qint64 nowTs = QDateTime::currentMSecsSinceEpoch();
                m_devices[i].id = QString("DY%1_%2").arg(nowTs).arg(m_devices[i].address);
            }
            SubDeviceManager::instance()->registerSubDevice(m_devices[i].id, "power");
            reportDeviceProperties(m_devices[i]);
        } else {
            m_devices[i].id = "";
        }
    }
    settings.endArray();

    saveToLocal();
    Logger::log("[电源模块] 已从本地加载设备并向云端重新注册与上报。", Logger::Info);
}

void PowerService::maintainSerialConnection() {
    QSettings configSettings("HUAPU", "DC_Cabinet");
    configSettings.beginGroup("power");
    QString portName = configSettings.value("port").toString();
    int baud = configSettings.value("baud", 115200).toInt();
    int dataBits = configSettings.value("data", 8).toInt();
    QString stopStr = configSettings.value("stop", "1").toString();
    int stopBits = stopStr == "2" ? 2 : 1;
    int parity = configSettings.value("parity", 0).toInt();
    configSettings.endGroup();

    if (portName.isEmpty() || portName == "未设置") {
        emit sigClosePort();
        return;
    }
    emit sigInitPort(portName, baud, dataBits, stopBits, parity);
}

void PowerService::onWorkerPortOpened(bool success, const QString &err) {
    if (success) {
        Logger::log("[电源模块] 独立串口成功在后台线程打开！", Logger::Info);
        checkAndStartBootSequence();
    } else {
        static qint64 lastErr = 0;
        if (QDateTime::currentMSecsSinceEpoch() - lastErr > 10000) {
            Logger::log(QString("[电源模块] 串口后台打开失败: %1").arg(err), Logger::Error);
            lastErr = QDateTime::currentMSecsSinceEpoch();
        }
    }
}

void PowerService::checkAndStartBootSequence() {
    QSerialPort* s = getSharedSerialPort();
    if (m_startupDelayFinished && s && s->isOpen() && m_bootSequencePending) {
        m_bootSequencePending = false;
        m_autoStep = 0;
        m_autoOnTimer->start(50);
    }
}

void PowerService::onAutoPowerOnTick() {
    if (m_autoSlotIdx >= 4) {
        m_autoOnTimer->stop();
        m_isBooting = false;
        syncWorkerState();
        pollData();
        m_pollTimer->start(600000);
        Logger::log("[电源模块] 流水线执行完毕，10分钟详情轮询已恢复。", Logger::Info);
        return;
    }

    PowerDeviceData& dev = m_devices[m_autoSlotIdx];
    if (dev.address == -1) {
        m_autoSlotIdx++;
        m_autoStep = 0;
        syncWorkerState();
        m_autoOnTimer->start(10);
        return;
    }

    int addr = dev.address;

    switch (m_autoStep) {
    case 0:
        Logger::log(QString("[电源模块][自启] 正在查询设备(Addr:%1)的状态...").arg(addr), Logger::Info);
        dev.resetAttempts = 0;
        this->setProperty("boot_query_time", QDateTime::currentMSecsSinceEpoch());
        readRegister(addr, REG_STATUS_WORD);
        m_autoStep = 1;
        m_autoOnTimer->start(300);
        break;
    case 1: {
        qint64 queryTime = this->property("boot_query_time").toLongLong();
        QVariant lastRxTime = this->property(QString("last_rx_%1").arg(addr).toUtf8().constData());
        bool hasResponse = lastRxTime.isValid() && lastRxTime.toLongLong() >= queryTime;

        int retry = this->property("boot_retry").toInt();
        uint32_t alarms = dev.statusWord & ~(1U << 22);

        if (hasResponse && alarms != 0) {
            if (retry < 2) {
                retry++;
                this->setProperty("boot_retry", retry);
                Logger::log(QString("[电源模块][自启] 设备(Addr:%1)状态异常，执行第 %2 次复位").arg(addr).arg(retry), Logger::Warning);
                QByteArray rstPayload = QByteArray::fromHex("00010000");
                emit sigEnqueueTx(addr, buildFrame(addr, 0x03, 0x0031, rstPayload), "过压复位", true);
                emit sigEnqueueTx(addr, buildFrame(addr, 0x03, 0x0044, rstPayload), "短路复位", true);
                m_autoStep = 0;
                m_autoOnTimer->start(600);
            } else {
                Logger::log(QString("[电源模块][自启] 设备(Addr:%1)连续复位失败，强制执行开机流程").arg(addr), Logger::Error);
                m_autoStep = 2;
                m_autoOnTimer->start(50);
            }
        } else {
            m_autoStep = 2;
            m_autoOnTimer->start(50);
        }
        break;
    }
    case 2:
        Logger::log(QString("[电源模块][自启] 步骤: 下发组号前盲发复位指令防错 (Addr:%1)").arg(addr), Logger::Info);
        {
            QByteArray rstPayload = QByteArray::fromHex("00010000");
            emit sigEnqueueTx(addr, buildFrame(addr, 0x03, 0x0031, rstPayload), "过压复位", true);
            emit sigEnqueueTx(addr, buildFrame(addr, 0x03, 0x0044, rstPayload), "短路复位", true);
        }
        m_autoStep = 3;
        m_autoOnTimer->start(400);
        break;
    case 3:
        Logger::log(QString("[电源模块][自启] 步骤: 下发组号 (Addr:%1)").arg(addr), Logger::Info);
        setGroup(m_autoSlotIdx, addr);
        m_autoStep = 4;
        m_autoOnTimer->start(100);
        break;
    case 4:
        Logger::log(QString("[电源模块][自启] 步骤: 下发电压电流与开机指令 (Addr:%1)").arg(addr), Logger::Info);
        if (dev.setV.isEmpty()) dev.setV = "50.0";
        if (dev.setI.isEmpty()) dev.setI = "6.0";
        sendSettingsToHardware(addr, dev.setV.toFloat(), dev.setI.toFloat());
        powerOn(m_autoSlotIdx);
        m_autoStep = 5;
        m_autoOnTimer->start(800);
        break;
    case 5:
        Logger::log(QString("[电源模块][自启] 设备(Addr:%1)开机流程已发毕。").arg(addr), Logger::Info);
        this->setProperty("boot_retry", 0);
        m_autoSlotIdx++;
        m_autoStep = 0;
        syncWorkerState();
        m_autoOnTimer->start(50);
        break;
    }
}

void PowerService::pollData() {
    QSerialPort* s = getSharedSerialPort();
    if (!s || !s->isOpen() || m_isBooting) return;

    for (int i = 0; i < 4; ++i) {
        int addr = m_devices[i].address;
        if (addr != -1) {
            readRegister(addr, REG_RATED_POWER);
            readRegister(addr, REG_MODULE_TEMP);
            readRegister(addr, REG_INPUT_POWER);
            readRegister(addr, REG_VOLT_PHASE_A);
            readRegister(addr, REG_VOLT_PHASE_B);
            readRegister(addr, REG_VOLT_PHASE_C);
            readRegister(addr, REG_OUT_VOLTAGE);
            readRegister(addr, REG_OUT_CURRENT);
            reportDeviceProperties(m_devices[i]);
        }
    }
}

void PowerService::onMaintenanceTick() {
    QDateTime now = QDateTime::currentDateTime();
    for (int i = 0; i < m_devices.size(); ++i) {
        PowerDeviceData &dev = m_devices[i];
        if (dev.address == -1 || dev.isOff || dev.setV.isEmpty() || dev.setI.isEmpty()) continue;
        if (!dev.lastSettingsTime.isValid() || dev.lastSettingsTime.secsTo(now) >= 1800) {
            sendSettingsToHardware(dev.address, dev.setV.toFloat(), dev.setI.toFloat());
            dev.lastSettingsTime = now;
        }
    }
}

void PowerService::onWorkerDataParsed(int addr, int reg, float fVal, quint32 uVal, bool isFloat, QByteArray rawFrame, int type) {
    if (reg == REG_STATUS_WORD && type != 0x41) {
        QString alarmStr = parseAlarmStatus(uVal & ~(1U << 22));
        bool isOff = checkIsOff(uVal);

        QString logMsg = QString("[电源模块][Addr:%1] [状态解析] 原始回复: %2 | 解析状态: [%3], 告警: [%4]")
                             .arg(addr)
                             .arg(QString(rawFrame.toHex().toUpper()))
                             .arg(isOff ? "已关机" : "运行中")
                             .arg(alarmStr);
        Logger::log(logMsg, Logger::Info);
    }

    updateDeviceData(addr, reg, fVal, uVal, isFloat);
    this->setProperty(QString("last_rx_%1").arg(addr).toUtf8().constData(), QDateTime::currentMSecsSinceEpoch());
}

void PowerService::updateDeviceData(int address, int reg, float value, quint32 uValue, bool isFloat) {
    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == address) {
            PowerDeviceData &dev = m_devices[i];
            bool changed = false;

            if (isFloat) {
                switch(reg) {
                case REG_RATED_POWER:  if (std::abs(dev.ratedPower - value) > 0.01) { dev.ratedPower = value; changed = true; } break;
                case REG_MODULE_TEMP:  if (std::abs(dev.moduleTemp - value) > 0.01) { dev.moduleTemp = value; changed = true; } break;
                case REG_VOLT_PHASE_A: if (std::abs(dev.phaseAVoltage - value) > 0.01) { dev.phaseAVoltage = value; changed = true; } break;
                case REG_VOLT_PHASE_B: if (std::abs(dev.phaseBVoltage - value) > 0.01) { dev.phaseBVoltage = value; changed = true; } break;
                case REG_VOLT_PHASE_C: if (std::abs(dev.phaseCVoltage - value) > 0.01) { dev.phaseCVoltage = value; changed = true; } break;
                case REG_OUT_VOLTAGE:  if (std::abs(dev.vOutReal - value) > 0.01) { dev.vOutReal = value; changed = true; } break;
                case REG_OUT_CURRENT:  if (std::abs(dev.iOutReal - value) > 0.01) { dev.iOutReal = value; changed = true; } break;
                }
            } else {
                switch(reg) {
                case REG_STATUS_WORD: {
                    bool newIsOff = checkIsOff(uValue);
                    QString newAlarmText = parseAlarmStatus(uValue & ~(1U << 22));

                    if (dev.statusWord != uValue || dev.isOff != newIsOff || dev.alarmText != newAlarmText) {
                        dev.statusWord = uValue;
                        dev.isOff = newIsOff;
                        dev.alarmText = newAlarmText;
                        changed = true;
                    }
                    break;
                }
                case REG_INPUT_POWER:
                    if (dev.inputPower != static_cast<int>(uValue)) {
                        dev.inputPower = static_cast<int>(uValue);
                        changed = true;
                    }
                    break;
                }
            }

            dev.lastReportTime = QDateTime::currentDateTime().toString("HH:mm:ss");

            if (changed && !m_isBooting) {
                QString dirtyKey = QString("dirty_%1").arg(address);
                if (!this->property(dirtyKey.toUtf8().constData()).toBool()) {
                    this->setProperty(dirtyKey.toUtf8().constData(), true);
                    QTimer::singleShot(1000, this, [this, address]() {
                        QString dKey = QString("dirty_%1").arg(address);
                        this->setProperty(dKey.toUtf8().constData(), false);
                        for (int j = 0; j < 4; ++j) {
                            if (m_devices[j].address == address) {
                                reportDeviceProperties(m_devices[j]);
                                break;
                            }
                        }
                    });
                }
            }

            bool isDeviceBooted = !m_isBooting || (i < m_autoSlotIdx);

            if (reg == REG_STATUS_WORD && isDeviceBooted) {
                bool isManualIntent = s_manualShutdownAddresses.contains(address);
                bool hasAlarm = (dev.alarmText != "正常");

                if (!isManualIntent) {
                    if (hasAlarm) {
                        if (!dev.isInRecovery) {
                            Logger::log(QString("[电源模块][Addr:%1] 轮询查到故障: [%2]，立刻下发复位指令尝试恢复").arg(address).arg(dev.alarmText), Logger::Warning);
                            sendResetCommands(i);
                            dev.isInRecovery = true;
                        }
                    } else {
                        if (dev.isInRecovery) {
                            Logger::log(QString("[电源模块][Addr:%1] 故障复位成功，即将重新下发组号、电压电流及开机指令").arg(address), Logger::Info);
                            dev.hasSetGroup = false;

                            QByteArray pOn = QByteArray::fromHex("00000000");
                            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_POWER_CTRL, pOn), "重新开机指令", true);

                            float v = dev.setV.isEmpty() ? 50.0f : dev.setV.toFloat();
                            float curr = dev.setI.isEmpty() ? 6.0f : dev.setI.toFloat();

                            QByteArray pI(4, 0);
                            uint32_t iVal = static_cast<uint32_t>(std::round(curr * 1024.0f));
                            qToBigEndian(iVal, pI.data());
                            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_SET_CURRENT, pI), QString("重新设电流 %1A").arg(curr), true);

                            QByteArray pV(4, 0);
                            qToBigEndian(v, pV.data());
                            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_SET_VOLTAGE, pV), QString("重新设电压 %1V").arg(v), true);

                            uint32_t groupVal = static_cast<uint32_t>(address & 0x3F);
                            QByteArray pGrp(4, 0);
                            qToBigEndian(groupVal, pGrp.data());
                            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_GROUP_SET, pGrp), QString("重新设组号 %1").arg(address), true);

                            dev.hasSetGroup = true;
                            dev.isInRecovery = false;
                        } else if (dev.isOff) {
                            Logger::log(QString("[电源模块][Addr:%1] 检测到无故障非人为关机，直接下发开机指令").arg(address), Logger::Info);
                            QByteArray pOn = QByteArray::fromHex("00000000");
                            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_POWER_CTRL, pOn), "开机指令", true);
                        }
                    }
                }
            }
            break;
        }
    }
}

bool PowerService::checkIsOff(uint32_t statusValue) { return ((statusValue >> 22) & 1) == 1; }

void PowerService::sendResetCommands(int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 4) return;
    PowerDeviceData &dev = m_devices[slotIndex];
    if (dev.address == -1) return;

    QByteArray resetPayload = QByteArray::fromHex("00010000");
    emit sigEnqueueTx(dev.address, buildFrame(dev.address, 0x03, REG_MODULE_SHORT_RESET, resetPayload), "短路复位", true);
    emit sigEnqueueTx(dev.address, buildFrame(dev.address, 0x03, REG_MODULE_OVP_RESET, resetPayload), "过压复位", true);
}

void PowerService::powerOn(int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 4 || m_devices[slotIndex].address == -1) return;
    int addr = m_devices[slotIndex].address;
    s_manualShutdownAddresses.remove(addr);

    QByteArray payload = QByteArray::fromHex("00000000");
    emit sigEnqueueTx(addr, buildFrame(addr, 0x03, REG_POWER_CTRL, payload), "开机指令");
}

void PowerService::powerOff(int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 4 || m_devices[slotIndex].address == -1) return;
    int addr = m_devices[slotIndex].address;

    Logger::log(QString("[电源模块][Addr:%1] 用户手动下发关机指令，标记为人为关机不再自动重启。").arg(addr), Logger::Info);
    s_manualShutdownAddresses.insert(addr);
    m_devices[slotIndex].hasSetGroup = false;

    QByteArray payload = QByteArray::fromHex("00010000");
    emit sigEnqueueTx(addr, buildFrame(addr, 0x03, REG_POWER_CTRL, payload), "下发关机指令");
}

void PowerService::setGroup(int slotIndex, int group) {
    if (slotIndex < 0 || slotIndex >= 4 || m_devices[slotIndex].address == -1) return;
    int addr = m_devices[slotIndex].address;
    uint32_t groupVal = static_cast<uint32_t>(group & 0x3F);
    QByteArray payload(4, 0);
    qToBigEndian(groupVal, payload.data());
    emit sigEnqueueTx(addr, buildFrame(addr, 0x03, REG_GROUP_SET, payload), QString("设置组号 %1").arg(group));
    m_devices[slotIndex].hasSetGroup = true;
}

void PowerService::sendSettingsToHardware(int addr, float v, float i) {
    QByteArray pV(4, 0);
    qToBigEndian(v, pV.data());
    emit sigEnqueueTx(addr, buildFrame(addr, 0x03, REG_SET_VOLTAGE, pV), QString("设电压 %1V").arg(v));

    QByteArray pI(4, 0);
    uint32_t iVal = static_cast<uint32_t>(std::round(i * 1024.0f));
    qToBigEndian(iVal, pI.data());
    emit sigEnqueueTx(addr, buildFrame(addr, 0x03, REG_SET_CURRENT, pI), QString("设电流 %1A").arg(i));
}

void PowerService::readRegister(int address, int reg) {
    if (reg == REG_STATUS_WORD) {
        float v = 50.0f;
        float curr = 6.0f;
        bool isManualOff = s_manualShutdownAddresses.contains(address);
        for (int i = 0; i < 4; ++i) {
            if (m_devices[i].address == address) {
                v = m_devices[i].setV.isEmpty() ? 50.0f : m_devices[i].setV.toFloat();
                curr = m_devices[i].setI.isEmpty() ? 6.0f : m_devices[i].setI.toFloat();
                break;
            }
        }

        sendSettingsToHardware(address, v, curr);

        if (!isManualOff) {
            QByteArray pOn = QByteArray::fromHex("00000000");
            emit sigEnqueueTx(address, buildFrame(address, 0x03, REG_POWER_CTRL, pOn), "查状态前-防丢开机");
        }
    }

    QByteArray frame = buildFrame(static_cast<uint8_t>(address), 0x10, static_cast<uint16_t>(reg), QByteArray(4, 0));
    emit sigEnqueueTx(address, frame, QString("查询 %1").arg(getRegName(reg)));
}

void PowerService::reportDeviceProperties(PowerDeviceData &dev) {
    if (dev.id.isEmpty() || dev.address == -1) return;

    auto formatJson = [](float v, int prec) -> double {
        if (v < 0) return 0.0;
        return QString::number(v, 'f', prec).toDouble();
    };

    QJsonObject props;
    props["rated_power"] = formatJson(dev.ratedPower, 2);
    props["module_temperature"] = formatJson(dev.moduleTemp, 1);
    props["input_power"] = dev.inputPower < 0 ? 0 : dev.inputPower;
    props["phase_a_voltage"] = formatJson(dev.phaseAVoltage, 1);
    props["phase_b_voltage"] = formatJson(dev.phaseBVoltage, 1);
    props["phase_c_voltage"] = formatJson(dev.phaseCVoltage, 1);
    props["output_voltage"] = formatJson(dev.vOutReal, 1);
    props["output_current"] = formatJson(dev.iOutReal, 1);
    props["device_status"] = dev.isOff ? "off" : "on";
    if (!dev.setV.isEmpty()) props["set_voltage"] = dev.setV.toFloat();
    if (!dev.setI.isEmpty()) props["set_current"] = dev.setI.toFloat();

    SubDeviceManager::instance()->postPropertyEvent(dev.id, "power", props);
}

void PowerService::onCloudReconnected() {
    Logger::log("[电源模块] 检测到云平台重连，全量上报本地参数...", Logger::Info);
    for (auto &dev : m_devices) {
        if (dev.address != -1 && !dev.id.isEmpty()) {
            SubDeviceManager::instance()->registerSubDevice(dev.id, "power");
            reportDeviceProperties(dev);
        }
    }
}

void PowerService::onPropertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId) {
    int targetIdx = -1;
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices[i].id == deviceName) {
            targetIdx = i;
            break;
        }
    }
    if (targetIdx == -1) return;

    PowerDeviceData &targetDev = m_devices[targetIdx];
    bool isUpdated = false;

    if (params.contains("set_voltage")) {
        QJsonValue jv = params.value("set_voltage");
        targetDev.setV = QString::number(jv.isString() ? jv.toString().toDouble() : jv.toDouble(), 'f', 1);
        isUpdated = true;
    }

    if (params.contains("set_current")) {
        QJsonValue jv = params.value("set_current");
        targetDev.setI = QString::number(jv.isString() ? jv.toString().toDouble() : jv.toDouble(), 'f', 1);
        isUpdated = true;
    }

    if (isUpdated) {
        saveToLocal();
        sendSettingsToHardware(targetDev.address, targetDev.setV.toFloat(), targetDev.setI.toFloat());
        reportDeviceProperties(targetDev);
    }

    SubDeviceManager::instance()->replyPropertySet(productKey, deviceName, msgId, 0);
}

QString PowerService::parseAlarmStatus(uint32_t status) {
    QStringList alarms;
    if (status & (1U << 0))  alarms << "模块故障";
    if (status & (1U << 1))  alarms << "模块保护";
    if (status & (1U << 3))  alarms << "SCI通信故障";
    if (status & (1U << 4))  alarms << "输入接线错误";
    if (status & (1U << 5))  alarms << "工作模式不匹配";
    if (status & (1U << 7))  alarms << "DCDC过压";
    if (status & (1U << 8))  alarms << "PFC异常";
    if (status & (1U << 9))  alarms << "交流过压";
    if (status & (1U << 14)) alarms << "交流欠压";
    if (status & (1U << 16)) alarms << "CAN通信故障";
    if (status & (1U << 17)) alarms << "模块不均流";
    if (status & (1U << 23)) alarms << "模块限功率";
    if (status & (1U << 24)) alarms << "温度限功率";
    if (status & (1U << 25)) alarms << "交流限功率";
    if (status & (1U << 27)) alarms << "风扇故障";
    if (status & (1U << 28)) alarms << "DCDC短路";
    if (status & (1U << 30)) alarms << "DCDC过温";
    if (status & (1U << 31)) alarms << "输出过压";

    if (alarms.isEmpty()) return "正常";
    return alarms.join(", ");
}

QString PowerService::getRegName(int reg) {
    switch(reg) {
    case REG_POWER_CTRL:         return "开关机控制";
    case REG_MODULE_TEMP:        return "模块温度";
    case REG_VOLT_PHASE_A:       return "A相电压";
    case REG_VOLT_PHASE_B:       return "B相电压";
    case REG_VOLT_PHASE_C:       return "C相电压";
    case REG_RATED_POWER:        return "额定功率";
    case REG_OUT_CURRENT:        return "实时输出电流";
    case REG_OUT_VOLTAGE:        return "实时输出电压";
    case REG_SET_CURRENT:        return "设置电流";
    case REG_GROUP_SET:          return "设置组号";
    case REG_SET_VOLTAGE:        return "设置电压";
    case REG_STATUS_WORD:        return "状态/告警";
    case REG_INPUT_POWER:        return "输入功率";
    default: return QString("未知寄存器(0x%1)").arg(reg, 4, 16, QChar('0'));
    }
}

uint32_t PowerService::pack29bitId(uint8_t dstAddr, uint8_t group) {
    uint32_t protno = 0x060 & 0x1FF;
    uint32_t ptp = 1 & 0x1;
    uint32_t srcaddr = 0xF0 & 0xFF;
    uint32_t dst = dstAddr & 0xFF;
    uint32_t grp = group & 0x7;
    return ((protno << 20) | (ptp << 19) | (dst << 11) | (srcaddr << 3) | grp) & 0x1FFFFFFF;
}

QByteArray PowerService::buildFrame(uint8_t dstAddr, uint8_t func, uint16_t reg, const QByteArray &payload4) {
    uint8_t group = 0;
    for (int i = 0; i < 4; ++i) {
        if (m_devices[i].address == dstAddr) {
            if (m_devices[i].isOff) {
                group = 0;
            } else if (m_devices[i].hasSetGroup) {
                group = dstAddr;
            }
            break;
        }
    }
    QByteArray frame;
    frame.append(static_cast<char>(0x88));
    uint32_t idBE = qToBigEndian(pack29bitId(dstAddr, group));
    frame.append(reinterpret_cast<const char*>(&idBE), 4);
    frame.append(func);
    frame.append(static_cast<char>(0x00));
    uint16_t regBE = qToBigEndian(reg);
    frame.append(reinterpret_cast<const char*>(&regBE), 2);
    frame.append(payload4.left(4));
    return frame;
}