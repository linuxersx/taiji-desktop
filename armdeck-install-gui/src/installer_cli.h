#ifndef ARMDECK_INSTALLER_CLI_H
#define ARMDECK_INSTALLER_CLI_H

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QJsonObject>

class InstallerCli : public QObject {
    Q_OBJECT
public:
    explicit InstallerCli(QObject *parent = nullptr);

    static QString binaryPath();
    static bool isRoot();
    static bool sudoAvailable();

    // Runs a JSON subcommand and returns true on exit 0.  stderr is returned
    // in *error (last non-empty line) for GUI messages.
    bool runJson(const QStringList &args, QJsonObject *out, QString *error,
                 int timeoutMs = 180000);

    // install --json-events, asynchronous.
    void startInstall(const QStringList &args);
    void cancelInstall();
    bool installRunning() const;

signals:
    void event(const QJsonObject &obj);
    void logLine(const QString &line);
    void finished(int exitCode, bool cancelled);

private slots:
    void onStdout();
    void onStderr();
    void onFinished(int code, QProcess::ExitStatus status);

private:
    static QStringList elevated(const QStringList &args);
    QStringList buildArgs(const QStringList &args) const;

    QProcess *m_proc = nullptr;
    QByteArray m_buffer;
    bool m_cancelled = false;
};

#endif
