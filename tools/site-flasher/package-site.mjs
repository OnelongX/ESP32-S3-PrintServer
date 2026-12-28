// Publish the JS module graph as one immutable directory. ESA rules can ignore query strings.
import {createHash} from 'node:crypto';
import {mkdirSync, readFileSync, writeFileSync} from 'node:fs';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import assert from 'node:assert/strict';

const root=fileURLToPath(new URL('../../site/',import.meta.url));
const out=resolve(process.argv[2]||fileURLToPath(new URL('../../build/site-cdn/',import.meta.url)));
const entries=['style.css','site.js','device-tools.js','assets/setup-qr.svg'];
const modules=[...entries,'setup-serial.js','flash-core.js','assets/n16r8.js','assets/esptool.js','assets/esptool-licenses.txt'];
const read=name=>readFileSync(join(root,name));
const digest=createHash('sha256');
const content=modules.map(name=>{
  const bytes=read(name);
  digest.update(JSON.stringify([name,bytes.length])).update(bytes);
  return [name,bytes];
});
const prefix='assets/ui-'+digest.digest('hex').slice(0,20);
function write(name,bytes){
  const file=join(out,name);
  mkdirSync(dirname(file),{recursive:true});
  writeFileSync(file,bytes,{flag:'wx'});
}
const pages=['index.html','compatibility.html'].map(name=>{
  let html=read(name).toString();
  for(const file of name==='index.html'?entries:['style.css']){
    const ref='"'+file+'"';
    assert.ok(html.includes(ref),'Missing asset '+file+' in '+name);
    html=html.replaceAll(ref,'"'+prefix+'/'+file+'"');
  }
  return [name,html];
});
// Always use a fresh staging directory to keep unrelated files out of the release.
mkdirSync(dirname(out),{recursive:true});
mkdirSync(out);
for(const [file,bytes] of content)write(prefix+'/'+file,bytes);
for(const [file,html] of pages)write(file,html);
console.log(prefix);
