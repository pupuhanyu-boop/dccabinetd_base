#include <QCoreApplication>
#include <QDebug>
#include <QStringList>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaType>
#include <iostream>

#include "Logger.h" // ⭐ 新增：引入你自己的工业级日志系统
#include "CloudManager.h" // ⭐ 新增：引入云端管理器，用于启动连接

#include "SerialConfigService.h"
#include "MeterService.h"
#include "PowerService.h"
#include "SingleLightControl.h"

// 全局指针，用于将 qDebug 的内容重定向到当前连接的客户端套接字
QLocalSocket* g_currentClient = nullptr;

// 自定义消息处理函数：拦截 qDebug/qWarning 等输出
void customMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    // 1. 发给客户端终端（用于 dccmd 实时查看终端交互）
    if (g_currentClient && g_currentClient->isOpen()) {
        g_currentClient->write((msg + "\n").toUtf8());
        g_currentClient->flush();
    }

    // 2. 将 Qt 的底层消息级别映射到你自定义的 Logger 等级
    Logger::LogLevel myLevel;
    switch (type) {
    case QtDebugMsg:
    case QtInfoMsg:
        myLevel = Logger::Info;
        break;
    case QtWarningMsg:
        myLevel = Logger::Warning;
        break;
    case QtCriticalMsg:
    case QtFatalMsg:
        myLevel = Logger::Error;
        break;
    default:
        myLevel = Logger::Info;
        break;
    }

    // 3. 写入工业级日志文件（自动享受 200MB 截断、14天清理、加时间戳等所有高级特性）
    Logger::log(msg, myLevel);
}

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    // 解决跨线程信号槽调用时的 Cannot queue arguments 警告
    qRegisterMetaType<QList<int>>("QList<int>");

    // 1. 安装自定义的日志拦截器 (全局接管 Qt 打印)
    qInstallMessageHandler(customMessageHandler);

    SerialConfigService configService;
    MeterService meterService;
    PowerService powerService;
    SingleLightControl lightControl(SingleLightControl::Module_Light1);

    // =====================================
    // ⭐ 新增：让云平台真正开始拨号连接！
    // =====================================
    CloudManager::instance()->startConnection();

    // 2. 核心命令处理逻辑
    auto handleCommand = [&](const QString &cmdLine) {
        QString trimmedCmdLine = cmdLine.trimmed();
        if (trimmedCmdLine.isEmpty()) return;

        QStringList parts = trimmedCmdLine.split(" ", Qt::SkipEmptyParts);
        QString cmd = parts.first().toLower();

        // (1) 全局退出指令
        if (cmd == "quit" || cmd == "exit") {
            qDebug() << "正在安全退出系统...";
            a.quit();
        }
        // (2) 全局帮助指令
        else if (trimmedCmdLine.toLower() == "help" || trimmedCmdLine == "?") {
            qDebug().noquote() << "\n================ 直流柜纯后台控制系统 ================";
            qDebug().noquote() << "欢迎使用！请输入以下指令查看具体模块的操作指南：";
            qDebug().noquote() << "";
            qDebug().noquote() << "  help serial   --- 查看【串口通信】设置指令";
            qDebug().noquote() << "  help network  --- 查看【网络与IP】设置指令";
            qDebug().noquote() << "  help meter    --- 查看【电表监控】相关指令";
            qDebug().noquote() << "  help power    --- 查看【电源控制】相关指令";
            qDebug().noquote() << "  help light    --- 查看【单灯控制】相关指令";
            qDebug().noquote() << "  help device   --- 查看【其他硬件控制】相关指令 (规划中)";
            qDebug().noquote() << "";
            qDebug().noquote() << "提示: 直接输入 exit 退出系统。";
            qDebug().noquote() << "======================================================\n";
        }
        // (3) 单灯控制帮助
        else if (trimmedCmdLine.toLower() == "help light") {
            qDebug().noquote() << "\n--- 单灯控制指令说明 ---";
            qDebug().noquote() << "light add <mac>                  : 添加设备";
            qDebug().noquote() << "light del <mac>                  : 删除设备";
            qDebug().noquote() << "light ctrl <mac> <sw> <dim>      : 单独控制灯 (例: light ctrl AABBCC 1 80)";
            qDebug().noquote() << "light broadcast <sw> <dim>       : 广播控制所有灯 (例: light broadcast 1 50)";
            qDebug().noquote() << "light net                        : 触发组网检索";
            qDebug().noquote() << "------------------------\n";
        }
        // (4) 模块指令分发
        else if (configService.processCommand(trimmedCmdLine)) {}
        else if (meterService.processCommand(trimmedCmdLine)) {}
        else if (powerService.processCommand(trimmedCmdLine)) {}
        // (5) 单灯控制核心指令分发
        else if (cmd == "light") {
            if (parts.size() >= 3 && parts[1].toLower() == "add") {
                lightControl.cmdAddDevice(parts[2]);
            }
            else if (parts.size() >= 3 && parts[1].toLower() == "del") {
                lightControl.cmdDeleteDevice(parts[2]);
            }
            else if (parts.size() >= 5 && parts[1].toLower() == "ctrl") {
                lightControl.cmdControlLight(parts[2], parts[3].toInt(), parts[4].toInt());
            }
            else if (parts.size() >= 4 && parts[1].toLower() == "broadcast") {
                lightControl.cmdBroadcastControl(parts[2].toInt(), parts[3].toInt());
            }
            else if (parts.size() >= 2 && parts[1].toLower() == "net") {
                lightControl.cmdStartNetworking(false);
            }
            else {
                qDebug() << "❌ 单灯指令格式错误，请输入 'help light' 查看帮助。";
            }
        }
        else {
            qDebug().noquote() << "未知命令: " << trimmedCmdLine;
            qDebug().noquote() << "请输入 'help' 或 '?' 查看系统支持的指令目录。";
        }
    };

    // 3. 建立本地 IPC 服务器监听
    QLocalServer server;
    const QString serverName = "DcCabinetDaemon";
    QLocalServer::removeServer(serverName);

    if (!server.listen(serverName)) {
        qCritical() << "后台服务启动失败, 端口被占用或权限不足:" << server.errorString();
        return -1;
    }

    // 4. 处理客户端发来的连接
    QObject::connect(&server, &QLocalServer::newConnection, [&]() {
        QLocalSocket* clientSocket = server.nextPendingConnection();

        QObject::connect(clientSocket, &QLocalSocket::readyRead, [&, clientSocket]() {
            g_currentClient = clientSocket;
            QString cmdLine = QString::fromUtf8(clientSocket->readAll());

            handleCommand(cmdLine);

            clientSocket->flush();
            clientSocket->disconnectFromServer();
            g_currentClient = nullptr;
        });

        QObject::connect(clientSocket, &QLocalSocket::disconnected, clientSocket, &QLocalSocket::deleteLater);
    });

    qDebug().noquote() << "后台守护进程已启动，IPC名称:" << serverName;

    return a.exec();
}
