// gui/main.cpp — 切片预览 GUI（阶段 4，路线 A：独立 Qt 程序驱动已验证的 CLI）
//
// 设计：本程序不链接内核，而是通过子进程调用 prefab_preview_c++.exe 的既有子命令
// （render / manifest / export / ocr / clipboard），自己只负责界面与 JSON 解析。
// 这样内核保持 zig/MSVC-ABI 的已验证产物不变，GUI 可用 MinGW 版 Qt 编译。
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QTextStream>
#include <QSplitter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

#include "third_party/nlohmann/json.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>

namespace {

const char* kDefaultPrefabRoot =
    "G:/HD/sword3-products/tools/CocosCreator/project/assets/Prefab";

QString defaultExePath() {
    // 默认取本程序同目录/上一级的 prefab_preview_c++.exe
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList cands = {appDir + "/prefab_preview_c++.exe",
                               appDir + "/../prefab_preview_c++.exe",
                               appDir + "/../../prefab_preview_c++.exe"};
    for (const QString& c : cands) {
        if (QFileInfo::exists(c)) return QDir(c).absolutePath() + "/prefab_preview_c++.exe";
    }
    return appDir + "/prefab_preview_c++.exe";
}

} // namespace

class MainWindow : public QMainWindow {
public:
    MainWindow(QString exePath, QString prefabRoot) : exePath_(std::move(exePath)),
                                                      prefabRoot_(std::move(prefabRoot)) {
        setWindowTitle(QStringLiteral("Prefab 切片预览（Qt 前端 · 内核 CLI：") + exePath_ + ")");
        resize(1500, 900);

        // ---- 左：prefab 列表 ----
        QWidget* left = new QWidget;
        auto* leftLayout = new QVBoxLayout(left);
        rootEdit_ = new QLineEdit(prefabRoot_);
        filterEdit_ = new QLineEdit;
        filterEdit_->setPlaceholderText(QStringLiteral("过滤（子串匹配）"));
        auto* refreshBtn = new QPushButton(QStringLiteral("刷新列表"));
        prefabList_ = new QListWidget;
        leftLayout->addWidget(new QLabel(QStringLiteral("Prefab 根目录")));
        leftLayout->addWidget(rootEdit_);
        leftLayout->addWidget(filterEdit_);
        leftLayout->addWidget(refreshBtn);
        leftLayout->addWidget(prefabList_, 1);

        // ---- 中：画布 ----
        QWidget* center = new QWidget;
        auto* centerLayout = new QVBoxLayout(center);
        auto* optsRow = new QHBoxLayout;
        luaBox_ = new QCheckBox(QStringLiteral("注入 Lua 动态子控件"));
        noTextBox_ = new QCheckBox(QStringLiteral("不渲染文本"));
        auto* renderBtn = new QPushButton(QStringLiteral("渲染"));
        auto* exportBtn = new QPushButton(QStringLiteral("导出切片"));
        auto* ocrBtn = new QPushButton(QStringLiteral("OCR"));
        auto* bridgeBtn = new QPushButton(QStringLiteral("写剪贴板桥"));
        optsRow->addWidget(renderBtn);
        optsRow->addWidget(exportBtn);
        optsRow->addWidget(ocrBtn);
        optsRow->addWidget(bridgeBtn);
        optsRow->addWidget(luaBox_);
        optsRow->addWidget(noTextBox_);
        optsRow->addStretch(1);
        canvas_ = new QLabel(QStringLiteral("（选中左侧 prefab 后点“渲染”）"));
        canvas_->setAlignment(Qt::AlignCenter);
        canvas_->setMinimumSize(320, 200);
        canvas_->setStyleSheet("QLabel { background: #2b2b2b; color: #bbb; }");
        auto* scroll = new QScrollArea;
        scroll->setWidget(canvas_);
        scroll->setWidgetResizable(true);
        centerLayout->addLayout(optsRow);
        centerLayout->addWidget(scroll, 1);

        // ---- 右：节点树 + 日志 ----
        nodeTree_ = new QTreeWidget;
        nodeTree_->setColumnCount(4);
        nodeTree_->setHeaderLabels({QStringLiteral("节点"), "kind", "type", QStringLiteral("bounds")});
        nodeTree_->header()->setStretchLastSection(true);
        log_ = new QPlainTextEdit;
        log_->setReadOnly(true);
        auto* right = new QSplitter(Qt::Vertical);
        right->addWidget(nodeTree_);
        right->addWidget(log_);

        auto* mainSplit = new QSplitter(Qt::Horizontal);
        mainSplit->addWidget(left);
        mainSplit->addWidget(center);
        mainSplit->addWidget(right);
        mainSplit->setSizes({300, 800, 400});
        setCentralWidget(mainSplit);

        connect(refreshBtn, &QPushButton::clicked, this, [this] { refreshList(); });
        connect(filterEdit_, &QLineEdit::textChanged, this, [this](const QString&) { refreshList(); });
        connect(rootEdit_, &QLineEdit::returnPressed, this, [this] { refreshList(); });
        connect(prefabList_, &QListWidget::itemSelectionChanged, this, [this] { onSelect(); });
        connect(renderBtn, &QPushButton::clicked, this, [this] { renderSelected(); });
        connect(exportBtn, &QPushButton::clicked, this, [this] { exportSelected(); });
        connect(ocrBtn, &QPushButton::clicked, this, [this] { ocrSelected(); });
        connect(bridgeBtn, &QPushButton::clicked, this, [this] { bridgeSelected(); });

        refreshList();
    }

private:
    QString exePath_;
    QString prefabRoot_;
    QLineEdit* rootEdit_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QListWidget* prefabList_ = nullptr;
    QLabel* canvas_ = nullptr;
    QTreeWidget* nodeTree_ = nullptr;
    QPlainTextEdit* log_ = nullptr;
    QCheckBox* luaBox_ = nullptr;
    QCheckBox* noTextBox_ = nullptr;

public:
    // 无界面自检：跑一次 render + manifest，验证 QProcess 接线（供开发期验证）
    bool selfTest(const QString& rel) {
        prefabList_->clear();
        prefabList_->addItem(rel);
        prefabList_->setCurrentRow(0);
        renderSelected();
        const int rows = nodeTree_->topLevelItemCount();
        const bool rendered = QFileInfo::exists(renderedPngPath());
        QTextStream out(stdout);
        out << "selftest render=" << (rendered ? "ok" : "FAIL")
            << " tree_top_rows=" << rows << Qt::endl;
        out.flush();
        return rendered && rows > 0;
    }

private:
    void logLine(const QString& s) {
        log_->appendPlainText(s);
        statusBar()->showMessage(s.left(160), 5000);
    }

