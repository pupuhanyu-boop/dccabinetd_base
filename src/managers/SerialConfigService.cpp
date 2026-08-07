#include "SerialConfigService.h"
#include "SerialConfigManager.h"
#include "Logger.h"
#include <QDebug>
#include <utility> // 用于 std::as_const

// 局部静态变量用于记录 Y/N 确认状态 (这样无需修改 .h 头文件)
static bool s_waitingForSerialSave = false;

/* ==========================================================
 * SerialConfigService 实现
 * ========================================================== */
SerialConfigService::SerialConfigService(QObject *parent)
    : QObject(parent)
{
    m_configMgr = new SerialConfigManager(this);

    // 1. 初始化受管理的硬件设备列表 (完整移植原界面 6 个模块)
    m_devices << DeviceInfo{"电表模块", "meter"};
    m_devices << DeviceInfo{"电源模块", "power"};
    m_devices << DeviceInfo{"单灯控制1", "light1"};
    m_devices << DeviceInfo{"单灯控制2", "light2"};
    m_devices << DeviceInfo{"光传感器", "sensor"};
    m_devices << DeviceInfo{"光照变送器", "transmitter"};

    // 2. 从本地加载串口配置到内存缓存
    for (int i = 0; i < m_devices.size(); ++i) {
        QString key = m_devices.at(i).key;
        m_tempConfigs[key] = m_configMgr->loadConfig(key);
    }

    // 3. 从本地加载云平台地址到内存缓存
    m_tempCloudAddress = m_configMgr->loadCloudAddress();

    // 监听串口热插拔
    connect(m_configMgr, SIGNAL(availablePortsChanged()), this, SLOT(onAvailablePortsChanged()));
}

bool SerialConfigService::processCommand(const QString &commandLine)
{
    QString fullCmd = commandLine.trimmed().toLower();

    // ==========================================
    // 拦截 Y/N 确认状态 (用于 serial save 保存确认)
    // ==========================================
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
            // 清除之前的临时修改，重新从本地加载还原配置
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

    // 将命令行按空格分割
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QStringList args = commandLine.split(" ", Qt::SkipEmptyParts);
#else
    QStringList args = commandLine.split(" ", QString::SkipEmptyParts);
#endif

    if (args.isEmpty()) return false;

    // 提取一级指令 (模块名)
    QString module = args.first().toLower();

    // ==========================================
    // 专属帮助指令拦截
    // ==========================================
    if (fullCmd == "help serial") {
        showSerialHelp();
        return true;
    } else if (fullCmd == "help network") {
        showNetworkHelp();
        return true;
    }

    // ==========================================
    // 路由 1: 串口配置模块 (serial)
    // ==========================================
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
    // ==========================================
    // 路由 2: 网络与云平台模块 (network)
    // ==========================================
    else if (module == "network") {
        if (args.size() < 2) {
            qDebug().noquote() << "错误: 指令不完整。请输入 'help network' 查看子命令。";
            return true;
        }

        QString action = args.at(1).toLower();

        if (action == "show" || action == "status") {
            showNetworkConfigs();
        } else if (action == "set") {
            setNetworkConfig(args);
        } else if (action == "save") {
            saveNetworkConfigs();
        } else {
            qDebug().noquote() << "错误: 未知的网络指令 '" << action << "'";
            qDebug().noquote() << "请输入 'help network' 查看支持的指令。";
        }
        return true;
    }

    // 若不是 serial 也不是 network，退回给 main.cpp 报未知命令
    return false;
}

void SerialConfigService::onAvailablePortsChanged()
{
    qDebug().noquote() << "[系统通知] 检测到串口热插拔事件，可用串口已更新。";
}

// ------------------- 串口模块实现 -------------------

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

