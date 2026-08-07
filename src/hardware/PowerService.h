/**
 * @file PowerService.h
 * @brief 电源模块控制后台服务（无UI纯命令行版）
 */

#ifndef POWERSERVICE_H
#define POWERSERVICE_H

#include <QObject>
#include <QSettings>
#include <QSerialPort>
#include <QTimer>
#include <QDateTime>
#include <QQueue>
#include <QJsonObject>
#include <QThread>
#include <QStringList>
#include <QSet>

#include "SerialConfigManager.h"
#include "SubDeviceManager.h"

// 电源设备数据结构
struct PowerDeviceData {
    QString id;                   // 设备唯一标识 (DY{timestamp}_{address})
    int address = -1;
    bool hasSetGroup = false;     // 标记是否已经下发过组号指令

    // 业务参数：默认值修改为 -1.0 / -1，用于区分“值为0”和“未获取到数据”
    float ratedPower = -1.0f;       // 0x0011 (Float)
    float moduleTemp = -1.0f;       // 0x0004 (Float)
    int inputPower = -1;            // 0x0048 (Int)
    float phaseAVoltage = -1.0f;    // 0x000C (Float)
    float phaseBVoltage = -1.0f;    // 0x000D (Float)
    float phaseCVoltage = -1.0f;    // 0x000E (Float)
    float vOutReal = -1.0f;         // 0x0013 (Float)
    float iOutReal = -1.0f;         // 0x0012 (Float)

    // 控制与状态
    QString setV = "";          // 设定值电压 (为空表示未设定)
    QString setI = "";          // 设定值电流 (为空表示未设定)
    uint32_t statusWord = 0;    // 0x0040 (Int)
    bool isOff = true;
    QString alarmText = "正常"; // 解析后的中文告警状态
    QString lastReportTime = "-";
    QDateTime lastSettingsTime;

    // 状态机辅助字段
    int resetAttempts = 0;
    bool isInRecovery = false;
};

// 发送队列任务结构体
struct TxTask {
    int addr; // 记录指令发往的地址
    QByteArray frame;
    QString desc;
};

// ======================== 后台独立串口通讯工作者类 ========================
class PowerSerialWorker : public QObject {
    Q_OBJECT
public:
    explicit PowerSerialWorker(QObject *parent = nullptr);
    ~PowerSerialWorker();
    QSerialPort* getSerialPort() const { return m_serial; }

public slots:
    void initPort(const QString &portName, int baud, int dataBits, int stopBits, int parity);
    void closePort();
    void enqueueTx(int addr, const QByteArray &frame, const QString &desc, bool highPriority = false);
    void syncState(const QList<int> &addrs, bool isBooting, int autoSlotIdx);

signals:
    void rxDataParsed(int addr, int reg, float fVal, quint32 uVal, bool isFloat, QByteArray rawFrame, int type);
    void portOpened(bool success, const QString &err);

private slots:
    void handleSerialRead();
    void processTxQueue();
    void doFastPoll(); // 定时轮询告警与状态

private:
    uint32_t pack29bitId(uint8_t dstAddr, uint8_t group);
    QByteArray buildFrame(uint8_t dstAddr, uint8_t func, uint16_t reg, const QByteArray &payload4);

    QSerialPort *m_serial;
    QTimer *m_rxTimeoutTimer;
    QTimer *m_txTimer;
    QTimer *m_fastPollTimer;

    QQueue<TxTask> m_txQueue;
    QByteArray m_rxBuffer;
    bool m_txBusy = false;

    QList<int> m_pollAddrs;
    bool m_isBooting = false;
    int m_autoSlotIdx = 0;
};

// ======================== 电源模块主控服务类 ========================
class PowerService : public QObject {
    Q_OBJECT
    friend class PowerSerialWorker;

public:
    explicit PowerService(QObject *parent = nullptr);
    ~PowerService();

    static PowerService* instance;
    QSerialPort* getSharedSerialPort() const;

    // 命令行指令入口
    bool processCommand(const QString &commandLine);

signals:
    void sigInitPort(const QString &portName, int baud, int dataBits, int stopBits, int parity);
    void sigClosePort();
    void sigEnqueueTx(int addr, const QByteArray &frame, const QString &desc, bool highPriority = false);
    void sigSyncWorkerState(const QList<int> &addrs, bool isBooting, int autoSlotIdx);

private slots:
    void maintainSerialConnection();
    void pollData();
    void onAutoPowerOnTick();
    void onMaintenanceTick();
    void checkAndStartBootSequence();

    // 接收端同步
    void onWorkerDataParsed(int addr, int reg, float fVal, quint32 uVal, bool isFloat, QByteArray rawFrame, int type);
    void onWorkerPortOpened(bool success, const QString &err);

    void onPropertySetRequested(const QString &productKey, const QString &deviceName, const QJsonObject &params, const QString &msgId);
    void onCloudReconnected();

private:
    // 命令行功能实现
    void showHelp();
    void showDeviceList();
    void addDevice(int address);
    void removeDevice(int address);
    void powerOnSlot(int address);
    void powerOffSlot(int address);
    void setPowerParams(int address, float v, float i);

    // 核心业务
    void saveToLocal();
    void loadFromLocal();
    void syncWorkerState();

    void powerOn(int slotIndex);
    void powerOff(int slotIndex);
    void setGroup(int slotIndex, int group);
    void sendSettingsToHardware(int addr, float v, float i);
    void readRegister(int address, int reg);
    void updateDeviceData(int address, int reg, float value, quint32 uValue, bool isFloat);
    bool checkIsOff(uint32_t statusValue);
    QString parseAlarmStatus(uint32_t status);
    QString getRegName(int reg);
    void sendResetCommands(int slotIndex);
    void reportDeviceProperties(PowerDeviceData &dev);

    QByteArray buildFrame(uint8_t dstAddr, uint8_t func, uint16_t reg, const QByteArray &payload4);
    uint32_t pack29bitId(uint8_t dstAddr, uint8_t group);

    QList<PowerDeviceData> m_devices;

    bool m_isBooting = true;
    bool m_startupDelayFinished = false;
    bool m_bootSequencePending = true;

    QThread *m_workerThread;
    PowerSerialWorker *m_worker;

    QTimer *m_reconnectTimer;
    QTimer *m_pollTimer;
    QTimer *m_autoOnTimer;
    QTimer *m_maintenanceTimer;
    QTimer *m_bootDelayTimer;

    int m_autoStep = 0;
    int m_autoSlotIdx = 0;
};

#endif // POWERSERVICE_H
