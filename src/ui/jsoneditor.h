// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QPlainTextEdit>

namespace nova::ui {
class JsonEditor final : public QPlainTextEdit {
    QWidget *numbers;
    int reported = 0;
    void positionNumbers();
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

  public:
    explicit JsonEditor(QWidget *parent = nullptr);
    QString sourceText() const;
    void markLine(int line);
};
} // namespace nova::ui
