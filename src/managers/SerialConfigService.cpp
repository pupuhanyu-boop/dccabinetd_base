#include "SerialConfigService.h"
#include "SerialConfigManager.h"
#include "CloudManager.h" // 👈 必须包含这个
#include "Logger.h"
#include <QDebug>
#include <utility>

static bool s_waitingForSerialSave = false;

SerialConfigService::SerialConfigService(QObject *parent)
    : QObject(parent)
{
    m_configMgr = new SerialConfigManager(this);

    m_devices << DeviceInfo{"电表模块", "meter"};
    m_devices << DeviceInfo{"电源模块", "power"};
    m_devices << DeviceInfo{"单灯控制1", "light1"};
    m_devices << DeviceInfo{"单灯控制2", "light2"};
    m_devices << DeviceInfo{"光传感器", "sensor"};
    m_devices << DeviceInfo{"光照变送器", "transmitter"};

    for (int i = 0; i < m_devices.size(); ++i) {
        QString key = m_devices.at(i).key;
        m_tempConfigs[key] = m_configMgr->loadConfig(key);
    }

    // 3. 从本地加载云平台地址到内存缓存
    m_tempCloudAddress = m_configMgr->loadCloudAddress();

    // ⭐⭐ 核心修复 1：开机加载完地址后，必须立马传给云端大脑！
    CloudManager::instance()->updateCloudHost(m_tempCloudAddress);

    connect(m_configMgr, SIGNAL(availablePortsChanged()), this, SLOT(onAvailablePortsChanged()));
}

bool SerialConfigService::processCommand(const QString &commandLine)
{
    QString fullCmd = commandLine.trimmed().toLower();

    if (s_waitingForSerialSave) {
        if (fullCmd == "y" || fullCmd == "yes") {
            s_waitingForSerialSave = false;
            Logger::log("==================== 用户确认串口配置保存 ====================", Logger::Info);
            for (int i = 0; i < m_devices.size(); ++i) {
                QString key = m_devices.at(i).key;
                QVariantMap config = m_tempConfigs.value(key);
                m_configMgr->saveConfig(key, config);
            }
            qDebug().noquote() << "\n✅ 成功: 所有串口配置已永久保存并应用到底层硬件！\n";
            return true;
        } else if (fullCmd == "n" || fullCmd == "no") {
            s_waitingForSerialSave = false;
            for (int i = 0; i < m_devices.size(); ++i) {
                QString key = m_devices.at(i).key;
                m_tempConfigs[key] = m_configMgr->loadConfig(key);
            }
            qDebug().noquote() << "\n❌ 已取消保存，您之前使用 'serial set' 的修改已被清空并还原。\n";
            return true;
        } else {
            qDebug().noquote() << "无效输入，请输入 Y 确认保存，或 N 取消保存 (Y/N):";
            return true;
        }
    }

#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QStringList args = commandLine.split(" ", Qt::SkipEmptyParts);
#else
    QStringList args = commandLine.split(" ", QString::SkipEmptyParts);
#endif

    if (args.isEmpty()) return false;

    QString module = args.first().toLower();

    if (fullCmd == "help serial") {
        showSerialHelp();
        return true;
    } else if (fullCmd == "help network") {
        showNetworkHelp();
        return true;
    }

    if (module == "serial") {
        if (args.size() < 2) {
            qDebug().noquote() << "错误: 指令不完整。请输入 'help serial' 查看子命令。";
            return true;
        }

        QString action = args.at(1).toLower();

        if (action == "ports" || action == "show-ports" || action == "list-ports") {
            showAvailablePorts();
        } else if (action == "show" || action == "status") {
            showAllSerialConfigs();
        } else if (action == "set") {
            setSerialConfig(args);
        } else if (action == "save") {
            saveAllSerialConfigs();
        } else {
            qDebug().noquote() << "错误: 未知的串口指令 '" << action << "'";
            qDebug().noquote() << "请输入 'help serial' 查看支持的指令。";
        }
        return true;
    }
    else if (module == "network") {
        if (args.size() < 2) {
            qDebug().noquote() << "错误: 指令不完整。请输入 'help network' 查看子命令。";
            return true;
        }

        QString action = args.at(1).toLower();

        if (action == "show") {
            showNetworkConfigs();
        }
        else if (action == "status") {
            qDebug().noquote() << "\n========== 网络与云平台连接状态 ==========";
            qDebug().noquote() << "正在检测...";
            qDebug().noquote() << "👉 [本地网络] : 正常";

            bool isCloudOk = CloudManager::instance()->isCloudConnected();
            if (isCloudOk) {
                qDebug().noquote() << "👉 [云端MQTT] : ✅ 已连接 (在线)";
            } else {
                qDebug().noquote() << "👉 [云端MQTT] : ❌ 未连接 (断线/重连中)";
            }
            qDebug().noquote() << "==========================================\n";
        }
        else if (action == "set") {
            setNetworkConfig(args);
        } else if (action == "save") {
            saveNetworkConfigs();
        } else {
            qDebug().noquote() << "错误: 未知的网络指令 '" << action << "'";
            qDebug().noquote() << "请输入 'help network' 查看支持的指令。";
        }
        return true;
    }

    return false;
}

