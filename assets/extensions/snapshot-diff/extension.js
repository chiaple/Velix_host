/// <reference path="./velix-host.d.ts" />
(function () {
    'use strict';

    var analyzer = require('./analyzer.js');
    var report = require('./report.js');

    var PANEL_ID = 'velix.snapshot-diff.panel';
    var TILE_ID = 'velix.snapshot-diff.summary-tile';
    var STATUS_ID = 'velix.snapshot-diff.status';
    var STORAGE_KEY = 'snapshot_diff_state_v1';

    function formatClock(d) {
        var pad = function (n) { return n < 10 ? ('0' + n) : String(n); };
        return pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds());
    }

    function readConfig() {
        var sampleCount = Math.max(32, Math.min(2000, Number(velix.configuration.get('velix.snapshot-diff.sampleCount')) || 400));
        var maxSnapshots = Math.max(2, Math.min(100, Number(velix.configuration.get('velix.snapshot-diff.maxSnapshots')) || 20));
        var warnDeltaPct = Math.max(0.1, Number(velix.configuration.get('velix.snapshot-diff.warnDeltaPct')) || 5);
        var reportTitle = String(velix.configuration.get('velix.snapshot-diff.reportTitle') || 'VelixHost 实验对比报告');
        return {
            sampleCount: sampleCount,
            maxSnapshots: maxSnapshots,
            warnDeltaPct: warnDeltaPct,
            reportTitle: reportTitle
        };
    }

    exports.activate = function (context) {
        var saved = velix.storage.get(STORAGE_KEY, null);
        var state = {
            snapshots: (saved && Array.isArray(saved.snapshots)) ? saved.snapshots : [],
            selection: (saved && saved.selection && typeof saved.selection === 'object')
                ? saved.selection
                : { baseId: '', targetId: '' }
        };

        function findSnapshot(id) {
            for (var i = 0; i < state.snapshots.length; ++i) {
                if (state.snapshots[i].id === id) return state.snapshots[i];
            }
            return null;
        }

        function ensureValidSelection() {
            if (state.snapshots.length === 0) {
                state.selection = { baseId: '', targetId: '' };
                return;
            }
            if (state.snapshots.length === 1) {
                var onlyId = state.snapshots[0].id;
                state.selection = { baseId: onlyId, targetId: onlyId };
                return;
            }
            var base = findSnapshot(state.selection.baseId);
            var target = findSnapshot(state.selection.targetId);
            if (!base) {
                state.selection.baseId = state.snapshots[state.snapshots.length - 2].id;
            }
            if (!target) {
                state.selection.targetId = state.snapshots[state.snapshots.length - 1].id;
            }
        }

        function saveState() {
            ensureValidSelection();
            velix.storage.set(STORAGE_KEY, state);
        }

        function updateStatusBar() {
            var liveChs = velix.channels.list();
            var base = findSnapshot(state.selection.baseId);
            var target = findSnapshot(state.selection.targetId);
            var tip = '点击拍摄当前通道快照（共 ' + state.snapshots.length + ' 组快照 · 当前 ' + liveChs.length + ' 通道）';
            if (base && target && base.id !== target.id) {
                tip += '\n当前对比：' + base.label + ' → ' + target.label;
            }
            velix.window.setStatusBarItem(STATUS_ID, {
                text: '快照 ' + state.snapshots.length,
                tooltip: tip,
                visible: true
            });
        }

        function currentDiff(cfg) {
            ensureValidSelection();
            var base = findSnapshot(state.selection.baseId);
            var target = findSnapshot(state.selection.targetId);
            if (!base || !target) return null;
            return analyzer.compareSnapshots(base, target, cfg.warnDeltaPct);
        }

        function broadcastState() {
            var cfg = readConfig();
            var diff = currentDiff(cfg);
            var liveChs = velix.channels.list();
            var payload = {
                type: 'state',
                snapshots: state.snapshots,
                selection: state.selection,
                diff: diff,
                config: cfg,
                connected: velix.device.isConnected(),
                liveChannels: liveChs.length
            };
            velix.views.postMessage(PANEL_ID, payload);
            velix.views.postMessage(TILE_ID, payload);
            updateStatusBar();
        }

        function enforceCap(maxSnapshots) {
            while (state.snapshots.length > maxSnapshots) {
                state.snapshots.shift();
            }
        }

        function captureSnapshot(customLabel, note) {
            var channels = velix.channels.list();
            if (!channels || channels.length === 0) {
                return {
                    ok: false,
                    reason: '当前没有可采集的通道数据（可先连接设备、导入数据，或点击「演示对比」体验）'
                };
            }
            var cfg = readConfig();
            var stats = velix.channels.stats();
            var now = new Date();
            var prevLatest = state.snapshots.length > 0 ? state.snapshots[state.snapshots.length - 1] : null;
            var label = String(customLabel || '').trim();
            if (!label) {
                label = '实验 #' + (state.snapshots.length + 1) + ' (' + formatClock(now) + ')';
            }

            var capturedChannels = [];
            for (var i = 0; i < channels.length; ++i) {
                var ch = channels[i];
                var range = velix.channels.range(ch.index, { targetPoints: cfg.sampleCount });
                var values = (range && Array.isArray(range.values)) ? range.values : [];
                capturedChannels.push({
                    index: ch.index,
                    name: ch.name || ('CH' + ch.index),
                    unit: ch.unit || '',
                    sampleCount: Number(range && range.sampleCount) || values.length,
                    firstFrame: Number(range && range.firstFrame) || 0,
                    lastFrame: Number(range && range.lastFrame) || 0,
                    decimated: !!(range && range.decimated),
                    stats: analyzer.computeSeriesStats(values),
                    curve: analyzer.resampleCurve(values, 180)
                });
            }

            var snap = {
                id: 'snap-' + now.getTime() + '-' + Math.floor(Math.random() * 10000),
                label: label,
                note: String(note || ''),
                createdAt: now.toISOString(),
                totalFrames: Number(stats && stats.totalFrames) || 0,
                bufferedFrames: Number(stats && stats.bufferedFrames) || 0,
                demo: false,
                channels: capturedChannels
            };

            state.snapshots.push(snap);
            enforceCap(cfg.maxSnapshots);
            if (prevLatest && findSnapshot(prevLatest.id)) {
                state.selection = { baseId: prevLatest.id, targetId: snap.id };
            } else {
                state.selection = { baseId: snap.id, targetId: snap.id };
            }
            saveState();
            broadcastState();
            return { ok: true, snapshot: snap };
        }

        function loadDemoSnapshots() {
            var pair = analyzer.generateDemoPair(Date.now());
            var cfg = readConfig();
            state.snapshots.push(pair.base);
            state.snapshots.push(pair.target);
            enforceCap(cfg.maxSnapshots);
            state.selection = { baseId: pair.base.id, targetId: pair.target.id };
            saveState();
            broadcastState();
            return pair;
        }

        function copyMarkdownReport() {
            var cfg = readConfig();
            var diff = currentDiff(cfg);
            if (!diff || diff.channels.length === 0) {
                velix.window.showWarningMessage('请先拍摄或载入两组实验快照后再复制对比表');
                return false;
            }
            var base = findSnapshot(state.selection.baseId);
            var target = findSnapshot(state.selection.targetId);
            var md = report.buildMarkdown(base, target, diff, cfg.reportTitle);
            velix.clipboard.writeText(md);
            velix.window.setStatusBarMessage('已复制 Markdown 对比表到剪贴板', 3000);
            velix.views.postMessage(PANEL_ID, { type: 'toast', level: 'success', text: '已复制 Markdown 对比表到剪贴板' });
            return true;
        }

        function exportHtmlReport() {
            var cfg = readConfig();
            var diff = currentDiff(cfg);
            if (!diff || diff.channels.length === 0) {
                velix.window.showWarningMessage('请先拍摄或载入两组实验快照后再导出报告');
                return Promise.resolve(false);
            }
            var base = findSnapshot(state.selection.baseId);
            var target = findSnapshot(state.selection.targetId);
            var html = report.buildHtml(base, target, diff, cfg.reportTitle);
            return velix.window.showSaveDialog(html, {
                title: '导出独立 HTML 实验对比报告',
                defaultName: 'velix-snapshot-diff.html',
                filter: 'HTML 报告 (*.html);;所有文件 (*)',
                encoding: 'utf8'
            }).then(function (savedFile) {
                if (savedFile && savedFile.path) {
                    velix.window.setStatusBarMessage('已导出对比报告：' + savedFile.path, 4000);
                    velix.views.postMessage(PANEL_ID, {
                        type: 'toast',
                        level: 'success',
                        text: '已导出报告（' + savedFile.bytesWritten + ' 字节）'
                    });
                    return true;
                }
                return false;
            });
        }

        function exportJsonArchive() {
            if (state.snapshots.length === 0) {
                velix.window.showWarningMessage('当前没有可导出的快照');
                return Promise.resolve(false);
            }
            var payload = JSON.stringify({
                version: 1,
                exportedAt: new Date().toISOString(),
                selection: state.selection,
                snapshots: state.snapshots
            }, null, 2);
            return velix.window.showSaveDialog(payload, {
                title: '导出实验快照 JSON 归档',
                defaultName: 'velix-snapshots.json',
                filter: 'JSON 文件 (*.json);;所有文件 (*)',
                encoding: 'utf8'
            }).then(function (savedFile) {
                if (savedFile && savedFile.path) {
                    velix.views.postMessage(PANEL_ID, {
                        type: 'toast',
                        level: 'success',
                        text: '已保存 JSON 归档（' + savedFile.bytesWritten + ' 字节）'
                    });
                    return true;
                }
                return false;
            });
        }

        function handleViewMessage(msg) {
            if (!msg || typeof msg !== 'object') return;
            var t = String(msg.type || '');
            if (t === 'ready') {
                broadcastState();
            } else if (t === 'capture') {
                var res = captureSnapshot(msg.label, msg.note);
                if (!res.ok) {
                    velix.window.showWarningMessage(res.reason);
                    velix.views.postMessage(PANEL_ID, { type: 'toast', level: 'warning', text: res.reason });
                } else {
                    velix.window.setStatusBarMessage('已拍摄快照：' + res.snapshot.label, 3000);
                    velix.views.postMessage(PANEL_ID, { type: 'toast', level: 'success', text: '已拍摄快照：' + res.snapshot.label });
                }
            } else if (t === 'loadDemo') {
                loadDemoSnapshots();
                velix.window.setStatusBarMessage('已载入两组 PID 调参演示快照', 3000);
                velix.views.postMessage(PANEL_ID, { type: 'toast', level: 'success', text: '已载入「PID 调参前/后」演示快照' });
            } else if (t === 'selectPair') {
                if (msg.baseId) state.selection.baseId = String(msg.baseId);
                if (msg.targetId) state.selection.targetId = String(msg.targetId);
                saveState();
                broadcastState();
            } else if (t === 'swapPair') {
                var tmp = state.selection.baseId;
                state.selection.baseId = state.selection.targetId;
                state.selection.targetId = tmp;
                saveState();
                broadcastState();
            } else if (t === 'renameSnapshot') {
                var targetSnap = findSnapshot(String(msg.id || ''));
                var nextLabel = String(msg.label || '').trim();
                if (targetSnap && nextLabel) {
                    targetSnap.label = nextLabel;
                    saveState();
                    broadcastState();
                }
            } else if (t === 'deleteSnapshot') {
                var rmId = String(msg.id || '');
                state.snapshots = state.snapshots.filter(function (s) { return s.id !== rmId; });
                saveState();
                broadcastState();
            } else if (t === 'clearAll') {
                state.snapshots = [];
                state.selection = { baseId: '', targetId: '' };
                saveState();
                broadcastState();
            } else if (t === 'copyMarkdown') {
                copyMarkdownReport();
            } else if (t === 'exportHtml') {
                return exportHtmlReport();
            } else if (t === 'exportJson') {
                return exportJsonArchive();
            }
        }

        // ---- Commands ----
        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.capture', function () {
                var defaultName = '实验 #' + (state.snapshots.length + 1);
                return velix.window.showInputBox({
                    title: '拍摄实验快照',
                    prompt: '为当前所有通道波形命名（留空则自动按时间编号）',
                    value: defaultName
                }).then(function (label) {
                    if (label === null) return null;
                    var res = captureSnapshot(label);
                    if (!res.ok) {
                        velix.window.showWarningMessage(res.reason);
                        return null;
                    }
                    velix.window.setStatusBarMessage('已拍摄快照：' + res.snapshot.label, 3000);
                    return res.snapshot.id;
                });
            })
        );

        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.quickCapture', function (label) {
                var res = captureSnapshot(label);
                if (!res.ok) {
                    velix.window.showWarningMessage(res.reason);
                    return null;
                }
                velix.window.setStatusBarMessage('快速快照已保存：' + res.snapshot.label, 3000);
                return res.snapshot.id;
            })
        );

        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.compare', function () {
                if (state.snapshots.length < 2) {
                    velix.window.showWarningMessage('至少需要 2 组快照才能对比；可在面板点击「演示对比」或先拍两组快照。');
                    return null;
                }
                var items = state.snapshots.map(function (s) {
                    return {
                        label: s.label,
                        description: s.channels.length + ' 通道 · ' + s.totalFrames + ' 帧',
                        detail: s.createdAt,
                        id: s.id
                    };
                });
                return velix.window.showQuickPick(items, {
                    title: '选择对比快照 (1/2)',
                    placeHolder: '请选择基线快照 (A)…'
                }).then(function (basePick) {
                    if (!basePick) return null;
                    return velix.window.showQuickPick(items, {
                        title: '选择对比快照 (2/2)',
                        placeHolder: '请选择目标快照 (B)…'
                    }).then(function (targetPick) {
                        if (!targetPick) return null;
                        state.selection = { baseId: basePick.id, targetId: targetPick.id };
                        saveState();
                        broadcastState();
                        return state.selection;
                    });
                });
            })
        );

        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.copyMarkdown', function () {
                return copyMarkdownReport();
            })
        );

        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.exportHtml', function () {
                return exportHtmlReport();
            })
        );

        context.subscriptions.push(
            velix.commands.registerCommand('velix.snapshot-diff.clearAll', function () {
                state.snapshots = [];
                state.selection = { baseId: '', targetId: '' };
                saveState();
                broadcastState();
                velix.window.setStatusBarMessage('已清空实验快照', 2500);
                return true;
            })
        );

        // ---- View & Host Listeners ----
        context.subscriptions.push(velix.views.onDidReceiveMessage(PANEL_ID, handleViewMessage));
        context.subscriptions.push(velix.views.onDidReceiveMessage(TILE_ID, handleViewMessage));
        context.subscriptions.push(velix.configuration.onDidChange(function () {
            enforceCap(readConfig().maxSnapshots);
            saveState();
            broadcastState();
        }));
        context.subscriptions.push(velix.device.onDidChangeConnection(function () {
            broadcastState();
        }));
        context.subscriptions.push(velix.channels.onDidUpdate(function () {
            updateStatusBar();
        }));

        ensureValidSelection();
        updateStatusBar();
    };
})();
