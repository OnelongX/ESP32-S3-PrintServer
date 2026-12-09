import {createHash, randomBytes, scrypt, timingSafeEqual} from 'node:crypto';
import {promisify} from 'node:util';

const derive = promisify(scrypt);
const options = {N: 65536, r: 8, p: 2, maxmem: 80 * 1024 * 1024};
const hex = /^[0-9a-f]{64}$/;
const digest = value => createHash('sha256').update(value).digest('hex');
const equal = (a, b) => hex.test(a ?? '') && hex.test(b ?? '') && timingSafeEqual(Buffer.from(a,'hex'), Buffer.from(b,'hex'));
const cookie = '__Host-oneprint_admin';
const maxAge = 8 * 3600;
const idle = 30 * 60 * 1000;
const validSecret = value => typeof value === 'string' && value.length > 0 && Buffer.byteLength(value) <= 256 && !/[\x00-\x1f\x7f]/.test(value);
const strong = value => validSecret(value) && [...value].length >= 12;

export function adminAuth({db, bootstrapHash, origin, now, audit, transaction, allowLegacyAdmin}) {
  db.exec('CREATE TABLE IF NOT EXISTS admin_account (id INTEGER PRIMARY KEY CHECK(id=1), salt TEXT NOT NULL, secret TEXT NOT NULL)');
  const getAccount = db.prepare('SELECT salt,secret FROM admin_account WHERE id=1');
  if (!getAccount.get() && !hex.test(bootstrapHash ?? '')) throw Error('Administrator setup requires a bootstrap hash');
  const sessions = new Map();
  let failed = 0, lastFailure = -Infinity, busy = false;
  const prune = () => { for (const [key,s] of sessions) if (now() >= s.until || now() >= s.seen + idle) sessions.delete(key); };
  const read = req => {
    prune();
    const id = (req.headers.cookie ?? '').split(';').map(v=>v.trim()).filter(v=>v.startsWith(cookie+'='));
    const raw = id.length === 1 ? id[0].slice(cookie.length+1) : '';
    if (!hex.test(raw)) return null;
    const key = digest(raw), state = sessions.get(key);
    return state ? {key,state} : null;
  };
  const setCookie = (res,value,age) => res.setHeader('Set-Cookie',`${cookie}=${value}; Path=/; Max-Age=${age}; Secure; HttpOnly; SameSite=Strict`);
  const sameOrigin = req => req.headers.origin === origin && (!req.headers['sec-fetch-site'] || req.headers['sec-fetch-site'] === 'same-origin');
  const verifySecret = async (account, supplied) => account
    ? equal((await derive(supplied,Buffer.from(account.salt,'hex'),32,options)).toString('hex'),account.secret)
    : equal(digest(supplied),bootstrapHash);
  const unauthorized = {error:'login_required'};
  const passwordRequired = {error:'password_change_required'};
  const endpoint = async (req,res,reply,body) => {
    const path = req.url;
    const current = read(req);
    if (path.endsWith('/session') && req.method === 'GET') {
      if(!current) return reply(res,401,unauthorized);
      current.state.seen=now();
      return reply(res,200,{username:'admin',mustChange:current.state.bootstrap});
    }
    if (req.method !== 'POST') return reply(res,405,{});
    if (!sameOrigin(req)) return reply(res,403,{error:'origin_rejected'});
    if (path.endsWith('/logout')) {
      if(current) sessions.delete(current.key);
      setCookie(res,'',0);
      return reply(res,200,{ok:true});
    }
    const login = path.endsWith('/login');
    if (!login && !current) return reply(res,401,unauthorized);
    const data = await body(req,2048);
    const supplied = login ? data?.password : data?.currentPassword;
    if (!validSecret(supplied) || (login && (typeof data?.username !== 'string' || data.username.length>64))) return reply(res,400,{error:'invalid_credentials_input'});
    if (!login && (!strong(data.newPassword) || supplied === data.newPassword || equal(digest(data.newPassword),bootstrapHash))) return reply(res,400,{error:'invalid_new_password'});
    if (busy || (failed >= 5 && now()-lastFailure < 30000)) {
      res.setHeader('Retry-After','30');
      return reply(res,429,{error:'try_later'});
    }
    if (now()-lastFailure >= 30000) failed=0;
    busy=true;
    try {
      const account=getAccount.get();
      const correct=await verifySecret(account,supplied);
      if (!correct || (login && data.username !== 'admin')) {
        failed++;lastFailure=now();
        return reply(res,401,{error:login?'incorrect_login':'incorrect_current_password'});
      }
      failed=0;
      if (login) {
        if(current) sessions.delete(current.key);
        const raw=randomBytes(32).toString('hex');
        prune();
        if(sessions.size>=16) sessions.delete(sessions.keys().next().value);
        sessions.set(digest(raw),{seen:now(),until:now()+maxAge*1000,bootstrap:!account});
        setCookie(res,raw,maxAge);
        return reply(res,200,{username:'admin',mustChange:!account});
      }
      const salt=randomBytes(24);
      const secret=(await derive(data.newPassword,salt,32,options)).toString('hex');
      if(!read(req))return reply(res,401,unauthorized);
      transaction(()=>{
        db.prepare('INSERT INTO admin_account VALUES(1,?,?) ON CONFLICT(id) DO UPDATE SET salt=excluded.salt,secret=excluded.secret').run(salt.toString('hex'),secret);
        audit('admin_password_changed','admin');
      });
      sessions.clear();setCookie(res,'',0);
      return reply(res,200,{ok:true});
    } finally {busy=false;}
  };
  const authorize = (req,bearerDigest) => {
    if (allowLegacyAdmin && !getAccount.get() && equal(bearerDigest,bootstrapHash)) return {status:200};
    const session=read(req);
    if (!session) return {status:bearerDigest?403:401,body:unauthorized};
    if (session.state.bootstrap) return {status:403,body:passwordRequired};
    if (req.method!=='GET'&&!sameOrigin(req)) return {status:403,body:{error:'origin_rejected'}};
    session.state.seen=now();
    return {status:200};
  };
  return {endpoint,authorize};
}
