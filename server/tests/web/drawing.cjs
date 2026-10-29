// Synthetic API only: test the drawing grant without touching an installed server.
const {chromium}=require('playwright');
const assert=require('node:assert/strict');const fs=require('node:fs');const path=require('node:path');const http=require('node:http');
const root=path.resolve(process.argv[2]);const out=path.resolve(process.argv[3]);fs.mkdirSync(out,{recursive:true});
let saved;
const server=http.createServer((req,res)=>{
 const url=new URL(req.url,'http://localhost');
 if(url.pathname.startsWith('/api/')){
  res.setHeader('Content-Type','application/json');
  if(req.method==='POST'){
   assert.equal(url.pathname,'/api/beam/users');let body='';req.on('data',x=>body+=x);req.on('end',()=>{saved=JSON.parse(body);res.end(JSON.stringify({status:true}))});return;
  }
  const fixtures={
   '/api/configLocale':{locale:'ru'},'/api/config':{status:true,version:'2.3.3',platform:'windows',locale:'ru'},
   '/api/beam/users':{status:true,displays:[{id:'screen',number:1,name:'Экран',width:1920,height:1080}],users:[{name:'viewer',enabled:true,control:false,gamepad:false,drawing:true,drawing_seconds:7,devices:1,displays:[],silent:true}]},
   '/api/beam/notifications':{status:true,beam:true,moonlight:true,connected:true,disconnected:true},
   '/api/clients/list':{status:true,named_certs:[]},'/api/beam/moonlight':{status:true,enabled:true},
  };res.end(JSON.stringify(fixtures[url.pathname]||{status:true}));return;
 }
 const target=path.join(root,url.pathname==='/'?'users.html':decodeURIComponent(url.pathname).replace(/^\//,''));
 if(!target.startsWith(root+path.sep)||!fs.existsSync(target)){res.writeHead(404);res.end();return}
 const types={'.html':'text/html','.js':'application/javascript','.css':'text/css','.json':'application/json','.ttf':'font/ttf','.woff2':'font/woff2','.svg':'image/svg+xml'};
 res.setHeader('Content-Type',types[path.extname(target)]||'application/octet-stream');fs.createReadStream(target).pipe(res);
});
(async()=>{
 await new Promise(r=>server.listen(0,'127.0.0.1',r));const base='http://127.0.0.1:'+server.address().port;
 const browser=await chromium.launch({executablePath:'C:/Program Files/Google/Chrome/Application/chrome.exe',headless:true});let count=0;
 try{
  for(const theme of ['swiss-light','swiss-dark','light','dark'])for(const width of [640,1100]){
   const page=await browser.newPage({viewport:{width,height:900},reducedMotion:'reduce'});const errors=[];page.on('pageerror',e=>errors.push(e.message));
   await page.addInitScript(theme=>localStorage.setItem('theme',theme),theme);await page.goto(base+'/users.html',{waitUntil:'networkidle'});
   await page.getByRole('button',{name:'Изменить',exact:true}).click();
   assert.equal(await page.locator('#rightControl').isChecked(),false);assert.equal(await page.locator('#rightGamepad').isChecked(),false);assert.equal(await page.locator('#rightDrawing').isChecked(),true);
   assert.equal(await page.locator('#drawingSeconds').count(),0);
   assert.equal(await page.getByText('Здесь задаётся только право рисования.',{exact:false}).count(),1);
   await page.locator('#rightDrawing').uncheck();assert.equal(await page.locator('#drawingSeconds').count(),0);
   await page.locator('#rightDrawing').check();
   await page.screenshot({path:path.join(out,`users-drawing-${theme}-${width}.png`),fullPage:true});
   const scroll=await page.evaluate(()=>document.documentElement.scrollWidth);assert(scroll<=width+1);
   saved=null;await page.getByRole('button',{name:'Сохранить',exact:true}).click();await page.locator('.alert-success').waitFor();
   assert.equal(saved.control,false);assert.equal(saved.gamepad,false);assert.equal(saved.drawing,true);
   assert.equal(Object.hasOwn(saved,'drawing_seconds'),false);assert.deepEqual(errors,[]);
   await page.getByRole('button',{name:'Добавить пользователя',exact:true}).click();await page.locator('#userName').fill('admin');
   assert.equal(await page.locator('#rightDrawing').isChecked(),true);
   await page.locator('#rightDrawing').uncheck();await page.locator('#userName').fill('other');assert.equal(await page.locator('#rightDrawing').isChecked(),false);
   await page.getByRole('button',{name:'Отмена',exact:true}).click();await page.getByRole('button',{name:'Добавить пользователя',exact:true}).click();
   await page.locator('#userName').fill('viewer2');assert.equal(await page.locator('#rightDrawing').isChecked(),false);
   await page.close();count++;
  }
 }finally{await browser.close();server.close()}
 fs.writeFileSync(path.join(out,'results.json'),JSON.stringify({cases:count,independent_permissions:true,client_only_expiry:true,legacy_field_ignored:true,overflow:0,errors:0},null,2));
 console.log('PASS: 8 user-editor theme/width cases; drawing grant only, client expiry, legacy field excluded from save payload, no overflow/errors');
})().catch(e=>{console.error(e);server.close();process.exitCode=1});
