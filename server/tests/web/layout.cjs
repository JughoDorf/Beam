// Built pages and synthetic GET-only API; never starts Beam or changes settings.
// NODE_PATH may point to the bundled Playwright. Pass the Vite output and screenshot directory.
const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const http=require('node:http');
const fs=require('node:fs');
const path=require('node:path');
const root=path.resolve(process.argv[2] || 'build/assets/web');
const output=path.resolve(process.argv[3] || 'web-layout-results');
const displays=[
  {id:'fixture-1',number:1,name:'Экран 1',capture_name:'DISPLAY1',x:0,y:0,width:1920,height:1080,refresh:144,primary:true},
  {id:'fixture-2',number:2,name:'Экран 2',capture_name:'DISPLAY2',x:1920,y:0,width:1920,height:1080,refresh:60,primary:false}
];
const settings={fallback_mode:'1920x1080x60',dd_configuration_option:'disabled',dd_resolution_option:'disabled',dd_refresh_rate_option:'disabled',headless_mode:false,isolated_virtual_display_option:false,virtual_display_primary:false,virtual_display_only:false,dd_config_revert_on_disconnect:true};
const fixtures={
  '/api/configLocale':{locale:'ru'},
  '/api/config':{status:true,version:'2.2.2 Preview',platform:'windows',locale:'ru',sunshine_name:'Beam Demo',vdisplayStatus:{ready:true},fallback_mode:settings.fallback_mode},
  '/api/beam/screens':{status:true,displays,virtual:{ready:true,supported:true,installed:true},active_display:'',settings},
  '/api/beam/users':{status:true,displays,users:[
    {name:'demo',enabled:true,control:true,devices:2,displays:[],silent:false},
    {name:'viewer',enabled:true,control:false,devices:1,displays:[],silent:true}
  ]},
  '/api/beam/internet':{status:true,settings:{upnp:false,address_family:'ipv4'},running:{external_ip:''},ports:[],router:{phase:'unknown'},restart_required:false},
  '/api/beam/easytier':{status:true,easytier:{installed:true,configured:false,running:false,ready:false,enabled:false,settings:{peers:'',listen:11010,direct_only:false},node_check:{nodes:[]},setup:{busy:false}}},
};
const writes=[];
const logRequests=[];
const types={'.html':'text/html; charset=utf-8','.js':'text/javascript; charset=utf-8','.css':'text/css; charset=utf-8','.json':'application/json','.svg':'image/svg+xml','.png':'image/png','.ico':'image/x-icon','.woff2':'font/woff2','.woff':'font/woff','.ttf':'font/ttf'};
const server=http.createServer((req,res)=>{
  const pathname=new URL(req.url,'http://localhost').pathname;
  if(req.method!=='GET') {writes.push(pathname);res.writeHead(405);res.end('Read-only fixture');return;}
  if(pathname==='/api/logs') {
    const tail=new URL(req.url,'http://localhost').searchParams.get('tail')==='1';
    const etag=tail?'W/"fixture-tail"':'W/"fixture-full"';
    logRequests.push({tail,validator:req.headers['if-none-match']});
    const headers={'Content-Type':'text/plain; charset=utf-8','ETag':etag,'X-Beam-Log-Truncated':tail?'1':'0'};
    if(req.headers['if-none-match']===etag){res.writeHead(304,headers);res.end();return;}
    res.writeHead(200,headers);res.end((tail?'':'Older event\n')+'Recent event\n');return;
  }
  if(fixtures[pathname]) {res.writeHead(200,{'Content-Type':'application/json'});res.end(JSON.stringify(fixtures[pathname]));return;}
  const relative=pathname==='/'?'index.html':pathname.slice(1)+(path.extname(pathname)?'':'.html');
  const target=path.resolve(root,decodeURIComponent(relative));
  if(!target.startsWith(root+path.sep) || !fs.existsSync(target) || !fs.statSync(target).isFile()) {res.writeHead(404);res.end('Not found');return;}
  res.writeHead(200,{'Content-Type':types[path.extname(target)]||'application/octet-stream'});fs.createReadStream(target).pipe(res);
});
async function checkAutomaticThemes(browser,origin) {
  const results=[];
  for(const [saved,colorScheme,manual,manualBootstrap] of [
    [null,'light','dark','dark'],[null,'dark','light','light'],
    ['auto','light','dracula','dark'],['auto','dark','ocean','light']
  ]) {
    const context=await browser.newContext({colorScheme,viewport:{width:360,height:520},reducedMotion:'reduce'});
    try {
      if(saved)await context.addInitScript(value=>{if(!localStorage.getItem('theme'))localStorage.setItem('theme',value)},saved);
      const page=await context.newPage();
      const errors=[];
      page.on('pageerror',error=>errors.push(error.message));
      const waitForTheme=async (theme,bootstrap)=>{
        await page.waitForFunction(value=>document.documentElement.dataset.theme===value,theme);
        assert.equal(await page.locator('html').getAttribute('data-bs-theme'),bootstrap);
      };
      const openMenu=async()=>{
        await page.getByRole('button',{name:'Открыть меню'}).click();
        await page.locator('#beamNavigation.show').waitFor();
        await page.locator('#bd-theme').click();
        await page.locator('.theme-menu.show').waitFor();
      };
      await page.goto(origin,{waitUntil:'networkidle'});
      await page.waitForFunction(()=>!document.querySelector('[v-cloak]'));
      await waitForTheme('swiss-'+colorScheme,colorScheme);
      await page.evaluate(()=>document.fonts.ready);
      assert.ok(await page.evaluate(()=>document.fonts.check('500 16px "Beam Onest"')),'automatic mode loads the Swiss font');
      assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),saved,'automatic startup preserves the preference');
      assert.equal(await page.locator('[data-bs-theme-value="auto"]').getAttribute('aria-pressed'),'true');
      assert.match(await page.locator('#bd-theme').getAttribute('aria-label'),/Неошвейцарская: Автоматически \(система\)/);
      const opposite=colorScheme==='dark'?'light':'dark';
      await page.emulateMedia({colorScheme:opposite});
      await waitForTheme('swiss-'+opposite,opposite);
      assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),saved,'system changes do not save a resolved palette');
      await page.goto(origin+'/screens',{waitUntil:'networkidle'});
      await waitForTheme('swiss-'+opposite,opposite);
      await openMenu();
      assert.equal(await page.locator('[data-bs-theme-value="auto"]').innerText(),'Автоматически (система)\nНеошвейцарская тема по умолчанию');
      const bounds=await page.locator('.theme-menu').boundingBox();
      assert.ok(bounds.x>=0 && bounds.x+bounds.width<=361 && bounds.y>=0 && bounds.y+bounds.height<=521,'automatic label fits the short phone menu');
      await page.locator(`[data-bs-theme-value="${manual}"]`).click();
      assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),manual);
      await page.evaluate(()=>{
        window.__themeSystemChangeObserved=false;
        matchMedia('(prefers-color-scheme: dark)').addEventListener('change',()=>{window.__themeSystemChangeObserved=true},{once:true});
      });
      await page.emulateMedia({colorScheme});
      await page.waitForFunction(()=>window.__themeSystemChangeObserved);
      await waitForTheme(manual,manualBootstrap);
      await page.reload({waitUntil:'networkidle'});
      await waitForTheme(manual,manualBootstrap);
      assert.equal(await page.locator(`[data-bs-theme-value="${manual}"]`).getAttribute('aria-pressed'),'true','manual selection survives system change and reload');
      await openMenu();
      await page.locator('[data-bs-theme-value="auto"]').click();
      await waitForTheme('swiss-'+colorScheme,colorScheme);
      assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),'auto');
      await page.emulateMedia({colorScheme:opposite});
      await waitForTheme('swiss-'+opposite,opposite);
      await page.reload({waitUntil:'networkidle'});
      await waitForTheme('swiss-'+opposite,opposite);
      assert.equal(await page.locator('[data-bs-theme-value="auto"]').getAttribute('aria-pressed'),'true','automatic mode stays selected after reload');
      assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),'auto','automatic choice persists without becoming a fixed palette');
      assert.deepEqual(errors,[],'automatic theme transitions produce no browser exceptions');
      results.push({saved,system:colorScheme,manual});
    } finally {await context.close();}
  }
  return results;
}
(async()=>{
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  const origin=`http://127.0.0.1:${server.address().port}`;
  const browser=await chromium.launch({headless:true,...(process.env.BEAM_TEST_CHROME?{executablePath:process.env.BEAM_TEST_CHROME}:{})});
  fs.mkdirSync(output,{recursive:true});
  const results=[];
  try {
    const automaticResults=await checkAutomaticThemes(browser,origin);
    for(const theme of ['light','dark','swiss-light','swiss-dark']) {
      const context=await browser.newContext({reducedMotion:'reduce'});
      await context.addInitScript(theme=>{if(!localStorage.getItem('theme'))localStorage.setItem('theme',theme)},theme);
      const page=await context.newPage();
      const errors=[];
      page.on('pageerror',error=>errors.push(error.message));
      page.on('dialog',dialog=>dialog.accept());
      for(const width of [360,768,1440]) {
        await page.setViewportSize({width,height:900});
        for(const name of ['index','screens','users','config','internet','login','troubleshooting']) {
          await page.goto(origin+'/'+(name==='index'?'':name),{waitUntil:'networkidle'});
          await page.waitForFunction(()=>!document.querySelector('[v-cloak]'));
          if(theme.startsWith('swiss-')) {
            await page.evaluate(()=>document.fonts.ready);
            assert.ok(await page.evaluate(()=>document.fonts.check('500 16px "Beam Onest"')),'local Swiss font loaded');
            assert.match(await page.locator('body').evaluate(e=>getComputedStyle(e).fontFamily),/Beam Onest/);
            assert.equal(await page.locator('html').getAttribute('data-bs-theme'),theme==='swiss-dark'?'dark':'light');
          }
          const overflow=await page.evaluate(()=>({width:innerWidth,scroll:document.documentElement.scrollWidth,
            offenders:[...document.querySelectorAll('body *')].filter(e=>e.getBoundingClientRect().right>innerWidth+1 && getComputedStyle(e).position!=='absolute').slice(0,5).map(e=>e.tagName+'.'+e.className)}));
          assert.ok(overflow.scroll<=width+1,`${theme}/${name}/${width}: horizontal overflow ${JSON.stringify(overflow)}`);
          assert.equal(await page.locator('h1').count(),1,`${name}: one clear page heading`);
          await page.screenshot({path:path.join(output,`${name}-${theme}-${width}.png`),fullPage:true});
          if(name==='config') {
            const save=page.getByRole('button',{name:'Сохранить',exact:true});
            assert.ok(await save.isDisabled(),'browsing settings does not change them');
            await page.locator('#sunshine_name').fill('Beam Preview');
            await page.waitForFunction(()=>!document.querySelector('.beam-savebar .btn-primary').disabled);
            assert.ok(await save.isEnabled(),'editing settings still enables save');
          }
          if(name==='troubleshooting') {
            const log=page.locator('.troubleshooting-logs');
            await page.waitForFunction(()=>document.querySelector('.troubleshooting-logs').textContent.includes('Recent event'));
            assert.ok(!(await log.innerText()).includes('Older event'),'initial view loads only recent entries');
            const search=page.getByRole('searchbox',{name:'Поиск в журнале'});
            await search.fill('Older');
            await page.getByRole('button',{name:'Весь журнал',exact:true}).click();
            await page.waitForFunction(()=>document.querySelector('.troubleshooting-logs').textContent.includes('Older event'));
            await page.getByRole('button',{name:'Последние записи',exact:true}).click();
            await page.getByRole('button',{name:'Обновить',exact:true}).waitFor({state:'visible'});
            await search.fill('');
            await page.waitForFunction(()=>document.querySelector('.troubleshooting-logs').textContent==='Recent event\n');
            const refresh=page.getByRole('button',{name:'Обновить',exact:true});
            await refresh.click();
            await page.waitForFunction(()=>[...document.querySelectorAll('button')].some(b=>b.textContent==='Обновить'&&!b.disabled));
            assert.ok(logRequests.some(item=>item.tail&&item.validator==='W/"fixture-tail"'),'manual refresh reuses the validator');
            assert.equal(await log.innerText(),'Recent event\n','304 keeps the rendered log');
          }
          if(name==='index') {
            if(theme.startsWith('swiss-'))assert.equal(await page.locator('.beam-hero').evaluate(e=>getComputedStyle(e).borderTopLeftRadius),'4px','Swiss hero uses the compact desktop corners');
            await page.mouse.move(1,1);
            const palette=await page.locator('.beam-hero .btn-primary').evaluate(button=>{
              const probe=document.createElement('span');probe.style.background='var(--color-primary)';document.body.append(probe);
              const result={expected:getComputedStyle(probe).backgroundColor,actual:getComputedStyle(button).backgroundColor};probe.remove();return result;
            });
            assert.equal(palette.actual,palette.expected,'built page uses the selected theme instead of Bootstrap blue');
            assert.equal(await page.locator('.beam-launch-card').count(),4,'home exposes all four main sections');
            {
              if(width===360)await page.setViewportSize({width,height:520});
              if(width<1200) {
              await page.getByRole('button',{name:'Открыть меню'}).click();
              await page.locator('#beamNavigation.show').waitFor();
              }
              const toggle=page.locator('#bd-theme');
              assert.equal(await toggle.evaluate(e=>e.tagName),'BUTTON','theme selector is keyboard-accessible');
              await toggle.focus();
              await page.keyboard.press('Enter');
              await page.locator('.theme-menu.show').waitFor();
              const bounds=await page.locator('.theme-menu').boundingBox();
              const height=page.viewportSize().height;
              assert.ok(bounds.x>=0 && bounds.x+bounds.width<=width+1 && bounds.y>=0 && bounds.y+bounds.height<=height+1,'theme selector fits the viewport');
              assert.ok(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth+1),'expanded theme selector does not widen the page');
              await page.keyboard.press('ArrowDown');
              assert.equal(await page.evaluate(()=>document.activeElement.dataset.bsThemeValue),'auto','arrow key reaches the first choice');
              const choices=await page.locator('.theme-menu .dropdown-item').count();
              for(let index=1;index<choices;index++)await page.keyboard.press('ArrowDown');
              assert.equal(await page.evaluate(()=>document.activeElement.dataset.bsThemeValue),'monochrome','arrow keys reach the last existing choice');
              const last=await page.locator('[data-bs-theme-value="monochrome"]').boundingBox();
              assert.ok(last.y>=bounds.y && last.y+last.height<=bounds.y+bounds.height+1,'last existing theme scrolls into view');
              if(width===360)await page.screenshot({path:path.join(output,`theme-menu-${theme}-360x520.png`)});
              await page.keyboard.press('Escape');
              await page.locator('.theme-menu.show').waitFor({state:'hidden'});
              assert.ok(await toggle.evaluate(e=>document.activeElement===e),'Escape returns focus to the theme button');
              for(const choice of ['swiss-light','swiss-dark']) {
                await toggle.click();
                await page.locator(`[data-bs-theme-value="${choice}"]`).click();
                assert.equal(await page.evaluate(()=>localStorage.getItem('theme')),choice);
                assert.equal(await page.locator(`[data-bs-theme-value="${choice}"]`).getAttribute('aria-pressed'),'true');
                await page.reload({waitUntil:'networkidle'});
                assert.equal(await page.locator('html').getAttribute('data-theme'),choice,'new style persists across navigation');
                assert.match(await page.locator('#bd-theme').getAttribute('aria-label'),/Неошвейцарская/);
                if(width<1200) {
                  await page.getByRole('button',{name:'Открыть меню'}).click();
                  await page.locator('#beamNavigation.show').waitFor();
                }
              }
              await page.setViewportSize({width,height:900});
              await page.evaluate(value=>localStorage.setItem('theme',value),theme);
            }
          }
          results.push({theme,page:name,width,overflow:overflow.scroll-width});
        }
      }
      assert.deepEqual(errors,[],`${theme}: no browser exceptions`);
      await context.close();
    }
    assert.deepEqual(writes,[],'preview never writes settings or starts a network');
    fs.writeFileSync(path.join(output,'layout-results.json'),JSON.stringify(results,null,2));
    fs.writeFileSync(path.join(output,'theme-auto-results.json'),JSON.stringify(automaticResults,null,2));
    console.log(`PASS: ${results.length} built-page layouts; ${automaticResults.length} fresh/automatic system-theme cases; keyboard theme menu, settings dirty state, no writes or browser exceptions`);
  } finally {await browser.close();}
})().catch(error=>{console.error(error);process.exitCode=1}).finally(()=>server.close());
