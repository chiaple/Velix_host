// Pure ES5/ES6 statistics & waveform diff analyzer for VelixHost QJSEngine.
(function () {
    'use strict';

    function roundSig(n) {
        if (!isFinite(n)) return null;
        if (Math.abs(n) < 1e-12) return 0;
        return Number(n.toPrecision(6));
    }

    function computeSeriesStats(values) {
        var list = Array.isArray(values) ? values : [];
        var validCount = 0;
        var min = Infinity;
        var max = -Infinity;
        var sum = 0;
        var sumSq = 0;
        var latest = null;

        for (var i = 0; i < list.length; ++i) {
            var v = list[i];
            if (typeof v !== 'number' || !isFinite(v)) continue;
            validCount++;
            if (v < min) min = v;
            if (v > max) max = v;
            sum += v;
            sumSq += v * v;
            latest = v;
        }

        if (validCount === 0) {
            return {
                count: list.length,
                validCount: 0,
                min: null,
                max: null,
                mean: null,
                rms: null,
                std: null,
                p2p: null,
                latest: null
            };
        }

        var mean = sum / validCount;
        var rms = Math.sqrt(sumSq / validCount);
        var varSum = 0;
        for (var j = 0; j < list.length; ++j) {
            var x = list[j];
            if (typeof x !== 'number' || !isFinite(x)) continue;
            var d = x - mean;
            varSum += d * d;
        }
        var std = Math.sqrt(varSum / validCount);
        var p2p = max - min;

        return {
            count: list.length,
            validCount: validCount,
            min: roundSig(min),
            max: roundSig(max),
            mean: roundSig(mean),
            rms: roundSig(rms),
            std: roundSig(std),
            p2p: roundSig(p2p),
            latest: roundSig(latest)
        };
    }

    function resampleCurve(values, maxPoints) {
        var list = Array.isArray(values) ? values : [];
        var clean = [];
        for (var i = 0; i < list.length; ++i) {
            var v = list[i];
            if (typeof v === 'number' && isFinite(v)) {
                clean.push(v);
            }
        }
        var cap = Math.max(16, Math.min(360, Number(maxPoints) || 180));
        if (clean.length <= cap) {
            return clean.map(roundSig);
        }
        var out = [];
        var lastIdx = clean.length - 1;
        for (var k = 0; k < cap; ++k) {
            var pos = (k / (cap - 1)) * lastIdx;
            var lo = Math.floor(pos);
            var hi = Math.min(lastIdx, lo + 1);
            var frac = pos - lo;
            var val = clean[lo] * (1 - frac) + clean[hi] * frac;
            out.push(roundSig(val));
        }
        return out;
    }

    function calcPct(baseVal, targetVal) {
        if (baseVal === null || targetVal === null || !isFinite(baseVal) || !isFinite(targetVal)) {
            return null;
        }
        var denom = Math.abs(baseVal);
        if (denom < 1e-9) {
            if (Math.abs(targetVal - baseVal) < 1e-9) return 0;
            return null;
        }
        return Number((((targetVal - baseVal) / denom) * 100).toFixed(2));
    }

    function calcDelta(baseVal, targetVal) {
        if (baseVal === null || targetVal === null || !isFinite(baseVal) || !isFinite(targetVal)) {
            return null;
        }
        return roundSig(targetVal - baseVal);
    }

    function channelKey(ch) {
        var name = String((ch && ch.name) || '').trim();
        return name ? ('name:' + name) : ('idx:' + String(ch ? ch.index : 0));
    }

    function compareSnapshots(baseSnap, targetSnap, warnDeltaPct) {
        var threshold = Math.max(0.01, Number(warnDeltaPct) || 5);
        var baseChs = (baseSnap && Array.isArray(baseSnap.channels)) ? baseSnap.channels : [];
        var targetChs = (targetSnap && Array.isArray(targetSnap.channels)) ? targetSnap.channels : [];

        var targetMap = {};
        var baseMap = {};
        for (var i = 0; i < targetChs.length; ++i) {
            targetMap[channelKey(targetChs[i])] = targetChs[i];
        }
        for (var j = 0; j < baseChs.length; ++j) {
            baseMap[channelKey(baseChs[j])] = baseChs[j];
        }

        var rows = [];
        var onlyBase = [];
        var onlyTarget = [];
        var significantCount = 0;
        var maxAbsDeltaPct = 0;
        var maxDeltaChannel = '';

        for (var b = 0; b < baseChs.length; ++b) {
            var bc = baseChs[b];
            var key = channelKey(bc);
            var tc = targetMap[key];
            if (!tc) {
                onlyBase.push(bc.name || ('CH' + bc.index));
                continue;
            }
            var bs = bc.stats || {};
            var ts = tc.stats || {};

            var dMean = calcDelta(bs.mean, ts.mean);
            var dMeanPct = calcPct(bs.mean, ts.mean);
            var dRms = calcDelta(bs.rms, ts.rms);
            var dRmsPct = calcPct(bs.rms, ts.rms);
            var dP2p = calcDelta(bs.p2p, ts.p2p);
            var dP2pPct = calcPct(bs.p2p, ts.p2p);
            var dMax = calcDelta(bs.max, ts.max);
            var dMin = calcDelta(bs.min, ts.min);

            var candidates = [dMeanPct, dRmsPct, dP2pPct];
            var peakPct = 0;
            for (var c = 0; c < candidates.length; ++c) {
                if (typeof candidates[c] === 'number' && isFinite(candidates[c])) {
                    var absV = Math.abs(candidates[c]);
                    if (absV > peakPct) peakPct = absV;
                }
            }
            var significant = peakPct >= threshold;
            if (significant) significantCount++;
            if (peakPct >= maxAbsDeltaPct) {
                maxAbsDeltaPct = Number(peakPct.toFixed(2));
                maxDeltaChannel = tc.name || bc.name || ('CH' + tc.index);
            }

            rows.push({
                name: tc.name || bc.name || ('CH' + tc.index),
                unit: tc.unit || bc.unit || '',
                baseIndex: bc.index,
                targetIndex: tc.index,
                baseStats: bs,
                targetStats: ts,
                baseCurve: Array.isArray(bc.curve) ? bc.curve : [],
                targetCurve: Array.isArray(tc.curve) ? tc.curve : [],
                deltaMean: dMean,
                deltaMeanPct: dMeanPct,
                deltaRms: dRms,
                deltaRmsPct: dRmsPct,
                deltaP2p: dP2p,
                deltaP2pPct: dP2pPct,
                deltaMax: dMax,
                deltaMin: dMin,
                peakAbsDeltaPct: Number(peakPct.toFixed(2)),
                significant: significant
            });
        }

        for (var t = 0; t < targetChs.length; ++t) {
            var tcOnly = targetChs[t];
            if (!baseMap[channelKey(tcOnly)]) {
                onlyTarget.push(tcOnly.name || ('CH' + tcOnly.index));
            }
        }

        return {
            baseId: baseSnap ? baseSnap.id : '',
            targetId: targetSnap ? targetSnap.id : '',
            thresholdPct: threshold,
            channels: rows,
            onlyBase: onlyBase,
            onlyTarget: onlyTarget,
            summary: {
                matchedCount: rows.length,
                onlyBaseCount: onlyBase.length,
                onlyTargetCount: onlyTarget.length,
                significantCount: significantCount,
                maxAbsDeltaPct: maxAbsDeltaPct,
                maxDeltaChannel: maxDeltaChannel
            }
        };
    }

    function buildChannelRecord(index, name, unit, values) {
        return {
            index: index,
            name: name,
            unit: unit,
            sampleCount: values.length,
            firstFrame: 1,
            lastFrame: values.length,
            decimated: false,
            stats: computeSeriesStats(values),
            curve: resampleCurve(values, 180)
        };
    }

    function generateDemoPair(nowMs) {
        var t0 = Number(nowMs) || Date.now();
        var n = 160;
        var rpmBefore = [];
        var rpmAfter = [];
        var curBefore = [];
        var curAfter = [];
        var tempBefore = [];
        var tempAfter = [];

        for (var i = 0; i < n; ++i) {
            var u = i / (n - 1);
            // PID 调参前：较大超调与欠阻尼振荡
            var oscBefore = Math.exp(-3.1 * u) * Math.sin(u * Math.PI * 7.5);
            rpmBefore.push(2400 - 420 * Math.exp(-4.2 * u) + 390 * oscBefore);
            curBefore.push(4.6 + 2.8 * Math.exp(-3.4 * u) + 1.45 * Math.abs(oscBefore));
            tempBefore.push(44.2 + 9.4 * (1 - Math.exp(-2.2 * u)) + 0.35 * Math.sin(i * 0.25));

            // PID 调参后：阻尼收敛更快、稳态波动与发热降低
            var oscAfter = Math.exp(-7.4 * u) * Math.sin(u * Math.PI * 3.8);
            rpmAfter.push(2400 - 380 * Math.exp(-7.8 * u) + 95 * oscAfter);
            curAfter.push(3.85 + 1.35 * Math.exp(-6.2 * u) + 0.32 * Math.abs(oscAfter));
            tempAfter.push(43.8 + 5.6 * (1 - Math.exp(-2.6 * u)) + 0.14 * Math.sin(i * 0.25));
        }

        var d1 = new Date(t0 - 180000);
        var d2 = new Date(t0);
        var baseSnap = {
            id: 'demo-base-' + t0,
            label: 'PID 调参前 (演示)',
            note: '默认 PI 参数阶跃响应',
            createdAt: d1.toISOString(),
            totalFrames: 1600,
            bufferedFrames: 1600,
            demo: true,
            channels: [
                buildChannelRecord(0, '电机转速', 'rpm', rpmBefore),
                buildChannelRecord(1, '母线电流', 'A', curBefore),
                buildChannelRecord(2, '驱动温度', '°C', tempBefore)
            ]
        };

        var targetSnap = {
            id: 'demo-target-' + t0,
            label: 'PID 调参后 (演示)',
            note: '加入微分阻尼与前馈补偿后',
            createdAt: d2.toISOString(),
            totalFrames: 3200,
            bufferedFrames: 1600,
            demo: true,
            channels: [
                buildChannelRecord(0, '电机转速', 'rpm', rpmAfter),
                buildChannelRecord(1, '母线电流', 'A', curAfter),
                buildChannelRecord(2, '驱动温度', '°C', tempAfter)
            ]
        };

        return { base: baseSnap, target: targetSnap };
    }

    exports.computeSeriesStats = computeSeriesStats;
    exports.resampleCurve = resampleCurve;
    exports.compareSnapshots = compareSnapshots;
    exports.generateDemoPair = generateDemoPair;
})();