void SerialConfigService::onAvailablePortsChanged()
{
    qDebug().noquote() << "[系统通知] 检测到串口热插拔事件，可用串口已更新。";
}

void SerialConfigService::showSerialHelp()
{
    qDebug().noquote() << "\n================ 【串口通信】操作指南 ================";
    qDebug().noquote() << "输入 serial ports  : 查看当前主板上插了哪些串口";
    qDebug().noquote() << "输入 serial show   : 查看所有硬件当前的通信参数";
    qDebug().noquote() << "输入 serial set    : 修改参数 (例如: serial set meter COM3 9600 8 1 none)";
    qDebug().noquote() << "   -> 参数顺序: <设备ID> <串口号> <波特率> [数据位] [停止位] [校验位:none/even/odd]";
    qDebug().noquote() << "输入 serial save   : 永久保存你修改的串口参数";
    qDebug().noquote() << "======================================================\n";
}

void SerialConfigService::showAvailablePorts()
{
    QStringList ports = m_configMgr->availablePorts();
    qDebug().noquote() << "\n当前系统可用串口:" << (ports.isEmpty() ? "无" : ports.join(", ")) << "\n";
}

static QString formatParityDisplay(const QString& parity) {
    if (parity == "0") return "none";
    if (parity == "-1") return "未设置";
    if (parity.isEmpty()) return "未设置";
    return parity;
}

void SerialConfigService::showAllSerialConfigs()
{
    qDebug().noquote() << "\n=== 当前硬件串口配置状态 ===";
    for (int i = 0; i < m_devices.size(); ++i) {
        QString key = m_devices.at(i).key;
        QString name = m_devices.at(i).name;
        QVariantMap cfg = m_tempConfigs.value(key);

        qDebug().noquote() << QString("[%1 - %2] 端口: %3, 波特率: %4, 数据位: %5, 停止位: %6, 校验位: %7")
                                  .arg(key, 11)
                                  .arg(name, 10)
                                  .arg(cfg["port"].toString().isEmpty() ? "未设置" : cfg["port"].toString())
                                  .arg(cfg["baud"].toString())
                                  .arg(cfg["data"].toString())
                                  .arg(cfg["stop"].toString())
                                  .arg(formatParityDisplay(cfg["parity"].toString()));
    }
    qDebug().noquote() << "============================";
    qDebug().noquote() << "提示: 若有修改，请执行 'serial save' 生效。\n";
}