// 内部帮助函数：优化校验位显示（兼容历史旧数据 0, -1 等）
static QString formatParityDisplay(const QString& parity) {
    if (parity == "0") return "none";
    if (parity == "-1") return "未设置";
    if (parity.isEmpty()) return "未设置";
    return parity; // 正常显示 none, even, odd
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
    // 格式：serial(0) set(1) <设备ID>(2) <串口号>(3) <波特率>(4) [数据位](5) [停止位](6) [校验位](7)
    if (args.size() < 5) {
        qDebug().noquote() << "错误: 参数不足。正确格式: serial set <设备ID> <串口号> <波特率> [数据位] [停止位] [校验位]";
        qDebug().noquote() << "示例: serial set meter COM1 9600 8 1 even";
        return;
    }

    QString key = args.at(2);

    // 1. 校验设备ID
    bool isValidDevice = false;
    for (const auto& dev : std::as_const(m_devices)) {
        if (dev.key == key) { isValidDevice = true; break; }
    }
    if (!isValidDevice) {
        qDebug().noquote() << "错误: 未知的设备 ID:" << key;
        return;
    }

    QVariantMap &cfg = m_tempConfigs[key];

    // 2. 端口赋值（可选告警：如果没在可用列表中，给个提示但不拦截，防止提前配置）
    QString port = args.at(3);
    if (!m_configMgr->availablePorts().contains(port, Qt::CaseInsensitive)) {
        qDebug().noquote() << "⚠️ 警告: 端口" << port << "当前未在系统中检测到，请确保拼写正确或后续接入硬件。";
    }
    cfg["port"] = port;

    // 3. 校验波特率
    QString baud = args.at(4);
    QStringList validBauds = {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200"};
    if (!validBauds.contains(baud)) {
        qDebug().noquote() << "❌ 错误: 无效的波特率" << baud << "。支持的值:" << validBauds.join(", ");
        return;
    }
    cfg["baud"] = baud;

    // 4. 校验数据位
    if (args.size() > 5) {
        QString data = args.at(5);
        QStringList validData = {"5", "6", "7", "8"};
        if (!validData.contains(data)) {
            qDebug().noquote() << "❌ 错误: 无效的数据位" << data << "。支持的值: 5, 6, 7, 8";
            return;
        }
        cfg["data"] = data;
    }

    // 5. 校验停止位
    if (args.size() > 6) {
        QString stop = args.at(6);
        QStringList validStop = {"1", "1.5", "2"};
        if (!validStop.contains(stop)) {
            qDebug().noquote() << "❌ 错误: 无效的停止位" << stop << "。支持的值: 1, 1.5, 2";
            return;
        }
        cfg["stop"] = stop;
    }

    // 6. 校验校验位
    if (args.size() > 7) {
        QString parity = args.at(7).toLower(); // 允许大小写，统一转小写
        if (parity == "none" || parity == "even" || parity == "odd") {
            cfg["parity"] = parity;
        } else {
            qDebug().noquote() << "❌ 错误: 无效的校验位" << parity << "。支持的值: none (无校验), even (偶校验), odd (奇校验)";
            return;
        }
    }

    qDebug().noquote() << "✅ 已临时修改 [" << key << "] 的配置。请注意尚未永久保存，需执行 'serial save' 使其生效。";
}

void SerialConfigService::saveAllSerialConfigs()
{
    bool hasChanges = false;
    QList<DeviceInfo> changedDevices;

    // 1. 判断并收集有修改的设备
    for (int i = 0; i < m_devices.size(); ++i) {
        QString key = m_devices.at(i).key;
        if (m_tempConfigs.value(key) != m_configMgr->loadConfig(key)) {
            hasChanges = true;
            changedDevices.append(m_devices.at(i));
        }
    }

    // 若无修改，直接退出
    if (!hasChanges) {
        qDebug().noquote() << "\n检测到当前没有任何串口配置被修改，无需保存。\n";
        return;
    }

    // 2. 有修改时，只打印有修改的模块配置给用户预览确认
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

    // 进入等待用户 Y/N 确认的状态
    s_waitingForSerialSave = true;
}

// ------------------- 网络与云平台模块实现 -------------------

void SerialConfigService::showNetworkHelp()
{
    qDebug().noquote() << "\n================ 【网络与IP】操作指南 ================";
    qDebug().noquote() << "输入 network show       : 查看当前的云平台地址及网络状态";
    qDebug().noquote() << "输入 network set cloud  : 修改云平台地址 (例如: network set cloud 192.168.1.100)";
    qDebug().noquote() << "输入 network save       : 永久保存你修改的网络参数";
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
    // 格式: network(0) set(1) cloud(2) <地址>(3)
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

    // 调用底层的 Manager 进行持久化
    m_configMgr->saveCloudAddress(m_tempCloudAddress);

    qDebug().noquote() << "\n成功: 云平台地址已保存并生效！\n";
}
