// NMEA 0183：一行一条语句，$ 开头，*hh 是校验和(从 $ 后到 * 前所有字符的异或)。
// GGA / RMC 各输出一帧(所有通道取最新值)，VTG / GSA / GSV 只更新状态，TXT 输出一行文字；
// 不是 $ 开头的行原样显示在终端(模块的其他输出、AT 应答等)。校验和不对的语句丢弃。

var state = {lat: NaN, lon: NaN, alt: NaN, speed: NaN, course: NaN, quality: NaN, sats: NaN, hdop: NaN};
var inView = {};  // 各系统(GP / BD / GL / GA …)的可见卫星数

var MAX_LINE = 120;  // 标准规定一条语句不超过 82 个字符，留些余量

function num(text) {
    return text === undefined || text === '' ? NaN : parseFloat(text);
}

// ddmm.mmmm / dddmm.mmmm → 度；南纬、西经为负
function degrees(text, hemisphere) {
    var v = num(text);
    if (isNaN(v)) return NaN;
    var d = Math.floor(v / 100);
    var result = d + (v - d * 100) / 60;
    return hemisphere === 'S' || hemisphere === 'W' ? -result : result;
}

function totalInView() {
    var total = 0, any = false;
    for (var k in inView) { total += inView[k]; any = true; }
    return any ? total : NaN;
}

function frame(length) {
    return {length: length, values: {
        '纬度': state.lat, '经度': state.lon, '海拔': state.alt, '速度': state.speed, '航向': state.course,
        '定位质量': state.quality, '卫星数': state.sats, '可见卫星数': totalInView(), 'HDOP': state.hdop
    }};
}

function sentence(line, length) {
    var star = line.lastIndexOf('*');
    var body = star > 0 ? line.substring(1, star) : line.substring(1);
    if (star > 0) {
        var sum = 0;
        for (var i = 0; i < body.length; i++) sum ^= body.charCodeAt(i);
        if (sum !== parseInt(line.substring(star + 1, star + 3), 16)) return {skip: length};
    }
    var f = body.split(',');
    var address = f[0];
    if (address.charAt(0) === 'P') return {length: length};  // 厂商私有语句
    var talker = address.substring(0, 2);
    var type = address.substring(2);

    if (type === 'GGA') {
        state.quality = num(f[6]);
        var fixed = state.quality > 0;
        state.lat = fixed ? degrees(f[2], f[3]) : NaN;
        state.lon = fixed ? degrees(f[4], f[5]) : NaN;
        state.sats = num(f[7]);
        state.hdop = num(f[8]);
        state.alt = fixed ? num(f[9]) : NaN;
        return frame(length);
    }
    if (type === 'RMC') {
        var valid = f[2] === 'A';
        state.lat = valid ? degrees(f[3], f[4]) : NaN;
        state.lon = valid ? degrees(f[5], f[6]) : NaN;
        state.speed = valid ? num(f[7]) * 1.852 : NaN;  // 节 → km/h
        state.course = valid ? num(f[8]) : NaN;
        if (!valid) state.quality = 0;
        return frame(length);
    }
    if (type === 'VTG') {
        if (!isNaN(num(f[1]))) state.course = num(f[1]);
        if (!isNaN(num(f[7]))) state.speed = num(f[7]);
        return {length: length};
    }
    if (type === 'GSA') {
        if (!isNaN(num(f[16]))) state.hdop = num(f[16]);
        return {length: length};
    }
    if (type === 'GSV') {
        var count = num(f[3]);
        if (!isNaN(count)) inView[talker] = count;
        return {length: length};
    }
    if (type === 'TXT') {
        var text = f.slice(4).join(',');
        return text ? {length: length, text: '定位模块消息：' + text} : {length: length};
    }
    return {length: length};  // 其他语句：认得格式，不出数
}

function parse(b) {
    var nl = find(b, [0x0a], 0);
    var dollar = find(b, [0x24], 0);
    if (dollar > 0 && (nl < 0 || dollar < nl)) {
        // $ 前面有不完整的一行(多半是刚连上时截断的)：有内容就当文字显示
        var head = ascii(b, 0, dollar).replace(/[\r\n]+$/, '');
        return head.trim() ? {length: dollar, text: head} : {skip: dollar};
    }
    if (nl < 0) {
        if (b.length > MAX_LINE * 4) return {skip: b.length};
        return;  // 等这一行收全
    }
    var line = ascii(b, 0, nl).replace(/\r$/, '');
    if (dollar === 0 && line.length <= MAX_LINE) return sentence(line, nl + 1);
    if (/\*[0-9A-Fa-f]{2}$/.test(line)) return {skip: nl + 1};  // 刚连上时截断的半条语句
    return line.trim() ? {length: nl + 1, text: line} : {length: nl + 1};
}
