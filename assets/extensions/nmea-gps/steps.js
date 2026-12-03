// 「检查定位」：读最近收到的定位通道，看是否满足要求

var QUALITY_NAMES = {0: '未定位', 1: '单点定位', 2: '差分定位', 3: 'PPS', 4: 'RTK 固定解', 5: 'RTK 浮点解', 6: '推算定位'};
var REQUIRED = {'任意定位': [1, 2, 3, 4, 5, 6], '差分及以上': [2, 4, 5], 'RTK 固定解': [4]};

function latest(name) {
    var v = velix.channels.latest(name);
    return typeof v === 'number' ? v : NaN;
}

// 通道是单精度浮点，日志里保留两位小数
function fmt(v) {
    return isNaN(v) ? '无' : String(Math.round(v * 100) / 100);
}

exports.run = function (args, ctx) {
    var quality = latest('定位质量');
    if (isNaN(quality))
        throw new Error('尚未收到定位数据，请确认已选用「NMEA 0183」协议且模块正在输出');
    var sats = latest('卫星数');
    var hdop = latest('HDOP');
    var lat = latest('纬度');
    var lon = latest('经度');
    var qualityName = QUALITY_NAMES[quality] || ('定位质量 ' + quality);
    ctx.log(qualityName + '，卫星数 ' + fmt(sats) + '，HDOP ' + fmt(hdop));

    var allowed = REQUIRED[String(args.quality)] || REQUIRED['任意定位'];
    if (allowed.indexOf(quality) < 0 || isNaN(lat) || isNaN(lon))
        throw new Error('定位不满足要求(' + args.quality + ')：当前为' + qualityName);
    var minSats = Number(args.minSatellites);
    if (!isNaN(minSats) && !(sats >= minSats))
        throw new Error('卫星数 ' + fmt(sats) + ' 低于要求的 ' + minSats);
    var maxHdop = Number(args.maxHdop);
    if (!isNaN(maxHdop) && !(hdop <= maxHdop))
        throw new Error('HDOP ' + fmt(hdop) + ' 高于要求的 ' + maxHdop);
    return lat.toFixed(6) + ',' + lon.toFixed(6);
};
