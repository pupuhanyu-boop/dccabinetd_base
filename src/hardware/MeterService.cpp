/**
 * @file MeterService.cpp
 * @brief 电表监控后台服务实现
 */

#include "MeterService.h"
#include "CloudManager.h"
#include "Logger.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDebug>
#include <cmath>

MeterService* MeterService::instance = nullptr;

MeterService::MeterService(SerialConfigManager *configMgr, QObject *parent)
    : QObject(parent) {

    instance = this;

    Logger::log("==================== 电表监控模块启动 ====================", Logger::Info);
    Logger::log("[电表模块] 正在初始化电表监控服务...", Logger::Info);

    if (configMgr) {
        m_configMgr = configMgr;
        Logger::log("[电表模块] 使用外部配置管理器", Logger::Info);
    } else {
        m_configMgr = new SerialConfigManager(this);
        Logger::log("[电表模块] 创建内部配置管理器", Logger::Info);
    }

    m_serial = qApp->findChild<QSerialPort*>("GlobalSharedRS485Port");
    if (!m_serial) {
        m_serial = new QSerialPort(qApp);
        m_serial->setObjectName("GlobalSharedRS485Port");
        Logger::log("[电表模块] 创建新的共享串口对象: GlobalSharedRS485Port", Logger::Info);
    } else {
        Logger::log("[电表模块] 复用已存在的共享串口对象", Logger::Info);
    }

    Logger::log("[电表模块] 正在从本地加载设备列表...", Logger::Info);
    loadDevices();
    Logger::log(QString("[电表模块] 设备加载完成，当前设备数量: %1").arg(m_devices.size()), Logger::Info);

    m_serialTimer = new QTimer(this);
    connect(m_serialTimer, &QTimer::timeout, this, &MeterService::onCheckSerialStatus);
    m_serialTimer->start(3000);
    Logger::log("[电表模块] 串口状态检测定时器已启动 (间隔: 3000ms)", Logger::Info);

    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &MeterService::onPollTimerTick);
    m_pollTimer->start(50);
    Logger::log("[电表模块] 设备轮询定时器已启动 (间隔: 50ms)", Logger::Info);

    connect(m_serial, &QSerialPort::readyRead, this, &MeterService::onReadSerialData);
    connect(SubDeviceManager::instance(), &SubDeviceManager::propertySetRequested, this, &MeterService::onPropertySetRequested);
    connect(CloudManager::instance(), &CloudManager::cloudReconnected, this, &MeterService::onCloudReconnected);
    Logger::log("[电表模块] 信号槽连接完成", Logger::Info);

    onCheckSerialStatus();
    Logger::log("[电表模块] 电表监控服务初始化完成！", Logger::Info);
    Logger::log("==========================================================", Logger::Info);
}

MeterService::~MeterService() {
    Logger::log("==================== 电表监控模块关闭 ====================", Logger::Info);
    Logger::log("[电表模块] 正在保存设备数据到本地...", Logger::Info);
    saveDevices();
    Logger::log("[电表模块] 设备数据保存完成", Logger::Info);
    
    if (instance == this) {
        instance = nullptr;
    }
    
    if (m_serial) {
        disconnect(m_serial, &QSerialPort::readyRead, this, &MeterService::onReadSerialData);
        if (m_serial->isOpen()) {
            Logger::log(QString("[电表模块] 关闭串口: %1").arg(m_serial->portName()), Logger::Info);
            m_serial->close();
        }
    }
    
    Logger::log("[电表模块] 电表监控服务已安全关闭", Logger::Info);
    Logger::log("==========================================================", Logger::Info);
}

QSerialPort* MeterService::getSharedSerialPort() const {
    if (m_serial && m_serial->isOpen()) {
        return m_serial;
    }
    return nullptr;
}

// ==========================================
// 命令行解析入口
// ==========================================
bool MeterService::processCommand(const QString &commandLine)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QStringList args = commandLine.split(" ", Qt::SkipEmptyParts);
#else
    QStringList args = commandLine.split(" ", QString::SkipEmptyParts);
