(function () {
    'use strict';

    var appState = {
        snapshots: [],
        selection: { baseId: '', targetId: '' },
        diff: null,
        config: { warnDeltaPct: 5 },
        connected: false,
        liveChannels: 0
    };
    var hydrated = false;
    var activeChannelName = '';
    var hoverNormX = null;
    var toastTimer = null;

    var el = {
        statusSub: document.getElementById('statusSub'),
        labelInput: document.getElementById('labelInput'),
        btnCapture: document.getElementById('btnCapture'),
        btnDemo: document.getElementById('btnDemo'),
        btnCopyMd: document.getElementById('btnCopyMd'),
        btnExportHtml: document.getElementById('btnExportHtml'),
        btnClear: document.getElementById('btnClear'),
        selectBase: document.getElementById('selectBase'),
        selectTarget: document.getElementById('selectTarget'),
        btnDelBase: document.getElementById('btnDelBase'),
        btnDelTarget: document.getElementById('btnDelTarget'),
        btnSwap: document.getElementById('btnSwap'),
        toast: document.getElementById('toast'),
        emptyState: document.getElementById('emptyState'),
        btnEmptyDemo: document.getElementById('btnEmptyDemo'),
        btnEmptyCapture: document.getElementById('btnEmptyCapture'),
        content: document.getElementById('content'),
        kpiMatched: document.getElementById('kpiMatched'),
        kpiSig: document.getElementById('kpiSig'),
        kpiMaxPct: document.getElementById('kpiMaxPct'),
        kpiFrames: document.getElementById('kpiFrames'),
        channelPills: document.getElementById('channelPills'),
        chkFill: document.getElementById('chkFill'),
        chkNorm: document.getElementById('chkNorm'),
        canvasWrap: document.getElementById('canvasWrap'),
        canvas: document.getElementById('waveCanvas'),
        hoverTip: document.getElementById('hoverTip'),
        legendBase: document.getElementById('legendBase'),
        legendTarget: document.getElementById('legendTarget'),
        legendDetail: document.getElementById('legendDetail'),
        thresholdHint: document.getElementById('thresholdHint'),
        diffBody: document.getElementById('diffBody')
    };

    function postToExt(payload) {
        if (window.velix && window.velix.extension) {
            window.velix.extension.postMessage(payload);
        }
    }

    function showToast(text, level) {
        if (!el.toast) return;
        el.toast.textContent = text;
        el.toast.className = 'toast ' + (level || 'success');
        if (toastTimer) clearTimeout(toastTimer);
        toastTimer = setTimeout(function () {
            el.toast.classList.add('hidden');
        }, 3200);
    }

    function fmtNum(v, digits) {
        if (v === null || v === undefined || typeof v !== 'number' || !isFinite(v)) return '—';
        var d = typeof digits === 'number' ? digits : 3;
        var abs = Math.abs(v);
        if (abs >= 1000) return v.toFixed(1);
        if (abs >= 100) return v.toFixed(Math.min(d, 2));
        return Number(v.toFixed(d)).toString();
    }

    function fmtPct(v) {
        if (v === null || v === undefined || typeof v !== 'number' || !isFinite(v)) return '—';
        return (v > 0 ? '+' : '') + v.toFixed(2) + '%';
    }

    function pctBadge(v) {
        var span = document.createElement('span');
        if (v === null || v === undefined || !isFinite(v)) {
            span.className = 'pill neutral';
            span.textContent = '—';
            return span;
        }
        span.className = 'pill ' + (v > 0.01 ? 'up' : (v < -0.01 ? 'down' : 'neutral'));
        span.textContent = fmtPct(v);
        return span;
    }

    function findSnap(id) {
        for (var i = 0; i < appState.snapshots.length; ++i) {
            if (appState.snapshots[i].id === id) return appState.snapshots[i];
        }
        return null;
    }

    function activeRow() {
        var rows = (appState.diff && Array.isArray(appState.diff.channels)) ? appState.diff.channels : [];
        if (rows.length === 0) return null;
        for (var i = 0; i < rows.length; ++i) {
            if (rows[i].name === activeChannelName) return rows[i];
        }
        activeChannelName = rows[0].name;
        return rows[0];
    }

    function renderSelectors() {
        var snaps = appState.snapshots || [];
        var fillSelect = function (sel, selectedId) {
            sel.innerHTML = '';
            if (snaps.length === 0) {
                var emptyOpt = document.createElement('option');
                emptyOpt.value = '';
                emptyOpt.textContent = '（暂无快照）';
                sel.appendChild(emptyOpt);
                sel.disabled = true;
                return;
            }
            sel.disabled = false;
            for (var i = 0; i < snaps.length; ++i) {
                var s = snaps[i];
                var opt = document.createElement('option');
                opt.value = s.id;
                opt.textContent = s.label + ' · ' + (s.channels ? s.channels.length : 0) + 'CH';
                if (s.id === selectedId) opt.selected = true;
                sel.appendChild(opt);
            }
        };
        fillSelect(el.selectBase, appState.selection.baseId);
        fillSelect(el.selectTarget, appState.selection.targetId);
        el.btnDelBase.disabled = snaps.length === 0;
        el.btnDelTarget.disabled = snaps.length === 0;
        el.btnSwap.disabled = snaps.length < 2;
    }

    function renderTable(rows) {
        el.diffBody.innerHTML = '';
        for (var i = 0; i < rows.length; ++i) {
            (function (r) {
                var tr = document.createElement('tr');
                if (r.name === activeChannelName) tr.className = 'selected';
                tr.addEventListener('click', function () {
                    activeChannelName = r.name;
                    renderPills(rows);
                    renderTable(rows);
                    drawChart();
                });

                var bs = r.baseStats || {};
                var ts = r.targetStats || {};

                var tdName = document.createElement('td');
                tdName.textContent = r.unit ? (r.name + ' [' + r.unit + ']') : r.name;
                tr.appendChild(tdName);

                var addNum = function (val) {
                    var td = document.createElement('td');
                    td.className = 'num';
                    td.textContent = fmtNum(val);
                    tr.appendChild(td);
                };
                var addPct = function (val) {
                    var td = document.createElement('td');
                    td.className = 'num';
                    td.appendChild(pctBadge(val));
                    tr.appendChild(td);
                };

                addNum(bs.mean);
                addNum(ts.mean);
                addPct(r.deltaMeanPct);
                addNum(bs.p2p);
                addNum(ts.p2p);
                addPct(r.deltaP2pPct);
                addPct(r.deltaRmsPct);

                var tdStatus = document.createElement('td');
                tdStatus.className = 'center';
                var st = document.createElement('span');
                st.className = 'pill ' + (r.significant ? 'warn' : 'ok');
                st.textContent = r.significant ? '显著变化' : '稳定';
                tdStatus.appendChild(st);
                tr.appendChild(tdStatus);

                el.diffBody.appendChild(tr);
            })(rows[i]);
        }
    }

    function renderPills(rows) {
        el.channelPills.innerHTML = '';
        for (var i = 0; i < rows.length; ++i) {
            (function (r) {
                var btn = document.createElement('button');
                btn.type = 'button';
                btn.className = 'ch-pill' + (r.name === activeChannelName ? ' active' : '') + (r.significant ? ' sig' : '');
                btn.textContent = r.unit ? (r.name + ' (' + r.unit + ')') : r.name;
                btn.addEventListener('click', function () {
                    activeChannelName = r.name;
                    renderPills(rows);
                    renderTable(rows);
                    drawChart();
                });
                el.channelPills.appendChild(btn);
            })(rows[i]);
        }
    }

    function sampleAt(arr, normX) {
        if (!Array.isArray(arr) || arr.length === 0) return null;
        if (arr.length === 1) return arr[0];
        var pos = Math.max(0, Math.min(1, normX)) * (arr.length - 1);
        var lo = Math.floor(pos);
        var hi = Math.min(arr.length - 1, lo + 1);
        var f = pos - lo;
        var a = arr[lo];
        var b = arr[hi];
        if (typeof a !== 'number' || !isFinite(a)) return null;
        if (typeof b !== 'number' || !isFinite(b)) return a;
        return a * (1 - f) + b * f;
    }

    function normalizeArr(arr) {
        var min = Infinity;
        var max = -Infinity;
        for (var i = 0; i < arr.length; ++i) {
            var v = arr[i];
            if (typeof v !== 'number' || !isFinite(v)) continue;
            if (v < min) min = v;
            if (v > max) max = v;
        }
        var span = max - min;
        return arr.map(function (v) {
            if (typeof v !== 'number' || !isFinite(v)) return null;
            return span > 1e-12 ? ((v - min) / span) * 100 : 50;
        });
    }

    function drawChart() {
        var canvas = el.canvas;
        var wrap = el.canvasWrap;
        if (!canvas || !wrap) return;
        var rect = wrap.getBoundingClientRect();
        var w = Math.max(240, Math.floor(rect.width));
        var h = Math.max(160, Math.floor(rect.height));
        var dpr = window.devicePixelRatio || 1;
        if (canvas.width !== Math.floor(w * dpr) || canvas.height !== Math.floor(h * dpr)) {
            canvas.width = Math.floor(w * dpr);
            canvas.height = Math.floor(h * dpr);
        }
        var ctx = canvas.getContext('2d');
        ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        ctx.clearRect(0, 0, w, h);

        var row = activeRow();
        if (!row) return;

        var normMode = !!(el.chkNorm && el.chkNorm.checked);
        var fillBand = !!(el.chkFill && el.chkFill.checked);
        var rawBase = Array.isArray(row.baseCurve) ? row.baseCurve : [];
        var rawTarget = Array.isArray(row.targetCurve) ? row.targetCurve : [];
        var baseCurve = normMode ? normalizeArr(rawBase) : rawBase;
        var targetCurve = normMode ? normalizeArr(rawTarget) : rawTarget;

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
        if (normMode) {
            minY = 0;
            maxY = 100;
        } else {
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
        }

        var pad = { left: 52, right: 14, top: 14, bottom: 24 };
        var plotW = w - pad.left - pad.right;
        var plotH = h - pad.top - pad.bottom;
        var spanY = Math.max(1e-9, maxY - minY);
        var yOf = function (v) { return pad.top + plotH - ((v - minY) / spanY) * plotH; };

        var style = getComputedStyle(document.documentElement);
        var mutedColor = style.getPropertyValue('--muted').trim() || '#94a3b8';

        // Grid + Y labels
        ctx.strokeStyle = 'rgba(148, 163, 184, 0.18)';
        ctx.fillStyle = mutedColor;
        ctx.font = '11px -apple-system, BlinkMacSystemFont, sans-serif';
        ctx.textAlign = 'right';
        ctx.textBaseline = 'middle';
        ctx.lineWidth = 1;

        var ticks = 4;
        for (var g = 0; g <= ticks; ++g) {
            var frac = g / ticks;
            var y = pad.top + plotH * frac;
            var val = maxY - frac * spanY;
            ctx.beginPath();
            ctx.moveTo(pad.left, y);
            ctx.lineTo(pad.left + plotW, y);
            ctx.stroke();
            ctx.fillText(normMode ? (val.toFixed(0) + '%') : fmtNum(val, 2), pad.left - 6, y);
        }

        // Difference shaded band between A and B
        if (fillBand && baseCurve.length > 1 && targetCurve.length > 1) {
            var steps = Math.max(baseCurve.length, targetCurve.length);
            ctx.beginPath();
            for (var s = 0; s < steps; ++s) {
                var u = s / (steps - 1);
                var x = pad.left + u * plotW;
                var vb = sampleAt(baseCurve, u);
                if (vb !== null) {
                    if (s === 0) ctx.moveTo(x, yOf(vb));
                    else ctx.lineTo(x, yOf(vb));
                }
            }
            for (var s2 = steps - 1; s2 >= 0; --s2) {
                var u2 = s2 / (steps - 1);
                var x2 = pad.left + u2 * plotW;
                var vt = sampleAt(targetCurve, u2);
                if (vt !== null) ctx.lineTo(x2, yOf(vt));
            }
            ctx.closePath();
            ctx.fillStyle = 'rgba(16, 185, 129, 0.12)';
            ctx.fill();
        }

        var strokeCurve = function (arr, color, dash) {
            if (!Array.isArray(arr) || arr.length === 0) return;
            ctx.save();
            ctx.strokeStyle = color;
            ctx.lineWidth = 2;
            ctx.lineJoin = 'round';
            ctx.lineCap = 'round';
            if (dash) ctx.setLineDash([5, 4]);
            ctx.beginPath();
            var started = false;
            for (var i = 0; i < arr.length; ++i) {
                var v = arr[i];
                if (typeof v !== 'number' || !isFinite(v)) {
                    started = false;
                    continue;
                }
                var x = pad.left + (arr.length > 1 ? (i / (arr.length - 1)) * plotW : plotW * 0.5);
                var y = yOf(v);
                if (!started) {
                    ctx.moveTo(x, y);
                    started = true;
                } else {
                    ctx.lineTo(x, y);
                }
            }
            ctx.stroke();
            ctx.restore();
        };

        strokeCurve(baseCurve, '#3B82F6', false);
        strokeCurve(targetCurve, '#10B981', false);

        // Hover crosshair
        if (hoverNormX !== null) {
            var cx = pad.left + hoverNormX * plotW;
            ctx.save();
            ctx.strokeStyle = 'rgba(148, 163, 184, 0.65)';
            ctx.setLineDash([3, 3]);
            ctx.beginPath();
            ctx.moveTo(cx, pad.top);
            ctx.lineTo(cx, pad.top + plotH);
            ctx.stroke();
            ctx.restore();

            var vbCur = sampleAt(baseCurve, hoverNormX);
            var vtCur = sampleAt(targetCurve, hoverNormX);
            if (vbCur !== null) {
                ctx.fillStyle = '#3B82F6';
                ctx.beginPath();
                ctx.arc(cx, yOf(vbCur), 4, 0, Math.PI * 2);
                ctx.fill();
            }
            if (vtCur !== null) {
                ctx.fillStyle = '#10B981';
                ctx.beginPath();
                ctx.arc(cx, yOf(vtCur), 4, 0, Math.PI * 2);
                ctx.fill();
            }
            var rawVb = sampleAt(rawBase, hoverNormX);
            var rawVt = sampleAt(rawTarget, hoverNormX);
            var delta = (rawVb !== null && rawVt !== null) ? (rawVt - rawVb) : null;
            el.hoverTip.innerHTML =
                '<div>位置 ' + (hoverNormX * 100).toFixed(0) + '%</div>' +
                '<div style="color:#3B82F6">基线 A：' + fmtNum(rawVb) + (row.unit ? (' ' + row.unit) : '') + '</div>' +
                '<div style="color:#10B981">对比 B：' + fmtNum(rawVt) + (row.unit ? (' ' + row.unit) : '') + '</div>' +
                '<div>差值 Δ：' + (delta === null ? '—' : ((delta > 0 ? '+' : '') + fmtNum(delta))) + '</div>';
            el.hoverTip.classList.remove('hidden');
        } else {
            el.hoverTip.classList.add('hidden');
        }

        // X axis progress hints
        ctx.fillStyle = mutedColor;
        ctx.textBaseline = 'top';
        ctx.textAlign = 'left';
        ctx.fillText('窗口起点 (0%)', pad.left, h - 18);
        ctx.textAlign = 'right';
        ctx.fillText('窗口末端 (100%)', pad.left + plotW, h - 18);
    }

    function render() {
        var snaps = appState.snapshots || [];
        var liveTxt = '当前实时通道：' + (appState.liveChannels || 0) + ' · ' +
                      (appState.connected ? '设备已连接' : '离线 / 演示模式') +
                      ' · 已保存 ' + snaps.length + ' 组快照';
        el.statusSub.textContent = liveTxt;
        renderSelectors();

        var hasDiff = !!(appState.diff && Array.isArray(appState.diff.channels) && appState.diff.channels.length > 0);
        el.emptyState.classList.toggle('hidden', hasDiff);
        el.content.classList.toggle('hidden', !hasDiff);

        if (!hasDiff) {
            return;
        }

        var diff = appState.diff;
        var summary = diff.summary || {};
        var base = findSnap(appState.selection.baseId);
        var target = findSnap(appState.selection.targetId);

        el.kpiMatched.textContent = String(summary.matchedCount || 0);
        el.kpiSig.textContent = String(summary.significantCount || 0);
        el.kpiMaxPct.textContent = (summary.maxAbsDeltaPct || 0).toFixed(2) + '%' +
            (summary.maxDeltaChannel ? (' · ' + summary.maxDeltaChannel) : '');
        el.kpiFrames.textContent = (base ? base.totalFrames : 0) + ' / ' + (target ? target.totalFrames : 0);
        el.thresholdHint.textContent = '显著阈值 ≥ ' + (diff.thresholdPct || 5) + '%';
        el.legendBase.textContent = '基线 A：' + (base ? base.label : '—');
        el.legendTarget.textContent = '对比 B：' + (target ? target.label : '—');

        activeRow();
        renderPills(diff.channels);
        renderTable(diff.channels);
        drawChart();
    }

    // ---- Events ----
    el.btnCapture.addEventListener('click', function () {
        postToExt({ type: 'capture', label: el.labelInput.value });
        el.labelInput.value = '';
    });
    el.labelInput.addEventListener('keydown', function (ev) {
        if (ev.key === 'Enter') el.btnCapture.click();
    });
    el.btnEmptyCapture.addEventListener('click', function () { el.btnCapture.click(); });
    el.btnDemo.addEventListener('click', function () { postToExt({ type: 'loadDemo' }); });
    el.btnEmptyDemo.addEventListener('click', function () { postToExt({ type: 'loadDemo' }); });
    el.btnCopyMd.addEventListener('click', function () { postToExt({ type: 'copyMarkdown' }); });
    el.btnExportHtml.addEventListener('click', function () { postToExt({ type: 'exportHtml' }); });
    el.btnClear.addEventListener('click', function () { postToExt({ type: 'clearAll' }); });
    el.btnSwap.addEventListener('click', function () { postToExt({ type: 'swapPair' }); });

    el.selectBase.addEventListener('change', function () {
        postToExt({ type: 'selectPair', baseId: el.selectBase.value, targetId: el.selectTarget.value });
    });
    el.selectTarget.addEventListener('change', function () {
        postToExt({ type: 'selectPair', baseId: el.selectBase.value, targetId: el.selectTarget.value });
    });
    el.btnDelBase.addEventListener('click', function () {
        if (el.selectBase.value) postToExt({ type: 'deleteSnapshot', id: el.selectBase.value });
    });
    el.btnDelTarget.addEventListener('click', function () {
        if (el.selectTarget.value) postToExt({ type: 'deleteSnapshot', id: el.selectTarget.value });
    });

    el.chkFill.addEventListener('change', drawChart);
    el.chkNorm.addEventListener('change', drawChart);
    el.canvasWrap.addEventListener('mousemove', function (ev) {
        var rect = el.canvasWrap.getBoundingClientRect();
        var plotLeft = 52;
        var plotRight = 14;
        var plotW = Math.max(10, rect.width - plotLeft - plotRight);
        var rel = (ev.clientX - rect.left - plotLeft) / plotW;
        hoverNormX = Math.max(0, Math.min(1, rel));
        drawChart();
    });
    el.canvasWrap.addEventListener('mouseleave', function () {
        hoverNormX = null;
        drawChart();
    });
    window.addEventListener('resize', drawChart);

    // ---- Velix Host Bridge ----
    function requestReady() {
        postToExt({ type: 'ready' });
    }

    if (window.velix && window.velix.extension) {
        window.velix.extension.onMessage(function (msg) {
            if (!msg || typeof msg !== 'object') return;
            if (msg.type === 'state') {
                hydrated = true;
                appState = msg;
                render();
            } else if (msg.type === 'toast') {
                showToast(msg.text || '', msg.level || 'success');
            }
        });
    }
    if (window.velix && typeof window.velix.onTheme === 'function') {
        window.velix.onTheme(function () {
            if (!hydrated) requestReady();
            drawChart();
        });
    }

    window.addEventListener('load', requestReady);
    requestReady();
    setTimeout(function () {
        if (!hydrated) requestReady();
    }, 250);
})();
