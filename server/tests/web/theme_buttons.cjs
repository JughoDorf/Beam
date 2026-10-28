// Optional real-browser regression. npm install --no-save playwright, then:
// node tests/web/theme_buttons.cjs [output-directory]
const { chromium } = require('playwright');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const server = path.resolve(__dirname, '../..');
const cssRoot = path.join(server, 'src_assets/common/assets/web/public/assets/css');
const base = fs.readFileSync(path.join(cssRoot, 'sunshine-base.css'), 'utf8');
const styles = [fs.readFileSync(path.join(server, 'node_modules/bootstrap/dist/css/bootstrap.min.css'), 'utf8'), base,
    fs.readFileSync(path.join(cssRoot, 'beam.css'), 'utf8')].join('\n');
const themes = [...new Set([...styles.matchAll(/\[data-theme="([^"]+)"\]/g)].map(m => m[1]))];
const output = process.argv[2];
const contrast = (first, second) => {
    const luminance = value => value.match(/[\d.]+/g).slice(0,3).map(Number).map(channel => {
        channel /= 255;
        return channel <= .04045 ? channel / 12.92 : ((channel + .055) / 1.055) ** 2.4;
    }).reduce((sum, channel, index) => sum + channel * [.2126,.7152,.0722][index], 0);
    const values = [luminance(first), luminance(second)].sort((a,b) => a-b);
    return (values[1]+.05)/(values[0]+.05);
};
(async () => {
    const browser = await chromium.launch({headless: true, ...(process.env.BEAM_TEST_CHROME ? {executablePath: process.env.BEAM_TEST_CHROME} : {})});
    try {
        const page = await browser.newPage({viewport: {width: 640, height: 480}});
        await page.setContent(`<style>${styles}\n*{transition:none!important}</style>
            <div id="palette" style="background:var(--color-primary);color:var(--color-primary-hover);border:1px solid var(--color-on-primary)"></div>
            <button id="solid" class="btn btn-primary">Сохранить</button>
            <button id="outline" class="btn btn-outline-primary">Скопировать ID</button>
            ${['success','danger','warning','info','secondary'].map(name=>`<button id="${name}" class="btn btn-${name}">${name}</button><button id="outline-${name}" class="btn btn-outline-${name}">${name}</button><span id="badge-${name}" class="badge text-bg-${name}">${name}</span><span id="text-${name}" class="text-${name}">${name}</span>`).join('')}
            <input class="form-check-input" id="check" type="checkbox" checked>
            <input class="form-check-input" id="radio" type="radio" checked>
            <input class="form-check-input" id="mixed" type="checkbox">
            <div class="form-switch"><input class="form-check-input" id="switch" type="checkbox" checked></div>
            <div class="progress"><div id="progress" class="progress-bar" style="width:50%">50%</div></div>
            <input id="placeholder" class="form-control" placeholder="Поиск">
            <a id="link" href="#fixture">Сопряжение по PIN</a>
            <div class="dropdown-menu show" style="position:static"><button id="choice" class="dropdown-item active">Selected theme</button></div>`);
        await page.locator('#mixed').evaluate(e=>e.indeterminate=true);
        const color = id => page.locator(id).evaluate(e => {const s=getComputedStyle(e);return {bg:s.backgroundColor,color:s.color,border:s.borderTopColor}});
        const results=[];
        for (const theme of themes) {
            await page.evaluate(t => {document.documentElement.dataset.theme=t;document.documentElement.dataset.bsTheme=t==='swiss-dark'?'dark':'light'}, theme);
            const palette=await color('#palette');
            for (const id of ['solid','outline']) {
                const button=page.locator('#'+id);
                await button.evaluate(e=>{e.disabled=false;e.classList.remove('active');e.blur()});
                await page.mouse.move(630,470);
                const idle=await color('#'+id);
                assert.equal(id==='solid'?idle.bg:idle.color,palette.bg,`${theme}/${id}: idle`);
                await button.hover();
                assert.equal((await color('#'+id)).bg,id==='solid'?palette.color:palette.bg,`${theme}/${id}: hover`);
                await button.evaluate(e=>e.classList.add('active'));
                assert.equal((await color('#'+id)).bg,id==='solid'?palette.color:palette.bg,`${theme}/${id}: pressed`);
                await button.evaluate(e=>{e.classList.remove('active');e.disabled=true});
                await page.mouse.move(630,470);
                const disabled=await color('#'+id);
                assert.equal(id==='solid'?disabled.bg:disabled.color,palette.bg,`${theme}/${id}: disabled`);
                await button.evaluate(e=>{e.disabled=false;e.focus()});
                const focus=await color('#'+id);
                assert.equal(focus.color,palette.border,`${theme}/${id}: focused text`);
            }
            assert.equal((await color('#check')).bg,palette.bg,`${theme}: checkbox`);
            assert.equal((await color('#progress')).bg,palette.bg,`${theme}: progress`);
            if (theme.startsWith('swiss-')) {
                assert.equal((await color('#mixed')).bg,palette.bg,`${theme}: indeterminate checkbox`);
                assert.equal((await color('#progress')).color,palette.border,`${theme}: progress text`);
                for (const name of ['success','danger','warning','info','secondary']) {
                    const button=page.locator('#'+name);
                    const expected=await button.evaluate((element,name)=>{
                        const probe=document.createElement('span');
                        const token=name==='secondary'?'bg-muted':name;
                        const hover=name==='secondary'?'bg-subtle':name+'-hover';
                        const outline=name==='secondary'?'text-muted':name==='success'?'success-text':name;
                        probe.style.cssText=`background:var(--color-${token});color:var(--color-${hover});border:1px solid var(--color-${name==='secondary'?'text-base':'on-'+name});outline:1px solid var(--color-${outline})`;
                        element.after(probe);const s=getComputedStyle(probe);
                        const result={bg:s.backgroundColor,hover:s.color,text:s.borderTopColor,outline:s.outlineColor};probe.remove();return result;
                    },name);
                    for (const state of ['idle','hover','active','disabled','focus']) {
                        await button.evaluate((e,state)=>{e.disabled=state==='disabled';e.classList.toggle('active',state==='active');e.blur();if(state==='focus')e.focus()},state);
                        await page.mouse.move(630,470);
                        if(state==='hover')await button.hover();
                        if(state==='focus') {await page.keyboard.press('Tab');await button.focus();assert.ok(await button.evaluate(e=>e.matches(':focus-visible')));}
                        const actual=await color('#'+name);
                        assert.equal(actual.bg,['hover','active','focus'].includes(state)?expected.hover:expected.bg,`${theme}/${name}/${state}: background`);
                        assert.equal(actual.color,expected.text,`${theme}/${name}/${state}: text`);
                        assert.ok(contrast(actual.color,actual.bg)>=4.5,`${theme}/${name}/${state}: readable text`);
                    }
                    const outline=page.locator('#outline-'+name);
                    for(const state of ['idle','hover','active','disabled','focus']) {
                        await outline.evaluate((e,state)=>{e.disabled=state==='disabled';e.classList.toggle('active',state==='active');e.blur()},state);
                        await page.mouse.move(630,470);
                        if(state==='hover')await outline.hover();
                        if(state==='focus') {await page.keyboard.press('Tab');await outline.focus();}
                        const actual=await color('#outline-'+name);
                        const filled=['hover','active','focus'].includes(state);
                        assert.equal(actual.color,filled?expected.text:expected.outline,`${theme}/outline-${name}/${state}: text`);
                        assert.equal(actual.bg,filled?expected.bg:'rgba(0, 0, 0, 0)',`${theme}/outline-${name}/${state}: fill`);
                        const background=filled?actual.bg:await page.locator('body').evaluate(e=>getComputedStyle(e).backgroundColor);
                        assert.ok(contrast(actual.color,background)>=4.5,`${theme}/outline-${name}/${state}: readable text`);
                    }
                    const badge=await color('#badge-'+name);
                    assert.ok(contrast(badge.color,badge.bg)>=4.5,`${theme}/${name}: readable badge`);
                    const status=await color('#text-'+name);
                    const surface=await page.locator('body').evaluate(e=>getComputedStyle(e).backgroundColor);
                    assert.ok(contrast(status.color,surface)>=4.5,`${theme}/${name}: readable status`);
                }
                const selected=await color('#choice');
                assert.equal(selected.bg,palette.bg,`${theme}: selected menu fill`);
                assert.equal(selected.color,palette.border,`${theme}: selected menu text`);
                assert.ok(contrast(selected.color,selected.bg)>=4.5,`${theme}: readable selected menu item`);
                const placeholder=await page.locator('#placeholder').evaluate(e=>({color:getComputedStyle(e,'::placeholder').color,opacity:getComputedStyle(e,'::placeholder').opacity,bg:getComputedStyle(e).backgroundColor}));
                assert.equal(placeholder.opacity,'1',`${theme}: placeholder keeps its contrast`);
                assert.ok(contrast(placeholder.color,placeholder.bg)>=4.5,`${theme}: readable placeholder`);
                await page.mouse.move(630,470);
                assert.equal((await color('#link')).color,palette.bg,`${theme}: ordinary link color`);
                await page.locator('#link').hover();
                assert.equal((await color('#link')).color,palette.color,`${theme}: ordinary link hover`);
                const textContrast=await page.evaluate(()=>{
                    const tokens=['text-base','text-muted','text-subtle'];
                    const backgrounds=['bg-base','bg-subtle','bg-muted','surface','surface-raised'];
                    return tokens.flatMap(text=>backgrounds.map(bg=>{
                        const probe=document.createElement('span');probe.style.cssText=`color:var(--color-${text});background:var(--color-${bg})`;document.body.append(probe);
                        const s=getComputedStyle(probe);const result={text,bg,fg:s.color,background:s.backgroundColor};probe.remove();return result;
                    }));
                });
                for (const sample of textContrast)assert.ok(contrast(sample.fg,sample.background)>=4.5,`${theme}/${sample.text}/${sample.bg}: readable text`);
                if(theme==='swiss-dark') {
                    for(const id of ['check','radio','mixed','switch']) {
                        const mark=await page.locator('#'+id).evaluate(e=>decodeURIComponent(getComputedStyle(e).backgroundImage));
                        assert.match(mark,/#1c2c20/,`${theme}/${id}: dark mark on pale fill`);
                    }
                }
                if(output) {fs.mkdirSync(output,{recursive:true});await page.screenshot({path:path.join(output,`theme-buttons-${theme}.png`)});}
            }
            results.push({theme,primary:palette.bg,hover:palette.color});
        }
        if(output) {fs.mkdirSync(output,{recursive:true});fs.writeFileSync(path.join(output,'theme-buttons.json'),JSON.stringify(results,null,2));
            await page.screenshot({path:path.join(output,'theme-buttons.png')});}
        console.log(`PASS: ${themes.length} themes; primary states, Swiss semantic states/text contrast, checkboxes and progress`);
    } finally {await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1});