#endif

    if (args.isEmpty()) return false;

    QString module = args.first().toLower();
    QString fullCmd = commandLine.trimmed().toLower();

    if (fullCmd == "help meter") {
        showHelp();
        return true;
    }

    if (module == "meter") {
        if (args.size() < 2) {
            qDebug().noquote() << "错误: 指令不完整。请输入 'help meter' 查看支持的指令。";
            return true;
        }

        QString action = args.at(1).toLower();

        if (action == "show" || action == "list") {
            showDeviceList();
        } else if (action == "add") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电表地址。示例: meter add 1";
            } else {
                addDevice(args.at(2).toInt());
            }
        } else if (action == "remove" || action == "del") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供电表地址。示例: meter remove 1";
            } else {
                removeDevice(args.at(2).toInt());
            }
        } else if (action == "clear") {
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供需要清零的电表地址。示例: meter clear 1";
            } else {
                clearMeter(args.at(2).toInt());
            }
        } else if (action == "refresh") { // ⭐ 新增：刷新电表指令
            if (args.size() < 3) {
                qDebug().noquote() << "错误: 请提供需要刷新的电表地址。示例: meter refresh 1";
            } else {
                refreshMeter(args.at(2).toInt());
            }
        } else {
            qDebug().noquote() << "错误: 未知的电表指令 '" << action << "'";
            qDebug().noquote() << "请输入 'help meter' 查看支持的指令。";
        }
        return true;
    }

    return false;
}

// ==========================================
// 命令行功能实现
// ==========================================
void MeterService::showHelp()
{
    qDebug().noquote() << "\n================ 【电表监控模块】操作指南 ================";
    qDebug().noquote() << "输入 meter show         : 查看当前已添加的所有电表及最新数据";
    qDebug().noquote() << "输入 meter add <地址>   : 添加一个电表 (例如: meter add 1)";
    qDebug().noquote() << "输入 meter remove <地址>: 移除一个电表 (例如: meter remove 1)";
    qDebug().noquote() << "输入 meter clear <地址> : 下发清零指令到指定电表 (例如: meter clear 1)";
    qDebug().noquote() << "输入 meter refresh <地址>: 立刻刷新指定电表的数据 (例如: meter refresh 1)";
    qDebug().noquote() << "==========================================================\n";
}

void MeterService::showDeviceList()
{
    if (m_devices.isEmpty()) {
        qDebug().noquote() << "\n当前系统未添加任何电表设备。请使用 'meter add <地址>' 添加。\n";
        return;
    }

    qDebug().noquote() << "\n=== 当前电表设备实时状态 ===";
    auto formatVal = [](double v, int prec) { return (v < -0.5) ? "--" : QString::number(v, 'f', prec); };

    for (const auto &dev : std::as_const(m_devices)) {
        qDebug().noquote() << QString("[%1] 地址: %2").arg(dev.id).arg(dev.address);
        qDebug().noquote() << QString("  -> 状态: %1 (上报时间: %2)").arg(dev.isAlarm ? "通信异常" : "在线").arg(dev.lastReportTime);

        // ⭐ 完整还原“总参汇总”数据
        qDebug().noquote() << QString("  -> [总参汇总] 总有功功率: %1 W | 总视在功率: %2 VA | 总功率因数: %3 | 总有功电能: %4 kWh")
                                  .arg(formatVal(dev.totalActivePower, 0))
                                  .arg(formatVal(dev.totalApparentPower, 0))
                                  .arg(formatVal(dev.totalPowerFactor, 2))
                                  .arg(formatVal(dev.totalActiveEnergy, 2));

        // ⭐ 完整还原“电压、电流、分相功率”数据
        qDebug().noquote() << QString("  -> [A相] 电压: %1 V | 电流: %2 A | 有功功率: %3 W")
                                  .arg(formatVal(dev.voltageA, 1))
                                  .arg(formatVal(dev.currentA, 2))
                                  .arg(formatVal(dev.activePowerA, 0));

        qDebug().noquote() << QString("  -> [B相] 电压: %1 V | 电流: %2 A | 有功功率: %3 W")
                                  .arg(formatVal(dev.voltageB, 1))
                                  .arg(formatVal(dev.currentB, 2))
                                  .arg(formatVal(dev.activePowerB, 0));

        qDebug().noquote() << QString("  -> [C相] 电压: %1 V | 电流: %2 A | 有功功率: %3 W")
                                  .arg(formatVal(dev.voltageC, 1))
                                  .arg(formatVal(dev.currentC, 2))
                                  .arg(formatVal(dev.activePowerC, 0));

        qDebug().noquote() << "----------------------------------------------------------";
    }
    qDebug().noquote() << "";
}