    // 运行 CLI，返回 stdout；失败时把 stderr 写入日志并返回空
    QByteArray runCli(const QStringList& args, int timeoutMs = 180000) {
        QProcess proc;
        proc.setProgram(exePath_);
        proc.setArguments(args);
        QElapsedTimer timer;
        timer.start();
        proc.start();
        if (!proc.waitForStarted(15000)) {
            logLine(QStringLiteral("[错误] 无法启动 %1").arg(exePath_));
            return {};
        }
        if (!proc.waitForFinished(timeoutMs)) {
            proc.kill();
            logLine(QStringLiteral("[错误] 超时：%1").arg(args.join(' ')));
            return {};
        }
        const QByteArray out = proc.readAllStandardOutput();
        const QByteArray err = proc.readAllStandardError();
        logLine(QStringLiteral("[cli %1ms rc=%2] %3")
                    .arg(timer.elapsed())
                    .arg(proc.exitCode())
                    .arg(args.join(' ')));
        if (!err.isEmpty()) log_->appendPlainText(QString::fromUtf8(err).trimmed());
        if (proc.exitCode() != 0 && out.isEmpty()) {
            logLine(QStringLiteral("[错误] rc=%1").arg(proc.exitCode()));
        }
        return out;
    }

    QString currentPrefabRel() const {
        QListWidgetItem* item = prefabList_->currentItem();
        return item ? item->text() : QString();
    }

