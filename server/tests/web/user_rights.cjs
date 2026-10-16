// Synthetic admin API and built Vue page. No Beam process or real account is used.
const {chromium}=require('playwright');
const assert=require('node:assert/strict');const fs=require('node:fs');const path=require('node:path');const http=require('node:http');
const root=path.resolve(process.argv[2]||'build/assets/web');const output=path.resolve(process.argv[3]||'user-rights-results');
let users=[{name:'viewer',control:false,gamepad:false,enabled:true,silent:true,displays:[],devices:0}];const writes=[];
const mime={'.html':'text/html; charset=utf-8','.js':'text/javascript; charset=utf-8','.css':'text/css; charset=utf-8','.svg':'image/svg+xml','.png':'image/png','.woff2':'font/woff2','.woff':'font/woff'};
const server=http.createServer((req,res)=>{
 const url=new URL(req.url,'http://fixture');
 const json=data=>{res.writeHead(200,{'Content-Type':'application/json'});res.end(JSON.stringify(data))};
 if(url.pathname==='/api/beam/users'){
  if(req.method==='GET')return json({status:true,users,displays:[]});
  let body='';req.on('data',x=>body+=x);req.on('end',()=>{const data=JSON.parse(body);writes.push(data);users=users.map(x=>x.name===data.name?{...x,...data}:x);json({status:true})});return;
 }
 if(url.pathname==='/api/configLocale')return json({locale:'ru'});
 if(url.pathname==='/api/config')return json({platform:'windows',version:'2.2.3',status:true});
 if(req.method!=='GET'){res.writeHead(405);res.end();return;}
 const relative=url.pathname.slice(1)+(path.extname(url.pathname)?'':'.html');const target=path.resolve(root,relative);
 if(!target.startsWith(root+path.sep)||!fs.existsSync(target)){res.writeHead(404);res.end();return;}
 res.writeHead(200,{'Content-Type':mime[path.extname(target)]||'application/octet-stream'});fs.createReadStream(target).pipe(res);
});
(async()=>{
 await new Promise(r=>server.listen(0,'127.0.0.1',r));
 const browser=await chromium.launch({headless:true,executablePath:process.env.BEAM_TEST_CHROME});fs.mkdirSync(output,{recursive:true});
 try{
  for(const width of [390,1280]){
   const page=await browser.newPage({viewport:{width,height:900},reducedMotion:'reduce'});const errors=[];page.on('pageerror',e=>errors.push(e.message));
   await page.goto(`http://127.0.0.1:${server.address().port}/users`,{waitUntil:'networkidle'});
   for(const [desktop,gamepad] of [[false,true],[true,false],[true,true],[false,false]]){
    await page.getByRole('button',{name:'Изменить',exact:true}).click();
    await page.locator('#rightControl').setChecked(desktop);await page.locator('#rightGamepad').setChecked(gamepad);
    assert.equal(await page.locator('#rightControl').isChecked(),desktop);assert.equal(await page.locator('#rightGamepad').isChecked(),gamepad);
    await page.getByRole('button',{name:'Сохранить',exact:true}).click();await page.locator('form.card').waitFor({state:'detached'});
    const body=writes.at(-1);assert.equal(body.control,desktop);assert.equal(body.gamepad,gamepad);assert.equal(body.password,'');assert.equal(body.old_name,'viewer');
    const row=await page.locator('tbody tr').textContent();
    if(gamepad)assert(row.includes('Геймпад'));if(desktop)assert(row.includes('Клавиатура и мышь'));if(!desktop&&!gamepad)assert(row.includes('Только просмотр'));
   }
   await page.getByRole('button',{name:'Изменить',exact:true}).click();await page.locator('#rightGamepad').check();
   await page.screenshot({path:path.join(output,`users-${width}.png`),fullPage:true});
   assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1));assert.deepEqual(errors,[]);await page.close();
  }
  console.log('PASS: desktop/gamepad toggles independent in all four combinations at 390/1280 px; exact API payloads; no keyboard permission added to gamepad-only account');
 }finally{await browser.close();server.close()}
})().catch(e=>{console.error(e);server.close();process.exit(1)});
