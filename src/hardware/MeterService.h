/**
 * @file MeterService.h
 * @brief 电表监控后台服务（无UI纯命令行版）
 */

#ifndef METERSERVICE_H
#define METERSERVICE_H

#include <QObject>
#include <QSerialPort>
#include <QTimer>
#include <QList>
#include <QSettings>
#include <QDateTime>
#include <QJsonObject>
#include <QStringList>

// 引用系统配置管理器与云端设备管理器
#include "SerialConfigManager.h"
#include "SubDeviceManager.h"

/**
 * @struct MeterDevice
 * @brief 电表设备电参结构体 (已去除倍率)
 */
struct MeterDevice {
    QString id;                         // 设备唯一标识 (格式：DB{timestamp}_{address})
    int address = -1;                   // 设备物理地址 (0-255)
    QString lastReportTime = "未更新";   // 最新上报时间

    // 电力核心参数
    double totalActivePower = -1.0;     // 总有功功率 (W)
    double totalApparentPower = -1.0;   // 总视在功率 (VA)
    double totalPowerFactor = -1.0;     // 总功率因素
    double totalActiveEnergy = -1.0;    // 总有功电能 (kWh)

    // 三相电压与电流
    double voltageA = -1.0, voltageB = -1.0, voltageC = -1.0;
    double currentA = -1.0, currentB = -1.0, currentC = -1.0;

    // 分相功率
    double activePowerA = -1.0, activePowerB = -1.0, activePowerC = -1.0;

    // 状态监控
    int failCount = 0;                  // 连续读取失败次数
    bool isAlarm = false;               // 通信异常报警标识
};

class MeterService : public QObject {
    Q_OBJECT

public:
    explicit MeterService(SerialConfigManager *configMgr = nullptr, QObject *parent = nullptr);
    ~MeterService();

    static MeterService* instance;
    QSerialPort* getSharedSerialPort() const;

    // 命令行指令入口
    bool processCommand(const QString &commandLine);

private slots:
    void onCheckSerialStatus();
    void onPollTimerTick();
    void onReadSerialData();

    // 处理云平台下发的属性设置指令
    void onPropertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId);

    // 当云端链路重连成功时执行
    void onCloudReconnected();

private:
    // 命令行功能实现
    void showHelp();
    void showDeviceList();
    void addDevice(int addr);
    void removeDevice(int addr);
    void clearMeter(int addr);
    void refreshMeter(int addr); // ⭐ 新增：在这里声明刷新电表的函数

    // 串口与Modbus底层协议
    void sendModbusRequest(int addr, int reg, int len);
    quint16 calculateCRC(const QByteArray &data);
    void processResponse(const QByteArray &packet);

    // 云端同步与持久化
    void reportDeviceToCloud(const MeterDevice &dev);
    void saveDevices();
    void loadDevices();

    SerialConfigManager *m_configMgr;
    QSerialPort *m_serial;

    QTimer *m_serialTimer;
    QTimer *m_pollTimer;

    QList<MeterDevice> m_devices;

    int m_pollDeviceIdx = 0;
    int m_pollStep = 0;
};

#endif // METERSERVICE_H