void MeterService::addDevice(int addr)
{
    Logger::log(QString("[电表模块] 收到添加设备请求，地址: %1").arg(addr), Logger::Info);
    
    if (addr < 0 || addr > 255) {
        Logger::log(QString("[电表模块] ❌ 添加失败：地址 %1 超出有效范围 (0-255)").arg(addr), Logger::Error);
        qDebug().noquote() << "❌ 错误: 电表地址范围必须在 0-255 之间。";
        return;
    }

    for (const auto &d : std::as_const(m_devices)) {
        if (d.address == addr) {
            Logger::log(QString("[电表模块] ❌ 添加失败：地址 %1 的电表已存在").arg(addr), Logger::Warning);
            qDebug().noquote() << "❌ 错误: 地址为" << addr << "的电表已存在。";
            return;
        }
    }

    if (m_devices.size() >= 4) {
        Logger::log(QString("[电表模块] ❌ 添加失败：设备数量已达上限 (4个)").arg(addr), Logger::Warning);
        qDebug().noquote() << "❌ 错误: 最多只允许添加 4 个电表设备。";
        return;
    }

    MeterDevice newDev;
    qint64 nowTs = QDateTime::currentMSecsSinceEpoch();
    newDev.id = QString("DB%1_%2").arg(QString::number(nowTs), QString::number(addr));
    newDev.address = addr;
    m_devices.append(newDev);

    saveDevices();
    Logger::log(QString("[电表模块] ✅ 设备添加成功！地址: %1, ID: %2, 当前设备总数: %3")
                    .arg(addr).arg(newDev.id).arg(m_devices.size()), Logger::Info);

    Logger::log(QString("[电表模块] 正在触发立即轮询读取设备数据..."), Logger::Info);
    refreshMeter(addr);

    Logger::log(QString("[电表模块] 正在向云平台注册子设备: %1").arg(newDev.id), Logger::Info);
    SubDeviceManager::instance()->registerSubDevice(newDev.id, "homeEnergy");
    reportDeviceToCloud(newDev);
    Logger::log(QString("[电表模块] 子设备注册完成，已上报初始数据"), Logger::Info);

    qDebug().noquote() << "✅ 成功: 已添加电表设备 (物理地址:" << addr << "ID:" << newDev.id << ")";
}

void MeterService::removeDevice(int addr)
{
    Logger::log(QString("[电表模块] 收到删除设备请求，地址: %1").arg(addr), Logger::Info);
    
    QString devIdToRemove;
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices[i].address == addr) {
            devIdToRemove = m_devices[i].id;
            m_devices.removeAt(i);
            break;
        }
    }

    if (devIdToRemove.isEmpty()) {
        Logger::log(QString("[电表模块] ❌ 删除失败：未找到地址为 %1 的设备").arg(addr), Logger::Error);
        qDebug().noquote() << "❌ 错误: 未找到地址为" << addr << "的电表设备。";
        return;
    }

    Logger::log(QString("[电表模块] 正在向云平台注销子设备: %1").arg(devIdToRemove), Logger::Info);
    SubDeviceManager::instance()->deregisterSubDevice(devIdToRemove);
    saveDevices();
    
    Logger::log(QString("[电表模块] ✅ 设备删除成功！地址: %1, 剩余设备数: %2")
                    .arg(addr).arg(m_devices.size()), Logger::Info);
    qDebug().noquote() << "✅ 成功: 已移除电表设备 (物理地址:" << addr << ")";
}

