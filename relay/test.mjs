import test from 'node:test';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {createHash, randomBytes} from 'node:crypto';
import WebSocket from 'ws';

test('registration, pairing, binary forwarding and cleanup', {timeout:12000}, async t=>{
  const proc=spawn(process.execPath,['server.mjs'],{
    env:{...process.env, BIND:'127.0.0.1',PORT:'0',VELIX_HOST_KEY:'test-only'},
    cwd:new URL('.',import.meta.url),stdio:['ignore','pipe','inherit']
  });
  t.after(()=>proc.kill());
  const port=Number(String((await once(proc.stdout,'data'))[0]).trim().split(' ').at(-1));
  const base='127.0.0.1:'+port;
  const connect=(path, ticket)=>new WebSocket('ws://'+base+path,{
    headers:ticket?{'X-Velix-Ticket':ticket}:{}
  });
  const registration=randomBytes(32).toString('hex');
  const id=createHash('sha256').update(registration).digest('hex').slice(0,24);
  const health=await fetch('http://'+base+'/health');
  assert.equal(health.headers.get('x-velix-service'),'relay');
  assert.equal(await health.text(),'ok');
  assert.equal((await fetch('http://'+base+'/d/'+id)).status,200);
  assert.equal((await fetch('http://'+base+'/api/snapshot')).status,404);
  assert.equal((await fetch('http://'+base+'/api/probe/'+id)).status,404);
  const offline=connect('/viewer/'+id);
  const [offlineCode]=await once(offline,'close');
  assert.equal(offlineCode,4004);
  const wrong=connect('/host');
  await once(wrong,'open');
  wrong.send(JSON.stringify({registration,hostKey:'bad'}));
  const [wrongCode]=await once(wrong,'close');
  assert.equal(wrongCode,4001);
  const host=connect('/host');
  await once(host,'open');
  host.send(JSON.stringify({registration,hostKey:'test-only'}));
  assert.equal(String((await once(host,'message'))[0]),'ready');
  const online=await fetch('http://'+base+'/api/probe/'+id);
  assert.equal(online.status,200);
  assert.deepEqual(await online.json(),{online:true});
  const viewer=connect('/viewer/'+id);
  const ticket=String((await once(host,'message'))[0]);
  assert.match(ticket,/^[a-f0-9]{64}$/);
  const peer=connect('/pair',ticket);
  await once(peer,'open');
  const replay=connect('/pair',ticket);
  await once(replay,'close');
  for (const [sender,receiver] of [[peer,viewer],[viewer,peer]]) {
    const packet=randomBytes(1024);
    sender.send(packet);
    assert.deepEqual(await once(receiver,'message'),[packet,true]);
  }
  const closed=Promise.all([once(viewer,'close'),once(peer,'close')]);
  host.close();
  await closed;
});
