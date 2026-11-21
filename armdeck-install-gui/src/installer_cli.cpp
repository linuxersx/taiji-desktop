#include "installer_cli.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QDebug>
#include <QFile>

#include <signal.h>
#include <unistd.h>

#ifdef Q_OS_LINUX
#include <QDir>
#endif

InstallerCli::InstallerCli(QObject *parent) : QObject(parent) {}

QString InstallerCli::binaryPath()
{
    const QByteArray env = qgetenv("ARMDECK_INSTALL_BIN");
    if (!env.isEmpty())
        return QString::fromLocal8Bit(env);
    return QStringLiteral(ARMDECK_INSTALL_BIN);
}

bool InstallerCli::isRoot()
{
    return geteuid() == 0;
}

bool InstallerCli::sudoAvailable()
{
    if (isRoot()) return true;
    return !QStandardPaths::findExecutable(QStringLiteral("sudo")).isEmpty();
}

QStringList InstallerCli::elevated(const QStringList &args)
{
    QStringList cmd;
    // The GUI runs as armdeck.  The image ships a sudoers rule for the
    // installer (see the package), so -n never prompts.  If the GUI itself is
    // root, call the script directly so SIGTERM reaches the installer's
    // process group without sudo in between.
    if (InstallerCli::isRoot() || qEnvironmentVariableIsSet("ARMDECK_INSTALL_NO_SUDO")) {
        cmd << binaryPath();
    } else {
        cmd << QStringLiteral("sudo") << QStringLiteral("-n");
        cmd << binaryPath();
    }
    cmd << args;
    return cmd;
}

QStringList InstallerCli::buildArgs(const QStringList &args) const
{
    return elevated(args);
}

bool InstallerCli::runJson(const QStringList &args, QJsonObject *out, QString *error,
                           int timeoutMs)
{
    if (error) error->clear();
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    const QStringList cmd = elevated(args);
    p.setProgram(cmd.first());
    p.setArguments(cmd.mid(1));
    p.start();
    if (!p.waitForStarted(5000)) {
        if (error) *error = QStringLiteral("无法启动安装器：%1").arg(p.errorString());
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(2000);
        if (error) *error = QStringLiteral("安装器超时或没有响应");
        return false;
    }
    const QByteArray outBytes = p.readAllStandardOutput();
    const QByteArray errBytes = p.readAllStandardError();
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        QString last;
        const QStringList lines = QString::fromLocal8Bit(errBytes).split('\n', Qt::SkipEmptyParts);
        for (int i = lines.size() - 1; i >= 0; --i) {
            if (!lines.at(i).trimmed().isEmpty()) { last = lines.at(i).trimmed(); break; }
        }
        if (last.isEmpty())
            last = QStringLiteral("安装器退出码 %1").arg(p.exitCode());
        if (error) *error = last;
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(outBytes, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) *error = QStringLiteral("安装器输出不是 JSON：%1").arg(pe.errorString());
        return false;
    }
    if (out) *out = doc.object();
    return true;
}

bool InstallerCli::installRunning() const
{
    return m_proc && m_proc->state() != QProcess::NotRunning;
}

void InstallerCli::startInstall(const QStringList &args)
{
    if (installRunning()) return;
    m_cancelled = false;
    m_buffer.clear();
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    const QStringList cmd = elevated(args);
    m_proc->setProgram(cmd.first());
    m_proc->setArguments(cmd.mid(1));
    // New session: cancel must reach the installer and its cleanup trap, not
    // just sudo/QProcess.
    m_proc->setChildProcessModifier([]() { setsid(); });
    connect(m_proc, &QProcess::readyReadStandardOutput, this, &InstallerCli::onStdout);
    connect(m_proc, &QProcess::readyReadStandardError, this, &InstallerCli::onStderr);
    connect(m_proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &InstallerCli::onFinished);
    m_proc->start();
    if (!m_proc->waitForStarted(5000)) {
        emit event(QJsonObject{{"event", "error"},
                               {"code", 3},
                               {"message", QStringLiteral("无法启动安装器：%1").arg(m_proc->errorString())}});
        m_proc->deleteLater();
        m_proc = nullptr;
        emit finished(3, false);
    }
}

#ifdef Q_OS_LINUX
static QList<qint64> childPids(qint64 parent)
{
    QList<qint64> out;
    const QStringList entries = QDir(QStringLiteral("/proc"))
        .entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool ok = false;
        const qint64 pid = entry.toLongLong(&ok);
        if (!ok) continue;
        QFile f(QStringLiteral("/proc/%1/stat").arg(entry));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray stat = f.readAll();
        const int rp = stat.lastIndexOf(')');
        if (rp < 0) continue;
        const QList<QByteArray> rest = stat.mid(rp + 2).split(' ');
        if (rest.size() > 1 && rest.at(1).toLongLong() == parent)
            out.append(pid);
    }
    return out;
}

static void collectDescendants(qint64 pid, QList<qint64> *out)
{
    for (qint64 c : childPids(pid)) {
        collectDescendants(c, out);
        out->append(c); // deepest first, so cleanup traps run before sudo exits
    }
}
#endif

void InstallerCli::cancelInstall()
{
    if (!installRunning()) return;
    m_cancelled = true;
    const qint64 pid = m_proc->processId();
    if (pid > 0) {
        // The install process runs in its own session.  With sudo's use_pty
        // default the installer can live in a different process group, so
        // signal the whole descendant tree as well as the group.
#ifdef Q_OS_LINUX
        QList<qint64> pids;
        collectDescendants(pid, &pids);
        for (qint64 p : pids)
            ::kill((pid_t)p, SIGTERM);
#endif
        ::kill(-(pid_t)pid, SIGTERM); // setsid(): pgid == pid
    } else {
        m_proc->terminate();
    }
}

void InstallerCli::onStdout()
{
    if (!m_proc) return;
    m_buffer += m_proc->readAllStandardOutput();
    int idx;
    while ((idx = m_buffer.indexOf('\n')) >= 0) {
        QByteArray line = m_buffer.left(idx).trimmed();
        m_buffer.remove(0, idx + 1);
        if (line.isEmpty()) continue;
        QJsonParseError pe;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
        if (pe.error == QJsonParseError::NoError && doc.isObject())
            emit event(doc.object());
    }
}

void InstallerCli::onStderr()
{
    if (!m_proc) return;
    const QByteArray data = m_proc->readAllStandardError();
    const QString text = QString::fromLocal8Bit(data);
    for (const QString &line : text.split('\n', Qt::SkipEmptyParts))
        emit logLine(line);
}

void InstallerCli::onFinished(int code, QProcess::ExitStatus status)
{
    if (m_proc) {
        onStdout(); // flush a final partial line
        onStderr();
    }
    const bool cancelled = m_cancelled;
    if (m_proc) {
        m_proc->deleteLater();
        m_proc = nullptr;
    }
    Q_UNUSED(status);
    emit finished(code, cancelled);
}