void MeterService::clearMeter(int addr)
{
    bool found = false;
    for (const auto &d : std::as_const(m_devices)) {
        if (d.address == addr) { found = true; break; }
    }

    if (!found) {
        qDebug().noquote() << "❌ 错误: 未找到地址为" << addr << "的电表设备，无法发送清零指令。";
        return;
    }

    if (!m_serial->isOpen()) {
        qDebug().noquote() << "❌ 错误: 串口未打开，无法发送指令。";
        return;
    }

    QByteArray cmd;
    cmd.append(static_cast<char>(addr));
    cmd.append(0x10);
    cmd.append(static_cast<char>(0x00)); cmd.append(static_cast<char>(0x20));
    cmd.append(static_cast<char>(0x00)); cmd.append(static_cast<char>(0x01));
    cmd.append(0x02); cmd.append(0x55); cmd.append(0x55);

    quint16 crc = calculateCRC(cmd);
    cmd.append(static_cast<char>(crc & 0xFF));
    cmd.append(static_cast<char>((crc >> 8) & 0xFF));

    Logger::log(QString("[电表模块] 发送清零指令至地址 %1: %2").arg(addr).arg(QString(cmd.toHex(' ').toUpper())), Logger::Tx);
    qDebug().noquote() << "✅ 已向地址" << addr << "的电表发送清零指令，请稍后使用 'meter show' 查看结果。";

    QStringList queue = m_serial->property("writeQueue").toStringList();
    queue.append(cmd.toHex());
    m_serial->setProperty("writeQueue", queue);

    QTimer* txTimer = m_serial->findChild<QTimer*>("SharedTxTimer");
    if (!txTimer) {
        txTimer = new QTimer(m_serial);
        txTimer->setObjectName("SharedTxTimer");
        QSerialPort* serialPtr = m_serial;
        connect(txTimer, &QTimer::timeout, serialPtr, [serialPtr, txTimer]() {
            QStringList q = serialPtr->property("writeQueue").toStringList();
            if (!q.isEmpty()) {
                QByteArray data = QByteArray::fromHex(q.takeFirst().toUtf8());
                serialPtr->write(data);
                serialPtr->setProperty("writeQueue", q);
            }
            if (q.isEmpty()) {
                txTimer->stop();
            }
        });
    }
    txTimer->setInterval(300);
    if (!txTimer->isActive()) {
        txTimer->start(300);
    }
}

// ⭐ 新增：刷新指定电表实现
void MeterService::refreshMeter(int addr)
{
    Logger::log(QString("[电表模块] 收到刷新设备数据请求，地址: %1").arg(addr), Logger::Info);
    
    bool found = false;
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices[i].address == addr) {
            m_pollDeviceIdx = i;
            m_pollStep = 0;
            this->setProperty("forcePoll", true);
            found = true;
            Logger::log(QString("[电表模块] ✅ 已触发立即轮询，设备索引: %1, 地址: %2").arg(i).arg(addr), Logger::Info);
            break;
        }
    }

    if (!found) {
        Logger::log(QString("[电表模块] ❌ 刷新失败：未找到地址为 %1 的设备").arg(addr), Logger::Error);
        qDebug().noquote() << "❌ 错误: 未找到地址为" << addr << "的电表设备。";
        return;
    }

    qDebug().noquote() << "✅ 已触发地址为" << addr << "的电表数据刷新，正在读取最新数据，请稍后使用 'meter show' 查看。";
}


// ==========================================
// 云平台通信逻辑
// ==========================================
void MeterService::onCloudReconnected() {
    Logger::log("[电表模块] 检测到云平台重连，重新向平台补发最新参数", Logger::Info);
    for (const auto &dev : std::as_const(m_devices)) {
        SubDeviceManager::instance()->registerSubDevice(dev.id, "homeEnergy");
        reportDeviceToCloud(dev);
    }
}

void MeterService::reportDeviceToCloud(const MeterDevice &dev) {
    if (dev.id.isEmpty()) {
        Logger::log("[电表模块] ⚠️ 设备ID为空，跳过云端上报", Logger::Warning);
        return;
    }

    Logger::log(QString("[电表模块] 正在上报设备数据到云平台，设备ID: %1, 地址: %2").arg(dev.id).arg(dev.address), Logger::Info);

    auto formatJson = [](double v, int prec) -> double {
        if (v < 0) return 0.0;
        double factor = std::pow(10.0, prec);
        return std::round(v * factor) / factor;
    };

    QJsonObject props;
    props["pwr"]  = formatJson(dev.totalActivePower, 0);
    props["apwr"] = formatJson(dev.totalApparentPower, 0);
    props["pwra"] = formatJson(dev.activePowerA, 0);
    props["pwrb"] = formatJson(dev.activePowerB, 0);
    props["pwrc"] = formatJson(dev.activePowerC, 0);

    props["ua"]   = formatJson(dev.voltageA, 1);
    props["ub"]   = formatJson(dev.voltageB, 1);
    props["uc"]   = formatJson(dev.voltageC, 1);

    props["ia"]   = formatJson(dev.currentA, 2);
    props["ib"]   = formatJson(dev.currentB, 2);
    props["ic"]   = formatJson(dev.currentC, 2);

    props["active_energy"]  = formatJson(dev.totalActiveEnergy, 2);
    props["cos"]  = formatJson(dev.totalPowerFactor, 2);
    props["last_report_time"] = dev.lastReportTime;

    Logger::log(QString("[电表模块] 上报数据详情 - 总功率: %1 W, A相电压: %2 V, A相电流: %3 A")
                    .arg(props["pwr"].toDouble())
                    .arg(props["ua"].toDouble())
                    .arg(props["ia"].toDouble()), Logger::Info);

    SubDeviceManager::instance()->postPropertyEvent(dev.id, "homeEnergy", props);
    Logger::log(QString("[电表模块] ✅ 设备数据上报完成，设备ID: %1").arg(dev.id), Logger::Info);
}