    QString currentPrefabAbs() const {
        const QString rel = currentPrefabRel();
        if (rel.isEmpty()) return {};
        return QDir(rootEdit_->text()).absoluteFilePath(rel);
    }

    QString renderedPngPath() const {
        return QDir(QDir::tempPath()).absoluteFilePath("prefab_gui_render.png");
    }

    void refreshList() {
        const QString root = rootEdit_->text();
        const QString filter = filterEdit_->text().trimmed();
        prefabList_->clear();
        if (!QDir(root).exists()) {
            logLine(QStringLiteral("[错误] 目录不存在：%1").arg(root));
            return;
        }
        QStringList rels;
        std::error_code ec;
        const std::filesystem::path rootPath(root.toStdWString());
        for (std::filesystem::recursive_directory_iterator it(rootPath, ec), end; it != end;
             it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            const QString p = QString::fromStdWString(it->path().wstring());
            if (!p.endsWith(".prefab", Qt::CaseInsensitive)) continue;
            rels << QDir(root).relativeFilePath(p);
            if (rels.size() >= 4000) break;
        }
        rels.sort(Qt::CaseInsensitive);
        int shown = 0;
        for (const QString& r : rels) {
            if (!filter.isEmpty() && !r.contains(filter, Qt::CaseInsensitive)) continue;
            prefabList_->addItem(r);
            if (++shown >= 2000) break;
        }
        logLine(QStringLiteral("共 %1 个 prefab，显示 %2 个").arg(rels.size()).arg(shown));
    }

    void onSelect() {
        const QString rel = currentPrefabRel();
        if (rel.isEmpty()) return;
        statusBar()->showMessage(rel);
    }

    void loadNodeTree() {
        nodeTree_->clear();
        const QString prefab = currentPrefabAbs();
        if (prefab.isEmpty()) return;
        const QByteArray out = runCli({"manifest", "--skeleton-only", prefab});
        if (out.isEmpty()) return;
        try {
            const auto doc = nlohmann::json::parse(out.toStdString());
            const auto& layers = doc.at("layers");
            if (layers.empty()) return;
            std::function<QTreeWidgetItem*(const nlohmann::json&, QTreeWidgetItem*)> add =
                [&](const nlohmann::json& entry, QTreeWidgetItem* parent) -> QTreeWidgetItem* {
                const QString name = QString::fromStdString(entry.value("name", std::string()));
                const QString kind = QString::fromStdString(entry.value("kind", std::string()));
                const QString type = QString::fromStdString(entry.value("type", std::string()));
                QString bounds;
                if (entry.contains("bounds")) {
                    const auto& b = entry.at("bounds");
                    bounds = QStringLiteral("%1,%2 %3x%4")
                                 .arg(b.value("left", 0.0), 0, 'f', 1)
                                 .arg(b.value("top", 0.0), 0, 'f', 1)
                                 .arg(b.value("width", 0.0), 0, 'f', 1)
                                 .arg(b.value("height", 0.0), 0, 'f', 1);
                }
                auto* node = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(nodeTree_);
                node->setText(0, name);
                node->setText(1, kind);
                node->setText(2, type);
                node->setText(3, bounds);
                if (entry.contains("children")) {
                    for (const auto& child : entry.at("children")) add(child, node);
                }
                return node;
            };
            QTreeWidgetItem* root = add(layers.at(0), nullptr);
            if (root) root->setExpanded(true);
        } catch (const std::exception& exc) {
            logLine(QStringLiteral("[错误] manifest JSON 解析失败：%1").arg(exc.what()));
        }
    }

