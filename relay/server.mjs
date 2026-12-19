import http from 'node:http';
import {createHash, randomBytes, timingSafeEqual} from 'node:crypto';
import {createReadStream, existsSync, readFileSync, stat, statSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
import {join} from 'node:path';
import {WebSocketServer, WebSocket} from 'ws';

const root = fileURLToPath(new URL('.', import.meta.url));
const web = process.env.VELIX_WEB_DIR || join(root, 'dist');
const key = process.env.VELIX_HOST_KEY || '';
const bind = process.env.BIND || '127.0.0.1';
if (!key && !['127.0.0.1','::1'].includes(bind))
  throw Error('Set VELIX_HOST_KEY before exposing a relay');
const fontCandidates = [
  process.env.VELIX_FONT,
  '/usr/share/fonts/truetype/wqy/wqy-microhei.ttc',
  '/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc'
].filter(Boolean);
const fontPath = fontCandidates.find(p => existsSync(p)) || fontCandidates[0];
const files = new Map([
  ['/Velix.js', [join(web,'Velix.js'), 'text/javascript', true]],
  ['/qtloader.js', [join(web,'qtloader.js'), 'text/javascript', true]],
  ['/Velix.wasm', [join(web,'Velix.wasm'), 'application/wasm', true]],
  ['/api/font', [fontPath, 'font/collection', false]]
]);
function wasmVersion() {
  try {
    const w = statSync(join(web, 'Velix.wasm'));
    const j = statSync(join(web, 'Velix.js'));
    return `${w.size}-${Math.trunc(w.mtimeMs)}-${Math.trunc(j.mtimeMs)}`;
  } catch { return ''; }
}
const indexHtml = readFileSync(join(root, 'index.html'), 'utf8');
function clientIp(req) {
  return (process.env.VELIX_TRUST_PROXY === '1' && req.headers['x-real-ip']) || req.socket.remoteAddress;
}
const server = http.createServer((req,res) => {
  const qIndex = req.url.indexOf('?');
  const path = qIndex >= 0 ? req.url.slice(0, qIndex) : req.url;
  const query = qIndex >= 0 ? new URLSearchParams(req.url.slice(qIndex + 1)) : null;
  res.setHeader('X-Content-Type-Options','nosniff');
  res.setHeader('Referrer-Policy','no-referrer');
  res.setHeader('X-Frame-Options','DENY');
  res.setHeader('Cache-Control','no-cache');
  if (req.method !== 'GET' && req.method !== 'HEAD') return res.writeHead(405).end();
  if (path === '/health') {
    res.setHeader('X-Velix-Service','relay');
    return res.end('ok');
  }
  const probe = /^\/api\/probe\/([a-f0-9]{24})$/.exec(path);
  if (probe) {
    if (req.method !== 'GET') return res.writeHead(405).end();
    const ip = clientIp(req);
    const count = (rates.get(ip) || 0) + 1;
    rates.set(ip, count);
    res.setHeader('Cache-Control', 'no-store');
    if (count > 120)
      return res.writeHead(429, {'Content-Type':'application/json'}).end('{"error":"rate"}');
    const host = hosts.get(probe[1]);
    if (!host || host.ws.readyState !== WebSocket.OPEN)
      return res.writeHead(404, {'Content-Type':'application/json'}).end('{"online":false}');
    if (host.viewers.size >= 8)
      return res.writeHead(429, {'Content-Type':'application/json'}).end('{"online":true,"busy":true}');
    return res.writeHead(200, {'Content-Type':'application/json'}).end('{"online":true}');
  }
  if (path === '/' || /^\/d\/[a-f0-9]{24}$/.test(path)) {
    const ver = wasmVersion();
    const body = Buffer.from(ver ? indexHtml.replace('__VELIX_WASM_VER__', ver) : indexHtml, 'utf8');
    res.writeHead(200, {'Content-Type':'text/html; charset=utf-8', 'Content-Length':body.length, 'Cache-Control':'no-store'});
    return req.method === 'HEAD' ? res.end() : res.end(body);
  }
  const file = files.get(path);
  if (!file) return res.writeHead(404).end();
  stat(file[0], (err,info) => {
    if (err) return res.writeHead(404).end();
    const etag = '"' + info.size + '-' + info.mtimeMs + '"';
    const ver = file[2] ? wasmVersion() : '';
    const cache = path === '/api/font' ? 'public, max-age=86400'
                : (ver && query?.get('v') === ver) ? 'public, max-age=31536000, immutable'
                : 'no-cache';
    if (req.headers['if-none-match'] === etag)
      return res.writeHead(304, {ETag:etag, 'Cache-Control':cache}).end();
    res.writeHead(200, {'Content-Type': file[1], 'Content-Length': info.size, ETag:etag, 'Cache-Control':cache});
    if (req.method === 'HEAD') return res.end();
    const stream = createReadStream(file[0]);
    res.on('close',()=>stream.destroy());
    stream.on('error',()=>res.destroy()).pipe(res);
  });
});

const hosts = new Map(), pending = new Map(), rates = new Map();
const digest = s => createHash('sha256').update(s).digest();
const wss = new WebSocketServer({noServer:true, perMessageDeflate:false, maxPayload:32*1024*1024});
const hex64 = /^[a-f0-9]{64}$/;
function reject(ws, code, reason) {
  try { ws.close(code, reason); } catch { return ws.terminate(); }
  const t = setTimeout(() => ws.terminate(), 1000);
  t.unref();
  ws.once('close', () => clearTimeout(t));
}
function register(ws) {
  const timeout = setTimeout(()=>ws.terminate(),5000);
  ws.on('close',()=>clearTimeout(timeout));
  ws.once('message',(data,binary)=>{
    clearTimeout(timeout);
    if (binary || data.length>2048) return ws.terminate();
    let auth;
    try { auth=JSON.parse(data); } catch { return ws.terminate(); }
    if (typeof auth?.registration!=='string' || !hex64.test(auth.registration))
      return ws.terminate();
    if (key && (typeof auth.hostKey!=='string' || !timingSafeEqual(digest(auth.hostKey),digest(key))))
      return reject(ws, 4001, 'invalid host key');
    const id = digest(auth.registration).toString('hex').slice(0,24);
    const host = {ws,viewers:new Set()};
    hosts.get(id)?.ws.terminate();
    hosts.set(id,host);
    ws.on('close',()=>{
      if (hosts.get(id)===host) hosts.delete(id);
      for (const viewer of host.viewers) viewer.terminate();
    });
    ws.on('message',()=>ws.terminate());
    ws.send('ready');
  });
}
function view(viewer,id) {
  const host = hosts.get(id);
  if (!host || host.ws.readyState!==WebSocket.OPEN) return reject(viewer, 4004, 'offline');
  if (host.viewers.size>=8) return reject(viewer, 4008, 'busy');
  host.viewers.add(viewer);
  const ticket = randomBytes(32).toString('hex');
  pending.set(ticket,viewer);
  const timeout = setTimeout(()=>viewer.terminate(),10000);
  viewer.on('close',()=>{
    clearTimeout(timeout);
    pending.delete(ticket);
    host.viewers.delete(viewer);
  });
  // The viewer waits for the host's challenge. Never buffer unpaired traffic.
  const early = ()=>viewer.terminate();
  viewer.on('message',early);
  viewer.pair = peer=>{
    clearTimeout(timeout);
    viewer.off('message',early);
    forward(peer,viewer);
    forward(viewer,peer);
  };
  host.ws.send(ticket);
}
function forward(from,to) {
  from.on('close',()=>to.terminate());
  from.on('message',(data,binary)=>{
    if (!binary || to.readyState!==WebSocket.OPEN || to.bufferedAmount>8*1024*1024)
      return from.terminate();
    to.send(data,{binary:true});
  });
}
server.on('upgrade',(req,socket,head)=>{
  const path = req.url;
  const viewer = /^\/viewer\/([a-f0-9]{24})$/.exec(path);
  const origin = req.headers.origin;
  const ip = clientIp(req);
  const count = (rates.get(ip)||0)+1;
  rates.set(ip,count);
  if (count>120 || wss.clients.size>=2048 || (!viewer && path!=='/host' && path!=='/pair')
      || (origin && (!viewer || !['https://'+req.headers.host,'http://'+req.headers.host].includes(origin))))
    return socket.destroy();
  wss.handleUpgrade(req,socket,head,ws=>{
    ws.on('error',()=>ws.terminate());
    ws.alive=true;
    ws.on('pong',()=>{ws.alive=true;});
    if (path==='/host') return register(ws);
    if (viewer) return view(ws,viewer[1]);
    const ticket = req.headers['x-velix-ticket'];
    const client = pending.get(ticket);
    if (!client || client.readyState!==WebSocket.OPEN) return ws.terminate();
    pending.delete(ticket);
    client.pair(ws);
  });
});
setInterval(()=>{
  rates.clear();
  for (const ws of wss.clients) {
    if (!ws.alive) ws.terminate();
    else { ws.alive=false; ws.ping(); }
  }
  for (const {ws} of hosts.values()) if (ws.readyState===WebSocket.OPEN) ws.send('heartbeat');
},25000).unref();
server.listen(Number(process.env.PORT || 8080),bind,()=>{
  console.log('Velix relay listening on port',server.address().port);
});