void MeterService::onPropertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId) {
    Q_UNUSED(params);
    if (productKey != "PYtemsfMCc4crmTZ") return;

    MeterDevice *targetDev = nullptr;
    for (auto &dev : m_devices) {
        if (dev.id == deviceName) {
            targetDev = &dev;
            break;
        }
    }

    if (!targetDev) {
        SubDeviceManager::instance()->replyPropertySet(productKey, deviceName, msgId, 1);
        return;
    }

    SubDeviceManager::instance()->replyPropertySet(productKey, deviceName, msgId, 0);
}

// ==========================================
// 串口底层与Modbus协议
// ==========================================
void MeterService::onCheckSerialStatus() {
    if (!m_configMgr) {
        Logger::log("[电表模块] ⚠️ 配置管理器未初始化，跳过串口状态检测", Logger::Warning);
        return;
    }
    
    QVariantMap cfg = m_configMgr->loadConfig("meter");

    if (!cfg.contains("port") || cfg["port"].toString().isEmpty()) {
        if (m_serial->isOpen()) {
            QString oldPort = m_serial->portName();
            m_serial->close();
            Logger::log(QString("[电表模块] 检测到配置无端口，已关闭共享串口: %1").arg(oldPort), Logger::Warning);
        }
        return;
    }

    QString portName = cfg["port"].toString();
    int baud = cfg["baud"].toInt();
    int dataBits = cfg["data"].toInt();

    int parityIdx = 0;
    QString parityStr = cfg["parity"].toString().toLower();
    if (parityStr == "even" || parityStr == "1") parityIdx = 1;
    else if (parityStr == "odd" || parityStr == "2") parityIdx = 2;

    int stopBits = cfg["stop"].toInt();

    bool needsReopen = false;
    if (m_serial->isOpen()) {
        if (m_serial->portName() != portName || m_serial->baudRate() != baud) {
            QString oldPort = m_serial->portName();
            m_serial->close();
            needsReopen = true;
            Logger::log(QString("[电表模块] 串口配置已变更，关闭旧串口: %1").arg(oldPort), Logger::Info);
        }
    } else {
        needsReopen = true;
    }

    if (needsReopen) {
        Logger::log(QString("[电表模块] 正在打开串口: %1 (波特率: %2, 数据位: %3, 停止位: %4, 校验: %5)")
                        .arg(portName).arg(baud).arg(dataBits).arg(stopBits)
                        .arg(parityIdx == 0 ? "无" : (parityIdx == 1 ? "偶校验" : "奇校验")), Logger::Info);
        
        m_serial->setPortName(portName);
        m_serial->setBaudRate(baud);
        m_serial->setDataBits(dataBits == 7 ? QSerialPort::Data7 : QSerialPort::Data8);
        m_serial->setParity(parityIdx == 1 ? QSerialPort::EvenParity : (parityIdx == 2 ? QSerialPort::OddParity : QSerialPort::NoParity));
        m_serial->setStopBits(stopBits == 2 ? QSerialPort::TwoStop : QSerialPort::OneStop);

        if (m_serial->open(QIODevice::ReadWrite)) {
            Logger::log(QString("[电表模块] ✅ 串口打开成功！端口: %1, 波特率: %2").arg(portName).arg(baud), Logger::Info);
        } else {
            Logger::log(QString("[电表模块] ❌ 串口打开失败！端口: %1, 错误原因: %2")
                            .arg(portName).arg(m_serial->errorString()), Logger::Error);
        }
    }
}

