// Markdown & self-contained HTML report builder for VelixHost QJSEngine.
(function () {
    'use strict';

    function formatNum(v, digits) {
        if (v === null || v === undefined || typeof v !== 'number' || !isFinite(v)) {
            return '—';
        }
        var d = typeof digits === 'number' ? digits : 3;
        var abs = Math.abs(v);
        if (abs >= 1000) return v.toFixed(1);
        if (abs >= 100) return v.toFixed(Math.min(d, 2));
        return Number(v.toFixed(d)).toString();
    }

    function formatPct(v) {
        if (v === null || v === undefined || typeof v !== 'number' || !isFinite(v)) {
            return '—';
        }
        var sign = v > 0 ? '+' : '';
        return sign + v.toFixed(2) + '%';
    }

    function escapeHtml(text) {
        return String(text === undefined || text === null ? '' : text)
            .replace(/&/g, '&amp;')
            .replace(/</g, '&lt;')
            .replace(/>/g, '&gt;')
            .replace(/"/g, '&quot;')
            .replace(/'/g, '&#39;');
    }

    function escapeMdCell(text) {
        return String(text === undefined || text === null ? '' : text)
            .replace(/\|/g, '\\|')
            .replace(/\r?\n/g, ' ');
    }

    function formatTime(iso) {
        if (!iso) return '—';
        try {
            var d = new Date(iso);
            if (isNaN(d.getTime())) return String(iso);
            var pad = function (n) { return n < 10 ? ('0' + n) : String(n); };
            return d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) +
                   ' ' + pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds());
        } catch (e) {
            return String(iso);
        }
    }

    function buildMarkdown(baseSnap, targetSnap, diff, title) {
        var reportTitle = String(title || 'VelixHost 实验对比报告').trim();
        var summary = (diff && diff.summary) ? diff.summary : {};
        var rows = (diff && Array.isArray(diff.channels)) ? diff.channels : [];
        var threshold = (diff && diff.thresholdPct) ? diff.thresholdPct : 5;

        var lines = [];
        lines.push('# ' + reportTitle);
        lines.push('');
        lines.push('- **基线快照 (A)**：' + (baseSnap ? baseSnap.label : '—') + '（' + formatTime(baseSnap && baseSnap.createdAt) + '）');
        lines.push('- **对比快照 (B)**：' + (targetSnap ? targetSnap.label : '—') + '（' + formatTime(targetSnap && targetSnap.createdAt) + '）');
        lines.push('- **对齐通道**：' + (summary.matchedCount || 0) + ' 个 · **显著变化**（|Δ| >= ' + threshold + '%）：' +
                   (summary.significantCount || 0) + ' 个 · **最大波动**：' +
                   (summary.maxDeltaChannel ? (summary.maxDeltaChannel + ' (' + (summary.maxAbsDeltaPct || 0).toFixed(2) + '%)') : '—'));
        lines.push('');
        lines.push('| 通道 | 基线均值 | 目标均值 | 均值变化 | 基线峰峰值 | 目标峰峰值 | 峰峰值变化 | RMS变化 | 判定 |');
        lines.push('| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |');

        for (var i = 0; i < rows.length; ++i) {
            var r = rows[i];
            var chLabel = r.unit ? (r.name + ' [' + r.unit + ']') : r.name;
            var bs = r.baseStats || {};
            var ts = r.targetStats || {};
            lines.push('| ' + [
                escapeMdCell(chLabel),
                formatNum(bs.mean),
                formatNum(ts.mean),
                formatPct(r.deltaMeanPct),
                formatNum(bs.p2p),
                formatNum(ts.p2p),
                formatPct(r.deltaP2pPct),
                formatPct(r.deltaRmsPct),
                r.significant ? '显著变化' : '稳定'
            ].join(' | ') + ' |');
        }
        lines.push('');
        return lines.join('\n');
    }

    function buildSvgPath(points, w, h, pad, minY, spanY) {
        if (!Array.isArray(points) || points.length === 0) return '';
        var usableW = w - pad.left - pad.right;
        var usableH = h - pad.top - pad.bottom;
        var cmds = [];
        var started = false;
        for (var i = 0; i < points.length; ++i) {
            var v = points[i];
            if (typeof v !== 'number' || !isFinite(v)) {
                started = false;
                continue;
            }
            var x = pad.left + (points.length > 1 ? (i / (points.length - 1)) * usableW : usableW * 0.5);
            var y = pad.top + usableH - ((v - minY) / spanY) * usableH;
            cmds.push((started ? 'L' : 'M') + x.toFixed(1) + ' ' + y.toFixed(1));
            started = true;
        }
        return cmds.join(' ');
    }

    function buildChannelSvg(row) {
        var baseCurve = Array.isArray(row.baseCurve) ? row.baseCurve : [];
        var targetCurve = Array.isArray(row.targetCurve) ? row.targetCurve : [];
        var minY = Infinity;
        var maxY = -Infinity;
        var scan = function (arr) {
            for (var i = 0; i < arr.length; ++i) {
                var v = arr[i];
                if (typeof v !== 'number' || !isFinite(v)) continue;
                if (v < minY) minY = v;
                if (v > maxY) maxY = v;
            }
        };
        scan(baseCurve);
        scan(targetCurve);
        if (!isFinite(minY) || !isFinite(maxY)) {
            minY = 0;
            maxY = 1;
        }
        if (Math.abs(maxY - minY) < 1e-9) {
            minY -= 1;
            maxY += 1;
        } else {
            var margin = (maxY - minY) * 0.08;
            minY -= margin;
            maxY += margin;
        }
        var spanY = maxY - minY;
        var w = 640;
        var h = 156;
        var pad = { left: 10, right: 10, top: 12, bottom: 14 };
        var basePath = buildSvgPath(baseCurve, w, h, pad, minY, spanY);
        var targetPath = buildSvgPath(targetCurve, w, h, pad, minY, spanY);

        return '<svg viewBox="0 0 ' + w + ' ' + h + '" class="wave-svg" xmlns="http://www.w3.org/2000/svg">' +
               '<line x1="10" y1="' + (h / 2) + '" x2="' + (w - 10) + '" y2="' + (h / 2) + '" stroke="rgba(148,163,184,0.28)" stroke-dasharray="4 4"/>' +
               '<line x1="10" y1="' + (h - 14) + '" x2="' + (w - 10) + '" y2="' + (h - 14) + '" stroke="rgba(148,163,184,0.22)"/>' +
               (basePath ? ('<path d="' + basePath + '" fill="none" stroke="#3B82F6" stroke-width="2" stroke-linejoin="round" stroke-linecap="round"/>') : '') +
               (targetPath ? ('<path d="' + targetPath + '" fill="none" stroke="#10B981" stroke-width="2.1" stroke-linejoin="round" stroke-linecap="round"/>') : '') +
               '</svg>';
    }

    function pctBadgeHtml(val) {
        if (val === null || val === undefined || !isFinite(val)) {
            return '<span class="pill neutral">—</span>';
        }
        var cls = 'neutral';
        if (val > 0.01) cls = 'up';
        else if (val < -0.01) cls = 'down';
        return '<span class="pill ' + cls + '">' + escapeHtml(formatPct(val)) + '</span>';
    }

    function buildHtml(baseSnap, targetSnap, diff, title) {
        var reportTitle = String(title || 'VelixHost 实验对比报告').trim();
        var summary = (diff && diff.summary) ? diff.summary : {};
        var rows = (diff && Array.isArray(diff.channels)) ? diff.channels : [];
        var threshold = (diff && diff.thresholdPct) ? diff.thresholdPct : 5;

        var tableRows = '';
        var chartCards = '';
        for (var i = 0; i < rows.length; ++i) {
            var r = rows[i];
            var bs = r.baseStats || {};
            var ts = r.targetStats || {};
            var chTitle = r.unit ? (r.name + ' (' + r.unit + ')') : r.name;
            tableRows += '<tr>' +
                '<td class="ch">' + escapeHtml(chTitle) + '</td>' +
                '<td class="num">' + escapeHtml(formatNum(bs.mean)) + '</td>' +
                '<td class="num">' + escapeHtml(formatNum(ts.mean)) + '</td>' +
                '<td class="num">' + pctBadgeHtml(r.deltaMeanPct) + '</td>' +
                '<td class="num">' + escapeHtml(formatNum(bs.p2p)) + '</td>' +
                '<td class="num">' + escapeHtml(formatNum(ts.p2p)) + '</td>' +
                '<td class="num">' + pctBadgeHtml(r.deltaP2pPct) + '</td>' +
                '<td class="num">' + pctBadgeHtml(r.deltaRmsPct) + '</td>' +
                '<td class="center">' + (r.significant ? '<span class="pill warn">显著变化</span>' : '<span class="pill ok">稳定</span>') + '</td>' +
                '</tr>';

            chartCards += '<div class="card">' +
                '<div class="card-head">' +
                '<span class="card-title">' + escapeHtml(chTitle) + '</span>' +
                '<span class="card-meta">均值 ' + escapeHtml(formatNum(bs.mean)) + ' → ' + escapeHtml(formatNum(ts.mean)) +
                ' (' + escapeHtml(formatPct(r.deltaMeanPct)) + ') · 峰峰值 ' + escapeHtml(formatNum(bs.p2p)) +
                ' → ' + escapeHtml(formatNum(ts.p2p)) + '</span>' +
                '</div>' +
                buildChannelSvg(r) +
                '</div>';
        }

        return '<!doctype html>\n<html lang="zh-CN">\n<head>\n<meta charset="utf-8">\n' +
            '<title>' + escapeHtml(reportTitle) + '</title>\n' +
            '<style>\n' +
            ':root { --bg:#f8fafc; --card:#ffffff; --text:#0f172a; --muted:#64748b; --border:#e2e8f0; }\n' +
            '@media (prefers-color-scheme: dark) { :root { --bg:#0b1120; --card:#111827; --text:#e2e8f0; --muted:#94a3b8; --border:#1f2937; } }\n' +
            '* { box-sizing:border-box; }\n' +
            'body { margin:0; padding:28px; font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif; background:var(--bg); color:var(--text); line-height:1.5; }\n' +
            '.wrap { max-width:1080px; margin:0 auto; }\n' +
            'h1 { margin:0 0 8px; font-size:24px; }\n' +
            '.sub { color:var(--muted); font-size:13px; margin-bottom:20px; display:flex; flex-wrap:wrap; gap:16px; }\n' +
            '.dot { display:inline-block; width:9px; height:9px; border-radius:50%; margin-right:6px; }\n' +
            '.dot-a { background:#3B82F6; } .dot-b { background:#10B981; }\n' +
            '.kpis { display:grid; grid-template-columns:repeat(4,minmax(0,1fr)); gap:12px; margin-bottom:20px; }\n' +
            '.kpi { background:var(--card); border:1px solid var(--border); border-radius:12px; padding:14px 16px; }\n' +
            '.kpi-label { color:var(--muted); font-size:12px; } .kpi-val { font-size:20px; font-weight:700; margin-top:4px; }\n' +
            '.table-box { background:var(--card); border:1px solid var(--border); border-radius:12px; overflow:hidden; margin-bottom:22px; }\n' +
            'table { width:100%; border-collapse:collapse; font-size:13px; }\n' +
            'th, td { padding:10px 12px; border-bottom:1px solid var(--border); }\n' +
            'th { text-align:left; color:var(--muted); font-weight:600; font-size:12px; }\n' +
            'th.num, td.num { text-align:right; font-variant-numeric:tabular-nums; } td.center { text-align:center; }\n' +
            'tr:last-child td { border-bottom:none; } td.ch { font-weight:600; }\n' +
            '.pill { display:inline-block; padding:2px 8px; border-radius:999px; font-size:11px; font-weight:600; }\n' +
            '.pill.up { background:rgba(16,185,129,0.14); color:#059669; } .pill.down { background:rgba(239,68,68,0.14); color:#dc2626; }\n' +
            '.pill.warn { background:rgba(245,158,11,0.16); color:#d97706; } .pill.ok { background:rgba(16,185,129,0.14); color:#059669; }\n' +
            '.pill.neutral { background:rgba(148,163,184,0.16); color:var(--muted); }\n' +
            '.grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(420px,1fr)); gap:14px; }\n' +
            '.card { background:var(--card); border:1px solid var(--border); border-radius:12px; padding:14px 16px; }\n' +
            '.card-head { display:flex; justify-content:space-between; align-items:baseline; gap:8px; margin-bottom:8px; }\n' +
            '.card-title { font-weight:600; font-size:14px; } .card-meta { color:var(--muted); font-size:12px; }\n' +
            '.wave-svg { width:100%; height:140px; display:block; }\n' +
            '@media print { body { padding:0; } .card, .table-box, .kpi { break-inside:avoid; } }\n' +
            '</style>\n</head>\n<body>\n<div class="wrap">\n' +
            '<h1>' + escapeHtml(reportTitle) + '</h1>\n' +
            '<div class="sub">' +
            '<span><i class="dot dot-a"></i>基线 (A)：<strong>' + escapeHtml(baseSnap ? baseSnap.label : '—') + '</strong> (' + escapeHtml(formatTime(baseSnap && baseSnap.createdAt)) + ')</span>' +
            '<span><i class="dot dot-b"></i>对比 (B)：<strong>' + escapeHtml(targetSnap ? targetSnap.label : '—') + '</strong> (' + escapeHtml(formatTime(targetSnap && targetSnap.createdAt)) + ')</span>' +
            '</div>\n' +
            '<div class="kpis">' +
            '<div class="kpi"><div class="kpi-label">对齐通道数</div><div class="kpi-val">' + (summary.matchedCount || 0) + '</div></div>' +
            '<div class="kpi"><div class="kpi-label">显著变化 (≥ ' + threshold + '%)</div><div class="kpi-val">' + (summary.significantCount || 0) + '</div></div>' +
            '<div class="kpi"><div class="kpi-label">最大波动幅度</div><div class="kpi-val">' + (summary.maxAbsDeltaPct || 0).toFixed(2) + '%</div></div>' +
            '<div class="kpi"><div class="kpi-label">波动最大通道</div><div class="kpi-val">' + escapeHtml(summary.maxDeltaChannel || '—') + '</div></div>' +
            '</div>\n' +
            '<div class="table-box"><table><thead><tr>' +
            '<th>通道</th><th class="num">基线均值</th><th class="num">目标均值</th><th class="num">均值变化</th>' +
            '<th class="num">基线峰峰值</th><th class="num">目标峰峰值</th><th class="num">峰峰值变化</th>' +
            '<th class="num">RMS变化</th><th style="text-align:center">判定</th>' +
            '</tr></thead><tbody>' + tableRows + '</tbody></table></div>\n' +
            '<div class="grid">' + chartCards + '</div>\n' +
            '</div>\n</body>\n</html>\n';
    }

    exports.buildMarkdown = buildMarkdown;
    exports.buildHtml = buildHtml;
})();
