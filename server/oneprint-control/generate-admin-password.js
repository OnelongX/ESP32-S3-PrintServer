import {createHash, randomBytes} from 'node:crypto';

// Run only in a trusted operator terminal, not in a CI job or service logs.
const password = randomBytes(32).toString('hex');
const verifier = createHash('sha256').update(password).digest('hex');
console.log(`Initial admin password (save privately): ${password}`);
console.log(`CONTROL_ADMIN_HASH=${verifier}`);
