// SPDX-License-Identifier: GPL-3.0-or-later
#include "closed_loop.h"
#include <QJsonArray>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <utility>

namespace nova::testing {
namespace {
// After the companion reports the reload, the game log gets this long to confirm it (the log is
// polled once a second). A game without Remove Reloading Screen never confirms.
constexpr int LogGraceMs = 2500;
} // namespace

DriftMetrics computeDrift(const QImage &nova, const QImage &minecraft, const QColor &background,
                          int tolerance) {
    DriftMetrics result;
    result.actual = minecraft.convertToFormat(QImage::Format_ARGB32);
    if (!nova.isNull()) {
        result.expected = QImage(nova.size(), QImage::Format_ARGB32);
        result.expected.fill(background);
        QPainter painter(&result.expected);
        painter.drawImage(0, 0, nova.convertToFormat(QImage::Format_ARGB32_Premultiplied));
    }
    if (result.expected.isNull() || result.actual.isNull() ||
        result.expected.size() != result.actual.size())
        return result;
    result.heatmap = QImage(result.expected.size(), QImage::Format_ARGB32);
    qint64 sum = 0;
    for (int y = 0; y < result.expected.height(); ++y) {
        const auto a = reinterpret_cast<const QRgb *>(result.expected.constScanLine(y));
        const auto b = reinterpret_cast<const QRgb *>(result.actual.constScanLine(y));
        const auto out = reinterpret_cast<QRgb *>(result.heatmap.scanLine(y));
        for (int x = 0; x < result.expected.width(); ++x) {
            const int delta = qMax(qMax(qAbs(qRed(a[x]) - qRed(b[x])), qAbs(qGreen(a[x]) - qGreen(b[x]))),
                                   qAbs(qBlue(a[x]) - qBlue(b[x])));
            result.maxDelta = qMax(result.maxDelta, delta);
            sum += delta;
            ++result.total;
            // Matching pixels fade to grey; changed ones turn red by how much they differ.
            if (delta > tolerance) {
                ++result.changed;
                out[x] = qRgb(qMin(255, 120 + delta), 24, 24);
            } else {
                const int grey = qGray(b[x]) / 3 + 40;
                out[x] = qRgb(grey, grey, grey);
            }
        }
    }
    result.meanDelta = double(sum) / result.total;
    return result;
}

QStringList affectedItems(const QStringList &paths, int limit) {
    static const QRegularExpression asset(
        R"((?:^|/)assets/([a-z0-9_.-]+)/(?:items|models/item|models/block|textures/item|textures/block)/([a-z0-9_./-]+)\.(?:json|png(?:\.mcmeta)?)$)");
    QSet<QString> found;
    for (const auto &path : paths) {
        const auto match = asset.match(QString(path).replace('\\', '/').toLower());
        if (match.hasMatch())
            found.insert(match.captured(1) + ':' + match.captured(2));
    }
    QStringList items(found.begin(), found.end());
    items.sort();
    return items.mid(0, limit);
}

QString outcomeText(ClosedLoopReport::Outcome outcome) {
    using O = ClosedLoopReport::Outcome;
    switch (outcome) {
    case O::Passed: return "Pass";
    case O::Drifted: return "Drift";
    case O::ReloadOnly: return "Reloaded";
    case O::Failed: return "Failed";
    case O::TimedOut: return "Timed out";
    case O::Canceled: return "Canceled";
    case O::Superseded: return "Superseded";
    }
    return {};
}

ClosedLoop::ClosedLoop(Hooks h, QObject *parent)
    : QObject(parent), hooks(std::move(h)), debounce(new QTimer(this)), deadline(new QTimer(this)) {
    debounce->setSingleShot(true);
    debounce->setInterval(1500);
    deadline->setSingleShot(true);
    connect(debounce, &QTimer::timeout, this, &ClosedLoop::start);
    connect(deadline, &QTimer::timeout, this, &ClosedLoop::timedOut);
}

void ClosedLoop::setMonitor(GameLogMonitor *monitor) {
    if (log)
        disconnect(log, nullptr, this, nullptr);
    log = monitor;
    if (log)
        connect(log, &GameLogMonitor::changed, this, &ClosedLoop::logChanged);
}

void ClosedLoop::setDebounce(int milliseconds) { debounce->setInterval(qMax(0, milliseconds)); }
void ClosedLoop::setTimeout(int milliseconds) { timeoutMs = qMax(1, milliseconds); }

void ClosedLoop::setStage(Stage stage) {
    if (current == stage)
        return;
    current = stage;
    emit stageChanged(stage);
}

void ClosedLoop::request(const QStringList &paths) {
    for (const auto &path : paths)
        if (!queuedPaths.contains(path))
            queuedPaths << path;
    queued = true;
    // An in-flight run notices at its next step; only one follow-up run is ever queued.
    if (current == Stage::Idle || current == Stage::Waiting) {
        setStage(Stage::Waiting);
        debounce->start();
    }
}

void ClosedLoop::cancel() {
    debounce->stop();
    queued = false;
    queuedPaths.clear();
    if (current == Stage::Idle || current == Stage::Waiting)
        return setStage(Stage::Idle);
    conclude(ClosedLoopReport::Outcome::Canceled, "Canceled before Minecraft's result was compared");
}

void ClosedLoop::start() {
    if (!queued || (current != Stage::Idle && current != Stage::Waiting))
        return;
    queued = false;
    QStringList items = pinned;
    for (const auto &item : affectedItems(std::exchange(queuedPaths, {}), 64 - int(pinned.size())))
        if (!items.contains(item))
            items << item;
    runItems = items.mid(0, 64);
    report = {};
    report.run = ++runs;
    report.items = runItems;
    elapsed.start();
    logConfirmed = companionConfirmed = false;
    const int run = runs;
    setStage(Stage::Syncing);
    QString error;
    const bool synced = hooks.sync && hooks.sync(&error); // may process events (the export runs in the pool)
    if (current != Stage::Syncing || runs != run)
        return; // canceled meanwhile
    if (!synced)
        return conclude(ClosedLoopReport::Outcome::Failed, "Sync failed: " + error);
    if (supersededNow())
        return;
    baselineReloads = log ? log->state().reloads : 0;
    setStage(Stage::Reloading);
    if (!hooks.reload || !hooks.reload(&error))
        return conclude(ClosedLoopReport::Outcome::Failed, "Minecraft did not start reloading: " + error);
    deadline->start(timeoutMs);
}

void ClosedLoop::logChanged() {
    if (current != Stage::Reloading || !log)
        return;
    const auto &state = log->state();
    if (state.reloads > baselineReloads && state.reloadFinished) {
        logConfirmed = true;
        if (companionConfirmed)
            reloadConfirmed("game log");
    }
}

void ClosedLoop::reloadObserved(bool ok, qint64, const QString &error) {
    if (current != Stage::Reloading)
        return;
    if (!ok)
        return conclude(ClosedLoopReport::Outcome::Failed, "Minecraft did not reload: " + error);
    companionConfirmed = true;
    if (log)
        log->poll(); // the reload's end is usually in the log by now
    if (current != Stage::Reloading)
        return;
    if (logConfirmed || !log)
        return reloadConfirmed(logConfirmed ? "game log" : "companion");
    deadline->start(qMin(LogGraceMs, timeoutMs));
}

void ClosedLoop::timedOut() {
    if (current == Stage::Reloading && companionConfirmed)
        return reloadConfirmed("companion"); // no ReloadFinished in the log: the companion's word
    if (current == Stage::Reloading)
        return conclude(ClosedLoopReport::Outcome::TimedOut, "Minecraft did not finish reloading in time");
    if (current == Stage::Capturing)
        return conclude(ClosedLoopReport::Outcome::TimedOut, "Minecraft did not capture the icons in time");
}

void ClosedLoop::reloadConfirmed(const QString &by) {
    deadline->stop();
    report.confirmedBy = by;
    if (supersededNow())
        return;
    if (runItems.isEmpty())
        return conclude(ClosedLoopReport::Outcome::ReloadOnly,
                        "Reloaded in Minecraft; no item in the pack maps to the saved files");
    QString error;
    setStage(Stage::Capturing);
    if (!hooks.capture || !hooks.capture(runItems, &error))
        return conclude(ClosedLoopReport::Outcome::ReloadOnly,
                        "Reloaded in Minecraft, but the icons could not be captured: " + error);
    deadline->start(timeoutMs);
}

void ClosedLoop::iconsCaptured(bool ok, const QJsonObject &result, const QString &error) {
    if (current != Stage::Capturing)
        return;
    deadline->stop();
    if (supersededNow())
        return;
    if (!ok)
        // An older companion refuses the request type; the reload itself was still verified.
        return conclude(ClosedLoopReport::Outcome::ReloadOnly,
                        "Reloaded in Minecraft, but the companion could not capture icons (" + error +
                            "). Restart Minecraft from Nova if its companion is out of date.");
    report.guiScale = result.value("guiScale").toInt(1);
    const QColor background(result.value("background").toString("#8b8b8b"));
    const auto files = result.value("files").toArray();
    int compared = 0, drifted = 0;
    for (qsizetype i = 0; i < runItems.size(); ++i) {
        ClosedLoopItem entry;
        entry.item = runItems[i];
        const QImage game(files.at(i).toString());
        const auto nova = hooks.render ? hooks.render(entry.item, report.guiScale) : QImage();
        entry.drift = computeDrift(nova, game, background);
        if (game.isNull())
            entry.note = "Not an item in this Minecraft version";
        else if (nova.isNull())
            entry.note = "Nova could not draw it";
        else if (!entry.drift.comparable())
            entry.note = "The images differ in size";
        else {
            ++compared;
            drifted += entry.drift.matches() ? 0 : 1;
        }
        report.results.append(entry);
    }
    if (!compared)
        return conclude(ClosedLoopReport::Outcome::ReloadOnly,
                        "Reloaded in Minecraft; none of the saved items could be compared");
    conclude(drifted ? ClosedLoopReport::Outcome::Drifted : ClosedLoopReport::Outcome::Passed,
             drifted ? QString("%1 of %2 items drift from Nova's preview").arg(drifted).arg(compared)
                     : QString("%1 item%2 match Nova's preview").arg(compared).arg(compared == 1 ? "" : "s"));
}

bool ClosedLoop::supersededNow() {
    if (!queued)
        return false;
    conclude(ClosedLoopReport::Outcome::Superseded, "A newer save superseded this run");
    return true;
}

void ClosedLoop::conclude(ClosedLoopReport::Outcome outcome, const QString &message) {
    deadline->stop();
    report.outcome = outcome;
    report.message = message;
    report.elapsedMs = elapsed.isValid() ? elapsed.elapsed() : 0;
    setStage(Stage::Idle);
    emit finished(report);
    if (queued && current == Stage::Idle) { // the follow-up run for saves made meanwhile
        setStage(Stage::Waiting);
        debounce->start();
    }
}

} // namespace nova::testing
