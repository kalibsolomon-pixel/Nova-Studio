// SPDX-License-Identifier: GPL-3.0-or-later
#include "jsoneditor.h"
#include "theme.h"
#include <QFontDatabase>
#include <QMouseEvent>
#include <QPainter>
#include <QSyntaxHighlighter>
#include <QTextBlock>

namespace nova::ui {
namespace {
// Colour tokens even while a user is in the middle of typing. Actual JSON
// validation stays with the dialog, which can also check the resource schema.
class JsonColours final : public QSyntaxHighlighter {
  public:
    using QSyntaxHighlighter::QSyntaxHighlighter;
    void highlightBlock(const QString &text) override {
        // Bound formatting work on minified packs and large generated files.
        if (text.size() > 16384 || currentBlock().position() > 512 * 1024)
            return;
        const auto &t = current();
        const int end = int(text.size());
        for (int i = 0; i < end;) {
            const int first = i;
            const auto c = text[i++];
            if (c == '"') {
                while (i < end) {
                    const auto next = text[i++];
                    if (next == '\\' && i < end)
                        ++i;
                    else if (next == '"')
                        break;
                }
                int after = i;
                while (after < end && text[after].isSpace())
                    ++after;
                setFormat(first, i - first, after < end && text[after] == ':' ? t.info : t.success);
            } else if (c.isDigit() || c == '-') {
                while (i < end && (text[i].isDigit() || QStringLiteral(".eE+-").contains(text[i])))
                    ++i;
                setFormat(first, i - first, t.warning);
            } else if (c.isLetter()) {
                while (i < end && text[i].isLetter())
                    ++i;
                const auto word = QStringView(text).sliced(first, i - first);
                if (word == u"true" || word == u"false" || word == u"null")
                    setFormat(first, i - first, t.warning);
            }
        }
    }
};
} // namespace

JsonEditor::JsonEditor(QWidget *parent) : QPlainTextEdit(parent), numbers(new QWidget(this)) {
    auto code = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    code.setFamilies({"Cascadia Mono", "Consolas", code.family()});
    code.setPointSizeF(TypeBody);
    setFont(code);
    setTabStopDistance(4 * QFontMetricsF(code).horizontalAdvance(' '));
    numbers->setObjectName("jsonLineNumbers");
    numbers->setToolTip("Click a line number to select that line");
    numbers->installEventFilter(this);
    connect(this, &QPlainTextEdit::blockCountChanged, this, &JsonEditor::positionNumbers);
    connect(this, &QPlainTextEdit::updateRequest, numbers, [this] { numbers->update(); });
    connect(this, &QPlainTextEdit::cursorPositionChanged, numbers, [this] { numbers->update(); });
    positionNumbers();
    new JsonColours(document());
}
QString JsonEditor::sourceText() const {
    // toPlainText() also normalizes nonbreaking spaces inside JSON strings.
    return document()->toRawText().replace(QChar::ParagraphSeparator, '\n');
}
void JsonEditor::markLine(int line) {
    reported = line;
    const auto block = document()->findBlockByNumber(line - 1);
    if (line > 0 && block.isValid()) {
        QTextEdit::ExtraSelection mark;
        mark.cursor = QTextCursor(block);
        mark.format.setBackground(current().warningSurface);
        mark.format.setProperty(QTextFormat::FullWidthSelection, true);
        setExtraSelections({mark});
    } else {
        setExtraSelections({});
    }
    numbers->update();
}
void JsonEditor::positionNumbers() {
    const int digits = qMax(2, int(QString::number(blockCount()).size()));
    const int width = digits * fontMetrics().horizontalAdvance('9') + 2 * SpaceM;
    if (viewportMargins().left() != width)
        setViewportMargins(width, 0, 0, 0);
    const auto area = viewport()->geometry();
    numbers->setGeometry(area.left() - width, area.top(), width, area.height());
    numbers->update();
}
void JsonEditor::resizeEvent(QResizeEvent *event) {
    QPlainTextEdit::resizeEvent(event);
    positionNumbers();
}
bool JsonEditor::eventFilter(QObject *object, QEvent *event) {
    if (object != numbers)
        return QPlainTextEdit::eventFilter(object, event);
    if (event->type() == QEvent::MouseButtonPress) {
        auto click = static_cast<QMouseEvent *>(event);
        if (click->button() == Qt::LeftButton) {
            auto cursor = cursorForPosition({0, qRound(click->position().y())});
            cursor.movePosition(QTextCursor::StartOfBlock);
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            setTextCursor(cursor);
            setFocus();
            return true;
        }
    }
    if (event->type() != QEvent::Paint)
        return false;
    const auto &theme = current();
    QPainter painter(numbers);
    painter.fillRect(numbers->rect(), theme.base);
    painter.setFont(font());
    const int active = textCursor().blockNumber() + 1;
    for (auto block = firstVisibleBlock(); block.isValid(); block = block.next()) {
        const auto top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        if (top >= numbers->height())
            break;
        const int line = block.blockNumber() + 1;
        painter.setPen(line == reported ? theme.warning : line == active ? theme.text : theme.muted);
        painter.drawText(0, top, numbers->width() - SpaceM, fontMetrics().height(),
                         Qt::AlignRight | Qt::AlignVCenter, QString::number(line));
    }
    return true;
}
} // namespace nova::ui
