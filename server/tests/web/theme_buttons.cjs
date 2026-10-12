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
const themes = [...new Set([...base.matchAll(/\[data-theme="([^"]+)"\]/g)].map(m => m[1]))];
const output = process.argv[2];
(async () => {
    const browser = await chromium.launch({headless: true, ...(process.env.BEAM_TEST_CHROME ? {executablePath: process.env.BEAM_TEST_CHROME} : {})});
    try {
        const page = await browser.newPage({viewport: {width: 640, height: 480}});
        await page.setContent(`<style>${styles}\n*{transition:none!important}</style>
            <div id="palette" style="background:var(--color-primary);color:var(--color-primary-hover);border:1px solid var(--color-on-primary)"></div>
            <button id="solid" class="btn btn-primary">Сохранить</button>
            <button id="outline" class="btn btn-outline-primary">Скопировать ID</button>
            <button class="btn btn-danger">Удалить</button>
            <input class="form-check-input" id="check" type="checkbox" checked>
            <div class="progress"><div id="progress" class="progress-bar" style="width:50%">50%</div></div>`);
        const color = id => page.locator(id).evaluate(e => {const s=getComputedStyle(e);return {bg:s.backgroundColor,color:s.color,border:s.borderTopColor}});
        const results=[];
        for (const theme of themes) {
            await page.evaluate(t => document.documentElement.dataset.theme=t, theme);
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
            results.push({theme,primary:palette.bg,hover:palette.color});
        }
        if(output) {fs.mkdirSync(output,{recursive:true});fs.writeFileSync(path.join(output,'theme-buttons.json'),JSON.stringify(results,null,2));
            await page.screenshot({path:path.join(output,'theme-buttons.png')});}
        console.log(`PASS: ${themes.length} themes, solid/outline buttons in five states, checkboxes and progress`);
    } finally {await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1});
