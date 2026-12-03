// 距起点距离、累计里程：起点取第一个有效定位点；速度低于 1 km/h 时不累计(静止时的定位漂移不算里程)

var EARTH_RADIUS = 6371000;

function haversine(lat1, lon1, lat2, lon2) {
    var rad = Math.PI / 180;
    var dLat = (lat2 - lat1) * rad;
    var dLon = (lon2 - lon1) * rad;
    var a = Math.sin(dLat / 2) * Math.sin(dLat / 2)
          + Math.cos(lat1 * rad) * Math.cos(lat2 * rad) * Math.sin(dLon / 2) * Math.sin(dLon / 2);
    return 2 * EARTH_RADIUS * Math.asin(Math.min(1, Math.sqrt(a)));
}

function tick(ctx) {
    var lat = ctx.value('纬度');
    var lon = ctx.value('经度');
    var s = ctx.state;
    if (!isFinite(lat) || !isFinite(lon) || (lat === 0 && lon === 0))
        return {distance: NaN, odometer: s.odometer === undefined ? NaN : s.odometer};
    if (s.startLat === undefined) {
        s.startLat = lat;
        s.startLon = lon;
        s.odometer = 0;
    }
    if (s.lastLat !== undefined && ctx.value('速度') >= 1)
        s.odometer += haversine(s.lastLat, s.lastLon, lat, lon);
    s.lastLat = lat;
    s.lastLon = lon;
    return {distance: haversine(s.startLat, s.startLon, lat, lon), odometer: s.odometer};
}