    void renderSelected() {
        const QString prefab = currentPrefabAbs();
        if (prefab.isEmpty()) { logLine(QStringLiteral("请先选择一个 prefab")); return; }
        QStringList args{"render", prefab, "--out", renderedPngPath()};
        if (luaBox_->isChecked()) args << "--lua";
        if (noTextBox_->isChecked()) args << "--no-text";
        if (runCli(args).isEmpty()) return;
        QPixmap pm(renderedPngPath());
        if (pm.isNull()) { logLine(QStringLiteral("[错误] 渲染结果无法加载")); return; }
        canvas_->setPixmap(pm);
        canvas_->resize(pm.size());
        logLine(QStringLiteral("渲染 %1x%2").arg(pm.width()).arg(pm.height()));
        loadNodeTree();
    }

    void exportSelected() {
        const QString prefab = currentPrefabAbs();
        if (prefab.isEmpty()) { logLine(QStringLiteral("请先选择一个 prefab")); return; }
        const QString outDir = QDir(QDir::tempPath()).absoluteFilePath(
            "prefab_gui_export_" + QFileInfo(prefab).completeBaseName());
        QDir(outDir).removeRecursively();
        const QByteArray out = runCli({"export", prefab, "--out-dir", outDir});
        if (out.isEmpty()) return;
        try {
            const auto doc = nlohmann::json::parse(out.toStdString());
            logLine(QStringLiteral("导出 ok=%1 unique=%2 duplicate=%3 → %4")
                        .arg(doc.value("ok", false))
                        .arg(doc.value("unique_files", 0))
                        .arg(doc.value("duplicate_files", 0))
                        .arg(QString::fromStdString(doc.value("output_dir", std::string()))));
        } catch (const std::exception& exc) {
            logLine(QStringLiteral("[错误] export JSON 解析失败：%1").arg(exc.what()));
        }
    }

    void ocrSelected() {
        const QString png = renderedPngPath();
        if (!QFileInfo::exists(png)) { logLine(QStringLiteral("请先渲染")); return; }
        const QByteArray out = runCli({"ocr", png}, 60000);
        if (out.isEmpty()) return;
        try {
            const auto doc = nlohmann::json::parse(out.toStdString());
            logLine(QStringLiteral("[OCR] %1")
                        .arg(QString::fromStdString(doc.value("text", std::string()))));
        } catch (const std::exception& exc) {
            logLine(QStringLiteral("[错误] ocr JSON 解析失败：%1").arg(exc.what()));
        }
    }

    void bridgeSelected() {
        const QString prefab = currentPrefabAbs();
        if (prefab.isEmpty()) { logLine(QStringLiteral("请先选择一个 prefab")); return; }
        const QByteArray out = runCli({"clipboard", "--bridge", prefab, "--node", "1"});
        if (out.isEmpty()) return;
        try {
            const auto doc = nlohmann::json::parse(out.toStdString());
            if (doc.value("ok", false)) {
                logLine(QStringLiteral("桥接 payload → %1")
                            .arg(QString::fromStdString(doc.value("payload_path", std::string()))));
            } else {
                logLine(QStringLiteral("[错误] %1")
                            .arg(QString::fromStdString(doc.value("error", std::string()))));
            }
        } catch (const std::exception& exc) {
            logLine(QStringLiteral("[错误] clipboard JSON 解析失败：%1").arg(exc.what()));
        }
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QString exe = defaultExePath();
    QString root = QString::fromUtf8(kDefaultPrefabRoot);
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); i++) {
        if (args[i] == "--exe" && i + 1 < args.size()) exe = args[++i];
        else if (args[i] == "--prefab-root" && i + 1 < args.size()) root = args[++i];
    }
    MainWindow window(exe, root);
    for (int i = 1; i < args.size(); i++) {
        if (args[i] == "--selftest" && i + 1 < args.size()) {
            const bool ok = window.selfTest(args[i + 1]);
            return ok ? 0 : 1;
        }
    }
    window.show();
    return app.exec();
}