void MeterService::onPollTimerTick() {
    if (m_devices.isEmpty() || !m_serial->isOpen()) return;

    static const QList<QPair<int, int>> tasks = {
        {0x0100, 40}, // Task 0: 批量读取图表所有数据
        {0x001D, 2}   // Task 1: 读取原有的总有功电能
    };

    static QDateTime lastCycleStartTime = QDateTime::currentDateTime().addSecs(-1500);
    bool forcePoll = this->property("forcePoll").toBool();

    if (m_pollDeviceIdx == 0 && m_pollStep == 0) {
        if (!forcePoll && lastCycleStartTime.msecsTo(QDateTime::currentDateTime()) < 60000) return;
        lastCycleStartTime = QDateTime::currentDateTime();
        this->setProperty("forcePoll", false);
    }

    if (forcePoll) {
        this->setProperty("forcePoll", false);
        lastCycleStartTime = QDateTime::currentDateTime();
    }

    MeterDevice &currentDev = m_devices[m_pollDeviceIdx];

    if (m_pollStep < tasks.size()) {
        sendModbusRequest(currentDev.address, tasks[m_pollStep].first, tasks[m_pollStep].second);
        m_pollStep++;
    } else {
        saveDevices();
        reportDeviceToCloud(currentDev);

        m_pollStep = 0;
        m_pollDeviceIdx++;
        if (m_pollDeviceIdx >= m_devices.size()) m_pollDeviceIdx = 0;
    }
}

void MeterService::onReadSerialData() {
    QByteArray globalBuf = m_serial->property("rxBuffer").toByteArray();
    globalBuf.append(m_serial->readAll());

    while (globalBuf.size() >= 7) {
        bool packetFound = false;

        for (int i = 0; i <= globalBuf.size() - 7; ++i) {
            quint8 addr = static_cast<quint8>(globalBuf[i]);
            quint8 funcCode = static_cast<quint8>(globalBuf[i + 1]);

            bool isMyDevice = false;
            for (const auto &dev : std::as_const(m_devices)) {
                if (dev.address == addr) { isMyDevice = true; break; }
            }

            if (isMyDevice && (funcCode == 0x04 || funcCode == 0x10 || funcCode == 0x03)) {
                int expectedLen = (funcCode == 0x04 || funcCode == 0x03) ? static_cast<quint8>(globalBuf[i + 2]) + 5 : 8;

                if (globalBuf.size() - i >= expectedLen) {
                    QByteArray packet = globalBuf.mid(i, expectedLen);
                    quint16 calcCrc = calculateCRC(packet.left(packet.size() - 2));
                    quint16 recvCrc = (static_cast<quint8>(packet[packet.size()-1]) << 8) | static_cast<quint8>(packet[packet.size()-2]);

                    if (calcCrc == recvCrc) {
                        Logger::log(QString("[电表模块] 收到合法回复报文: %1").arg(QString(packet.toHex(' ').toUpper())), Logger::Rx);

                        processResponse(packet);
                        globalBuf.remove(i, expectedLen);
                        packetFound = true;
                        break;
                    }
                }
            }
        }

        if (!packetFound) {
            break;
        }
    }

    m_serial->setProperty("rxBuffer", globalBuf);

    QTimer* idleTimer = m_serial->findChild<QTimer*>("SharedIdleTimer");
    if (!idleTimer) {
        idleTimer = new QTimer(m_serial);
        idleTimer->setObjectName("SharedIdleTimer");
        idleTimer->setSingleShot(true);
        QSerialPort* serialPtr = m_serial;
        connect(idleTimer, &QTimer::timeout, serialPtr, [serialPtr]() {
            serialPtr->setProperty("rxBuffer", QByteArray());
        });
    }
    idleTimer->start(200);
}

