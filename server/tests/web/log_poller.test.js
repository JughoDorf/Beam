import assert from 'node:assert/strict'
import { test } from 'node:test'
import { createLogPoller } from '../../src_assets/common/assets/web/log-poller.js'

function fixture(fetchImpl) {
  const updates=[],errors=[],busy=[]
  const poller=createLogPoller({fetchImpl,onUpdate:(...args)=>updates.push(args),onError:e=>errors.push(e),onBusy:value=>busy.push(value)})
  return {poller,updates,errors,busy}
}
function reply(text,etag='"fixture"',truncated=false) {
  return new Response(text,{headers:{'Content-Type':'text/plain; charset=utf-8','ETag':etag,'X-Beam-Log-Truncated':truncated?'1':'0'}})
}
test('Changed tail is decoded; unchanged validator avoids decoding and updating the view',async()=>{
  const calls=[]
  const f=fixture(async(url,options)=>{calls.push({url,options});return calls.length===1?reply('Привет\n','"v1"',true):new Response(null,{status:304})})
  await f.poller.refresh();await f.poller.refresh()
  assert.deepEqual(f.updates,[['Привет\n',true]])
  assert.equal(calls[0].url,'./api/logs?tail=1');assert.equal(calls[0].options.credentials,'include');assert.equal(calls[0].options.cache,'no-store')
  assert.equal(calls[1].options.headers['If-None-Match'],'"v1"');assert.deepEqual(f.errors,[])
})
test('Overlapping timer ticks share one pending request',async()=>{
  let resolve,calls=0
  const f=fixture(()=>{calls++;return new Promise(done=>resolve=done)})
  const first=f.poller.refresh();await f.poller.refresh();await f.poller.refresh();assert.equal(calls,1)
  resolve(reply('one'));await first;assert.deepEqual(f.updates,[['one',false]])
})
test('Switching scope aborts old work and ignores stale completion, including a delayed body',async()=>{
  let resolveBody
  const calls=[]
  const f=fixture(async(url,options)=>{
    calls.push({url,options})
    if(calls.length===1) return {ok:true,status:200,headers:new Headers(),arrayBuffer:()=>new Promise(done=>resolveBody=done)}
    return reply('complete file','"full"')
  })
  const tail=f.poller.refresh();await Promise.resolve();const full=f.poller.refresh(false)
  assert.equal(calls[0].options.signal.aborted,true);assert.equal(calls[1].url,'./api/logs');assert.deepEqual(calls[1].options.headers,{})
  await full;resolveBody(new TextEncoder().encode('stale tail').buffer);await tail
  assert.deepEqual(f.updates,[['complete file',false]]);assert.deepEqual(f.errors,[])
})
test('Cancel and unmount prevent late writes and allow resuming after a hidden tab',async()=>{
  let resolve,calls=0
  const f=fixture(()=>{calls++;return new Promise(done=>resolve=done)})
  const first=f.poller.refresh();f.poller.cancel();resolve(reply('stale'));await first;assert.deepEqual(f.updates,[])
  const second=f.poller.refresh();resolve(reply('current'));await second;assert.equal(calls,2)
  f.poller.stop();await f.poller.refresh();assert.equal(calls,2);assert.deepEqual(f.updates,[['current',false]])
})
test('HTTP errors preserve the previous validator and let the next refresh recover',async()=>{
  let count=0
  const f=fixture(async()=>++count===1?new Response('',{status:500}):reply('recovered'))
  await f.poller.refresh();assert.equal(f.errors.length,1);assert.deepEqual(f.updates,[])
  await f.poller.refresh();assert.deepEqual(f.updates,[['recovered',false]]);assert.equal(f.busy.at(-1),false)
})
test('Unmount cancels a pending fetch and suppresses its late body and errors',async()=>{
  let resolve
  const f=fixture(()=>new Promise(done=>resolve=done))
  const pending=f.poller.refresh();f.poller.stop();resolve(reply('late'));await pending
  assert.deepEqual(f.updates,[]);assert.deepEqual(f.errors,[]);assert.equal(f.busy.at(-1),false)
})
