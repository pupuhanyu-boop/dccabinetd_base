/**
 * @file SingleLightControl.h
 * @brief 纯后端单灯控制模块（移除所有UI依赖）
 */

#ifndef SINGLELIGHTCONTROL_H
#define SINGLELIGHTCONTROL_H

#include <QObject>
#include <QSettings>
#include <QSerialPort>
#include <QTimer>
#include <QDateTime>
#include <QJsonObject>
#include <QMap>
#include <QQueue>
#include <QStringList>

#include "SubDeviceManager.h"

struct DeviceData {
    QString id;
    bool online = false;
    int sw = 0;
    int dim = 0;
    QString temperature = "--";
    QString voltage = "--";
    QString current = "--";
    QString power = "--";
    bool human_sw = false;
    int first_bright = 0;
    int first_time = 0;
    int second_bright = 0;
    int second_time = 0;
    bool selected = false;
    QDateTime lastResponseTime;
    int failCount = 0;
    qint64 lastCloudRegTime = 0;
};

// 多级优先级任务队列
enum TaskPriority {
    Priority_UI = 0,       // 最高优先级：手动/外部指令控制
    Priority_Platform = 1, // 中等优先级：平台云端控制
    Priority_Poll = 2      // 最低优先级：后台轮询查询
};

enum TaskType {
    Task_Control,       // 控制指令
    Task_SensorConfig,  // 传感器配置指令
    Task_Query          // 查询指令
};

struct QueueTask {
    QString mac;
    int cmdLen;
    QString innerCmd;
    TaskType type;
    int targetSw;
    int targetDim;
    TaskPriority priority;
    int maxRetries;
    int retries = 0;
};

struct PendingTask {
    QueueTask task;
    qint64 sendTime;
};

class SingleLightControl : public QObject {
    Q_OBJECT
public:
    enum ModuleId { Module_Light1 = 1, Module_Light2 = 2, Module_Light3 = 3 };
    enum WhitelistOpState { Op_Idle, Op_Adding, Op_Deleting };

    explicit SingleLightControl(ModuleId moduleId, QObject *parent = nullptr);
    ~SingleLightControl();

    QSerialPort* getSharedSerialPort() const;
    void executeAutoLinkage(int sw, int dim);
    qint64 sendSerialData(const QByteArray &data);

    // 供外部指令模块调用的底层发送接口
    void sendExternalCommand(const QString &mac, int validLen, const QString &innerCmd);
    void externalControlAll(int sw, int dim);

    // ================= ⭐ 供外部指令系统调用的纯后端操作 API =================
    void cmdControlLight(const QString &mac, int sw, int dim);
    void cmdConfigSensor(const QString &mac, bool human_sw, int b1, int t1, int b2, int t2);
    void cmdGroupSensorOff();
    void cmdBroadcastControl(int sw, int dim);
    void cmdAddDevice(const QString &mac);
    void cmdDeleteDevice(const QString &mac);
    void cmdStartNetworking(bool isAuto = false);
    void cmdAddWhitelist(const QStringList &macs);
    void cmdDeleteWhitelist(const QStringList &macs);
    void cmdQueryWhitelist();
    void cmdShowDeviceList();                       // ⭐ 新增：打印设备列表
    void cmdShowDeviceInfo(const QString &mac);     // ⭐ 新增：打印指定设备详细参数
    // =========================================================================

signals:
    void serialDataReceived(const QString &data);
    void deviceStatusUpdated(const QString &mac); // 设备状态更新通知
    void whitelistQueried(const QStringList &macs); // 白名单查询结果通知
    void operationMessage(const QString &msg, bool isError); // 后端操作提示/错误日志

private slots:
    void maintainSerialConnection();
    void onReadyRead();
    void handleResponse(const QString &data);
    void pollDevices();
    void onPropertySetRequested(const QString &productKey, const QString &deviceName,
                                const QJsonObject &params, const QString &msgId);
    void doSaveSettings();
    void onCloudReconnected();
    void processQueue();

private:
    void reportDeviceToCloud(DeviceData &dev);
    void saveSettings();
    void loadSettings();
    void sendCommand(const QString &mac, int validLen, const QString &innerCmd);
    void checkStatusWithRetry(const QString &mac);
    void executeCommandWithRepeat(const QString &mac, int validLen, const QString &innerCmd, TaskPriority priority = Priority_UI);

    void enqueueTask(const QueueTask& task);
    void removeDuplicateTasks(QQueue<QueueTask>& q, const QueueTask& t);

    QQueue<QueueTask> m_uiQueue;
    QQueue<QueueTask> m_platformQueue;
    QQueue<QueueTask> m_pollQueue;
    QMap<QString, PendingTask> m_pendingTasks;

    ModuleId m_moduleId;
    QList<DeviceData> m_deviceList;
    int m_pollIndex = 0;

    QSerialPort *m_serial;
    QByteArray m_rxBuffer;
    QSettings   *m_settings;
    QTimer      *m_pollTimer;
    QTimer      *m_reconnectTimer;
    QTimer      *m_queueTimer;
    QMap<QString, QTimer*> m_repeatTimers;

    bool m_needSave = false;
    bool m_queryingWhitelist = false;
    QStringList m_whitelistMacs;
    WhitelistOpState m_whitelistOpState = Op_Idle;
};

#endif // SINGLELIGHTCONTROL_H
