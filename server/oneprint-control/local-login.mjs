import { control } from './server.js';
import { createHash } from 'node:crypto';
const hash=x=>createHash('sha256').update(x).digest('hex');
const app=control({dbPath:'./tmp-login-db.sqlite', adminHash:hash('test-password'), adminOrigin:'http://127.0.0.1:18799'});
await new Promise(r=>app.listen(18799,'127.0.0.1',r));
console.log('listening');