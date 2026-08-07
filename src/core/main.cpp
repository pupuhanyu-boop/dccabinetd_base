#include <QCoreApplication>
#include <QDebug>
#include <iostream>
#include <string>
#include <QStringList>
#include <QtGlobal> // 引入 Qt 全局宏定义

// 根据不同的操作系统引入不同的头文件
#ifdef Q_OS_WIN
#include <thread>
#include <QMetaObject>
#else
#include <QSocketNotifier>
#endif

// 推荐直接使用文件名（前提是已经在 CMake 中配置好了 target_include_directories）
#include "SerialConfigService.h"
#include "MeterService.h"
#include "PowerService.h"
#include "SingleLightControl.h" // ⭐ 引入刚刚创建的单灯控制模块

int main(int argc, char *argv[])
{
    QCoreApplication a(argc, argv);

    // 实例化后台服务
    SerialConfigService configService;
    MeterService meterService;
    PowerService powerService;

    // ⭐ 直接实例化单灯控制类 (默认初始化为 1 号模块)
    SingleLightControl lightControl(SingleLightControl::Module_Light1);

    // ==========================================================
    // 核心命令处理逻辑 (提取为公共函数，方便不同平台复用)
    // ==========================================================
    auto handleCommand = [&](const QString &cmdLine) {
        QString trimmedCmdLine = cmdLine.trimmed();
        if (trimmedCmdLine.isEmpty()) return;

        // 提取第一个单词作为主命令 (转为小写)
        QStringList parts = trimmedCmdLine.split(" ", Qt::SkipEmptyParts);
        QString cmd = parts.first().toLower();

        // 1. 全局退出指令
        if (cmd == "quit" || cmd == "exit") {
            qDebug() << "正在安全退出系统...";
            a.quit();
        }
        // 2. 全局帮助指令 (⭐ 修复：严格匹配仅输入 help)
        else if (trimmedCmdLine.toLower() == "help" || trimmedCmdLine == "?") {
            qDebug().noquote() << "\n================ 直流柜纯后台控制系统 ================";
            qDebug().noquote() << "欢迎使用！请输入以下指令查看具体模块的操作指南：";
            qDebug().noquote() << "";
            qDebug().noquote() << "  help serial   --- 查看【串口通信】设置指令";
            qDebug().noquote() << "  help network  --- 查看【网络与IP】设置指令";
            qDebug().noquote() << "  help meter    --- 查看【电表监控】相关指令";
            qDebug().noquote() << "  help power    --- 查看【电源控制】相关指令";
            qDebug().noquote() << "  help light    --- 查看【单灯控制】相关指令"; // ⭐ 单灯模块提示
            qDebug().noquote() << "  help device   --- 查看【其他硬件控制】相关指令 (规划中)";
            qDebug().noquote() << "";
            qDebug().noquote() << "提示: 直接输入 exit 退出系统。";
            qDebug().noquote() << "======================================================\n";
        }
        // ⭐ 修复：在这里拦截 help light 指令
        else if (trimmedCmdLine.toLower() == "help light") {
            qDebug().noquote() << "\n--- 单灯控制指令说明 ---";
            qDebug().noquote() << "light add <mac>                  : 添加设备";
            qDebug().noquote() << "light del <mac>                  : 删除设备";
            qDebug().noquote() << "light ctrl <mac> <sw> <dim>      : 单独控制灯 (例: light ctrl AABBCC 1 80)";
            qDebug().noquote() << "light broadcast <sw> <dim>       : 广播控制所有灯 (例: light broadcast 1 50)";
            qDebug().noquote() << "light net                        : 触发组网检索";
            qDebug().noquote() << "------------------------\n";
        }
        // 3. 模块指令分发：将完整命令传递给各个子服务 (路由)
        else if (configService.processCommand(trimmedCmdLine)) {
            // 如果 SerialConfigService 成功处理了，这里不需要做任何事
        }
        else if (meterService.processCommand(trimmedCmdLine)) {
            // 如果 MeterService 成功处理了，这里不需要做任何事
        }
        else if (powerService.processCommand(trimmedCmdLine)) {
            // 如果 PowerService 成功处理了，这里不需要做任何事
        }
        // ⭐ 单灯控制核心指令分发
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
        // 4. 未知指令处理
        else {
            qDebug().noquote() << "未知命令: " << trimmedCmdLine;
            qDebug().noquote() << "请输入 'help' 或 '?' 查看系统支持的指令目录。";
        }
    };

    // ==========================================================
    // 跨平台终端输入监听实现
    // ==========================================================
#ifdef Q_OS_WIN
    // 【Windows 环境】开辟标准 C++ 后台线程死等键盘输入
    std::thread([&]() {
        std::string line;
        while (std::getline(std::cin, line)) {
            QString cmdLine = QString::fromStdString(line).trimmed();
            if (!cmdLine.isEmpty()) {
                // 跨线程安全调用：将拿到的命令丢回 Qt 主线程去执行，防止崩溃
                QMetaObject::invokeMethod(&a, [&, cmdLine]() {
                    handleCommand(cmdLine);
                });
            }
        }
    }).detach();
#else
    // 【Linux/工控机环境】使用高效的 QSocketNotifier 监听标准输入(0)
    QSocketNotifier *notifier = new QSocketNotifier(qintptr(0), QSocketNotifier::Read, &a);
    QObject::connect(notifier, &QSocketNotifier::activated, [&]() {
        std::string line;
        std::getline(std::cin, line);
        QString cmdLine = QString::fromStdString(line).trimmed();
        handleCommand(cmdLine);
    });
#endif

    qDebug().noquote() << "后端系统已启动并进入守护模式。输入 'help' 查看操作指南。";

    // 进入 Qt 的主事件循环
    return a.exec();
}