void MeterService::processResponse(const QByteArray &packet) {
    quint8 addr = static_cast<quint8>(packet[0]);
    quint8 func = static_cast<quint8>(packet[1]);

    MeterDevice *targetDev = nullptr;
    for (auto &dev : m_devices) {
        if (dev.address == addr) { targetDev = &dev; break; }
    }
    if (!targetDev) {
        Logger::log(QString("[电表模块] ⚠️ 收到未知地址 %1 的回复，忽略处理").arg(addr), Logger::Warning);
        return;
    }

    if (func == 0x10) {
        targetDev->totalActiveEnergy = 0;
        Logger::log(QString("[电表模块] ✅ 电表清零成功，地址: %1").arg(addr), Logger::Info);
        return;
    }

    auto getU32 = [&](int wordOffset) -> quint32 {
        int byteOffset = 3 + wordOffset * 2;
        if (byteOffset + 3 >= packet.size() - 2) return 0;
        return (static_cast<quint32>(static_cast<quint8>(packet[byteOffset])) << 24) |
               (static_cast<quint32>(static_cast<quint8>(packet[byteOffset+1])) << 16) |
               (static_cast<quint32>(static_cast<quint8>(packet[byteOffset+2])) << 8) |
               static_cast<quint32>(static_cast<quint8>(packet[byteOffset+3]));
    };

    auto getS32 = [&](int wordOffset) -> qint32 {
        return static_cast<qint32>(getU32(wordOffset));
    };

    quint8 byteCount = static_cast<quint8>(packet[2]);

    if (func == 0x04 || func == 0x03) {
        if (byteCount == 0x50 && packet.size() >= 85) {
            targetDev->voltageA = getU32(0) * 0.1;
            targetDev->voltageB = getU32(2) * 0.1;
            targetDev->voltageC = getU32(4) * 0.1;

            targetDev->currentA = getU32(6) * 0.001;
            targetDev->currentB = getU32(8) * 0.001;
            targetDev->currentC = getU32(10) * 0.001;

            targetDev->totalActivePower = getS32(14) * 0.1;
            targetDev->activePowerA = getS32(16) * 0.1;
            targetDev->activePowerB = getS32(18) * 0.1;
            targetDev->activePowerC = getS32(20) * 0.1;

            targetDev->totalApparentPower = getU32(30);
            targetDev->totalPowerFactor = getU32(38) * 0.001;

            targetDev->lastReportTime = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
            targetDev->failCount = 0;
            targetDev->isAlarm = false;

            Logger::log(QString("[电表模块] ✅ 数据解析成功！地址: %1 | A相: %2V/%3A | B相: %4V/%5A | C相: %6V/%7A | 总功率: %8W")
                            .arg(addr)
                            .arg(targetDev->voltageA, 0, 'f', 1)
                            .arg(targetDev->currentA, 0, 'f', 2)
                            .arg(targetDev->voltageB, 0, 'f', 1)
                            .arg(targetDev->currentB, 0, 'f', 2)
                            .arg(targetDev->voltageC, 0, 'f', 1)
                            .arg(targetDev->currentC, 0, 'f', 2)
                            .arg(targetDev->totalActivePower, 0, 'f', 0), Logger::Info);

        } else if (byteCount == 0x04 && packet.size() >= 9) {
            targetDev->totalActiveEnergy = getU32(0) * 0.01;
            targetDev->lastReportTime = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
            targetDev->failCount = 0;
            targetDev->isAlarm = false;
            
            Logger::log(QString("[电表模块] ✅ 电能数据更新！地址: %1 | 总电能: %2 kWh")
                            .arg(addr).arg(targetDev->totalActiveEnergy, 0, 'f', 2), Logger::Info);
        }
    }
}

quint16 MeterService::calculateCRC(const QByteArray &data) {
    quint16 crc = 0xFFFF;
    for (int pos = 0; pos < data.size(); pos++) {
        crc ^= (quint8)data.at(pos);
        for (int i = 8; i != 0; i--) {
            if ((crc & 0x0001) != 0) { crc >>= 1; crc ^= 0xA001; }
            else { crc >>= 1; }
        }
    }
    return crc;
}

