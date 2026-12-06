// Run after `npm run build`; this is a fully mocked browser, not a board.
import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

const browser = await chromium.launch(process.env.BROWSER_EXE ? {executablePath: process.env.BROWSER_EXE} : {channel:'chrome'});
try {
  for (const width of [390, 1280]) {
    const page = await browser.newPage({viewport:{width,height:850}});
    const origin = 'http://workbench.test';
    const fwPath = '/api/printer-fw';
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    let posts = 0;
    let fw = {supported:true,stored:false,vid:0,pid:0,name:'',size:0,crc32:'00000000',usb_needs_fw:false,
      last_upload:'idle',last_error:'',usb_connected:false,usb_pid:0,busy:false,
      models:[{pid:0x2b17,name:'LaserJet 1020'},{pid:0x4117,name:'LaserJet 1018'}]};
    await page.route('**/*', async route => {
      const request = route.request();
      const url = new URL(request.url());
      const path = url.pathname;
      if (url.origin !== origin) return route.abort();
      if (path === fwPath) {
        if (request.method() === 'POST') {
          posts++;
          assert.equal(url.searchParams.get('pid'),'2b17');
          assert.equal(url.searchParams.get('name'),'fixture.dl');
          assert.equal(request.headers()['content-type'],'application/octet-stream');
          fw={...fw,stored:true,vid:0x03f0,pid:0x2b17,name:'fixture.dl',size:1100,busy:true,last_upload:'verifying'};
        }
        return route.fulfill({json:fw});
      }
      if (path === '/' || /^\/assets\/[\w.-]+\.(m?js|css)$/.test(path)) {
        const type = path === '/' ? 'text/html' : path.endsWith('.css') ? 'text/css' : 'text/javascript';
        const body = await readFile(new URL('../dist'+(path === '/' ? '/index.html' : path),import.meta.url));
        return route.fulfill({contentType:type,body});
      }
      return route.fulfill({status:404,body:''});
    });
    await page.goto(origin+'/#/printer');
    const panel=page.locator('section').filter({has:page.getByRole('heading',{name:'HP 打印机冷启动固件'})});
    const upload=panel.getByRole('button',{name:/上传固件/});
    await upload.waitFor();
    assert.equal(await upload.isEnabled(),false);
    await panel.getByLabel('固件对应机型').selectOption({label:'HP LaserJet 1018'});
    assert.equal(await upload.isEnabled(),true);
    fw={...fw,usb_connected:true,usb_pid:0x2b17,usb_needs_fw:true};
    await panel.getByText('HP LaserJet 1020',{exact:true}).waitFor({timeout:8000});
    const [chooser]=await Promise.all([page.waitForEvent('filechooser'),upload.click()]);
    await chooser.setFiles({name:'fixture.dl',mimeType:'application/octet-stream',buffer:Buffer.alloc(1100,1)});
    await panel.getByText(/正在确认打印机是否就绪/).waitFor();
    assert.equal(posts,1);
    fw={...fw,busy:false,last_upload:'unconfirmed',last_error:'ready_not_confirmed'};
    await panel.getByText(/未确认打印机就绪/).waitFor();
    fw={...fw,usb_needs_fw:false,last_upload:'ok',last_error:''};
    await panel.getByText('打印机已确认就绪',{exact:true}).waitFor();
    fw={...fw,supported:false,stored:false};
    await panel.getByText(/普通 OTA 不会添加分区/).waitFor();
    assert.deepEqual(errors,[]);
    await page.close();
    console.log(`PASS HP cold-start workbench (${width}px): explicit model, matched upload, readiness, missing partition`);
  }
} finally {
  await browser.close();
}
