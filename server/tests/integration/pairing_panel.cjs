const fs=require('node:fs');
const vm=require('node:vm');
const {createRequire}=require('node:module');
const root=process.argv[2]||require('node:path').resolve(__dirname,'../..');
const req=createRequire(root+'/package.json');
const {parse,compileScript}=req('@vue/compiler-sfc');
const {transformSync}=req('esbuild');
const {createSSRApp}=req('vue');
const {renderToString}=req('@vue/server-renderer');
async function render(file) {
    const {descriptor}=parse(fs.readFileSync(file,'utf8'));
    const script=compileScript(descriptor,{id:'beam-pairing-test',inlineTemplate:true});
    const code=transformSync(script.content,{format:'cjs',platform:'node'}).code;
    const module={exports:{}};
    vm.runInNewContext(code,{module,exports:module.exports,require:req,console,fetch:()=>{throw new Error('No network permitted in render test');}});
    const app=createSSRApp(module.exports.default);
    const warnings=[];app.config.warnHandler=(msg)=>warnings.push(msg);
    const html=await renderToString(app);
    return {html,warnings,bindings:script.bindings};
}
(async()=>{
    if(fs.existsSync(__dirname+'/PairingPanel-before.vue')) {
        const old=await render(__dirname+'/PairingPanel-before.vue');
        if(old.html.includes('192.168.1.10:49000'))throw new Error('Old missing port regression not reproduced');
        console.log('OLD PAIRING PORT REGRESSION REPRODUCED: missing default port');
    }
    const current=await render(root+'/src_assets/common/assets/web/PairingPanel.vue');
    if(!current.html.includes('192.168.1.10:49000')||current.warnings.length)throw new Error(JSON.stringify(current.warnings));
    console.log('PAIRING PANEL RENDER PASS: declared reactive port, correct default IP:49000, no Vue warnings');
    // Execute the real mounted callback against an isolated config response.
    const hooks=[];
    const {descriptor}=parse(fs.readFileSync(root+'/src_assets/common/assets/web/PairingPanel.vue','utf8'));
    const script=compileScript(descriptor,{id:'beam-custom-port-test',inlineTemplate:true});
    const code=transformSync(script.content,{format:'cjs',platform:'node'}).code;
    const module={exports:{}};
    const fakeRequire=name=>name==='vue'?{...req('vue'),onMounted:fn=>hooks.push(fn),onUnmounted:()=>{}}:req(name);
    const fetch=async url=>{
        if(url==='./api/beam/moonlight')return {ok:true,json:async()=>({enabled:true,pairing_allowed:true,port:47000,compatibility_listening:false,requests:[]})};
        if(url==='./api/beam/users')return {ok:true,json:async()=>({status:true,users:[]})};
        if(url==='./api/clients/list')return {ok:true,json:async()=>({status:true,named_certs:[]})};
        throw new Error('Unexpected request '+url);
    };
    vm.runInNewContext(code,{module,exports:module.exports,require:fakeRequire,console,fetch,setInterval:()=>1,clearInterval:()=>{}});
    const mountedRender=module.exports.default.setup({}, {expose(){}});
    await Promise.all(hooks.map(fn=>fn()));
    const custom=await renderToString(createSSRApp({render:mountedRender}));
    if(!custom.includes('192.168.1.10:47000'))throw new Error('Actual configured port is not rendered');
    console.log('PAIRING CUSTOM PORT PASS: real mounted callback renders config port 47000; no network requests');
})().catch(e=>{console.error(e);process.exitCode=1;});