void MeterService::sendModbusRequest(int addr, int reg, int len) {
    if (!m_serial->isOpen()) return;

    QByteArray cmd;
    cmd.append(static_cast<char>(addr));
    cmd.append(0x04);
    cmd.append(static_cast<char>(reg >> 8)); cmd.append(static_cast<char>(reg & 0xFF));
    cmd.append(static_cast<char>(len >> 8)); cmd.append(static_cast<char>(len & 0xFF));

    quint16 crc = calculateCRC(cmd);
    cmd.append(static_cast<char>(crc & 0xFF));
    cmd.append(static_cast<char>((crc >> 8) & 0xFF));

    Logger::log(QString("[电表模块] 发送查询指令: %1").arg(QString(cmd.toHex(' ').toUpper())), Logger::Tx);

    QStringList queue = m_serial->property("writeQueue").toStringList();
    queue.append(cmd.toHex());
    m_serial->setProperty("writeQueue", queue);

    QTimer* txTimer = m_serial->findChild<QTimer*>("SharedTxTimer");
    if (!txTimer) {
        txTimer = new QTimer(m_serial);
        txTimer->setObjectName("SharedTxTimer");
        QSerialPort* serialPtr = m_serial;
        connect(txTimer, &QTimer::timeout, serialPtr, [serialPtr, txTimer]() {
            QStringList q = serialPtr->property("writeQueue").toStringList();
            if (!q.isEmpty()) {
                QByteArray data = QByteArray::fromHex(q.takeFirst().toUtf8());
                serialPtr->write(data);
                serialPtr->setProperty("writeQueue", q);
            }
            if (q.isEmpty()) {
                txTimer->stop();
            }
        });
    }

    txTimer->setInterval(300);
    if (!txTimer->isActive()) {
        txTimer->start(300);
    }
}

// ==========================================
// 数据持久化
// ==========================================
void MeterService::loadDevices() {
    QSettings settings("HUAPU", "MeterApp");
    QJsonArray arr = QJsonDocument::fromJson(settings.value("DeviceList").toByteArray()).array();
    m_devices.clear();
    for (int i = 0; i < arr.size(); ++i) {
        MeterDevice dev;
        QJsonObject obj = arr[i].toObject();
        dev.address = obj["addr"].toInt();
        dev.id = obj["id"].toString();
        if (dev.id.isEmpty()) dev.id = QString("DB%1_%2").arg(QString::number(QDateTime::currentMSecsSinceEpoch()), QString::number(dev.address));

        dev.voltageA = obj.contains("vA") ? obj["vA"].toDouble() : -1.0;
        dev.voltageB = obj.contains("vB") ? obj["vB"].toDouble() : -1.0;
        dev.voltageC = obj.contains("vC") ? obj["vC"].toDouble() : -1.0;
        dev.currentA = obj.contains("iA") ? obj["iA"].toDouble() : -1.0;
        dev.currentB = obj.contains("iB") ? obj["iB"].toDouble() : -1.0;
        dev.currentC = obj.contains("iC") ? obj["iC"].toDouble() : -1.0;
        dev.activePowerA = obj.contains("pA") ? obj["pA"].toDouble() : -1.0;
        dev.activePowerB = obj.contains("pB") ? obj["pB"].toDouble() : -1.0;
        dev.activePowerC = obj.contains("pC") ? obj["pC"].toDouble() : -1.0;
        dev.totalActivePower = obj.contains("pwr") ? obj["pwr"].toDouble() : -1.0;
        dev.totalApparentPower = obj.contains("apwr") ? obj["apwr"].toDouble() : -1.0;
        dev.totalPowerFactor = obj.contains("cos") ? obj["cos"].toDouble() : -1.0;
        dev.totalActiveEnergy = obj.contains("kwh") ? obj["kwh"].toDouble() : -1.0;
        dev.lastReportTime = obj.contains("lastTime") ? obj["lastTime"].toString() : "未更新";

        m_devices.append(dev);
        SubDeviceManager::instance()->registerSubDevice(dev.id, "homeEnergy");
        reportDeviceToCloud(m_devices.last());
    }
}

void MeterService::saveDevices() {
    QSettings settings("HUAPU", "MeterApp");
    QJsonArray arr;
    for (const auto &dev : std::as_const(m_devices)) {
        QJsonObject obj;
        obj["addr"] = dev.address;
        obj["id"] = dev.id;

        // 去除 倍率 保存
        obj["vA"] = dev.voltageA;
        obj["vB"] = dev.voltageB;
        obj["vC"] = dev.voltageC;
        obj["iA"] = dev.currentA;
        obj["iB"] = dev.currentB;
        obj["iC"] = dev.currentC;
        obj["pA"] = dev.activePowerA;
        obj["pB"] = dev.activePowerB;
        obj["pC"] = dev.activePowerC;
        obj["pwr"] = dev.totalActivePower;
        obj["apwr"] = dev.totalApparentPower;
        obj["cos"] = dev.totalPowerFactor;
        obj["kwh"] = dev.totalActiveEnergy;
        obj["lastTime"] = dev.lastReportTime;

        arr.append(obj);
    }
    settings.setValue("DeviceList", QJsonDocument(arr).toJson());
}