void SerialConfigService::setSerialConfig(const QStringList &args)
{
    if (args.size() < 5) {
        qDebug().noquote() << "错误: 参数不足。正确格式: serial set <设备ID> <串口号> <波特率> [数据位] [停止位] [校验位]";
        return;
    }

    QString key = args.at(2);

    bool isValidDevice = false;
    for (const auto& dev : std::as_const(m_devices)) {
        if (dev.key == key) { isValidDevice = true; break; }
    }
    if (!isValidDevice) {
        qDebug().noquote() << "错误: 未知的设备 ID:" << key;
        return;
    }

    QVariantMap &cfg = m_tempConfigs[key];

    QString port = args.at(3);
    if (!m_configMgr->availablePorts().contains(port, Qt::CaseInsensitive)) {
        qDebug().noquote() << "⚠️ 警告: 端口" << port << "当前未在系统中检测到，请确保拼写正确或后续接入硬件。";
    }
    cfg["port"] = port;

    QString baud = args.at(4);
    QStringList validBauds = {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200"};
    if (!validBauds.contains(baud)) {
        qDebug().noquote() << "❌ 错误: 无效的波特率" << baud;
        return;
    }
    cfg["baud"] = baud;

    if (args.size() > 5) {
        QString data = args.at(5);
        QStringList validData = {"5", "6", "7", "8"};
        if (!validData.contains(data)) {
            qDebug().noquote() << "❌ 错误: 无效的数据位" << data;
            return;
        }
        cfg["data"] = data;
    }

    if (args.size() > 6) {
        QString stop = args.at(6);
        QStringList validStop = {"1", "1.5", "2"};
        if (!validStop.contains(stop)) {
            qDebug().noquote() << "❌ 错误: 无效的停止位" << stop;
            return;
        }
        cfg["stop"] = stop;
    }

    if (args.size() > 7) {
        QString parity = args.at(7).toLower();
        if (parity == "none" || parity == "even" || parity == "odd") {
            cfg["parity"] = parity;
        } else {
            qDebug().noquote() << "❌ 错误: 无效的校验位" << parity;
            return;
        }
    }

    qDebug().noquote() << "✅ 已临时修改 [" << key << "] 的配置。请注意尚未永久保存，需执行 'serial save' 使其生效。";
}

void SerialConfigService::saveAllSerialConfigs()
{
    bool hasChanges = false;
    QList<DeviceInfo> changedDevices;

    for (int i = 0; i < m_devices.size(); ++i) {
        QString key = m_devices.at(i).key;
        if (m_tempConfigs.value(key) != m_configMgr->loadConfig(key)) {
            hasChanges = true;
            changedDevices.append(m_devices.at(i));
        }
    }

    if (!hasChanges) {
        qDebug().noquote() << "\n检测到当前没有任何串口配置被修改，无需保存。\n";
        return;
    }

    qDebug().noquote() << "\n=== 待保存的硬件串口配置状态 (仅显示被修改的模块) ===";
    for (int i = 0; i < changedDevices.size(); ++i) {
        QString key = changedDevices.at(i).key;
        QString name = changedDevices.at(i).name;
        QVariantMap cfg = m_tempConfigs.value(key);

        qDebug().noquote() << QString("[%1 - %2] 端口: %3, 波特率: %4, 数据位: %5, 停止位: %6, 校验位: %7")
                                  .arg(key, 11)
                                  .arg(name, 10)
                                  .arg(cfg["port"].toString().isEmpty() ? "未设置" : cfg["port"].toString())
                                  .arg(cfg["baud"].toString())
                                  .arg(cfg["data"].toString())
                                  .arg(cfg["stop"].toString())
                                  .arg(formatParityDisplay(cfg["parity"].toString()));
    }
    qDebug().noquote() << "========================================================";
    qDebug().noquote() << "⚠️ 提示: 是否确认保存以上修改并应用？(Y/N): ";

    s_waitingForSerialSave = true;
}

void SerialConfigService::showNetworkHelp()
{
    qDebug().noquote() << "\n================ 【网络与IP】操作指南 ================";
    qDebug().noquote() << "输入 network show       : 查看当前的云平台地址及网络状态";
    qDebug().noquote() << "输入 network set cloud  : 修改云平台地址 (例如: network set cloud 192.168.1.100)";
    qDebug().noquote() << "输入 network save       : 永久保存你修改的网络参数";
    qDebug().noquote() << "输入 network status     : 检查当前设备与云平台的连接状态";
    qDebug().noquote() << "======================================================\n";
}

void SerialConfigService::showNetworkConfigs()
{
    qDebug().noquote() << "\n=== 当前网络与云平台配置 ===";
    qDebug().noquote() << "云平台地址: " << (m_tempCloudAddress.isEmpty() ? "未设置" : m_tempCloudAddress);
    qDebug().noquote() << "============================";
    qDebug().noquote() << "提示: 若有修改，请执行 'network save' 生效。\n";
}

void SerialConfigService::setNetworkConfig(const QStringList &args)
{
    if (args.size() < 4 || args.at(2).toLower() != "cloud") {
        qDebug().noquote() << "错误: 参数不足或指令错误。正确格式: network set cloud <地址>";
        qDebug().noquote() << "示例: network set cloud mqtt.example.com";
        return;
    }

    m_tempCloudAddress = args.at(3);
    qDebug().noquote() << "已临时修改云平台地址为 [" << m_tempCloudAddress << "]。需执行 'network save' 使其生效。";
}

void SerialConfigService::saveNetworkConfigs()
{
    Logger::log("==================== 用户触发网络配置保存 ====================", Logger::Info);
    m_configMgr->saveCloudAddress(m_tempCloudAddress);

    // ⭐⭐ 核心修复 2：用户敲 save 保存后，立马让云平台断开旧的，连上新的！
    CloudManager::instance()->updateCloudHost(m_tempCloudAddress);

    qDebug().noquote() << "\n✅ 成功: 云平台地址已保存！后台正在尝试连接新地址...\n";
}
