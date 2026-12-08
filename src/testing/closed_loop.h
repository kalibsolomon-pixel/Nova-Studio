// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Live Sync & Compare": after a saved pack file reaches the running test client, Nova checks what
// Minecraft actually draws. One run is save -> sync -> reload -> wait for Minecraft's own
// ReloadFinished (Remove Reloading Screen, from logs/latest.log) -> capture the affected items'
// inventory icons through the companion -> draw the same items in Nova -> pixel drift metrics.
//
// The controller only sequences; every side effect is a hook, so it runs the same against the
// real runtime and in tests. Saves that arrive while a run is in flight supersede it: the run
// stops at its next step and one run with the merged items follows. Each wait is bounded.
#include "gamelog.h"
#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>

class QTimer;
namespace nova::testing {

struct DriftMetrics {
    QImage expected, actual, heatmap; // expected is Nova's drawing on the slot background
    int changed = 0, total = 0, maxDelta = 0;
    double meanDelta = 0; // mean of the per-pixel largest channel difference, 0-255
    bool comparable() const { return total > 0; }
    double changedRatio() const { return total ? double(changed) / total : 0.0; }
    bool matches() const { return comparable() && changed == 0; }
};
// Composites nova on background, then compares it with minecraft pixel by pixel. A pixel changed
// when any colour channel differs by more than tolerance. Different sizes are not comparable.
// The heatmap greys matching pixels and reddens changed ones by how much they differ.
DriftMetrics computeDrift(const QImage &nova, const QImage &minecraft, const QColor &background,
                          int tolerance = 2);

// Item ids (namespace:path) whose inventory icon a saved pack file can change: item definitions,
// item and block models, and item and block textures of the same name. At most limit ids, sorted.
QStringList affectedItems(const QStringList &paths, int limit = 16);

struct ClosedLoopItem {
    QString item, note; // note: why the item was not compared
    DriftMetrics drift;
};
struct ClosedLoopReport {
    enum class Outcome { Passed, Drifted, ReloadOnly, Failed, TimedOut, Canceled, Superseded };
    Outcome outcome = Outcome::Failed;
    QString message, confirmedBy; // confirmedBy: "game log" or "companion"
    QStringList items;
    QList<ClosedLoopItem> results;
    int guiScale = 0;
    qint64 elapsedMs = 0;
    int run = 0;
};
QString outcomeText(ClosedLoopReport::Outcome outcome);

class ClosedLoop : public QObject {
    Q_OBJECT
  public:
    enum class Stage { Idle, Waiting, Syncing, Reloading, Capturing };
    struct Hooks {
        std::function<bool(QString *)> sync;   // export the saved pack into the test game (no reload)
        std::function<bool(QString *)> reload; // ask the game to reload its resources
        // Ask the game to draw these items' icons; the answer arrives through iconsCaptured().
        std::function<bool(const QStringList &, QString *)> capture;
        std::function<QImage(const QString &item, int guiScale)> render; // Nova's drawing, or null
    };
    explicit ClosedLoop(Hooks hooks, QObject *parent = nullptr);
    // The log of the test game; its ReloadFinished ends the reload wait. Optional.
    void setMonitor(GameLogMonitor *monitor);
    void setDebounce(int milliseconds);
    void setTimeout(int milliseconds); // per wait: reload and capture
    void setPinnedItems(const QStringList &items) { pinned = items; }
    // Saved pack files (project-relative). Coalesces: restarts the debounce, merges the items, and
    // supersedes a run that is in flight.
    void request(const QStringList &paths);
    void cancel();
    Stage stage() const { return current; }
    bool active() const { return current != Stage::Idle; }
    bool pending() const { return queued; }
    const ClosedLoopReport &lastReport() const { return report; }

    // Inputs from the companion; connect CompanionLink::reloadFinished and iconsFinished.
    void reloadObserved(bool ok, qint64 durationMs, const QString &error);
    void iconsCaptured(bool ok, const QJsonObject &result, const QString &error);

  signals:
    void stageChanged(Stage stage);
    void finished(const ClosedLoopReport &report);

  private:
    void start();
    void logChanged();
    void reloadConfirmed(const QString &by);
    void timedOut();
    void conclude(ClosedLoopReport::Outcome outcome, const QString &message);
    bool supersededNow(); // a newer save arrived: abandon this run and start the next
    void setStage(Stage stage);
    Hooks hooks;
    QPointer<GameLogMonitor> log;
    QTimer *debounce, *deadline;
    Stage current = Stage::Idle;
    bool queued = false, logConfirmed = false, companionConfirmed = false;
    QStringList queuedPaths, runItems, pinned;
    int baselineReloads = 0, runs = 0, timeoutMs = 60000;
    QElapsedTimer elapsed;
    ClosedLoopReport report;
};

} // namespace nova::testing

Q_DECLARE_METATYPE(nova::testing::ClosedLoopReport)
